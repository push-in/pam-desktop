/* webview.rs: the navigation policy and the web view controller. */
#include "pd_webview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media_util.h"
#include "pd_hash.h"
#include "pd_keys.h"
#include "pd_props.h"
#include "pd_wiremap.h"

/* A page that neither finished nor failed after this long is stopped. */
#define LOAD_TIMEOUT_MS 30000u

const char PD_WEBVIEW_BRIDGE_SCRIPT[] = PD_WEBVIEW_BRIDGE_TEXT;

bool pd_webview_host_of(pd_str url, pd_string *out) {
    const char *sep = pd_mu_find(url, "://", 3);
    if (!sep) {
        return false;
    }
    pd_str rest = pd_str_make(sep + 3, url.len - (size_t)(sep + 3 - url.ptr));
    size_t authority_len = 0;
    while (authority_len < rest.len && rest.ptr[authority_len] != '/' && rest.ptr[authority_len] != '?' &&
           rest.ptr[authority_len] != '#') {
        authority_len++;
    }
    const char *host = rest.ptr;
    size_t host_len = authority_len;
    for (size_t i = authority_len; i > 0; i--) {
        if (rest.ptr[i - 1] == '@') {
            host = rest.ptr + i;
            host_len = authority_len - i;
            break;
        }
    }
    if (host_len > 0 && host[0] == '[') {
        host++;
        host_len--;
        const char *close = memchr(host, ']', host_len);
        if (close) {
            host_len = (size_t)(close - host);
        }
    } else {
        const char *colon = memchr(host, ':', host_len);
        if (colon) {
            host_len = (size_t)(colon - host);
        }
    }
    if (host_len == 0) {
        return false;
    }
    for (size_t i = 0; i < host_len; i++) {
        char c = pd_mu_ascii_lower(host[i]);
        pd_string_push(out, &c, 1);
    }
    return true;
}

bool pd_webview_navigation_allowed(const pd_str *allowed_hosts, size_t count, pd_str url) {
    if (count == 0) {
        return true;
    }
    char *lower = pd_mu_ascii_lowercase(pd_mu_trim(url));
    pd_str view = pd_str_c(lower);
    bool allowed = pd_mu_starts_with(view, "about:") || pd_mu_starts_with(view, "data:");
    if (!allowed) {
        /* A blob: URL carries the origin that made it: it passes as that
         * page would. Any other scheme with a listed host after "://"
         * (file:, ftp:, an app's protocol handler) is not a web page. */
        if (pd_mu_starts_with(view, "blob:")) {
            view = pd_str_make(view.ptr + 5, view.len - 5);
        }
        pd_string host = {NULL, 0, 0};
        bool web = pd_mu_starts_with(view, "http://") || pd_mu_starts_with(view, "https://");
        if (web && pd_webview_host_of(view, &host)) {
            for (size_t i = 0; i < count && !allowed; i++) {
                allowed = pd_str_eq(pd_string_view(&host), allowed_hosts[i]);
            }
        }
        pd_string_free(&host);
    }
    free(lower);
    return allowed;
}

bool pd_webview_inline_page(pd_str url) {
    pd_str view = pd_mu_trim(url);
    static const char blank[] = "about:blank";
    size_t n = sizeof blank - 1;
    if (view.len < n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (pd_mu_ascii_lower(view.ptr[i]) != blank[i]) {
            return false;
        }
    }
    return view.len == n || view.ptr[n] == '#' || view.ptr[n] == '?';
}

void pd_webview_blocked_message(pd_str url, pd_string *out) {
    static const char prefix[] = "WebView blocked navigation to ";
    pd_string_push(out, prefix, sizeof prefix - 1);
    if (!pd_webview_host_of(url, out)) {
        pd_string_push(out, "unknown host", 12);
    }
}

void pd_webview_origin_of(pd_str url, pd_string *out) {
    pd_str view = pd_mu_trim(url);
    const char *sep = pd_mu_find(view, "://", 3);
    size_t scheme_len = sep ? (size_t)(sep - view.ptr) : 0;
    bool https = scheme_len == 5 && pd_mu_ascii_lower(view.ptr[4]) == 's';
    bool web = (scheme_len == 4 || https) && pd_mu_ascii_lower(view.ptr[0]) == 'h' &&
               pd_mu_ascii_lower(view.ptr[1]) == 't' && pd_mu_ascii_lower(view.ptr[2]) == 't' &&
               pd_mu_ascii_lower(view.ptr[3]) == 'p';
    pd_string host = {NULL, 0, 0};
    if (!web || !pd_webview_host_of(view, &host)) {
        pd_string_free(&host);
        pd_string_push(out, "null", 4);
        return;
    }
    /* The port follows the host: the authority ends at '/', '?' or '#', and
     * credentials end at its last '@'. */
    const char *authority = sep + 3;
    const char *end = view.ptr + view.len;
    const char *stop = authority;
    while (stop < end && *stop != '/' && *stop != '?' && *stop != '#') {
        stop++;
    }
    for (const char *c = stop; c > authority; c--) {
        if (c[-1] == '@') {
            authority = c;
            break;
        }
    }
    const char *port = NULL;
    if (authority < stop && *authority == '[') {
        const char *close = memchr(authority, ']', (size_t)(stop - authority));
        port = close && close + 1 < stop && close[1] == ':' ? close + 2 : NULL;
    } else {
        const char *colon = memchr(authority, ':', (size_t)(stop - authority));
        port = colon ? colon + 1 : NULL;
    }
    unsigned long number = 0;
    bool has_port = false;
    if (port) {
        for (const char *c = port; c < stop; c++) {
            if (*c < '0' || *c > '9' || number > 65535) {
                pd_string_free(&host);
                pd_string_push(out, "null", 4);
                return;
            }
            number = number * 10 + (unsigned long)(*c - '0');
            has_port = true;
        }
        if (number > 65535) {
            pd_string_free(&host);
            pd_string_push(out, "null", 4);
            return;
        }
    }
    pd_string_push(out, https ? "https://" : "http://", https ? 8 : 7);
    bool ipv6 = memchr(host.ptr, ':', host.len) != NULL;
    if (ipv6) {
        pd_string_push(out, "[", 1);
    }
    pd_string_push_str(out, pd_string_view(&host));
    if (ipv6) {
        pd_string_push(out, "]", 1);
    }
    if (has_port && number != (https ? 443ul : 80ul)) {
        char digits[8];
        int n = snprintf(digits, sizeof digits, ":%lu", number);
        pd_string_push(out, digits, (size_t)n);
    }
    pd_string_free(&host);
}

bool pd_webview_message_allowed(const pd_str *allowed_hosts, size_t count, pd_str url, bool inline_source) {
    if (count == 0) {
        return true;
    }
    pd_string origin = {NULL, 0, 0};
    pd_webview_origin_of(url, &origin);
    bool opaque = pd_str_eq_c(pd_string_view(&origin), "null");
    pd_string_free(&origin);
    if (opaque) {
        return inline_source && pd_webview_inline_page(url);
    }
    return pd_webview_navigation_allowed(allowed_hosts, count, url);
}

uint8_t *pd_webview_message_payload(pd_str message, pd_str origin, size_t *length) {
    *length = 0;
    /* The message alone already over the bound: no copy of it into a map. */
    if (message.len > PD_MAX_WIRE_MAP_BYTES) {
        return NULL;
    }
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "message", message);
    pd_wiremap_insert_text(&map, "url", origin);
    size_t len;
    uint8_t *payload = pd_wiremap_encode(&map, &len);
    pd_wiremap_free(&map);
    if (len > PD_MAX_WIRE_MAP_BYTES) {
        free(payload);
        return NULL;
    }
    *length = len;
    return payload;
}

/* ---- `WebViewState` -------------------------------------------------------------------- */

typedef struct web_state {
    pam_desktop_web_source_kind source_kind;
    pd_string source;
    uint32_t stop;
    bool javascript;
    bool dom_storage;
    pd_string user_agent;
    pd_string injected_script;
    bool inline_media;
    pd_string *hosts;
    size_t host_count, host_cap;
    bool scroll_enabled;
} web_state;

static void state_free(web_state *s) {
    pd_string_free(&s->source);
    pd_string_free(&s->user_agent);
    pd_string_free(&s->injected_script);
    for (size_t i = 0; i < s->host_count; i++) {
        pd_string_free(&s->hosts[i]);
    }
    free(s->hosts);
    memset(s, 0, sizeof *s);
}

static pd_string string_copy(const pd_string *s) {
    pd_string out = {NULL, 0, 0};
    pd_string_push_str(&out, pd_string_view(s));
    return out;
}

static web_state state_clone(const web_state *s) {
    web_state out = *s;
    out.source = string_copy(&s->source);
    out.user_agent = string_copy(&s->user_agent);
    out.injected_script = string_copy(&s->injected_script);
    out.hosts = pd_xmalloc(sizeof(pd_string) * (s->host_count ? s->host_count : 1));
    out.host_cap = s->host_count;
    for (size_t i = 0; i < s->host_count; i++) {
        out.hosts[i] = string_copy(&s->hosts[i]);
    }
    return out;
}

static bool string_eq(const pd_string *a, const pd_string *b) {
    return pd_str_eq(pd_string_view(a), pd_string_view(b));
}

static bool source_eq(const web_state *a, const web_state *b) {
    return a->source_kind == b->source_kind && string_eq(&a->source, &b->source);
}

static bool hosts_eq(const web_state *a, const web_state *b) {
    if (a->host_count != b->host_count) {
        return false;
    }
    for (size_t i = 0; i < a->host_count; i++) {
        if (!string_eq(&a->hosts[i], &b->hosts[i])) {
            return false;
        }
    }
    return true;
}

static bool state_eq(const web_state *a, const web_state *b) {
    return source_eq(a, b) && a->stop == b->stop && a->javascript == b->javascript &&
           a->dom_storage == b->dom_storage && string_eq(&a->user_agent, &b->user_agent) &&
           string_eq(&a->injected_script, &b->injected_script) && a->inline_media == b->inline_media &&
           hosts_eq(a, b) && a->scroll_enabled == b->scroll_enabled;
}

static pd_str *host_views(const web_state *s) {
    pd_str *views = pd_xmalloc(sizeof(pd_str) * (s->host_count ? s->host_count : 1));
    for (size_t i = 0; i < s->host_count; i++) {
        views[i] = pd_string_view(&s->hosts[i]);
    }
    return views;
}

static bool allowed(const web_state *s, pd_str url) {
    pd_str *views = host_views(s);
    bool result = pd_webview_navigation_allowed(views, s->host_count, url);
    free(views);
    return result;
}

static pam_desktop_str abi_string(const pd_string *s) { return pd_mu_abi(s->ptr, s->len); }

static void apply_set_web_view(pam_desktop_backend *backend, const pd_host_command *command) {
    const web_state *s = command->payload;
    pam_desktop_str *hosts = pd_xmalloc(sizeof(pam_desktop_str) * (s->host_count ? s->host_count : 1));
    for (size_t i = 0; i < s->host_count; i++) {
        hosts[i] = abi_string(&s->hosts[i]);
    }
    pam_desktop_web_view_state state;
    memset(&state, 0, sizeof state);
    state.source_kind = s->source_kind;
    state.source = abi_string(&s->source);
    state.stop = s->stop;
    state.javascript = s->javascript;
    state.dom_storage = s->dom_storage;
    state.user_agent = abi_string(&s->user_agent);
    state.injected_script = abi_string(&s->injected_script);
    state.inline_media = s->inline_media;
    state.allowed_hosts.items = hosts;
    state.allowed_hosts.count = s->host_count;
    state.scroll_enabled = s->scroll_enabled;
    backend->vtable->set_web_view(backend->self, command->id, &state);
    free(hosts);
}

static void free_web_payload(void *payload) {
    state_free(payload);
    free(payload);
}

static void push_state(pd_ctx *ctx, uint64_t id, const web_state *s) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_SET_WEB_VIEW;
    command.has_id = true;
    command.id = id;
    web_state *payload = pd_xmalloc(sizeof *payload);
    *payload = state_clone(s);
    command.payload = payload;
    command.apply = apply_set_web_view;
    command.free_payload = free_web_payload;
    pd_host_commands_push(ctx->commands, &command);
}

/* ---- the controller -------------------------------------------------------------------- */

typedef struct page {
    bool has_pushed;
    web_state pushed;
    uint32_t stop;
    pd_string url; /* what the main frame shows, as last reported */
    bool dirty;
} page;

typedef struct web_views {
    pd_idmap pages; /* page * */
    bool dirty;
} web_views;

static void page_free(page *p) {
    if (!p) {
        return;
    }
    if (p->has_pushed) {
        state_free(&p->pushed);
    }
    pd_string_free(&p->url);
    free(p);
}

static page *find_page(web_views *w, uint64_t id) {
    page **slot = pd_idmap_get(&w->pages, id);
    return slot ? *slot : NULL;
}

pd_controller *pd_web_views_new(const pd_controller_env *env) {
    (void)env;
    web_views *w = pd_xcalloc(1, sizeof *w);
    pd_idmap_init(&w->pages, sizeof(page *));
    return (pd_controller *)w;
}

void pd_web_views_free(pd_controller *self) {
    web_views *w = (web_views *)self;
    if (!w) {
        return;
    }
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&w->pages, &position, &id, &value)) {
        page_free(*(page **)value);
    }
    pd_idmap_free(&w->pages);
    free(w);
}

static void emit_error(pd_ctx *ctx, uint64_t id, pd_str message) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "message", message);
    size_t len;
    uint8_t *payload = pd_wiremap_encode(&map, &len);
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_WEB_VIEW_ERROR, PD_EVENT_WEBVIEW_ERROR, payload, len);
    free(payload);
    pd_wiremap_free(&map);
}

static pd_timer timeout_timer(uint64_t id) { return pd_timer_make(PD_TIMER_WEB_VIEW_TIMEOUT, id); }

void pd_web_views_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    web_views *w = (web_views *)self;
    if (change->kind == PD_CHANGE_CREATED && change->node_kind == PD_KIND_WEB_VIEW) {
        page *p = pd_xcalloc(1, sizeof *p);
        p->dirty = true;
        page *previous;
        if (pd_idmap_insert(&w->pages, change->id, &p, &previous)) {
            page_free(previous);
        }
        w->dirty = true;
    } else if (change->kind == PD_CHANGE_REMOVED && change->node_kind == PD_KIND_WEB_VIEW) {
        page *removed;
        if (pd_idmap_remove(&w->pages, change->id, &removed)) {
            page_free(removed);
        }
        pd_timers_cancel(ctx->timers, timeout_timer(change->id));
    } else if (change->kind == PD_CHANGE_UPDATED) {
        page *p = find_page(w, change->id);
        if (p) {
            p->dirty = true;
            w->dirty = true;
        }
    }
}

static void sync(web_views *w, pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    web_state state;
    memset(&state, 0, sizeof state);
    pd_str authored = pd_props_text_or_empty(props, PD_KEY_WEB_VIEW_SOURCE);
    pd_str trimmed = pd_mu_trim(authored);
    if (trimmed.len == 0) {
        state.source_kind = PAM_DESKTOP_WEB_SOURCE_NONE;
    } else if (pd_mu_starts_with(pd_mu_trim_start(authored), "<")) {
        state.source_kind = PAM_DESKTOP_WEB_SOURCE_HTML;
        pd_string_push_str(&state.source, authored);
    } else {
        state.source_kind = PAM_DESKTOP_WEB_SOURCE_URL;
        pd_string_push_str(&state.source, trimmed);
    }
    pd_str hosts = pd_props_text_or_empty(props, PD_KEY_WEB_VIEW_ALLOWED_HOSTS);
    for (size_t start = 0;;) {
        const char *newline = memchr(hosts.ptr + start, '\n', hosts.len - start);
        size_t end = newline ? (size_t)(newline - hosts.ptr) : hosts.len;
        pd_str host = pd_mu_trim(pd_str_make(hosts.ptr + start, end - start));
        if (host.len > 0) {
            pd_string lower = {NULL, 0, 0};
            for (size_t i = 0; i < host.len; i++) {
                char c = pd_mu_ascii_lower(host.ptr[i]);
                pd_string_push(&lower, &c, 1);
            }
            PD_VEC_PUSH(state.hosts, state.host_count, state.host_cap, lower);
        }
        if (!newline) {
            break;
        }
        start = end + 1;
    }
    page *p = find_page(w, id);
    if (!p) {
        state_free(&state);
        return;
    }
    p->dirty = false;
    state.stop = p->stop;
    state.javascript = pd_props_flag_or(props, PD_KEY_WEB_VIEW_JAVA_SCRIPT_ENABLED, true);
    state.dom_storage = pd_props_flag_or(props, PD_KEY_WEB_VIEW_DOM_STORAGE_ENABLED, true);
    pd_string_push_str(&state.user_agent, pd_props_text_or_empty(props, PD_KEY_WEB_VIEW_USER_AGENT));
    pd_string_push_str(&state.injected_script, pd_props_text_or_empty(props, PD_KEY_WEB_VIEW_INJECTED_JAVA_SCRIPT));
    state.inline_media = pd_props_flag_or(props, PD_KEY_WEB_VIEW_ALLOWS_INLINE_MEDIA, true);
    state.scroll_enabled = pd_props_flag_or(props, PD_KEY_SCROLL_ENABLED, true);
    const web_state *previous = p->has_pushed ? &p->pushed : NULL;
    if (previous && state_eq(previous, &state)) {
        state_free(&state);
        return;
    }
    bool source_changed = !previous || !source_eq(previous, &state);
    bool hosts_changed = previous && !hosts_eq(previous, &state);
    if (source_changed) {
        p->url.len = 0;
        if (state.source_kind == PAM_DESKTOP_WEB_SOURCE_NONE) {
            pd_timers_cancel(ctx->timers, timeout_timer(id));
        } else if (state.source_kind == PAM_DESKTOP_WEB_SOURCE_URL &&
                   !allowed(&state, pd_string_view(&state.source))) {
            /* Refused before it starts: the page on screen stays. */
            pd_timers_cancel(ctx->timers, timeout_timer(id));
            pd_string message = {NULL, 0, 0};
            pd_webview_blocked_message(pd_string_view(&state.source), &message);
            emit_error(ctx, id, pd_string_view(&message));
            pd_string_free(&message);
            state.source.len = 0;
            if (previous) {
                state.source_kind = previous->source_kind;
                pd_string_push_str(&state.source, pd_string_view(&previous->source));
            } else {
                state.source_kind = PAM_DESKTOP_WEB_SOURCE_NONE;
            }
        } else {
            pd_timers_schedule(ctx->timers, timeout_timer(id), ctx->now_ms + LOAD_TIMEOUT_MS);
        }
    } else if (hosts_changed && p->url.len > 0 && !allowed(&state, pd_string_view(&p->url))) {
        /* The page on screen is no longer allowed: stop whatever loads. */
        p->stop += 1;
        state.stop = p->stop;
        pd_timers_cancel(ctx->timers, timeout_timer(id));
        emit_error(ctx, id, pd_str_c("WebView navigation was blocked by the allowed-host policy"));
    }
    push_state(ctx, id, &state);
    if (p->has_pushed) {
        state_free(&p->pushed);
    }
    p->pushed = state;
    p->has_pushed = true;
}

void pd_web_views_after_commit(pd_controller *self, pd_ctx *ctx) {
    web_views *w = (web_views *)self;
    if (!w->dirty) {
        return;
    }
    w->dirty = false;
    uint64_t *ids = pd_xmalloc(sizeof(uint64_t) * (pd_idmap_len(&w->pages) + 1));
    size_t count = 0, position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&w->pages, &position, &id, &value)) {
        if ((*(page **)value)->dirty) {
            ids[count++] = id;
        }
    }
    for (size_t i = 0; i < count; i++) {
        sync(w, ctx, ids[i]);
    }
    free(ids);
}

void pd_web_views_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id) {
    web_views *w = (web_views *)self;
    page *p = find_page(w, id);
    if (!p || !p->has_pushed) {
        return;
    }
    p->stop += 1;
    p->pushed.stop = p->stop;
    push_state(ctx, id, &p->pushed);
    emit_error(ctx, id, pd_str_c("WebView navigation timed out after 30 seconds"));
}

static pd_str event_str(pam_desktop_str s) { return pd_str_make(s.ptr ? s.ptr : "", s.ptr ? s.len : 0); }

void pd_web_views_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_web_view_event *event) {
    web_views *w = (web_views *)self;
    page *p = find_page(w, id);
    if (!p) {
        return;
    }
    switch (event->kind) {
    case PAM_DESKTOP_WEB_VIEW_LOADED:
        p->url.len = 0;
        pd_string_push_str(&p->url, event_str(event->url));
        pd_timers_cancel(ctx->timers, timeout_timer(id));
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_WEB_VIEW_LOAD, PD_EVENT_WEBVIEW_LOAD, NULL, 0);
        break;
    case PAM_DESKTOP_WEB_VIEW_FAILED:
        pd_timers_cancel(ctx->timers, timeout_timer(id));
        emit_error(ctx, id, event_str(event->message));
        break;
    case PAM_DESKTOP_WEB_VIEW_BLOCKED: {
        pd_timers_cancel(ctx->timers, timeout_timer(id));
        pd_string message = {NULL, 0, 0};
        pd_webview_blocked_message(event_str(event->url), &message);
        emit_error(ctx, id, pd_string_view(&message));
        pd_string_free(&message);
        break;
    }
    case PAM_DESKTOP_WEB_VIEW_MESSAGE: {
        /* Backends report only the main frame's messages, with the URL it
         * shows; PHP gets that page's origin, never the URL. */
        bool inline_source = p->has_pushed && p->pushed.source_kind == PAM_DESKTOP_WEB_SOURCE_HTML;
        pd_str *hosts = p->has_pushed ? host_views(&p->pushed) : NULL;
        bool posts = pd_webview_message_allowed(hosts, p->has_pushed ? p->pushed.host_count : 0,
                                                event_str(event->url), inline_source);
        free(hosts);
        if (!posts) {
            break;
        }
        pd_string origin = {NULL, 0, 0};
        pd_webview_origin_of(event_str(event->url), &origin);
        size_t len;
        uint8_t *payload = pd_webview_message_payload(event_str(event->message), pd_string_view(&origin), &len);
        pd_string_free(&origin);
        if (!payload) {
            fprintf(stderr, "[pam-desktop] web view %llu dropped a page message of %zu bytes: with its origin, "
                    "it does not fit the %zu-byte event\n",
                    (unsigned long long)id, event_str(event->message).len, PD_MAX_WIRE_MAP_BYTES);
            emit_error(ctx, id, pd_str_c(PD_WEBVIEW_MESSAGE_TOO_LARGE));
            break;
        }
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_WEB_VIEW_MESSAGE, PD_EVENT_WEBVIEW_MESSAGE, payload, len);
        free(payload);
        break;
    }
    }
}

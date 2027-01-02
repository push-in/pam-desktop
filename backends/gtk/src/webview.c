/* The page of a `WebView` view, through WebKitGTK 6, loaded the first time
   an application shows one (dlopen): the few entry points used are resolved
   by name; objects, properties and signals go through GObject. Port of
   crates/pam-desktop-gtk/src/webview.rs. */
#include "gtk_backend.h"

#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <sys/random.h>

const char PGTK_WEB_DOWNLOAD_BLOCKED[] = "WebView blocked a download";

const char PGTK_WEBVIEW_UNAVAILABLE[] = "WebView needs WebKitGTK 6 (libwebkitgtk-6.0.so.4), which is not installed";

#define LIBRARY "libwebkitgtk-6.0.so.4"

/* WebKitUserContentInjectedFrames, WebKitUserScriptInjectionTime, WebKitUserStyleLevel. */
#define INJECT_TOP_FRAME 1
#define INJECT_AT_DOCUMENT_START 0
#define STYLE_LEVEL_USER 0
/* WebKitLoadEvent. */
#define LOAD_STARTED 0
#define LOAD_FINISHED 3
/* WebKitPolicyDecisionType. */
#define POLICY_NAVIGATION_ACTION 0
#define POLICY_NEW_WINDOW_ACTION 1
/* WebKitNetworkError, WebKitPolicyError. */
#define NETWORK_ERROR_CANCELLED 302
#define POLICY_ERROR_FRAME_LOAD_INTERRUPTED 102

typedef const char *const *Strings;

/* The entry points of WebKitGTK used by the backend. */
typedef struct {
    GType web_view_type;
    GType navigation_decision_type;
    GQuark network_error;
    GQuark policy_error;
    GObject *(*content_manager_new)(void);
    void (*add_script)(GObject *, void *);
    gboolean (*register_handler)(GObject *, const char *, const char *);
    void (*add_style_sheet)(GObject *, void *);
    void (*remove_all_style_sheets)(GObject *);
    void *(*user_script_new)(const char *, int, int, Strings, Strings);
    void (*user_script_unref)(void *);
    void *(*user_style_sheet_new)(const char *, int, int, Strings, Strings);
    void (*user_style_sheet_unref)(void *);
    void (*evaluate_javascript)(GObject *, const char *, gssize, const char *, const char *, void *, void *, void *);
    void (*load_uri)(GObject *, const char *);
    void (*load_html)(GObject *, const char *, const char *);
    void (*stop_loading)(GObject *);
    GObject *(*settings)(GObject *);
    void (*decision_ignore)(GObject *);
    void *(*decision_action)(GObject *);
    GObject *(*action_request)(void *);
    const char *(*request_uri)(GObject *);
    void (*permission_deny)(GObject *);
    GObject *(*network_session)(GObject *);
    GObject *(*download_web_view)(GObject *);
    void (*download_cancel)(GObject *);
    char *(*value_to_string)(GObject *);
} WebKit;

static bool load(WebKit *webkit)
{
    /* Never unloaded: GObject types cannot be unregistered. */
    void *library = dlopen(LIBRARY, RTLD_NOW | RTLD_GLOBAL);
    if (!library)
        return false;
#define SYMBOL(field, name)                                                                                            \
    do {                                                                                                               \
        void *pointer = dlsym(library, name);                                                                          \
        if (!pointer)                                                                                                  \
            return false;                                                                                              \
        memcpy(&field, &pointer, sizeof pointer);                                                                      \
    } while (0)
    GType (*web_view_type)(void), (*navigation_decision_type)(void);
    GQuark (*network_error)(void), (*policy_error)(void);
    SYMBOL(web_view_type, "webkit_web_view_get_type");
    SYMBOL(navigation_decision_type, "webkit_navigation_policy_decision_get_type");
    SYMBOL(network_error, "webkit_network_error_quark");
    SYMBOL(policy_error, "webkit_policy_error_quark");
    SYMBOL(webkit->content_manager_new, "webkit_user_content_manager_new");
    SYMBOL(webkit->add_script, "webkit_user_content_manager_add_script");
    SYMBOL(webkit->register_handler, "webkit_user_content_manager_register_script_message_handler");
    SYMBOL(webkit->add_style_sheet, "webkit_user_content_manager_add_style_sheet");
    SYMBOL(webkit->remove_all_style_sheets, "webkit_user_content_manager_remove_all_style_sheets");
    SYMBOL(webkit->user_script_new, "webkit_user_script_new");
    SYMBOL(webkit->user_script_unref, "webkit_user_script_unref");
    SYMBOL(webkit->user_style_sheet_new, "webkit_user_style_sheet_new");
    SYMBOL(webkit->user_style_sheet_unref, "webkit_user_style_sheet_unref");
    SYMBOL(webkit->evaluate_javascript, "webkit_web_view_evaluate_javascript");
    SYMBOL(webkit->load_uri, "webkit_web_view_load_uri");
    SYMBOL(webkit->load_html, "webkit_web_view_load_html");
    SYMBOL(webkit->stop_loading, "webkit_web_view_stop_loading");
    SYMBOL(webkit->settings, "webkit_web_view_get_settings");
    SYMBOL(webkit->decision_ignore, "webkit_policy_decision_ignore");
    SYMBOL(webkit->decision_action, "webkit_navigation_policy_decision_get_navigation_action");
    SYMBOL(webkit->action_request, "webkit_navigation_action_get_request");
    SYMBOL(webkit->request_uri, "webkit_uri_request_get_uri");
    SYMBOL(webkit->permission_deny, "webkit_permission_request_deny");
    SYMBOL(webkit->network_session, "webkit_web_view_get_network_session");
    SYMBOL(webkit->download_web_view, "webkit_download_get_web_view");
    SYMBOL(webkit->download_cancel, "webkit_download_cancel");
    /* Also found in the libraries WebKitGTK depends on (libjavascriptcoregtk). */
    SYMBOL(webkit->value_to_string, "jsc_value_to_string");
#undef SYMBOL
    webkit->web_view_type = web_view_type();
    webkit->navigation_decision_type = navigation_decision_type();
    webkit->network_error = network_error();
    webkit->policy_error = policy_error();
    return true;
}

/* The library, loaded on first use; NULL when it is not installed or lacks
   an entry point. */
static const WebKit *webkit_get(void)
{
    static WebKit webkit;
    static int state; /* 0 untried, 1 loaded, 2 unavailable */
    if (!state)
        state = load(&webkit) ? 1 : 2;
    return state == 1 ? &webkit : NULL;
}

typedef struct {
    int refs;
    const WebKit *webkit;
    pam_desktop_node_id id;
    pam_desktop_event_queue *events;
    GWeakRef view;
    /* Shared with the signal handlers. */
    pam_desktop_str *allowed_hosts;
    size_t allowed_count;
    /* Prefixes every message of this view's bridge (pgtk_web_bridge). */
    char token[PGTK_WEB_TOKEN_LEN + 1];
    char *script;
    bool javascript;
    /* A main-frame page finished and nothing new started since. */
    bool loaded;
} Shared;

struct PgtkWebHost {
    Shared *shared;
    GObject *view;
    /* The network session's download-started handler, removed on destroy:
       the session outlives the view. */
    GObject *session;
    gulong download_handler;
    GtkWidget *widget;
    GObject *content;
    bool has_state;
    pam_desktop_web_source_kind source_kind;
    char *source;
    uint32_t stop;
    bool scroll_enabled;
};

static Shared *shared_ref(Shared *shared)
{
    shared->refs++;
    return shared;
}

static void hosts_clear(Shared *shared)
{
    for (size_t i = 0; i < shared->allowed_count; i++)
        pgtk_str_clear(&shared->allowed_hosts[i]);
    g_free(shared->allowed_hosts);
    shared->allowed_hosts = NULL;
    shared->allowed_count = 0;
}

static void shared_unref(gpointer data, GClosure *closure)
{
    Shared *shared = data;
    if (--shared->refs > 0)
        return;
    hosts_clear(shared);
    g_free(shared->script);
    g_weak_ref_clear(&shared->view);
    g_free(shared);
}

static char *uri_of(GObject *view)
{
    char *uri = NULL;
    g_object_get(view, "uri", &uri, NULL);
    return uri ? uri : g_strdup("");
}

static void evaluate(const WebKit *webkit, GObject *view, const char *script)
{
    if (script[0])
        webkit->evaluate_javascript(view, script, -1, NULL, NULL, NULL, NULL, NULL);
}

static void push_web(Shared *shared, pam_desktop_web_view_event_kind kind, const char *message, const char *url)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WEB_VIEW};
    event.u.web_view.id = shared->id;
    event.u.web_view.event.kind = kind;
    event.u.web_view.event.message = pgtk_str_from(message);
    event.u.web_view.event.url = pgtk_str_from(url);
    pam_desktop_event_queue_push(shared->events, &event);
}

bool pgtk_web_token(char token[PGTK_WEB_TOKEN_LEN + 1])
{
    unsigned char bytes[PGTK_WEB_TOKEN_LEN / 2];
    size_t filled = 0;
    while (filled < sizeof bytes) {
        ssize_t got = getrandom(bytes + filled, sizeof bytes - filled, 0);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        filled += (size_t)got;
    }
    static const char HEX[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof bytes; i++) {
        token[2 * i] = HEX[bytes[i] >> 4];
        token[2 * i + 1] = HEX[bytes[i] & 15];
    }
    token[PGTK_WEB_TOKEN_LEN] = '\0';
    return true;
}

/* WebKitGTK registers the `pam` handler in every frame of the page and does
   not tell which frame posted (webkit_user_content_manager_register_script_
   message_handler, `script-message-received`). The bridge, injected in the
   top frame only, keeps the view's token in a closure and prefixes every
   message with it: an iframe of another origin can call the raw handler but
   cannot reach the closure, so its messages are dropped. The handler is
   taken at document start, before any script of the page runs. */
char *pgtk_web_bridge(const char *token)
{
    GString *bridge = g_string_new(PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT);
    g_string_replace(bridge, "__PAM_POST__", "send", 0);
    /* The token is only in this script's text, held by `send`'s closure;
       PamNative.postMessage.toString() shows `send(…)`, never the token. */
    char *script = g_strconcat("(function(){var send;try{var handler=window.webkit.messageHandlers.pam,"
                               "post=handler.postMessage.bind(handler),token='",
                               token, "';send=function(message){post(token+message);};}catch(e){return;}",
                               bridge->str, "})();", NULL);
    g_string_free(bridge, TRUE);
    return script;
}

const char *pgtk_web_unwrap(const char *token, const char *message)
{
    size_t length = strlen(token);
    if (length == 0 || !message || strncmp(message, token, length) != 0)
        return NULL;
    return message + length;
}

static void message_received(GObject *content, GObject *value, gpointer data)
{
    Shared *shared = data;
    if (!value)
        return;
    char *raw = shared->webkit->value_to_string(value);
    /* Only the top frame's bridge knows the token; anything else is dropped. */
    const char *message = pgtk_web_unwrap(shared->token, raw);
    if (message) {
        GObject *view = g_weak_ref_get(&shared->view);
        char *url = view ? uri_of(view) : g_strdup("");
        if (view)
            g_object_unref(view);
        push_web(shared, PAM_DESKTOP_WEB_VIEW_MESSAGE, message, url);
        g_free(url);
    }
    g_free(raw);
}

static void load_changed(GObject *view, int load_event, gpointer data)
{
    Shared *shared = data;
    if (load_event == LOAD_STARTED) {
        shared->loaded = false;
    } else if (load_event == LOAD_FINISHED) {
        /* A failed load also "finishes"; it was reported already. */
        gboolean loading = FALSE;
        double progress = 0.0;
        g_object_get(view, "is-loading", &loading, "estimated-load-progress", &progress, NULL);
        if (loading || progress < 1.0)
            return;
        shared->loaded = true;
        if (shared->javascript)
            evaluate(shared->webkit, view, shared->script);
        char *url = uri_of(view);
        push_web(shared, PAM_DESKTOP_WEB_VIEW_LOADED, "", url);
        g_free(url);
    }
}

static gboolean load_failed(GObject *view, int load_event, const char *uri, GError *error, gpointer data)
{
    Shared *shared = data;
    if (!error)
        return FALSE;
    /* A stopped load (timeout, new source) is not a failure of the page, nor
       a navigation that became a refused download (reported on its own), as
       on macOS. */
    bool cancelled = (error->domain == shared->webkit->network_error && error->code == NETWORK_ERROR_CANCELLED) ||
                     (error->domain == shared->webkit->policy_error &&
                      error->code == POLICY_ERROR_FRAME_LOAD_INTERRUPTED);
    if (!cancelled)
        push_web(shared, PAM_DESKTOP_WEB_VIEW_FAILED, error->message, "");
    return FALSE;
}

static gboolean decide_policy(GObject *view, GObject *decision, int type, gpointer data)
{
    Shared *shared = data;
    const WebKit *webkit = shared->webkit;
    if (!decision)
        return FALSE;
    /* New windows are never opened. */
    if (type == POLICY_NEW_WINDOW_ACTION) {
        webkit->decision_ignore(decision);
        return TRUE;
    }
    if (type != POLICY_NAVIGATION_ACTION || !g_type_is_a(G_OBJECT_TYPE(decision), webkit->navigation_decision_type))
        return FALSE;
    void *action = webkit->decision_action(decision);
    if (!action)
        return FALSE;
    /* Every frame is restricted, iframes included, as on macOS and Windows.
       (webkit_navigation_action_get_frame_name is the name of the target
       frame, not a sign of an iframe: it is NULL for both.) */
    GObject *request = webkit->action_request(action);
    const char *uri = request ? webkit->request_uri(request) : NULL;
    char *url = uri ? g_utf8_make_valid(uri, -1) : g_strdup("");
    pam_desktop_str_list hosts = {shared->allowed_hosts, shared->allowed_count};
    gboolean handled = FALSE;
    if (!pam_desktop_webview_navigation_allowed(&hosts, url)) {
        webkit->decision_ignore(decision);
        push_web(shared, PAM_DESKTOP_WEB_VIEW_BLOCKED, "", url);
        handled = TRUE;
    }
    g_free(url);
    return handled;
}

/* Permission prompts (camera, location, notifications…) are denied. */
static gboolean permission_request(GObject *view, GObject *request, gpointer data)
{
    Shared *shared = data;
    if (!request)
        return FALSE;
    shared->webkit->permission_deny(request);
    return TRUE;
}

/* The view never downloads, as on macOS and Windows (push-in/pam-team#1379).
   Every way a page starts one ends here: `<a download>` with a `data:`,
   `blob:` or http URL, and a response WebKit would not show (an attachment,
   an unknown type), which the default response policy turns into a
   download. Each is cancelled before it picks a destination and reported to
   onError. The network session may be shared with other views: each handler
   only takes its own view's downloads. */
static void download_started(GObject *session, GObject *download, gpointer data)
{
    Shared *shared = data;
    if (!download)
        return;
    GObject *view = g_weak_ref_get(&shared->view);
    bool ours = view && shared->webkit->download_web_view(download) == view;
    if (view)
        g_object_unref(view);
    if (!ours)
        return;
    shared->webkit->download_cancel(download);
    push_web(shared, PAM_DESKTOP_WEB_VIEW_FAILED, PGTK_WEB_DOWNLOAD_BLOCKED, "");
}

/* NULL when WebKitGTK is not installed. */
PgtkWebHost *pgtk_web_new(pam_desktop_node_id id, PamView *container, pam_desktop_event_queue *events)
{
    const WebKit *webkit = webkit_get();
    if (!webkit)
        return NULL;
    /* One token per view: the bridge is installed once, here. */
    char token[PGTK_WEB_TOKEN_LEN + 1];
    if (!pgtk_web_token(token))
        return NULL;
    GObject *content = webkit->content_manager_new();
    /* Pages reach the application through `PamNative.postMessage`, from the
       top frame only. */
    char *bridge = pgtk_web_bridge(token);
    void *script = webkit->user_script_new(bridge, INJECT_TOP_FRAME, INJECT_AT_DOCUMENT_START, NULL, NULL);
    g_free(bridge);
    webkit->add_script(content, script);
    webkit->user_script_unref(script);
    webkit->register_handler(content, "pam", NULL);
    GObject *view = g_object_new(webkit->web_view_type, "user-content-manager", content, NULL);
    if (!GTK_IS_WIDGET(view)) {
        g_object_unref(view);
        g_object_unref(content);
        return NULL;
    }
    g_object_ref_sink(view);
    GObject *settings = webkit->settings(view);
    if (settings)
        g_object_set(settings, "javascript-can-open-windows-automatically", FALSE, "enable-developer-extras", FALSE,
                     NULL);
    gtk_widget_set_parent(GTK_WIDGET(view), GTK_WIDGET(container));
    Shared *shared = g_new0(Shared, 1);
    shared->refs = 1;
    shared->webkit = webkit;
    shared->id = id;
    shared->events = events;
    memcpy(shared->token, token, sizeof token);
    shared->script = g_strdup("");
    shared->javascript = true;
    g_weak_ref_init(&shared->view, view);
    g_signal_connect_data(content, "script-message-received::pam", G_CALLBACK(message_received), shared_ref(shared),
                          shared_unref, 0);
    g_signal_connect_data(view, "load-changed", G_CALLBACK(load_changed), shared_ref(shared), shared_unref, 0);
    g_signal_connect_data(view, "load-failed", G_CALLBACK(load_failed), shared_ref(shared), shared_unref, 0);
    g_signal_connect_data(view, "decide-policy", G_CALLBACK(decide_policy), shared_ref(shared), shared_unref, 0);
    g_signal_connect_data(view, "permission-request", G_CALLBACK(permission_request), shared_ref(shared),
                          shared_unref, 0);
    PgtkWebHost *host = g_new0(PgtkWebHost, 1);
    GObject *session = webkit->network_session(view);
    if (session) {
        host->session = g_object_ref(session);
        host->download_handler = g_signal_connect_data(session, "download-started", G_CALLBACK(download_started),
                                                       shared_ref(shared), shared_unref, 0);
    }
    host->shared = shared;
    host->view = view;
    host->widget = GTK_WIDGET(view);
    host->content = content;
    return host;
}

GtkWidget *pgtk_web_widget(PgtkWebHost *host) { return host->widget; }

static void stop(PgtkWebHost *host) { host->shared->webkit->stop_loading(host->view); }

void pgtk_web_destroy(PgtkWebHost *host)
{
    stop(host);
    if (host->session) {
        g_signal_handler_disconnect(host->session, host->download_handler);
        g_object_unref(host->session);
    }
    gtk_widget_unparent(host->widget);
    g_object_unref(host->view);
    g_object_unref(host->content);
    shared_unref(host->shared, NULL);
    g_free(host->source);
    g_free(host);
}

void pgtk_web_apply(PgtkWebHost *host, const pam_desktop_web_view_state *state)
{
    Shared *shared = host->shared;
    const WebKit *webkit = shared->webkit;
    hosts_clear(shared);
    shared->allowed_hosts = g_new0(pam_desktop_str, state->allowed_hosts.count + 1);
    for (size_t i = 0; i < state->allowed_hosts.count; i++)
        shared->allowed_hosts[i] = pgtk_str_dup(state->allowed_hosts.items[i]);
    shared->allowed_count = state->allowed_hosts.count;
    shared->javascript = state->javascript;
    GObject *settings = webkit->settings(host->view);
    if (settings)
        /* No value restores the user agent of WebKitGTK. */
        g_object_set(settings, "enable-javascript", (gboolean)state->javascript, "enable-html5-local-storage",
                     (gboolean)state->dom_storage, "media-playback-requires-user-gesture",
                     (gboolean)!state->inline_media, "user-agent",
                     state->user_agent.len ? state->user_agent.ptr : NULL, NULL);
    bool script_changed = host->has_state && strcmp(shared->script, state->injected_script.ptr) != 0;
    g_free(shared->script);
    shared->script = g_strdup(state->injected_script.ptr);
    if (host->has_state && host->stop != state->stop)
        stop(host);
    bool source_changed = !host->has_state || host->source_kind != state->source_kind ||
                          strcmp(host->source, state->source.ptr) != 0;
    if (source_changed) {
        switch (state->source_kind) {
        case PAM_DESKTOP_WEB_SOURCE_NONE: stop(host); break;
        case PAM_DESKTOP_WEB_SOURCE_URL:
            shared->loaded = false;
            webkit->load_uri(host->view, state->source.ptr);
            break;
        case PAM_DESKTOP_WEB_SOURCE_HTML:
            shared->loaded = false;
            webkit->load_html(host->view, state->source.ptr, NULL);
            break;
        }
    } else if (script_changed && shared->loaded && state->javascript) {
        evaluate(webkit, host->view, state->injected_script.ptr);
    }
    if (!host->has_state || host->scroll_enabled != state->scroll_enabled) {
        webkit->remove_all_style_sheets(host->content);
        if (!state->scroll_enabled) {
            void *sheet = webkit->user_style_sheet_new("html,body{overflow:hidden !important;}", INJECT_TOP_FRAME,
                                                       STYLE_LEVEL_USER, NULL, NULL);
            webkit->add_style_sheet(host->content, sheet);
            webkit->user_style_sheet_unref(sheet);
        }
    }
    host->has_state = true;
    host->source_kind = state->source_kind;
    g_free(host->source);
    host->source = g_strdup(state->source.ptr);
    host->stop = state->stop;
    host->scroll_enabled = state->scroll_enabled;
}

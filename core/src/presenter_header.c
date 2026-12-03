/* presenter/header.rs: the header a `NavigationHost` asks the host to draw, a
 * bar over the top of the routes with the title of the active route, a back
 * button when there is somewhere to go back to, and an optional search field. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_presenter.h"

#define HEIGHT 56.0f
#define BACK_WIDTH 44.0f

typedef struct pd_header_chrome {
    bool has_bar;
    pd_node_id bar;
    bool has_search;
    pd_node_id search;
    /* Everything the bar was built from; a different key rebuilds it. */
    pd_string signature;
    bool dirty;
} pd_header_chrome;

void pd_headers_init(pd_headers *self) {
    pd_idmap_init(&self->hosts, sizeof(pd_header_chrome));
    self->dirty = false;
}

void pd_headers_free(pd_headers *self) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->hosts, &position, &key, &value)) {
        pd_string_free(&((pd_header_chrome *)value)->signature);
    }
    pd_idmap_free(&self->hosts);
}

void pd_headers_on_change(pd_headers *self, pd_ctx *ctx, const pd_change *change) {
    (void)ctx;
    if (change->kind == PD_CHANGE_CREATED && change->node_kind == PD_KIND_NAVIGATION_HOST) {
        pd_header_chrome chrome, previous;
        memset(&chrome, 0, sizeof chrome);
        chrome.dirty = true;
        if (pd_idmap_insert(&self->hosts, change->id, &chrome, &previous)) {
            pd_string_free(&previous.signature);
        }
        self->dirty = true;
    } else if (change->kind == PD_CHANGE_REMOVED && change->node_kind == PD_KIND_NAVIGATION_HOST) {
        /* The bar is a child of the host and goes away with it. */
        pd_header_chrome removed;
        if (pd_idmap_remove(&self->hosts, change->id, &removed)) {
            pd_string_free(&removed.signature);
        }
    } else if (change->kind == PD_CHANGE_UPDATED || change->kind == PD_CHANGE_FRAME) {
        pd_header_chrome *chrome = pd_idmap_get(&self->hosts, change->id);
        if (chrome) {
            chrome->dirty = true;
            self->dirty = true;
        }
    }
}

bool pd_headers_search_host(const pd_headers *self, pd_node_id input, pd_node_id *host) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->hosts, &position, &key, &value)) {
        const pd_header_chrome *chrome = value;
        if (chrome->has_search && chrome->search == input) {
            *host = key;
            return true;
        }
    }
    return false;
}

/* Rust's `Display` of an f32: the shortest digits that round-trip, written
 * without an exponent ("1", "0.5", "100000000000000000000", "-0", "NaN"). */
static bool f32_round_trips(const char *digits, size_t n, int exp10, float value) {
    char text[64];
    snprintf(text, sizeof text, "%c.%.*se%d", digits[0], (int)(n - 1), digits + 1, exp10);
    return strtof(text, NULL) == value;
}

static void f32_neighbour(const char *digits, size_t n, int exp10, int step, char *out, int *out_exp) {
    memcpy(out, digits, n);
    *out_exp = exp10;
    if (step > 0) {
        size_t i = n;
        while (i > 0 && out[i - 1] == '9') {
            out[--i] = '0';
        }
        if (i == 0) { /* 9.99 -> 1.00e+1 */
            out[0] = '1';
            *out_exp = exp10 + 1;
        } else {
            out[i - 1]++;
        }
    } else {
        size_t i = n;
        while (i > 0 && out[i - 1] == '0') {
            out[--i] = '9';
        }
        if (i > 0) {
            out[i - 1]--;
        }
        if (out[0] == '0') { /* 1.00 -> 9.99e-1 */
            memmove(out, out + 1, n - 1);
            out[n - 1] = '9';
            *out_exp = exp10 - 1;
        }
    }
}

static void display_f32(pd_string *out, float value) {
    if (isnan(value)) {
        pd_string_push(out, "NaN", 3);
        return;
    }
    if (signbit(value)) {
        pd_string_push(out, "-", 1);
        value = -value;
    }
    if (isinf(value)) {
        pd_string_push(out, "inf", 3);
        return;
    }
    if (value == 0.0f) {
        pd_string_push(out, "0", 1);
        return;
    }
    char digits[24];
    size_t n = 0;
    int exp10 = 0;
    for (int precision = 1; precision <= 9; precision++) {
        char buffer[64];
        snprintf(buffer, sizeof buffer, "%.*e", precision - 1, (double)value);
        n = 0;
        const char *p = buffer;
        while (*p && *p != 'e') {
            if (*p >= '0' && *p <= '9') {
                digits[n++] = *p;
            }
            p++;
        }
        exp10 = atoi(p + 1);
        bool found = f32_round_trips(digits, n, exp10, value);
        for (int step = 1; !found && step >= -1; step -= 2) {
            char other[24];
            int other_exp;
            f32_neighbour(digits, n, exp10, step, other, &other_exp);
            if (f32_round_trips(other, n, other_exp, value)) {
                memcpy(digits, other, n);
                exp10 = other_exp;
                found = true;
            }
        }
        if (found) {
            break;
        }
    }
    while (n > 1 && digits[n - 1] == '0') {
        n--;
    }
    if (exp10 >= 0) {
        size_t whole = (size_t)exp10 + 1;
        for (size_t i = 0; i < whole; i++) {
            pd_string_push(out, i < n ? &digits[i] : "0", 1);
        }
        if (n > whole) {
            pd_string_push(out, ".", 1);
            pd_string_push(out, digits + whole, n - whole);
        }
    } else {
        pd_string_push(out, "0.", 2);
        for (int i = 0; i < -exp10 - 1; i++) {
            pd_string_push(out, "0", 1);
        }
        pd_string_push(out, digits, n);
    }
}

static void push_bool(pd_string *s, bool value) { pd_string_push_str(s, pd_str_c(value ? "true" : "false")); }

static void push_i64(pd_string *s, int64_t value) {
    char buffer[32];
    int n = snprintf(buffer, sizeof buffer, "%" PRId64, value);
    pd_string_push(s, buffer, (size_t)n);
}

static void put_str(pd_propmap *map, uint16_t key, pd_str text) {
    pam_value value = pd_value_string(text);
    pd_propmap_insert(map, key, &value);
}

static void sync(pd_headers *self, pd_ctx *ctx, pd_node_id id, bool dark) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    bool shown = pd_props_flag_or(props, PD_KEY_NAVIGATION_HEADER_SHOWN, false);
    pd_str title = pd_props_text_or_empty(props, PD_KEY_NAVIGATION_TITLE);
    bool transparent = pd_props_flag_or(props, PD_KEY_NAVIGATION_HEADER_TRANSPARENT, false);
    int64_t background, tint;
    if (!pd_props_integer(props, PD_KEY_NAVIGATION_HEADER_BACKGROUND_COLOR, &background)) {
        background = dark ? 0xFF1C1C1E : 0xFFFFFFFF;
    }
    if (!pd_props_integer(props, PD_KEY_NAVIGATION_HEADER_TINT_COLOR, &tint)) {
        tint = dark ? 0xFFFFFFFF : 0xFF000000;
    }
    bool shadow = pd_props_flag_or(props, PD_KEY_NAVIGATION_HEADER_SHADOW_VISIBLE, true) && !transparent;
    bool search = pd_props_flag_or(props, PD_KEY_NAVIGATION_HEADER_SEARCH_ENABLED, false);
    pd_str placeholder;
    if (!pd_props_text(props, PD_KEY_NAVIGATION_HEADER_SEARCH_PLACEHOLDER, &placeholder)) {
        placeholder = pd_str_c(pd_i18n_text(PAM_DESKTOP_TEXT_SEARCH));
    }
    /* PHP disables the gesture on the first route: nothing to go back to. */
    bool back = false;
    if (pd_props_flag_or(props, PD_KEY_NAVIGATION_GESTURE_ENABLED, true)) {
        size_t routes = 0;
        for (size_t i = 0; i < node->children.len; i++) {
            const pd_scene_node *child = pd_scene_node_get(ctx->scene, node->children.items[i]);
            if (child && !pd_scene_node_is_synthetic(child)) {
                routes++;
            }
        }
        back = routes >= 2;
    }
    pd_string signature = {NULL, 0, 0};
    push_bool(&signature, shown);
    pd_string_push(&signature, "|", 1);
    pd_string_push_str(&signature, title);
    pd_string_push(&signature, "|", 1);
    push_bool(&signature, transparent);
    pd_string_push(&signature, "|", 1);
    push_i64(&signature, background);
    pd_string_push(&signature, "|", 1);
    push_i64(&signature, tint);
    pd_string_push(&signature, "|", 1);
    push_bool(&signature, shadow);
    pd_string_push(&signature, "|", 1);
    push_bool(&signature, search);
    pd_string_push(&signature, "|", 1);
    pd_string_push_str(&signature, placeholder);
    pd_string_push(&signature, "|", 1);
    push_bool(&signature, back);
    pd_string_push(&signature, "|", 1);
    display_f32(&signature, frame.x);
    pd_string_push(&signature, "|", 1);
    display_f32(&signature, frame.y);
    pd_string_push(&signature, "|", 1);
    display_f32(&signature, frame.width);

    pd_header_chrome *chrome = pd_idmap_get(&self->hosts, id);
    if (!chrome) {
        pd_string_free(&signature);
        return;
    }
    chrome->dirty = false;
    if (pd_str_eq(pd_string_view(&chrome->signature), pd_string_view(&signature))) {
        pd_string_free(&signature);
        return;
    }
    /* `title` and `placeholder` borrow the host's properties, which the
     * chrome below never changes. */
    pd_string_free(&chrome->signature);
    chrome->signature = signature;
    if (chrome->has_bar) {
        chrome->has_bar = false;
        pd_scene_remove_synthetic(ctx->scene, chrome->bar);
    }
    chrome->has_search = false;
    if (!shown) {
        return;
    }
    pd_propmap bar_props = {NULL, 0, 0};
    pd_propmap_insert_owned(&bar_props, PD_KEY_BACKGROUND_COLOR, pd_value_integer(transparent ? 0 : background));
    if (shadow) {
        put_str(&bar_props, PD_KEY_BOX_SHADOWS, pd_str_c("[[0,1,4,0,520093696,0]]"));
    }
    pd_node_id bar = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &bar_props,
                                            pd_rect_new(frame.x, frame.y, frame.width, HEIGHT), 1000, NULL);
    float left = frame.x + 16.0f;
    if (back) {
        pd_propmap glyph = {NULL, 0, 0};
        put_str(&glyph, PD_KEY_TEXT, pd_str_c("\xE2\x80\xB9")); /* ‹ */
        pd_propmap_insert_owned(&glyph, PD_KEY_FONT_SIZE, pd_value_float(30.0));
        pd_propmap_insert_owned(&glyph, PD_KEY_TEXT_COLOR, pd_value_integer(tint));
        pd_propmap_insert_owned(&glyph, PD_KEY_TEXT_ALIGN, pd_value_integer(2));
        put_str(&glyph, PD_KEY_CURSOR, pd_str_c("pointer"));
        pd_propmap_insert_owned(&glyph, PD_KEY_ACCESSIBILITY_ROLE, pd_value_integer(2));
        put_str(&glyph, PD_KEY_ACCESSIBILITY_LABEL, pd_str_c("Back"));
        pd_action action;
        memset(&action, 0, sizeof action);
        action.kind = PD_ACTION_NAVIGATION_BACK;
        action.node = id;
        pd_scene_add_synthetic(ctx->scene, bar, PD_KIND_TEXT, &glyph,
                               pd_rect_new(frame.x + 4.0f, frame.y, BACK_WIDTH, HEIGHT), 1, &action);
        left = frame.x + 4.0f + BACK_WIDTH + 4.0f;
    }
    float right = frame.x + frame.width - 16.0f;
    /* The scene may have moved node storage: read the host's texts again. */
    node = pd_scene_node_get(ctx->scene, id);
    props = pd_scene_node_props(node);
    if (search) {
        if (!pd_props_text(props, PD_KEY_NAVIGATION_HEADER_SEARCH_PLACEHOLDER, &placeholder)) {
            placeholder = pd_str_c(pd_i18n_text(PAM_DESKTOP_TEXT_SEARCH));
        }
        pd_propmap input = {NULL, 0, 0};
        put_str(&input, PD_KEY_PLACEHOLDER, placeholder);
        pd_propmap_insert_owned(&input, PD_KEY_FONT_SIZE, pd_value_float(15.0));
        pd_propmap_insert_owned(&input, PD_KEY_TEXT_COLOR, pd_value_integer(tint));
        pd_propmap_insert_owned(&input, PD_KEY_PADDING_LEFT, pd_value_float(12.0));
        pd_propmap_insert_owned(&input, PD_KEY_PADDING_RIGHT, pd_value_float(12.0));
        pd_propmap_insert_owned(&input, PD_KEY_BORDER_RADIUS, pd_value_float(10.0));
        pd_propmap_insert_owned(&input, PD_KEY_BACKGROUND_COLOR, pd_value_integer(dark ? 0x24FFFFFF : 0x14000000));
        pd_propmap_insert_owned(&input, PD_KEY_ON_CHANGE, pd_value_boolean(true));
        chrome->search = pd_scene_add_synthetic(
            ctx->scene, bar, PD_KIND_INPUT, &input,
            pd_rect_new(left, frame.y + 8.0f, pd_maxf(right - left, 40.0f), HEIGHT - 16.0f), 2, NULL);
        chrome->has_search = true;
    } else {
        title = pd_props_text_or_empty(props, PD_KEY_NAVIGATION_TITLE);
        pd_propmap label = {NULL, 0, 0};
        put_str(&label, PD_KEY_TEXT, title);
        pd_propmap_insert_owned(&label, PD_KEY_FONT_SIZE, pd_value_float(17.0));
        pd_propmap_insert_owned(&label, PD_KEY_FONT_WEIGHT, pd_value_integer(600));
        pd_propmap_insert_owned(&label, PD_KEY_TEXT_COLOR, pd_value_integer(tint));
        pd_propmap_insert_owned(&label, PD_KEY_NUMBER_OF_LINES, pd_value_integer(1));
        pd_propmap_insert_owned(&label, PD_KEY_ACCESSIBILITY_ROLE, pd_value_integer(10));
        pd_propmap_insert_owned(&label, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
        pd_scene_add_synthetic(ctx->scene, bar, PD_KIND_TEXT, &label,
                               pd_rect_new(left, frame.y, pd_maxf(right - left, 40.0f), HEIGHT), 2, NULL);
    }
    chrome->has_bar = true;
    chrome->bar = bar;
}

void pd_headers_after_commit(pd_headers *self, pd_ctx *ctx, bool dark) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    size_t count = pd_idmap_len(&self->hosts), n = 0, position = 0;
    pd_node_id *dirty = pd_xmalloc(sizeof(pd_node_id) * (count + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->hosts, &position, &key, &value)) {
        if (((pd_header_chrome *)value)->dirty) {
            dirty[n++] = key;
        }
    }
    for (size_t i = 0; i < n; i++) {
        sync(self, ctx, dirty[i], dark);
    }
    free(dirty);
}

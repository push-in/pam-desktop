/* The test driver (driver.rs). */
#include "pd_driver.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_json.h"
#include "pd_keys.h"
#include "pd_scene.h"

static atomic_bool FAILED = false;

void pd_driver_fail(void) { atomic_store(&FAILED, true); }
bool pd_driver_failed(void) { return atomic_load(&FAILED); }

typedef enum step_kind {
    STEP_WAIT = 0,
    STEP_CLICK,
    STEP_HOVER,
    STEP_TYPE,
    STEP_SUBMIT,
    STEP_KEY,
    STEP_EXPECT,
    STEP_SLEEP
} step_kind;

typedef struct step {
    step_kind kind;
    char *text;  /* selector, typed text or key */
    char *into;  /* TYPE: selector or NULL */
    uint8_t count; /* CLICK */
    bool present;  /* EXPECT */
    uint64_t ms;   /* SLEEP */
    uint64_t timeout;
} step;

struct pd_driver {
    step *steps;
    size_t count, cap;
    size_t index;
    bool has_started;
    uint64_t started;
    unsigned scrolls; /* wheels sent for the current step */
};

void pd_driver_action_free(pd_driver_action *action) {
    free(action->text);
    action->text = NULL;
}

void pd_driver_free(pd_driver *driver) {
    if (!driver) {
        return;
    }
    for (size_t i = 0; i < driver->count; i++) {
        free(driver->steps[i].text);
        free(driver->steps[i].into);
    }
    free(driver->steps);
    free(driver);
}

size_t pd_driver_steps(const pd_driver *driver) { return driver->count; }

static char *format_error(const char *format, ...) __attribute__((format(printf, 1, 2)));
static char *format_error(const char *format, ...) {
    va_list args;
    va_start(args, format);
    char *message = NULL;
    if (vasprintf(&message, format, args) < 0) {
        message = NULL;
    }
    va_end(args);
    return message;
}

pd_driver *pd_driver_load(const char *path, char **error) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        *error = format_error("%s: %s", path, strerror(errno));
        return NULL;
    }
    pd_string text = {0};
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, file)) > 0) {
        pd_string_push(&text, buffer, n);
    }
    fclose(file);
    if (!pd_utf8_valid(text.ptr ? text.ptr : "", text.len)) {
        pd_string_free(&text);
        *error = format_error("%s: stream did not contain valid UTF-8", path);
        return NULL;
    }
    pd_driver *driver = pd_driver_parse(pd_str_make(text.ptr ? text.ptr : "", text.len), error);
    pd_string_free(&text);
    return driver;
}

static char *text_field(const pd_json *entry, const char *key) {
    const pd_json *value = pd_json_get(entry, key);
    pd_str text;
    if (value && pd_json_as_str(value, &text)) {
        return pd_xstrndup(text.ptr, text.len);
    }
    return NULL;
}

/* `serde_json::Value::as_u64` */
static bool as_u64(const pd_json *value, uint64_t *out) {
    if (value && value->kind == PD_JSON_POSINT) {
        *out = value->u.posint;
        return true;
    }
    return false;
}

pd_driver *pd_driver_parse(pd_str json, char **error) {
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        *error = format_error("invalid JSON");
        return NULL;
    }
    const pd_json *entries = pd_json_is_array(&value) ? &value : pd_json_get(&value, "steps");
    if (!pd_json_is_array(entries)) {
        pd_json_free(&value);
        *error = format_error("a script is a list of steps");
        return NULL;
    }
    pd_driver *driver = pd_xcalloc(1, sizeof *driver);
    size_t total = pd_json_len(entries);
    for (size_t position = 0; position < total; position++) {
        const pd_json *entry = pd_json_at(entries, position);
        step s;
        memset(&s, 0, sizeof s);
        s.timeout = 10000;
        uint64_t timeout;
        if (as_u64(pd_json_get(entry, "timeout"), &timeout)) {
            s.timeout = timeout;
        }
        uint64_t ms;
        if ((s.text = text_field(entry, "wait"))) {
            s.kind = STEP_WAIT;
        } else if ((s.text = text_field(entry, "click"))) {
            s.kind = STEP_CLICK;
            s.count = 1;
        } else if ((s.text = text_field(entry, "doubleClick"))) {
            s.kind = STEP_CLICK;
            s.count = 2;
        } else if ((s.text = text_field(entry, "hover"))) {
            s.kind = STEP_HOVER;
        } else if ((s.text = text_field(entry, "type"))) {
            s.kind = STEP_TYPE;
            s.into = text_field(entry, "into");
        } else if ((s.text = text_field(entry, "submit"))) {
            s.kind = STEP_SUBMIT;
        } else if ((s.text = text_field(entry, "key"))) {
            s.kind = STEP_KEY;
        } else if ((s.text = text_field(entry, "expect"))) {
            s.kind = STEP_EXPECT;
            s.present = true;
        } else if ((s.text = text_field(entry, "expectNot"))) {
            s.kind = STEP_EXPECT;
            s.present = false;
        } else if (as_u64(pd_json_get(entry, "sleep"), &ms)) {
            s.kind = STEP_SLEEP;
            s.ms = ms < 60000 ? ms : 60000;
        } else {
            *error = format_error("step %llu is not one the driver knows", (unsigned long long)(position + 1));
            pd_driver_free(driver);
            pd_json_free(&value);
            return NULL;
        }
        PD_VEC_PUSH(driver->steps, driver->count, driver->cap, s);
    }
    pd_json_free(&value);
    return driver;
}

static bool node_text(const pd_scene_node *node, uint16_t key, pd_str *out) {
    return pd_props_text(pd_scene_node_props(node), key, out);
}

static bool contains(pd_str haystack, pd_str needle) {
    if (needle.len == 0) {
        return true;
    }
    for (size_t i = 0; i + needle.len <= haystack.len; i++) {
        if (memcmp(haystack.ptr + i, needle.ptr, needle.len) == 0) {
            return true;
        }
    }
    return false;
}

bool pd_driver_find(const pd_scene *scene, pd_str selector, uint64_t *id, pd_point *point) {
    bool keyed = selector.len > 0 && (selector.ptr[0] == '#' || selector.ptr[0] == '@');
    uint16_t key = 0;
    pd_str wanted = selector;
    if (keyed) {
        key = selector.ptr[0] == '#' ? PD_KEY_TEST_ID : PD_KEY_ACCESSIBILITY_LABEL;
        wanted = pd_str_make(selector.ptr + 1, selector.len - 1);
    }
    bool found = false;
    float smallest = 0.0f;
    size_t position = 0;
    const pd_scene_node *node;
    while ((node = pd_scene_nodes_next(scene, &position)) != NULL) {
        if (pd_scene_node_is_synthetic(node) || !pd_scene_is_effectively_visible(scene, node->id)) {
            continue;
        }
        pd_str text;
        bool matches;
        if (keyed) {
            matches = node_text(node, key, &text) && pd_str_eq(text, wanted);
        } else {
            matches = (node->kind == PD_KIND_TEXT || node->kind == PD_KIND_BUTTON || node->kind == PD_KIND_INPUT) &&
                      node_text(node, PD_KEY_TEXT, &text) && contains(text, wanted);
        }
        if (!matches || node->frame.width <= 0.0f || node->frame.height <= 0.0f) {
            continue;
        }
        /* The smallest match: the most specific element. */
        float area = node->frame.width * node->frame.height;
        if (!found || area < smallest) {
            found = true;
            smallest = area;
            *id = node->id;
            /* The middle of what its scroll views and clips leave in view (a
               click elsewhere lands on what covers the rest). */
            pd_rect shown;
            if (pd_scene_visible_rect(scene, node->id, &shown)) {
                point->x = shown.x + shown.width / 2.0f;
                point->y = shown.y + shown.height / 2.0f;
            } else {
                pd_point origin = pd_scene_window_origin(scene, node->id);
                point->x = origin.x + node->frame.width / 2.0f;
                point->y = origin.y + node->frame.height / 2.0f;
            }
        }
    }
    return found;
}

/* Rust's `{:?}` of a string. */
static void debug_str(pd_string *out, const char *text) {
    pd_string_push(out, "\"", 1);
    for (const char *p = text; *p; p++) {
        char c = *p;
        if (c == '"' || c == '\\') {
            pd_string_push(out, "\\", 1);
            pd_string_push(out, &c, 1);
        } else if (c == '\n') {
            pd_string_push(out, "\\n", 2);
        } else if (c == '\t') {
            pd_string_push(out, "\\t", 2);
        } else if (c == '\r') {
            pd_string_push(out, "\\r", 2);
        } else if ((unsigned char)c < 0x20 || c == 0x7f) {
            char escape[16];
            snprintf(escape, sizeof escape, "\\u{%x}", (unsigned)(unsigned char)c);
            pd_string_push(out, escape, strlen(escape));
        } else {
            pd_string_push(out, &c, 1);
        }
    }
    pd_string_push(out, "\"", 1);
}

/* `{step:?}` */
static void debug_step(pd_string *out, const step *s) {
    char number[32];
    switch (s->kind) {
    case STEP_WAIT:
        pd_string_push(out, "Wait(", 5);
        debug_str(out, s->text);
        break;
    case STEP_CLICK:
        pd_string_push(out, "Click(", 6);
        debug_str(out, s->text);
        snprintf(number, sizeof number, ", %u", (unsigned)s->count);
        pd_string_push(out, number, strlen(number));
        break;
    case STEP_HOVER:
        pd_string_push(out, "Hover(", 6);
        debug_str(out, s->text);
        break;
    case STEP_TYPE:
        pd_string_push(out, "Type(", 5);
        debug_str(out, s->text);
        pd_string_push(out, ", ", 2);
        if (s->into) {
            pd_string_push(out, "Some(", 5);
            debug_str(out, s->into);
            pd_string_push(out, ")", 1);
        } else {
            pd_string_push(out, "None", 4);
        }
        break;
    case STEP_SUBMIT:
        pd_string_push(out, "Submit(", 7);
        debug_str(out, s->text);
        break;
    case STEP_KEY:
        pd_string_push(out, "Key(", 4);
        debug_str(out, s->text);
        break;
    case STEP_EXPECT:
        pd_string_push(out, "Expect(", 7);
        debug_str(out, s->text);
        pd_string_push(out, s->present ? ", true" : ", false", s->present ? 6 : 7);
        break;
    case STEP_SLEEP:
        snprintf(number, sizeof number, "Sleep(%llu", (unsigned long long)s->ms);
        pd_string_push(out, number, strlen(number));
        break;
    }
    pd_string_push(out, ")", 1);
}

typedef struct visible_text {
    float y, x;
    char *text;
} visible_text;

static int compare_visible(const void *a, const void *b) {
    const visible_text *left = a, *right = b;
    /* `total_cmp` (frames are finite here). */
    if (left->y != right->y) {
        return left->y < right->y ? -1 : 1;
    }
    if (left->x != right->x) {
        return left->x < right->x ? -1 : 1;
    }
    return 0;
}

static bool is_alphanumeric_ascii(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* What is on screen, for a failure message. */
static void visible_texts(const pd_scene *scene, pd_string *out) {
    visible_text *texts = NULL;
    size_t len = 0, cap = 0;
    size_t position = 0;
    const pd_scene_node *node;
    while ((node = pd_scene_nodes_next(scene, &position)) != NULL) {
        if (pd_scene_node_is_synthetic(node) || !(node->kind == PD_KIND_TEXT || node->kind == PD_KIND_BUTTON)) {
            continue;
        }
        pd_str text;
        if (!node_text(node, PD_KEY_TEXT, &text)) {
            continue;
        }
        /* `char::is_alphanumeric` (non-ASCII letters count as alphanumeric). */
        size_t words = 0;
        for (size_t i = 0; i < text.len; i++) {
            unsigned char c = (unsigned char)text.ptr[i];
            if (c < 0x80 ? is_alphanumeric_ascii(c) : (c & 0xC0) != 0x80) {
                words++;
            }
        }
        if (words < 2) {
            continue;
        }
        pd_point origin = pd_scene_window_origin(scene, node->id);
        pd_string shown = {0};
        if (!pd_scene_is_effectively_visible(scene, node->id)) {
            pd_string_push(&shown, "(hidden) ", 9);
        }
        size_t chars = 0, end = 0;
        while (end < text.len && chars < 40) {
            end++;
            while (end < text.len && ((unsigned char)text.ptr[end] & 0xC0) == 0x80) {
                end++;
            }
            chars++;
        }
        pd_string_push(&shown, text.ptr, end);
        visible_text entry = {origin.y, origin.x, shown.ptr ? shown.ptr : pd_xstrndup("", 0)};
        PD_VEC_PUSH(texts, len, cap, entry);
    }
    if (len > 1) {
        /* A stable merge order is not needed for equal keys in a message. */
        qsort(texts, len, sizeof *texts, compare_visible);
    }
    for (size_t i = 0; i < len; i++) {
        if (i < 60) {
            if (i > 0) {
                pd_string_push(out, " | ", 3);
            }
            pd_string_push(out, texts[i].text, strlen(texts[i].text));
        }
        free(texts[i].text);
    }
    free(texts);
}

/* A target its scroll views leave (partly) out of view is scrolled in
   first, as a person would before clicking it: a wheel over the nearest
   scroll view that hides some of it, by what it hides plus a margin. */
static bool scroll_needed(const pd_scene *scene, pd_node_id id, pd_point *at, pd_point *delta) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return false;
    }
    pd_point origin = pd_scene_window_origin(scene, id);
    float top = origin.y, bottom = origin.y + node->frame.height;
    float left = origin.x, right = origin.x + node->frame.width;
    for (pd_node_id current = node->parent; current;) {
        const pd_scene_node *ancestor = pd_scene_node_get(scene, current);
        if (!ancestor) {
            break;
        }
        if (ancestor->view_class == PAM_DESKTOP_VIEW_SCROLL) {
            pd_rect shown;
            if (pd_scene_visible_rect(scene, current, &shown) && shown.width > 0.0f && shown.height > 0.0f) {
                float dy = 0.0f, dx = 0.0f;
                if (top < shown.y) {
                    dy = top - shown.y - 8.0f;
                } else if (bottom > shown.y + shown.height) {
                    dy = bottom - (shown.y + shown.height) + 8.0f;
                }
                if (left < shown.x) {
                    dx = left - shown.x - 8.0f;
                } else if (right > shown.x + shown.width) {
                    dx = right - (shown.x + shown.width) + 8.0f;
                }
                if (dx != 0.0f || dy != 0.0f) {
                    at->x = shown.x + shown.width / 2.0f;
                    at->y = shown.y + shown.height / 2.0f;
                    delta->x = dx;
                    delta->y = dy;
                    return true;
                }
            }
        }
        current = ancestor->parent;
    }
    return false;
}

pd_driver_action pd_driver_poll(pd_driver *driver, const pd_scene *scene, uint64_t now) {
    pd_driver_action action;
    memset(&action, 0, sizeof action);
    if (driver->index >= driver->count) {
        action.kind = PD_DRIVE_DONE;
        return action;
    }
    const step *s = &driver->steps[driver->index];
    if (!driver->has_started) {
        driver->has_started = true;
        driver->started = now;
    }
    uint64_t elapsed = now > driver->started ? now - driver->started : 0;
    bool late = elapsed > s->timeout;
    const char *reason = NULL;
    char *owned_reason = NULL;
    uint64_t id = 0;
    pd_point point = {0, 0};
    switch (s->kind) {
    case STEP_SLEEP:
        action.kind = elapsed >= s->ms ? PD_DRIVE_NEXT : PD_DRIVE_WAIT;
        break;
    case STEP_WAIT:
    case STEP_EXPECT: {
        bool present = pd_driver_find(scene, pd_str_c(s->text), &id, &point);
        bool wanted = s->kind == STEP_WAIT || s->present;
        if (present == wanted) {
            action.kind = PD_DRIVE_NEXT;
        } else if (late) {
            action.kind = PD_DRIVE_FAIL;
            reason = wanted ? "did not appear" : "is still on screen";
        } else {
            action.kind = PD_DRIVE_WAIT;
        }
        break;
    }
    case STEP_CLICK:
    case STEP_HOVER:
    case STEP_SUBMIT:
        if (pd_driver_find(scene, pd_str_c(s->text), &id, &point) && s->kind != STEP_SUBMIT && driver->scrolls < 20 &&
            scroll_needed(scene, id, &action.point, &action.delta)) {
            driver->scrolls++;
            action.kind = PD_DRIVE_SCROLL;
        } else if (pd_driver_find(scene, pd_str_c(s->text), &id, &point)) {
            action.kind = s->kind == STEP_CLICK ? PD_DRIVE_CLICK : s->kind == STEP_HOVER ? PD_DRIVE_HOVER : PD_DRIVE_SUBMIT;
            action.has_node = true;
            action.node = id;
            action.point = point;
            action.count = s->count;
        } else if (late) {
            action.kind = PD_DRIVE_FAIL;
            reason = s->kind == STEP_CLICK ? "nothing to click for" : s->kind == STEP_HOVER ? "nothing to hover for" : "no field";
        } else {
            action.kind = PD_DRIVE_WAIT;
        }
        break;
    case STEP_TYPE:
        if (s->into) {
            if (pd_driver_find(scene, pd_str_c(s->into), &id, &point)) {
                action.kind = PD_DRIVE_TYPE;
                action.has_node = true;
                action.node = id;
                action.text = pd_xstrndup(s->text, strlen(s->text));
            } else if (late) {
                action.kind = PD_DRIVE_FAIL;
                reason = "no field";
            } else {
                action.kind = PD_DRIVE_WAIT;
            }
        } else {
            action.kind = PD_DRIVE_TYPE;
            action.text = pd_xstrndup(s->text, strlen(s->text));
        }
        break;
    case STEP_KEY:
        action.kind = PD_DRIVE_KEY;
        action.text = pd_xstrndup(s->text, strlen(s->text));
        break;
    }
    if (action.kind != PD_DRIVE_WAIT && action.kind != PD_DRIVE_FAIL && action.kind != PD_DRIVE_DONE &&
        action.kind != PD_DRIVE_SCROLL) {
        driver->index++;
        driver->has_started = false;
        driver->scrolls = 0;
    }
    if (action.kind == PD_DRIVE_FAIL) {
        pd_driver_fail();
        pd_string message = {0};
        char head[48];
        snprintf(head, sizeof head, "step %llu ", (unsigned long long)(driver->index + 1));
        pd_string_push(&message, head, strlen(head));
        debug_step(&message, s);
        pd_string_push(&message, ": ", 2);
        const char *selector = s->kind == STEP_TYPE && s->into ? s->into : s->text;
        bool selector_first = s->kind == STEP_WAIT || s->kind == STEP_EXPECT;
        if (selector_first) {
            debug_str(&message, selector);
            pd_string_push(&message, " ", 1);
            pd_string_push(&message, reason, strlen(reason));
        } else {
            pd_string_push(&message, reason, strlen(reason));
            pd_string_push(&message, " ", 1);
            debug_str(&message, selector);
        }
        pd_string_push(&message, "\n  on screen: ", 14);
        visible_texts(scene, &message);
        action.text = message.ptr;
    }
    free(owned_reason);
    return action;
}

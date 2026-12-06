/* The visual inspector of `pam-desktop dev` (inspector.rs, F12 or
 * Ctrl+Shift+I): the node under the pointer is outlined and a card lists
 * what the host knows about it (kind, frame, every effective property, state
 * styles, events). A click pins the node (and prints the full description on
 * stderr); F12 or Escape leaves. While it is on, the pointer never reaches
 * the app. */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_chrome_controllers.h"
#include "pd_json.h"
#include "pd_keys.h"
#include "pd_names.h"

#define ACCENT 0xFF2563EB
#define FILL 0x332563EB
#define SURFACE 0xF0141820
#define TEXT 0xFFE6EDF3
#define MUTED 0xFF8B949E
#define NONE 2

typedef struct inspector {
    bool enabled;
    bool has_target;
    pd_node_id target;
    bool pinned;
    pd_node_id *roots;
    size_t root_count, root_cap;
} inspector;

pd_controller *pd_inspector_new(const pd_controller_env *env) {
    (void)env;
    return (pd_controller *)pd_xcalloc(1, sizeof(inspector));
}

void pd_inspector_free(pd_controller *self) {
    inspector *in = (inspector *)self;
    free(in->roots);
    free(in);
}

bool pd_inspector_enabled(const pd_controller *self) { return ((const inspector *)self)->enabled; }

void pd_inspector_toggle(pd_controller *self) {
    inspector *in = (inspector *)self;
    in->enabled = !in->enabled;
    in->has_target = false;
    in->pinned = false;
}

bool pd_inspector_target(const pd_controller *self, uint64_t *id) {
    const inspector *in = (const inspector *)self;
    if (in->has_target) {
        *id = in->target;
    }
    return in->has_target;
}

const uint64_t *pd_inspector_roots(const pd_controller *self, size_t *count) {
    const inspector *in = (const inspector *)self;
    *count = in->root_count;
    return in->roots;
}

/* The nearest application node at or above `id` (chrome is skipped). */
static bool inspectable(const pd_scene *scene, bool has_id, pd_node_id id, pd_node_id *out) {
    while (has_id) {
        const pd_scene_node *node = pd_scene_node_get(scene, id);
        if (!node) {
            return false;
        }
        if (!pd_scene_node_is_synthetic(node)) {
            *out = id;
            return true;
        }
        has_id = node->parent != 0;
        id = node->parent;
    }
    return false;
}

static pd_rect frame_of(const pd_scene *scene, pd_node_id id) {
    pd_point origin = pd_scene_window_origin(scene, id);
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    pd_rect frame = node ? node->frame : pd_rect_new(0.0f, 0.0f, 0.0f, 0.0f);
    return pd_rect_new(origin.x, origin.y, frame.width, frame.height);
}

/* ---- describe ------------------------------------------------------------------------- */

typedef struct lines {
    char **items;
    size_t *lens; /* byte lengths (a line may hold NUL bytes) */
    size_t len, cap, lens_cap;
} lines;

static void lines_push(lines *l, pd_string *line) {
    size_t length = line->len;
    char *text = pd_string_finish(line);
    PD_VEC_PUSH(l->items, l->len, l->cap, text);
    size_t at = l->len - 1;
    PD_VEC_PUSH(l->lens, at, l->lens_cap, length);
}

static pd_str line_at(const lines *l, size_t i) { return pd_str_make(l->items[i], l->lens[i]); }

void pd_inspector_lines_free(char **items, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(items[i]);
    }
    free(items);
}

/* The node's properties with its style layers applied, as the host uses them. */
static pd_propmap effective(const pd_scene *scene, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    pd_propmap props = node ? pd_propmap_clone(&node->props) : (pd_propmap){0};
    const pd_style_layer layers[3] = {PD_STYLE_LAYER_PRESENTER, PD_STYLE_LAYER_INTERACTION,
                                      PD_STYLE_LAYER_TRANSITION};
    for (size_t l = 0; l < 3; l++) {
        const pd_propmap *overlay = pd_scene_style_overlay(scene, id, layers[l]);
        if (!overlay) {
            continue;
        }
        for (size_t i = 0; i < overlay->len; i++) {
            pd_propmap_insert(&props, overlay->items[i].key, &overlay->items[i].value);
        }
    }
    return props;
}

static bool ends_with(const char *text, const char *suffix) {
    size_t a = strlen(text), b = strlen(suffix);
    return a >= b && memcmp(text + a - b, suffix, b) == 0;
}

static void value_text(pd_string *out, const char *name, const pam_value *value) {
    char buffer[64];
    switch (value->tag) {
    case PAM_VALUE_INTEGER:
        if (ends_with(name, "Color")) {
            snprintf(buffer, sizeof buffer, "#%08X", (uint32_t)value->u.integer);
        } else {
            snprintf(buffer, sizeof buffer, "%" PRId64, value->u.integer);
        }
        pd_string_push(out, buffer, strlen(buffer));
        break;
    case PAM_VALUE_FLOAT:
        pd_display_f64(out, round(value->u.number * 100.0) / 100.0);
        break;
    case PAM_VALUE_BOOLEAN:
        pd_string_push(out, value->boolean ? "true" : "false", value->boolean ? 4 : 5);
        break;
    case PAM_VALUE_STRING: {
        pd_string text = {0};
        const char *bytes = (const char *)value->u.bytes;
        size_t chars = 0;
        for (size_t i = 0; i < value->length; i++) {
            if (bytes[i] == '\n') {
                pd_string_push(&text, "\xE2\x8F\x8E", 3); /* ⏎ */
            } else {
                pd_string_push(&text, bytes + i, 1);
            }
        }
        for (size_t i = 0; i < text.len; i++) {
            chars += ((unsigned char)text.ptr[i] & 0xC0) != 0x80;
        }
        pd_string_push(out, "\"", 1);
        if (chars > 40) {
            size_t end = 0, seen = 0;
            while (end < text.len) {
                if (((unsigned char)text.ptr[end] & 0xC0) != 0x80) {
                    if (seen == 40) {
                        break;
                    }
                    seen++;
                }
                end++;
            }
            pd_string_push(out, text.ptr, end);
            pd_string_push(out, "\xE2\x80\xA6", 3); /* … */
        } else if (text.len > 0) {
            pd_string_push(out, text.ptr, text.len);
        }
        pd_string_push(out, "\"", 1);
        pd_string_free(&text);
        break;
    }
    default:
        snprintf(buffer, sizeof buffer, "<%" PRIu32 " bytes>", value->length);
        pd_string_push(out, buffer, strlen(buffer));
        break;
    }
}

/* `{"3":{…},"5":{…}}` → `hover focus`. */
static void state_names(pd_string *out, const pam_value *value) {
    if (value->tag != PAM_VALUE_STRING) {
        return;
    }
    pd_json json;
    if (!pd_json_parse(pd_str_make((const char *)value->u.bytes, value->length), &json)) {
        return;
    }
    if (json.kind == PD_JSON_OBJECT) {
        bool first = true;
        for (size_t i = 0; i < json.u.object.len; i++) {
            pd_str key = pd_str_make(json.u.object.items[i].key, json.u.object.items[i].key_len);
            const char *name = pd_str_eq_c(key, "1")    ? "pressed"
                               : pd_str_eq_c(key, "2")  ? "focus"
                               : pd_str_eq_c(key, "3")  ? "hover"
                               : pd_str_eq_c(key, "10") ? "focus-within"
                               : pd_str_eq_c(key, "11") ? "focus-visible"
                               : pd_str_eq_c(key, "12") ? "group-hover"
                               : pd_str_eq_c(key, "g")  ? "hover-group"
                                                        : NULL;
            if (!name) {
                continue;
            }
            if (!first) {
                pd_string_push(out, " ", 1);
            }
            first = false;
            pd_string_push(out, name, strlen(name));
        }
    }
    pd_json_free(&json);
}

static void push_kind(pd_string *out, uint8_t kind) {
    const char *name = pd_node_kind_name(kind);
    if (name) {
        pd_string_push(out, name, strlen(name));
    }
}

static lines describe(const pd_scene *scene, pd_node_id id) {
    lines result = {0};
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        pd_string removed = {0};
        pd_string_push(&removed, "(removed)", 9);
        lines_push(&result, &removed);
        return result;
    }
    pd_rect frame = frame_of(scene, id);
    pd_propmap props = effective(scene, id);
    pd_string title = {0};
    push_kind(&title, node->kind);
    pd_string_push(&title, "  ", 2);
    pd_display_f32(&title, roundf(frame.width));
    pd_string_push(&title, "\xC3\x97", 2); /* × */
    pd_display_f32(&title, roundf(frame.height));
    pd_string_push(&title, "  at ", 5);
    pd_display_f32(&title, roundf(frame.x));
    pd_string_push(&title, ",", 1);
    pd_display_f32(&title, roundf(frame.y));
    const pam_value *test_id = pd_propmap_get(&props, PD_KEY_TEST_ID);
    if (test_id && test_id->tag == PAM_VALUE_STRING) {
        pd_string_push(&title, "  #", 3);
        pd_string_push(&title, (const char *)test_id->u.bytes, test_id->length);
    }
    lines_push(&result, &title);

    pd_string events = {0};
    bool has_events = false, has_states = false;
    pd_string states = {0};
    lines fields = {0};
    for (size_t i = 0; i < props.len; i++) {
        uint16_t key = props.items[i].key;
        const pam_value *value = &props.items[i].value;
        const char *name = pd_prop_key_name(key);
        if (!name) {
            name = "";
        }
        if (strncmp(name, "On", 2) == 0) {
            if (has_events) {
                pd_string_push(&events, " ", 1);
            }
            has_events = true;
            pd_string_push(&events, name + 2, strlen(name + 2));
            continue;
        }
        if (key == PD_KEY_NATIVE_STATE_STYLES) {
            pd_string_free(&states);
            has_states = true;
            state_names(&states, value);
            continue;
        }
        if (key == PD_KEY_TEST_ID) {
            continue;
        }
        pd_string field = {0};
        pd_string_push(&field, name, strlen(name));
        pd_string_push(&field, " ", 1);
        value_text(&field, name, value);
        lines_push(&fields, &field);
    }
    /* Several short fields per line, as wide as the card allows. */
    pd_string line = {0};
    for (size_t i = 0; i < fields.len; i++) {
        size_t field_len = fields.lens[i];
        if (line.len > 0 && line.len + field_len + 3 > 52) {
            lines_push(&result, &line);
            line = (pd_string){0};
        }
        if (line.len > 0) {
            pd_string_push(&line, " \xC2\xB7 ", 4); /* · */
        }
        pd_string_push(&line, fields.items[i], field_len);
    }
    if (line.len > 0) {
        lines_push(&result, &line);
    } else {
        pd_string_free(&line);
    }
    pd_inspector_lines_free(fields.items, fields.len);
    free(fields.lens);
    if (has_states && states.len > 0) {
        pd_string text = {0};
        pd_string_push(&text, "states: ", 8);
        pd_string_push(&text, states.ptr, states.len);
        lines_push(&result, &text);
    }
    pd_string_free(&states);
    if (has_events) {
        pd_string text = {0};
        pd_string_push(&text, "events: ", 8);
        pd_string_push(&text, events.ptr, events.len);
        lines_push(&result, &text);
    }
    pd_string_free(&events);
    pd_string ancestors = {0};
    size_t ancestor_count = 0;
    pd_node_id parent = node->parent;
    while (parent != 0 && ancestor_count < 6) {
        const pd_scene_node *above = pd_scene_node_get(scene, parent);
        if (!above) {
            break;
        }
        if (ancestor_count > 0) {
            pd_string_push(&ancestors, " < ", 3);
        }
        push_kind(&ancestors, above->kind);
        ancestor_count++;
        parent = above->parent;
    }
    if (ancestor_count > 0) {
        pd_string text = {0};
        pd_string_push(&text, "in: ", 4);
        pd_string_push(&text, ancestors.ptr, ancestors.len);
        lines_push(&result, &text);
    }
    pd_string_free(&ancestors);
    pd_propmap_free(&props);
    return result;
}

char **pd_inspector_describe(const pd_scene *scene, pd_node_id id, size_t *count) {
    lines l = describe(scene, id);
    free(l.lens);
    *count = l.len;
    return l.items;
}

/* ---- events -------------------------------------------------------------------------- */

bool pd_inspector_pointer(pd_controller *self, const pd_scene *scene, const pam_desktop_pointer_event *event) {
    inspector *in = (inspector *)self;
    pd_point position = {event->position.x, event->position.y};
    if (event->phase == PAM_DESKTOP_POINTER_MOVE && !in->pinned) {
        pd_node_id hit = 0, target = 0;
        bool has_hit = pd_scene_hit_test(scene, position, &hit);
        bool has_target = inspectable(scene, has_hit, hit, &target);
        bool changed = has_target != in->has_target || (has_target && target != in->target);
        in->has_target = has_target;
        in->target = has_target ? target : 0;
        return changed;
    }
    if (event->phase == PAM_DESKTOP_POINTER_DOWN && event->button == PAM_DESKTOP_POINTER_PRIMARY) {
        if (in->pinned) {
            in->pinned = false;
            pd_node_id hit = 0, target = 0;
            bool has_hit = pd_scene_hit_test(scene, position, &hit);
            in->has_target = inspectable(scene, has_hit, hit, &target);
            in->target = in->has_target ? target : 0;
        } else if (in->has_target) {
            in->pinned = true;
            lines l = describe(scene, in->target);
            fprintf(stderr, "pam-desktop inspector:\n ");
            for (size_t i = 0; i < l.len; i++) {
                fputs(i == 0 ? " " : "\n  ", stderr);
                fwrite(l.items[i], 1, l.lens[i], stderr);
            }
            fputs("\n", stderr);
            pd_inspector_lines_free(l.items, l.len);
            free(l.lens);
        }
        return true;
    }
    return false;
}

/* ---- overlay ------------------------------------------------------------------------- */

static void push_root(inspector *in, pd_node_id id) { PD_VEC_PUSH(in->roots, in->root_count, in->root_cap, id); }

void pd_inspector_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
    inspector *in = (inspector *)self;
    for (size_t i = 0; i < in->root_count; i++) {
        pd_scene_remove_synthetic(ctx->scene, in->roots[i]);
    }
    in->root_count = 0;
    if (!in->enabled) {
        return;
    }
    if (in->has_target && !pd_scene_node_get(ctx->scene, in->target)) {
        in->has_target = false;
        in->pinned = false;
    }
    pam_desktop_size viewport = ctx->viewport;
    bool has_lines = in->has_target;
    pd_rect frame = {0};
    lines described = {0};
    if (has_lines) {
        frame = frame_of(ctx->scene, in->target);
        described = describe(ctx->scene, in->target);
    }
    pd_builder builder;
    pd_builder_init(&builder, ctx, measure);
    pd_str banner_text = pd_str_c(in->pinned ? "Inspector \xC2\xB7 pinned, click to release \xC2\xB7 F12 to close"
                                             : "Inspector \xC2\xB7 hover an element, click to pin \xC2\xB7 F12 to close");
    pd_text_style banner_style = pd_text_style_lines(pd_text_style_new(12.0f, 600, TEXT), 1);
    float banner_width = pd_builder_text_width(&builder, banner_text, &banner_style) + 24.0f;
    pd_propmap props = {0};
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, ACCENT);
    pd_props_put_float(&props, PD_KEY_BORDER_RADIUS, 13.0);
    pd_props_put_int(&props, PD_KEY_POINTER_EVENTS, NONE);
    pd_node_id banner = pd_builder_view(&builder, 0, PD_KIND_VIEW,
                                        pd_rect_new((viewport.width - banner_width) / 2.0f, 8.0f, banner_width, 26.0f),
                                        &props, -1);
    pd_builder_text(&builder, banner, (viewport.width - banner_width) / 2.0f + 12.0f, 13.0f, banner_width - 24.0f,
                    banner_text, &banner_style);
    push_root(in, banner);
    if (!has_lines) {
        return;
    }
    pd_propmap outline_props = {0};
    pd_props_put_int(&outline_props, PD_KEY_BACKGROUND_COLOR, FILL);
    pd_props_put_float(&outline_props, PD_KEY_BORDER_WIDTH, 1.0);
    pd_props_put_int(&outline_props, PD_KEY_BORDER_COLOR, ACCENT);
    pd_props_put_int(&outline_props, PD_KEY_POINTER_EVENTS, NONE);
    pd_node_id outline = pd_builder_view(&builder, 0, PD_KIND_VIEW, frame, &outline_props, -1);
    push_root(in, outline);

    float width = viewport.width - 16.0f;
    width = width < 160.0f ? 160.0f : width > 380.0f ? 380.0f : width;
    pd_text_style title = pd_text_style_lines(pd_text_style_mono(pd_text_style_new(12.0f, 700, TEXT)), 1);
    pd_text_style body = pd_text_style_mono(pd_text_style_new(11.0f, 400, MUTED));
    float inner = width - 20.0f;
    float *heights = pd_xmalloc(sizeof(float) * described.len);
    heights[0] = pd_builder_text_height(&builder, inner, line_at(&described, 0), &title);
    for (size_t i = 1; i < described.len; i++) {
        heights[i] = pd_builder_text_height(&builder, inner, line_at(&described, i), &body);
    }
    float sum = -0.0f;
    for (size_t i = 0; i < described.len; i++) {
        sum += heights[i];
    }
    float height = sum + 16.0f + 2.0f * ((float)described.len - 1.0f);
    /* Below the node when it fits, else above, else inside the window. */
    float y;
    if (pd_rect_bottom(frame) + 6.0f + height <= viewport.height) {
        y = pd_rect_bottom(frame) + 6.0f;
    } else if (frame.y - 6.0f - height >= 0.0f) {
        y = frame.y - 6.0f - height;
    } else {
        y = fmaxf(viewport.height - height - 8.0f, 8.0f);
    }
    float x_max = fmaxf(viewport.width - width - 8.0f, 8.0f);
    float x = frame.x;
    if (x < 8.0f) {
        x = 8.0f;
    }
    if (x > x_max) {
        x = x_max;
    }
    pd_propmap card_props = {0};
    pd_props_put_int(&card_props, PD_KEY_BACKGROUND_COLOR, SURFACE);
    pd_props_put_float(&card_props, PD_KEY_BORDER_RADIUS, 6.0);
    pd_props_put_float(&card_props, PD_KEY_BORDER_WIDTH, 1.0);
    pd_props_put_int(&card_props, PD_KEY_BORDER_COLOR, ACCENT);
    pd_props_put_int(&card_props, PD_KEY_POINTER_EVENTS, NONE);
    pd_node_id card = pd_builder_view(&builder, 0, PD_KIND_VIEW, pd_rect_new(x, y, width, height), &card_props, -1);
    float top = y + 8.0f;
    for (size_t i = 0; i < described.len; i++) {
        pd_builder_text(&builder, card, x + 10.0f, top, inner, line_at(&described, i), i == 0 ? &title : &body);
        top += heights[i] + 2.0f;
    }
    push_root(in, card);
    free(heights);
    pd_inspector_lines_free(described.items, described.len);
    free(described.lens);
}

/* Pointer and keyboard interaction (interaction.rs). */
#include "pd_interaction.h"

#include <stdlib.h>

#include "ctl_util.h"
#include "pd_json.h"
#include "str_ops.h"

#define PRESS_IN_MS 70u
#define PRESS_OUT_MS 110u
#define DEFAULT_PRESS_OPACITY 0.72f
#define DEFAULT_LONG_PRESS_MS 500
#define DEFAULT_DOUBLE_TAP_MS 250
/* Movement that cancels a pending long press. */
#define LONG_PRESS_SLOP 10.0f
/* Two taps farther apart than this are not a double tap. */
#define DOUBLE_TAP_SLOP 100.0f

#define STATE_PRESSED 1
#define STATE_FOCUSED 2
#define STATE_HOVERED 3
/* IDs 4-9 are PHP-evaluated states. Keep 10 aligned with StyleInteractionState. */
#define STATE_FOCUS_WITHIN 10
/* `:focus-visible`: focused while the last input was the keyboard. */
#define STATE_FOCUS_VISIBLE 11
/* `.group:hover .node`: the nearest hover group above the node is hovered. */
#define STATE_GROUP_HOVER 12

typedef struct press {
    pd_node_id node;
    pd_point started;
    bool inside; /* the pointer is within the retention bounds */
    bool in_sent;
    bool long_pressed;
    bool long_press_cancelled;
    bool has_long_press_target;
    pd_node_id long_press_target;
} press;

typedef struct tap {
    pd_node_id node;
    uint64_t at_ms;
    pd_point position;
} tap;

struct pd_interaction {
    bool has_press;
    press press;
    bool has_last_tap;
    tap last_tap;
    pd_id_vec hovered; /* innermost first */
    bool has_focused;
    pd_node_id focused;
    pd_id_vec focus_within;
    bool keyboard_modality;
    bool has_pointer;
    pd_point pointer;
    /* A pointer move waiting to be reported (one per drain). */
    bool has_pending_move;
    pd_node_id pending_node;
    pdx_bytes pending_payload;
    pd_idmap styles; /* pd_state_styles * */
    pd_id_vec outside_observers;
    pd_id_vec styled;
    pd_idmap press_fills; /* pd_color */
    bool dark;
};

/* ---- StateStyles ------------------------------------------------------------------------- */

static bool state_key(pd_str key, uint16_t *out) {
    uint16_t number;
    if (!pdx_parse_u16(key, &number)) {
        return false;
    }
    switch (number) {
    case 38: *out = PD_KEY_OPACITY; return true;
    case 74: *out = PD_KEY_SCALE_X; return true;
    case 75: *out = PD_KEY_SCALE_Y; return true;
    case 72: *out = PD_KEY_TRANSLATION_X; return true;
    case 73: *out = PD_KEY_TRANSLATION_Y; return true;
    case 10: *out = PD_KEY_BACKGROUND_COLOR; return true;
    case 11: *out = PD_KEY_TEXT_COLOR; return true;
    case 37: *out = PD_KEY_BORDER_COLOR; return true;
    case 480: *out = PD_KEY_BORDER_TOP_COLOR; return true;
    case 481: *out = PD_KEY_BORDER_RIGHT_COLOR; return true;
    case 482: *out = PD_KEY_BORDER_BOTTOM_COLOR; return true;
    case 483: *out = PD_KEY_BORDER_LEFT_COLOR; return true;
    case 56: *out = PD_KEY_ELEVATION; return true;
    default: return false;
    }
}

pd_state_styles pd_state_styles_parse(pd_str json) {
    pd_state_styles styles;
    memset(&styles, 0, sizeof styles);
    pd_json root;
    if (!pd_json_parse(json, &root)) {
        return styles;
    }
    if (root.kind != PD_JSON_OBJECT) {
        pd_json_free(&root);
        return styles;
    }
    size_t cap = 0;
    for (size_t i = 0; i < root.u.object.len; i++) {
        const pd_json_member *member = &root.u.object.items[i];
        pd_str name = pd_str_make(member->key, member->key_len);
        if (pd_str_eq_c(name, "g")) {
            styles.group = true;
            continue;
        }
        uint8_t state;
        if (!pdx_parse_u8(name, &state) || member->value.kind != PD_JSON_OBJECT) {
            continue;
        }
        if (!(state >= STATE_PRESSED && state <= STATE_HOVERED) &&
            !(state >= STATE_FOCUS_WITHIN && state <= STATE_GROUP_HOVER)) {
            continue;
        }
        pd_propmap props = {NULL, 0, 0};
        const pd_json *rules = &member->value;
        for (size_t k = 0; k < rules->u.object.len; k++) {
            const pd_json_member *rule = &rules->u.object.items[k];
            uint16_t key;
            if (!state_key(pd_str_make(rule->key, rule->key_len), &key)) {
                continue;
            }
            bool colour = key == PD_KEY_BACKGROUND_COLOR || key == PD_KEY_TEXT_COLOR || key == PD_KEY_BORDER_COLOR ||
                          key == PD_KEY_BORDER_TOP_COLOR || key == PD_KEY_BORDER_RIGHT_COLOR ||
                          key == PD_KEY_BORDER_BOTTOM_COLOR || key == PD_KEY_BORDER_LEFT_COLOR;
            int64_t integer;
            double number;
            bool has_integer = pd_json_as_i64(&rule->value, &integer);
            bool has_number = pd_json_as_f64(&rule->value, &number);
            if (colour && has_integer) {
                pd_propmap_insert_owned(&props, key, pd_value_integer(integer));
            } else if (colour && has_number) {
                pd_propmap_insert_owned(&props, key, pd_value_integer(pd_f64_as_i64(number)));
            } else if (!colour && has_number && isfinite(number)) {
                pd_propmap_insert_owned(&props, key, pd_value_float(number));
            }
        }
        if (!pd_propmap_is_empty(&props)) {
            pd_state_style entry = {state, props};
            PD_VEC_PUSH(styles.states, styles.len, cap, entry);
        } else {
            pd_propmap_free(&props);
        }
    }
    pd_json_free(&root);
    return styles;
}

const pd_propmap *pd_state_styles_get(const pd_state_styles *styles, uint8_t state) {
    for (size_t i = 0; i < styles->len; i++) {
        if (styles->states[i].state == state) {
            return &styles->states[i].props;
        }
    }
    return NULL;
}

void pd_state_styles_free(pd_state_styles *styles) {
    for (size_t i = 0; i < styles->len; i++) {
        pd_propmap_free(&styles->states[i].props);
    }
    free(styles->states);
    memset(styles, 0, sizeof *styles);
}

static pd_state_styles *styles_of(const pd_interaction *self, pd_node_id id) {
    pd_state_styles **slot = pd_idmap_get(&self->styles, id);
    return slot ? *slot : NULL;
}

static void styles_remove(pd_interaction *self, pd_node_id id) {
    pd_state_styles *old;
    if (pd_idmap_remove(&self->styles, id, &old)) {
        pd_state_styles_free(old);
        free(old);
    }
}

static bool is_group_member(const pd_state_styles *styles) {
    return styles && pd_state_styles_get(styles, STATE_GROUP_HOVER) != NULL;
}

/* ---- lifecycle ------------------------------------------------------------------------------- */

pd_interaction *pd_interaction_new(bool dark) {
    pd_interaction *self = pd_xcalloc(1, sizeof *self);
    pd_idmap_init(&self->styles, sizeof(pd_state_styles *));
    pd_idmap_init(&self->press_fills, sizeof(pd_color));
    self->dark = dark;
    return self;
}

void pd_interaction_free(pd_interaction *self) {
    if (!self) {
        return;
    }
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->styles, &position, &key, &value)) {
        pd_state_styles *styles = *(pd_state_styles **)value;
        pd_state_styles_free(styles);
        free(styles);
    }
    pd_idmap_free(&self->styles);
    pd_idmap_free(&self->press_fills);
    pdx_ids_free(&self->hovered);
    pdx_ids_free(&self->focus_within);
    pdx_ids_free(&self->outside_observers);
    pdx_ids_free(&self->styled);
    pdx_bytes_free(&self->pending_payload);
    free(self);
}

void pd_interaction_set_dark(pd_interaction *self, bool dark) { self->dark = dark; }

static pdx_bytes pointer_payload(const pd_ctx *ctx, pd_node_id node, pd_point position) {
    pd_point origin = pd_scene_window_origin(ctx->scene, node);
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_float(&map, "x", (double)(position.x - origin.x));
    pd_wiremap_insert_float(&map, "y", (double)(position.y - origin.y));
    pd_wiremap_insert_float(&map, "pageX", (double)position.x);
    pd_wiremap_insert_float(&map, "pageY", (double)position.y);
    pd_wiremap_insert_integer(&map, "timestamp", ctx->now_ms > (uint64_t)INT64_MAX ? 0 : (int64_t)ctx->now_ms);
    pd_wiremap_insert_integer(&map, "pointerId", 0);
    pd_wiremap_insert_integer(&map, "pointerCount", 1);
    return pdx_encode(&map);
}

static void emit_bytes(pd_ctx *ctx, pd_node_id node, uint16_t kind, pdx_bytes payload) {
    pd_ctx_emit(ctx, node, kind, payload.ptr, payload.len);
    pdx_bytes_free(&payload);
}

static bool emit_bytes_if(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t kind, pdx_bytes payload) {
    bool handled = pd_ctx_emit_if(ctx, node, marker, kind, payload.ptr, payload.len);
    pdx_bytes_free(&payload);
    return handled;
}

/* Whether presses on this node show the default dim/scale feedback. */
static bool shows_feedback(const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return false;
    }
    bool pressable_kind = (node->kind == PD_KIND_BUTTON || node->kind == PD_KIND_PRESSABLE) && !node->has_action;
    bool authored = pd_scene_node_handles(node, PD_KEY_PRESS_OPACITY) ||
                    pd_scene_node_handles(node, PD_KEY_PRESS_SCALE) ||
                    pd_scene_node_handles(node, PD_KEY_PRESS_BACKGROUND_COLOR);
    /* A surface that also takes a double tap would flash on each tap. */
    return (pressable_kind || authored) && !pd_scene_node_handles(node, PD_KEY_ON_DOUBLE_TAP);
}

static void restyle(pd_interaction *self, pd_ctx *ctx, pd_node_id id);
static void refresh_focus_within(pd_interaction *self, pd_ctx *ctx);

static void read_styles(pd_interaction *self, const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    pd_str json;
    if (node && pd_props_text(pd_scene_node_props(node), PD_KEY_NATIVE_STATE_STYLES, &json) && json.len > 0) {
        pd_state_styles *styles = pd_xmalloc(sizeof *styles);
        *styles = pd_state_styles_parse(json);
        pd_state_styles *previous;
        if (pd_idmap_insert(&self->styles, id, &styles, &previous)) {
            pd_state_styles_free(previous);
            free(previous);
        }
    } else {
        styles_remove(self, id);
    }
}

static void watch_outside(pd_interaction *self, const pd_ctx *ctx, pd_node_id id) {
    bool watches = pdx_node_handles(ctx->scene, id, PD_KEY_ON_CLICK_OUTSIDE);
    bool known = pdx_ids_contains(&self->outside_observers, id);
    if (watches && !known) {
        pdx_ids_push(&self->outside_observers, id);
    } else if (!watches && known) {
        pdx_ids_remove(&self->outside_observers, id);
    }
}

void pd_interaction_on_change(pd_interaction *self, pd_ctx *ctx, const pd_change *change) {
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_CREATED: {
        read_styles(self, ctx, id);
        watch_outside(self, ctx, id);
        bool group_member = is_group_member(styles_of(self, id));
        if (change->node_kind == PD_KIND_BUTTON || group_member) {
            restyle(self, ctx, id);
        }
        return;
    }
    case PD_CHANGE_UPDATED:
        if (change->key == PD_KEY_NATIVE_STATE_STYLES) {
            read_styles(self, ctx, id);
            restyle(self, ctx, id);
        } else if (change->key == PD_KEY_ON_CLICK_OUTSIDE) {
            watch_outside(self, ctx, id);
        } else if (change->key == PD_KEY_BACKGROUND_COLOR || change->key == PD_KEY_BACKGROUND_GRADIENT ||
                   change->key == PD_KEY_TEXT_COLOR || change->key == PD_KEY_BORDER_WIDTH) {
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
            if (node && node->kind == PD_KIND_BUTTON) {
                restyle(self, ctx, id);
            }
        }
        return;
    case PD_CHANGE_CHILDREN:
        if (self->has_focused) {
            refresh_focus_within(self, ctx);
        }
        return;
    case PD_CHANGE_REMOVED:
        styles_remove(self, id);
        pdx_ids_remove(&self->outside_observers, id);
        pdx_ids_remove(&self->hovered, id);
        pdx_ids_remove(&self->styled, id);
        pd_idmap_remove(&self->press_fills, id, NULL);
        if (self->has_press && self->press.node == id) {
            self->has_press = false;
            pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LONG_PRESS, id));
            pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_PRESS_IN, id));
        }
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_DEFERRED_PRESS, id));
        if (self->has_focused && self->focused == id) {
            self->has_focused = false;
            refresh_focus_within(self, ctx);
        }
        if (self->has_last_tap && self->last_tap.node == id) {
            self->has_last_tap = false;
        }
        return;
    default:
        return;
    }
}

/* The appearance of a button the application did not style: a neutral
 * control surface, like a native push button. */
static bool default_button(const pd_interaction *self, const pd_ctx *ctx, pd_node_id id, bool hovered, bool pressed,
                           pd_propmap *out) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node || node->kind != PD_KIND_BUTTON || pd_scene_node_is_synthetic(node)) {
        return false;
    }
    bool styled = pd_scene_node_handles(node, PD_KEY_BACKGROUND_COLOR) ||
                  pd_scene_node_handles(node, PD_KEY_BACKGROUND_GRADIENT) ||
                  pd_scene_node_handles(node, PD_KEY_BORDER_WIDTH) || pd_scene_node_handles(node, PD_KEY_TEXT_COLOR);
    if (styled) {
        return false;
    }
    if (!out) {
        return true;
    }
    uint32_t rest, hover, down, text;
    if (self->dark) {
        rest = 0xFF3A3A3Cu;
        hover = 0xFF48484Au;
        down = 0xFF545456u;
        text = 0xFFFFFFFFu;
    } else {
        rest = 0xFFE9E9EBu;
        hover = 0xFFDEDEE2u;
        down = 0xFFD1D1D6u;
        text = 0xFF1C1C1Eu;
    }
    uint32_t background = pressed ? down : hovered ? hover : rest;
    pd_propmap_insert_owned(out, PD_KEY_BACKGROUND_COLOR, pd_value_integer((int64_t)background));
    pd_propmap_insert_owned(out, PD_KEY_TEXT_COLOR, pd_value_integer((int64_t)text));
    if (!pd_scene_node_handles(node, PD_KEY_BORDER_RADIUS)) {
        pd_propmap_insert_owned(out, PD_KEY_BORDER_RADIUS, pd_value_integer(6));
    }
    return true;
}

/* The nearest hover group strictly above `id`. */
static bool hover_group(const pd_interaction *self, const pd_ctx *ctx, pd_node_id id, pd_node_id *out) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return false;
    }
    pd_node_id current = node->parent;
    while (current != 0) {
        const pd_state_styles *styles = styles_of(self, current);
        if (styles && styles->group) {
            *out = current;
            return true;
        }
        node = pd_scene_node_get(ctx->scene, current);
        if (!node) {
            return false;
        }
        current = node->parent;
    }
    return false;
}

/* Recomputes the style overlay of a node from its interaction state. */
static void restyle(pd_interaction *self, pd_ctx *ctx, pd_node_id id) {
    bool pressed = self->has_press && self->press.node == id && self->press.inside;
    bool hovered = pdx_ids_contains(&self->hovered, id);
    bool focused = self->has_focused && self->focused == id;
    const pd_state_styles *styles = styles_of(self, id);
    bool group_hovered = false;
    if (is_group_member(styles)) {
        pd_node_id group;
        group_hovered = hover_group(self, ctx, id, &group) && pdx_ids_contains(&self->hovered, group);
    }
    pd_propmap overlay = {NULL, 0, 0};
    default_button(self, ctx, id, hovered, pressed, &overlay);
    if (styles) {
        /* Later states win: group hover, hover, then focus, then pressed. */
        const struct {
            bool active;
            uint8_t state;
        } order[] = {
            {group_hovered, STATE_GROUP_HOVER},
            {hovered, STATE_HOVERED},
            {pdx_ids_contains(&self->focus_within, id), STATE_FOCUS_WITHIN},
            {focused, STATE_FOCUSED},
            {focused && self->keyboard_modality, STATE_FOCUS_VISIBLE},
            {pressed, STATE_PRESSED},
        };
        for (size_t i = 0; i < sizeof order / sizeof order[0]; i++) {
            if (!order[i].active) {
                continue;
            }
            const pd_propmap *props = pd_state_styles_get(styles, order[i].state);
            if (!props) {
                continue;
            }
            for (size_t k = 0; k < props->len; k++) {
                uint16_t key = props->items[k].key;
                /* The pressed dim and scale run as an animated layer. */
                if (order[i].state == STATE_PRESSED &&
                    (key == PD_KEY_OPACITY || key == PD_KEY_SCALE_X || key == PD_KEY_SCALE_Y)) {
                    continue;
                }
                pd_propmap_insert(&overlay, key, &props->items[k].value);
            }
        }
    }
    const pd_color *fill = pd_idmap_get(&self->press_fills, id);
    if (fill) {
        pd_propmap_insert_owned(&overlay, PD_KEY_BACKGROUND_COLOR, pd_value_integer((int64_t)pd_color_to_argb(*fill)));
    }
    bool has_overlay = !pd_propmap_is_empty(&overlay);
    pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_INTERACTION, has_overlay ? &overlay : NULL);
    pd_propmap_free(&overlay);
    bool tracked = pdx_ids_contains(&self->styled, id);
    if (has_overlay && !tracked) {
        pdx_ids_push(&self->styled, id);
    } else if (!has_overlay && tracked) {
        pdx_ids_remove(&self->styled, id);
    }
}

/* Restyles the nodes styled by the hover of one of `groups`. */
static void restyle_group_members(pd_interaction *self, pd_ctx *ctx, const pd_id_vec *groups) {
    if (groups->len == 0) {
        return;
    }
    pd_id_vec members = {NULL, 0, 0};
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&self->styles, &position, &id, &value)) {
        if (!is_group_member(*(pd_state_styles **)value)) {
            continue;
        }
        pd_node_id group;
        if (hover_group(self, ctx, id, &group) && pdx_ids_contains(groups, group)) {
            pdx_ids_push(&members, id);
        }
    }
    for (size_t i = 0; i < members.len; i++) {
        restyle(self, ctx, members.items[i]);
    }
    pdx_ids_free(&members);
}

void pd_interaction_refresh_defaults(pd_interaction *self, pd_ctx *ctx) {
    pd_id_vec buttons = {NULL, 0, 0};
    size_t position = 0;
    const pd_scene_node *node;
    while ((node = pd_scene_nodes_next(ctx->scene, &position)) != NULL) {
        if (node->kind == PD_KIND_BUTTON) {
            pdx_ids_push(&buttons, node->id);
        }
    }
    for (size_t i = 0; i < buttons.len; i++) {
        restyle(self, ctx, buttons.items[i]);
    }
    pdx_ids_free(&buttons);
}

/* ---- pointer ------------------------------------------------------------------------------- */

static bool is_text_field(const pd_scene_node *node) {
    return node->view_class == PAM_DESKTOP_VIEW_INPUT || node->view_class == PAM_DESKTOP_VIEW_TEXT_AREA;
}

/* Nearest enabled pressable at or above `id`. Native text fields keep
 * their own pointer handling. */
static bool press_target(const pd_ctx *ctx, pd_node_id id, pd_node_id *out) {
    pd_node_id current = id;
    for (;;) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
        if (!node || is_text_field(node)) {
            return false;
        }
        if (pd_scene_node_is_pressable(node)) {
            if (pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true)) {
                *out = current;
                return true;
            }
            return false;
        }
        if (node->parent == 0 || node->kind == PD_KIND_MODAL) {
            return false;
        }
        current = node->parent;
    }
}

/* Nearest node at or above `id` carrying `marker`. */
static bool nearest_with(const pd_ctx *ctx, pd_node_id id, uint16_t marker, pd_node_id *out) {
    pd_node_id current = id;
    for (;;) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
        if (!node) {
            return false;
        }
        if (pd_scene_node_handles(node, marker)) {
            *out = current;
            return true;
        }
        if (node->parent == 0) {
            return false;
        }
        current = node->parent;
    }
}

static float retention_edge(pd_props props, float slop, uint16_t slop_key, uint16_t retention_key, float fallback) {
    float value;
    float first = pd_props_number(props, slop_key, &value) ? pd_maxf(value, 0.0f) : slop;
    return first + pd_maxf(pd_props_number_or(props, retention_key, fallback), 0.0f);
}

/* The node's box on screen grown by its hit slop and press retention. */
static pd_rect retention_bounds(const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return PD_RECT_ZERO;
    }
    pd_point origin = pd_scene_window_origin(ctx->scene, id);
    pd_props props = pd_scene_node_props(node);
    float slop = pd_maxf(pd_props_number_or(props, PD_KEY_HIT_SLOP, 0.0f), 0.0f);
    pd_insets insets = pd_insets_new(
        retention_edge(props, slop, PD_KEY_HIT_SLOP_LEFT, PD_KEY_PRESS_RETENTION_LEFT, 20.0f),
        retention_edge(props, slop, PD_KEY_HIT_SLOP_TOP, PD_KEY_PRESS_RETENTION_TOP, 20.0f),
        retention_edge(props, slop, PD_KEY_HIT_SLOP_RIGHT, PD_KEY_PRESS_RETENTION_RIGHT, 20.0f),
        retention_edge(props, slop, PD_KEY_HIT_SLOP_BOTTOM, PD_KEY_PRESS_RETENTION_BOTTOM, 30.0f));
    return pd_rect_outset_by(pd_rect_new(origin.x, origin.y, node->frame.width, node->frame.height), insets);
}

static void set_pressed_visual(pd_interaction *self, pd_ctx *ctx, pd_node_id id, bool pressed) {
    restyle(self, ctx, id);
    if (!shows_feedback(ctx, id)) {
        return;
    }
    pd_owner owner = pd_owner_make(PD_OWNER_PRESS, id, 0);
    float from;
    if (!pd_animator_cancel(ctx->animator, owner, ctx->now_ms, &from)) {
        from = pressed ? 0.0f : 1.0f;
    }
    float to = pressed ? 1.0f : 0.0f;
    if (ctx->reduced_motion) {
        pd_interaction_on_press_sample(self, ctx, id, to);
    } else {
        uint32_t duration = pressed ? PRESS_IN_MS : PRESS_OUT_MS;
        pd_animator_start(ctx->animator, owner, from, to, pd_curve_timing(duration, PD_EASING_EASE_OUT), 0,
                          ctx->now_ms);
    }
}

void pd_interaction_on_press_sample(pd_interaction *self, pd_ctx *ctx, pd_node_id id, float amount) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    bool unstyled_button = default_button(self, ctx, id, false, false, NULL);
    /* A default button already changes its surface colour when pressed. */
    float target_opacity;
    if (unstyled_button && !pd_scene_node_handles(node, PD_KEY_PRESS_OPACITY)) {
        target_opacity = 1.0f;
    } else {
        target_opacity = pd_clampf(pd_props_number_or(props, PD_KEY_PRESS_OPACITY, DEFAULT_PRESS_OPACITY), 0.0f, 1.0f);
    }
    float target_scale = pd_clampf(pd_props_number_or(props, PD_KEY_PRESS_SCALE, 1.0f), 0.01f, 4.0f);
    pd_size size = pd_rect_size(node->frame);
    pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
    layer.opacity = 1.0f + (target_opacity - 1.0f) * amount;
    if (target_scale != 1.0f) {
        float scale = 1.0f + (target_scale - 1.0f) * amount;
        pd_affine scaling = pd_affine_scaling(scale, scale);
        layer.transform = pd_affine_around(&scaling, pd_point_new(size.width / 2.0f, size.height / 2.0f));
    }
    /* PressBackgroundColor fades the fill towards the pressed colour. */
    pd_color pressed_color, fill = PD_COLOR_TRANSPARENT;
    bool has_fill = pd_props_color(props, PD_KEY_PRESS_BACKGROUND_COLOR, &pressed_color);
    if (has_fill) {
        pd_color base;
        if (!pd_props_color(props, PD_KEY_BACKGROUND_COLOR, &base)) {
            base = PD_COLOR_TRANSPARENT;
        }
        fill = pd_color_lerp(base, pressed_color, amount);
    }
    pd_scene_set_layer_override(ctx->scene, id, PD_LAYER_SLOT_INTERACTION, layer);
    if (has_fill) {
        if (amount > 0.0f) {
            pd_idmap_insert(&self->press_fills, id, &fill, NULL);
        } else {
            pd_idmap_remove(&self->press_fills, id, NULL);
        }
        restyle(self, ctx, id);
    }
}

static bool hover_affected(const pd_interaction *self, const pd_ctx *ctx, pd_node_id id) {
    if (styles_of(self, id)) {
        return true;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    return node && node->kind == PD_KIND_BUTTON;
}

static void update_hover(pd_interaction *self, pd_ctx *ctx, bool has_position, pd_point position) {
    pd_id_vec chain = {NULL, 0, 0};
    pd_node_id hit;
    if (has_position && pd_scene_hit_test(ctx->scene, position, &hit)) {
        pd_node_id current = hit;
        const pd_scene_node *node;
        while ((node = pd_scene_node_get(ctx->scene, current)) != NULL) {
            pdx_ids_push(&chain, current);
            if (node->parent == 0) {
                break;
            }
            current = node->parent;
        }
    }
    if (pdx_ids_eq(&chain, &self->hovered)) {
        pdx_ids_free(&chain);
        return;
    }
    pd_id_vec previous = self->hovered;
    self->hovered = chain;
    if (!has_position) {
        position = PD_POINT_ZERO;
    }
    pd_id_vec groups = {NULL, 0, 0};
    for (size_t i = 0; i < previous.len; i++) {
        pd_node_id id = previous.items[i];
        const pd_state_styles *styles = styles_of(self, id);
        if (!pdx_ids_contains(&self->hovered, id) && styles && styles->group) {
            pdx_ids_push(&groups, id);
        }
    }
    for (size_t i = 0; i < self->hovered.len; i++) {
        pd_node_id id = self->hovered.items[i];
        const pd_state_styles *styles = styles_of(self, id);
        if (!pdx_ids_contains(&previous, id) && styles && styles->group) {
            pdx_ids_push(&groups, id);
        }
    }
    restyle_group_members(self, ctx, &groups);
    pdx_ids_free(&groups);
    pd_id_vec left = {NULL, 0, 0}, entered = {NULL, 0, 0};
    for (size_t i = 0; i < previous.len; i++) {
        if (!pdx_ids_contains(&self->hovered, previous.items[i])) {
            pdx_ids_push(&left, previous.items[i]);
        }
    }
    for (size_t i = 0; i < left.len; i++) {
        pd_node_id id = left.items[i];
        if (hover_affected(self, ctx, id)) {
            restyle(self, ctx, id);
        }
        emit_bytes_if(ctx, id, PD_KEY_ON_HOVER_OUT, PD_EVENT_HOVER_OUT, pointer_payload(ctx, id, position));
    }
    for (size_t i = 0; i < self->hovered.len; i++) {
        if (!pdx_ids_contains(&previous, self->hovered.items[i])) {
            pdx_ids_push(&entered, self->hovered.items[i]);
        }
    }
    for (size_t i = 0; i < entered.len; i++) {
        pd_node_id id = entered.items[i];
        if (hover_affected(self, ctx, id)) {
            restyle(self, ctx, id);
        }
        emit_bytes_if(ctx, id, PD_KEY_ON_HOVER_IN, PD_EVENT_HOVER_IN, pointer_payload(ctx, id, position));
    }
    pdx_ids_free(&left);
    pdx_ids_free(&entered);
    pdx_ids_free(&previous);
}

static void cancel_press(pd_interaction *self, pd_ctx *ctx);

static void send_press_in(pd_interaction *self, pd_ctx *ctx, pd_point position) {
    if (!self->has_press || self->press.in_sent) {
        return;
    }
    self->press.in_sent = true;
    pd_node_id node = self->press.node;
    emit_bytes_if(ctx, node, PD_KEY_ON_PRESS_IN, PD_EVENT_PRESS_IN, pointer_payload(ctx, node, position));
}

static void pointer_down(pd_interaction *self, pd_ctx *ctx, pd_point position) {
    cancel_press(self, ctx);
    pd_node_id hit;
    if (!pd_scene_hit_test(ctx->scene, position, &hit)) {
        return;
    }
    pd_node_id target;
    if (nearest_with(ctx, hit, PD_KEY_ON_TOUCH_START, &target)) {
        emit_bytes(ctx, target, PD_EVENT_TOUCH_START, pointer_payload(ctx, target, position));
    }
    pd_node_id node;
    if (!press_target(ctx, hit, &node)) {
        /* Nothing pressable: a drag region moves the window. */
        pd_node_id region;
        bool drags = false;
        if (nearest_with(ctx, hit, PD_KEY_WINDOW_DRAG, &region)) {
            const pd_scene_node *region_node = pd_scene_node_get(ctx->scene, region);
            drags = region_node && pd_props_flag_or(pd_scene_node_props(region_node), PD_KEY_WINDOW_DRAG, false);
        }
        const pd_scene_node *hit_node = pd_scene_node_get(ctx->scene, hit);
        if (drags && !(hit_node && is_text_field(hit_node))) {
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_BEGIN_WINDOW_DRAG;
            pd_host_commands_push(ctx->commands, &command);
        }
        return;
    }
    const pd_scene_node *scene_node = pd_scene_node_get(ctx->scene, node);
    if (!scene_node) {
        return;
    }
    pd_props props = pd_scene_node_props(scene_node);
    uint64_t delay_in = (uint64_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_PRESS_DELAY_IN_MS, 0), 0, 60000);
    uint64_t delay_long =
        (uint64_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_PRESS_DELAY_LONG_MS, DEFAULT_LONG_PRESS_MS), 1, 60000);
    /* A pressable without a long press lends it to the nearest one that has it. */
    pd_node_id long_target = 0;
    bool has_long_target = false;
    if (nearest_with(ctx, node, PD_KEY_ON_LONG_PRESS, &long_target)) {
        const pd_scene_node *candidate = pd_scene_node_get(ctx->scene, long_target);
        has_long_target = candidate && pd_scene_node_is_pressable(candidate);
    }
    press p = {node, position, true, false, false, false, has_long_target, has_long_target ? long_target : 0};
    self->press = p;
    self->has_press = true;
    set_pressed_visual(self, ctx, node, true);
    if (delay_in == 0) {
        send_press_in(self, ctx, position);
    } else {
        pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_PRESS_IN, node), ctx->now_ms + delay_in);
    }
    if (has_long_target) {
        pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_LONG_PRESS, node), ctx->now_ms + delay_in + delay_long);
    }
}

static void pointer_move(pd_interaction *self, pd_ctx *ctx, pd_point position) {
    if (!self->has_press) {
        return;
    }
    press p = self->press;
    pd_node_id target;
    if (nearest_with(ctx, p.node, PD_KEY_ON_TOUCH_MOVE, &target)) {
        pdx_bytes payload = pointer_payload(ctx, target, position);
        pdx_bytes_free(&self->pending_payload);
        self->has_pending_move = true;
        self->pending_node = target;
        self->pending_payload = payload;
    }
    if (!p.long_press_cancelled && pd_point_distance(p.started, position) > LONG_PRESS_SLOP) {
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LONG_PRESS, p.node));
        if (self->has_press) {
            self->press.long_press_cancelled = true;
        }
    }
    bool inside = pd_rect_contains(retention_bounds(ctx, p.node), position);
    if (inside != p.inside) {
        if (self->has_press) {
            self->press.inside = inside;
        }
        set_pressed_visual(self, ctx, p.node, inside);
        pdx_bytes payload = pointer_payload(ctx, p.node, position);
        if (inside) {
            /* Coming back re-arms the press. */
            emit_bytes_if(ctx, p.node, PD_KEY_ON_PRESS_IN, PD_EVENT_PRESS_IN, payload);
        } else {
            pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LONG_PRESS, p.node));
            emit_bytes_if(ctx, p.node, PD_KEY_ON_PRESS_OUT, PD_EVENT_PRESS_OUT, payload);
        }
    } else if (inside && pdx_node_handles(ctx->scene, p.node, PD_KEY_ON_PRESS_MOVE)) {
        emit_bytes(ctx, p.node, PD_EVENT_PRESS_MOVE, pointer_payload(ctx, p.node, position));
    }
}

/* `ClickOutside`: a pointer release anywhere outside an observing node. */
static void click_outside(pd_interaction *self, pd_ctx *ctx, pd_point position) {
    if (self->outside_observers.len == 0) {
        return;
    }
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_float(&map, "pageX", (double)position.x);
    pd_wiremap_insert_float(&map, "pageY", (double)position.y);
    pdx_bytes payload = pdx_encode(&map);
    pd_id_vec observers = {NULL, 0, 0};
    for (size_t i = 0; i < self->outside_observers.len; i++) {
        pdx_ids_push(&observers, self->outside_observers.items[i]);
    }
    for (size_t i = 0; i < observers.len; i++) {
        pd_node_id observer = observers.items[i];
        if (!pd_scene_is_effectively_visible(ctx->scene, observer)) {
            continue;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, observer);
        if (!node) {
            continue;
        }
        pd_point origin = pd_scene_window_origin(ctx->scene, observer);
        pd_rect bounds = pd_rect_new(origin.x, origin.y, node->frame.width, node->frame.height);
        if (!pd_rect_contains(bounds, position)) {
            pd_ctx_emit(ctx, observer, PD_EVENT_CLICK_OUTSIDE, payload.ptr, payload.len);
        }
    }
    pdx_ids_free(&observers);
    pdx_bytes_free(&payload);
}

static bool pointer_up(pd_interaction *self, pd_ctx *ctx, pd_point position, pd_action *action) {
    click_outside(self, ctx, position);
    if (!self->has_press) {
        return false;
    }
    press p = self->press;
    self->has_press = false;
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LONG_PRESS, p.node));
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_PRESS_IN, p.node));
    pd_node_id target;
    if (nearest_with(ctx, p.node, PD_KEY_ON_TOUCH_END, &target)) {
        emit_bytes(ctx, target, PD_EVENT_TOUCH_END, pointer_payload(ctx, target, position));
    }
    set_pressed_visual(self, ctx, p.node, false);
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, p.node);
    if (!node) {
        return false;
    }
    bool handles_press = pd_scene_node_handles(node, PD_KEY_ON_PRESS);
    bool handles_double_tap = pd_scene_node_handles(node, PD_KEY_ON_DOUBLE_TAP);
    bool has_action = node->has_action;
    pd_action node_action = node->action;
    bool is_switch = node->kind == PD_KIND_SWITCH;
    uint64_t double_tap_delay = (uint64_t)pdx_clamp_i64(
        pd_props_integer_or(pd_scene_node_props(node), PD_KEY_PRESS_DOUBLE_TAP_DELAY_MS, DEFAULT_DOUBLE_TAP_MS), 80,
        1000);
    if (!p.inside) {
        return false;
    }
    pdx_bytes payload = pointer_payload(ctx, p.node, position);
    if (!p.in_sent) {
        pd_ctx_emit_if(ctx, p.node, PD_KEY_ON_PRESS_IN, PD_EVENT_PRESS_IN, payload.ptr, payload.len);
    }
    pd_ctx_emit_if(ctx, p.node, PD_KEY_ON_PRESS_OUT, PD_EVENT_PRESS_OUT, payload.ptr, payload.len);
    /* A handled long press replaces the press of its release. */
    if (p.long_pressed) {
        pdx_bytes_free(&payload);
        return false;
    }
    if (has_action) {
        pdx_bytes_free(&payload);
        *action = node_action;
        return true;
    }
    if (is_switch) {
        pdx_bytes_free(&payload);
        memset(action, 0, sizeof *action);
        action->kind = PD_ACTION_TOGGLE;
        action->node = p.node;
        return true;
    }
    if (handles_double_tap) {
        bool previous = false;
        if (self->has_last_tap) {
            tap t = self->last_tap;
            self->has_last_tap = false;
            uint64_t since = ctx->now_ms > t.at_ms ? ctx->now_ms - t.at_ms : 0;
            previous = t.node == p.node && since <= double_tap_delay &&
                       pd_point_distance(t.position, position) <= DOUBLE_TAP_SLOP;
        }
        if (previous) {
            /* The second tap cancels the single press that was held back. */
            pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_DEFERRED_PRESS, p.node));
            emit_bytes(ctx, p.node, PD_EVENT_DOUBLE_TAP, payload);
        } else {
            tap t = {p.node, ctx->now_ms, position};
            self->last_tap = t;
            self->has_last_tap = true;
            if (handles_press) {
                pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_DEFERRED_PRESS, p.node),
                                   ctx->now_ms + double_tap_delay);
            }
            pdx_bytes_free(&payload);
        }
        return false;
    }
    if (handles_press) {
        emit_bytes(ctx, p.node, PD_EVENT_PRESS, payload);
    } else {
        pdx_bytes_free(&payload);
    }
    return false;
}

static void cancel_press(pd_interaction *self, pd_ctx *ctx) {
    if (!self->has_press) {
        return;
    }
    press p = self->press;
    self->has_press = false;
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LONG_PRESS, p.node));
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_PRESS_IN, p.node));
    set_pressed_visual(self, ctx, p.node, false);
    if (p.inside && p.in_sent) {
        pd_point position = self->has_pointer ? self->pointer : p.started;
        emit_bytes_if(ctx, p.node, PD_KEY_ON_PRESS_OUT, PD_EVENT_PRESS_OUT, pointer_payload(ctx, p.node, position));
    }
}

bool pd_interaction_on_pointer(pd_interaction *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer,
                               pd_action *action) {
    pd_point position = pd_point_new(pointer->position.x, pointer->position.y);
    switch (pointer->phase) {
    case PAM_DESKTOP_POINTER_DOWN:
        self->has_pointer = true;
        self->pointer = position;
        pd_interaction_set_keyboard_modality(self, ctx, false);
        if (pointer->button == PAM_DESKTOP_POINTER_PRIMARY) {
            pointer_down(self, ctx, position);
        }
        return false;
    case PAM_DESKTOP_POINTER_MOVE:
        self->has_pointer = true;
        self->pointer = position;
        update_hover(self, ctx, true, position);
        pointer_move(self, ctx, position);
        return false;
    case PAM_DESKTOP_POINTER_UP:
        self->has_pointer = true;
        self->pointer = position;
        if (pointer->button == PAM_DESKTOP_POINTER_PRIMARY) {
            return pointer_up(self, ctx, position, action);
        }
        return false;
    case PAM_DESKTOP_POINTER_CANCEL:
        cancel_press(self, ctx);
        return false;
    case PAM_DESKTOP_POINTER_LEAVE:
        self->has_pointer = false;
        update_hover(self, ctx, false, PD_POINT_ZERO);
        return false;
    }
    return false;
}

void pd_interaction_on_timer(pd_interaction *self, pd_ctx *ctx, pd_timer timer) {
    pd_node_id node = timer.node;
    switch (timer.kind) {
    case PD_TIMER_PRESS_IN:
        if (self->has_press && self->press.node == node) {
            send_press_in(self, ctx, self->has_pointer ? self->pointer : PD_POINT_ZERO);
        }
        return;
    case PD_TIMER_LONG_PRESS: {
        if (!self->has_press || self->press.node != node || !self->press.inside) {
            return;
        }
        if (!self->press.has_long_press_target) {
            return;
        }
        pd_node_id target = self->press.long_press_target;
        self->press.long_pressed = true;
        pd_point position = self->has_pointer ? self->pointer : self->press.started;
        emit_bytes(ctx, target, PD_EVENT_LONG_PRESS, pointer_payload(ctx, target, position));
        return;
    }
    case PD_TIMER_DEFERRED_PRESS: {
        /* No second tap arrived: the single press goes through. */
        pd_point position =
            self->has_last_tap && self->last_tap.node == node ? self->last_tap.position : PD_POINT_ZERO;
        self->has_last_tap = false;
        emit_bytes_if(ctx, node, PD_KEY_ON_PRESS, PD_EVENT_PRESS, pointer_payload(ctx, node, position));
        return;
    }
    default:
        return;
    }
}

void pd_interaction_flush(pd_interaction *self, pd_ctx *ctx) {
    if (self->has_pending_move) {
        self->has_pending_move = false;
        pdx_bytes payload = self->pending_payload;
        self->pending_payload.ptr = NULL;
        self->pending_payload.len = 0;
        emit_bytes(ctx, self->pending_node, PD_EVENT_TOUCH_MOVE, payload);
    }
}

/* ---- keyboard ---------------------------------------------------------------------------- */

void pd_interaction_set_keyboard_modality(pd_interaction *self, pd_ctx *ctx, bool keyboard) {
    bool previous = self->keyboard_modality;
    self->keyboard_modality = keyboard;
    if (previous != keyboard && self->has_focused) {
        restyle(self, ctx, self->focused);
    }
}

void pd_interaction_on_focus(pd_interaction *self, pd_ctx *ctx, pd_node_id id, bool focused) {
    bool had_previous = self->has_focused;
    pd_node_id previous = self->focused;
    if (focused) {
        self->has_focused = true;
        self->focused = id;
    } else if (self->has_focused && self->focused == id) {
        self->has_focused = false;
    }
    refresh_focus_within(self, ctx);
    if (had_previous && styles_of(self, previous)) {
        restyle(self, ctx, previous);
    }
    if (styles_of(self, id)) {
        restyle(self, ctx, id);
    }
}

/* Only the previous/new focus ancestry is revisited; no tree scan or timer. */
static void refresh_focus_within(pd_interaction *self, pd_ctx *ctx) {
    pd_id_vec chain = {NULL, 0, 0};
    bool has_current = self->has_focused;
    pd_node_id current = self->focused;
    while (has_current) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
        if (!node) {
            break;
        }
        pdx_ids_push(&chain, current);
        has_current = node->parent != 0;
        current = node->parent;
    }
    pd_id_vec affected = self->focus_within;
    self->focus_within = chain;
    for (size_t i = 0; i < self->focus_within.len; i++) {
        if (!pdx_ids_contains(&affected, self->focus_within.items[i])) {
            pdx_ids_push(&affected, self->focus_within.items[i]);
        }
    }
    for (size_t i = 0; i < affected.len; i++) {
        if (styles_of(self, affected.items[i])) {
            restyle(self, ctx, affected.items[i]);
        }
    }
    pdx_ids_free(&affected);
}

bool pd_interaction_focused(const pd_interaction *self, pd_node_id *id) {
    if (self->has_focused) {
        *id = self->focused;
    }
    return self->has_focused;
}

static pd_str key_str(const pam_desktop_key_event *key) { return pd_str_make(key->key.ptr, key->key.len); }

bool pd_interaction_capture_key(pd_interaction *self, pd_ctx *ctx, const pam_desktop_key_event *key) {
    if (key->modifiers.control || key->modifiers.alt || key->modifiers.meta) {
        return false;
    }
    if (!self->has_focused) {
        return false;
    }
    pd_node_id target;
    if (!nearest_with(ctx, self->focused, PD_KEY_CAPTURE_KEYS, &target)) {
        return false;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, target);
    if (!node) {
        return false;
    }
    if (!pd_scene_is_effectively_visible(ctx->scene, target) ||
        !pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true)) {
        return false;
    }
    pd_str wanted = pd_str_eq_c(key_str(key), " ") ? pd_str_c("Space") : key_str(key);
    bool capture = false;
    pd_str keys;
    if (pd_props_text(pd_scene_node_props(node), PD_KEY_CAPTURE_KEYS, &keys) && keys.len <= 512) {
        pdx_split it = pdx_split_new(keys, ',', 0);
        pd_str candidate;
        while (pdx_split_next(&it, &candidate)) {
            if (pd_str_eq(pdx_trim(candidate), wanted)) {
                capture = true;
                break;
            }
        }
    }
    if (!capture || !pd_scene_node_handles(node, PD_KEY_ON_KEY_DOWN)) {
        return false;
    }
    pd_interaction_report_key(self, ctx, key);
    return true;
}

bool pd_interaction_on_key(pd_interaction *self, pd_ctx *ctx, const pam_desktop_key_event *key, pd_action *action) {
    pd_str name = key_str(key);
    if (!key->pressed || key->repeat || !(pd_str_eq_c(name, "Enter") || pd_str_eq_c(name, " "))) {
        return false;
    }
    if (!self->has_focused) {
        return false;
    }
    return pd_interaction_activate(ctx, self->focused, action);
}

bool pd_interaction_activate(pd_ctx *ctx, pd_node_id focused, pd_action *action) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, focused);
    if (!node) {
        return false;
    }
    if (!pd_scene_node_is_pressable(node) || !pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true)) {
        return false;
    }
    if (node->has_action) {
        *action = node->action;
        return true;
    }
    if (node->kind == PD_KIND_SWITCH) {
        memset(action, 0, sizeof *action);
        action->kind = PD_ACTION_TOGGLE;
        action->node = focused;
        return true;
    }
    pd_point origin = pd_scene_window_origin(ctx->scene, focused);
    pd_point center = pd_point_new(origin.x + node->frame.width / 2.0f, origin.y + node->frame.height / 2.0f);
    emit_bytes_if(ctx, focused, PD_KEY_ON_PRESS, PD_EVENT_PRESS, pointer_payload(ctx, focused, center));
    return false;
}

void pd_interaction_report_key(pd_interaction *self, pd_ctx *ctx, const pam_desktop_key_event *key) {
    uint16_t marker = key->pressed ? PD_KEY_ON_KEY_DOWN : PD_KEY_ON_KEY_UP;
    uint16_t kind = key->pressed ? PD_EVENT_KEY_DOWN : PD_EVENT_KEY_UP;
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "key", key_str(key));
    pd_wiremap_insert_boolean(&map, "shift", key->modifiers.shift);
    pd_wiremap_insert_boolean(&map, "control", key->modifiers.control);
    pd_wiremap_insert_boolean(&map, "alt", key->modifiers.alt);
    pd_wiremap_insert_boolean(&map, "meta", key->modifiers.meta);
    pd_wiremap_insert_boolean(&map, "repeat", key->repeat);
    pdx_bytes payload = pdx_encode(&map);
    pd_node_id target;
    if (self->has_focused && nearest_with(ctx, self->focused, marker, &target)) {
        pd_ctx_emit(ctx, target, kind, payload.ptr, payload.len);
    } else {
        pd_id_vec listeners = {NULL, 0, 0};
        size_t position = 0;
        const pd_scene_node *node;
        while ((node = pd_scene_nodes_next(ctx->scene, &position)) != NULL) {
            if (pd_scene_node_handles(node, marker)) {
                pdx_ids_push(&listeners, node->id);
            }
        }
        for (size_t i = 0; i < listeners.len; i++) {
            if (pd_scene_is_effectively_visible(ctx->scene, listeners.items[i])) {
                pd_ctx_emit(ctx, listeners.items[i], kind, payload.ptr, payload.len);
            }
        }
        pdx_ids_free(&listeners);
    }
    pdx_bytes_free(&payload);
}

void pd_interaction_blur(pd_interaction *self, pd_ctx *ctx) {
    if (self->has_focused) {
        pd_host_command command;
        memset(&command, 0, sizeof command);
        command.kind = PD_COMMAND_FOCUS;
        command.has_id = false;
        pd_host_commands_push(ctx->commands, &command);
    }
}

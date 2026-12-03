/* Controls the host draws from scene nodes: the switch and the activity
 * indicator (controls.rs). They animate on the frame clock and never repaint
 * in PHP. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ctl_util.h"
#include "pd_animator.h"
#include "pd_color.h"
#include "pd_controls.h"
#include "pd_hash.h"
#include "pd_keys.h"
#include "pd_props.h"

#define SWITCH_MS 180u
#define SWITCH_TRACK_ON 0xFF34C759u
#define SWITCH_TRACK_OFF 0x29787880u
#define SWITCH_TRACK_OFF_DARK 0x52787880u
#define SWITCH_THUMB 0xFFFFFFFFu
#define SWITCH_THUMB_INSET 2.0f
#define DISABLED_OPACITY 0.5f

#define SPINNER_MS 900u
#define SPINNER_COLOR 0xFF8E8E93u

/* std::f32::consts::TAU and FRAC_PI_2 */
#define TAU_F32 6.28318530717958647692f
#define FRAC_PI_2_F32 1.57079632679489661923f

typedef struct switch_state {
    pd_node_id thumb;
    /* What the control shows (the user may have flipped it ahead of PHP). */
    bool on;
    /* 0 off … 1 on, the animated position. */
    float position;
    bool dirty;
    bool checked_changed;
} switch_state;

/* `Spinner` and `ButtonSpinner` have the same fields. */
typedef struct spinner_state {
    bool spinning;
    bool dirty;
    pd_id_vec dots;
} spinner_state;

typedef struct controls {
    pd_idmap switches;        /* switch_state */
    pd_idmap spinners;        /* spinner_state */
    pd_idmap button_spinners; /* spinner_state */
    bool dark;
    bool dirty;
    bool visibility_dirty;
} controls;

static pd_owner owner_of(pd_node_id id) { return pd_owner_make(PD_OWNER_CONTROL, id, 0); }

static void cancel(pd_ctx *ctx, pd_node_id id) {
    float ignored;
    pd_animator_cancel(ctx->animator, owner_of(id), ctx->now_ms, &ignored);
}

static void spin_from_zero(pd_ctx *ctx, pd_node_id id) {
    pd_animator_start(ctx->animator, owner_of(id), 0.0f, 360.0f,
                      pd_curve_timing(SPINNER_MS, PD_EASING_MAKE_LINEAR), 0, ctx->now_ms);
}

/* `f32 as u32`: saturating, NaN is 0. */
static uint32_t as_u32(float value) {
    if (!(value > 0.0f)) {
        return 0;
    }
    if (value >= 4294967296.0f) {
        return UINT32_MAX;
    }
    return (uint32_t)value;
}

/* `f32::rem_euclid` */
static float rem_euclid(float value, float rhs) {
    float r = fmodf(value, rhs);
    return r < 0.0f ? r + fabsf(rhs) : r;
}

static void free_dots(pd_id_vec *dots) {
    free(dots->items);
    memset(dots, 0, sizeof *dots);
}

static bool checked(const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return false;
    }
    pd_props props = pd_scene_node_props(node);
    bool value;
    if (pd_props_flag(props, PD_KEY_CHECKED, &value)) {
        return value;
    }
    if (pd_props_flag(props, PD_KEY_VALUE, &value)) {
        return value;
    }
    return false;
}

pd_controller *pd_controls_create(bool dark) {
    controls *c = pd_xcalloc(1, sizeof *c);
    pd_idmap_init(&c->switches, sizeof(switch_state));
    pd_idmap_init(&c->spinners, sizeof(spinner_state));
    pd_idmap_init(&c->button_spinners, sizeof(spinner_state));
    c->dark = dark;
    return (pd_controller *)c;
}

pd_controller *pd_controls_new(const pd_controller_env *env) { return pd_controls_create(env ? env->dark : false); }

static void free_spinner_map(pd_idmap *map) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(map, &position, &key, &value)) {
        free_dots(&((spinner_state *)value)->dots);
    }
    pd_idmap_free(map);
}

void pd_controls_free(pd_controller *self) {
    controls *c = (controls *)self;
    if (!c) {
        return;
    }
    pd_idmap_free(&c->switches);
    free_spinner_map(&c->spinners);
    free_spinner_map(&c->button_spinners);
    free(c);
}

void pd_controls_set_dark(pd_controller *self, bool dark) { ((controls *)self)->dark = dark; }

/* `HashMap::insert` of a fresh spinner: the replaced one's Vec is dropped. */
static void insert_spinner(pd_idmap *map, pd_node_id id) {
    spinner_state fresh = {false, true, {0}};
    spinner_state previous;
    if (pd_idmap_insert(map, id, &fresh, &previous)) {
        free_dots(&previous.dots);
    }
}

static void remove_dots(pd_ctx *ctx, pd_id_vec *dots) {
    for (size_t i = 0; i < dots->len; i++) {
        pd_scene_remove_synthetic(ctx->scene, dots->items[i]);
    }
    free_dots(dots);
}

void pd_controls_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    controls *c = (controls *)self;
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (change->node_kind == PD_KIND_SWITCH) {
            pd_propmap thumb_props = {0};
            pam_value pointer = pd_value_integer(2);
            pd_propmap_insert(&thumb_props, PD_KEY_POINTER_EVENTS, &pointer);
            pam_value shadows = pd_value_string(pd_str_c("[[0,1,3,0,1073741824,0]]"));
            pd_propmap_insert(&thumb_props, PD_KEY_BOX_SHADOWS, &shadows);
            pd_node_id thumb =
                pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &thumb_props, PD_RECT_ZERO, 0, NULL);
            pd_propmap_free(&thumb_props);
            bool on = checked(ctx, id);
            switch_state state = {thumb, on, on ? 1.0f : 0.0f, true, false};
            pd_idmap_insert(&c->switches, id, &state, NULL);
            c->dirty = true;
        } else if (change->node_kind == PD_KIND_ACTIVITY_INDICATOR) {
            insert_spinner(&c->spinners, id);
            c->dirty = true;
        } else if (change->node_kind == PD_KIND_BUTTON) {
            insert_spinner(&c->button_spinners, id);
            c->dirty = true;
        }
        break;
    case PD_CHANGE_REMOVED:
        if (change->node_kind == PD_KIND_SWITCH) {
            pd_idmap_remove(&c->switches, id, NULL);
        } else if (change->node_kind == PD_KIND_ACTIVITY_INDICATOR) {
            cancel(ctx, id);
            spinner_state spinner;
            if (pd_idmap_remove(&c->spinners, id, &spinner)) {
                remove_dots(ctx, &spinner.dots);
            }
        } else if (change->node_kind == PD_KIND_BUTTON) {
            spinner_state button;
            if (pd_idmap_remove(&c->button_spinners, id, &button)) {
                cancel(ctx, id);
                remove_dots(ctx, &button.dots);
            }
        }
        break;
    case PD_CHANGE_UPDATED: {
        uint16_t key = change->key;
        if (key == PD_KEY_VISIBLE) {
            c->visibility_dirty = true;
            c->dirty = true;
        }
        switch_state *sw = pd_idmap_get(&c->switches, id);
        spinner_state *spinner;
        if (sw) {
            sw->dirty = true;
            sw->checked_changed |= key == PD_KEY_CHECKED || key == PD_KEY_VALUE;
            c->dirty = true;
        } else if ((spinner = pd_idmap_get(&c->spinners, id)) != NULL) {
            spinner->dirty = true;
            c->dirty = true;
        } else if (key == PD_KEY_LOADING || key == PD_KEY_TEXT || key == PD_KEY_TEXT_COLOR ||
                   key == PD_KEY_PROGRESS_COLOR) {
            spinner_state *button = pd_idmap_get(&c->button_spinners, id);
            if (button) {
                button->dirty = true;
                c->dirty = true;
            }
        }
        break;
    }
    case PD_CHANGE_FRAME: {
        switch_state *sw = pd_idmap_get(&c->switches, id);
        spinner_state *spinner;
        if (sw) {
            sw->dirty = true;
            c->dirty = true;
        } else if ((spinner = pd_idmap_get(&c->spinners, id)) != NULL) {
            spinner->dirty = true;
            c->dirty = true;
        } else if ((spinner = pd_idmap_get(&c->button_spinners, id)) != NULL) {
            spinner->dirty = true;
            c->dirty = true;
        }
        break;
    }
    default:
        break;
    }
}

static void animate(pd_ctx *ctx, pd_node_id id, switch_state *sw) {
    float target = sw->on ? 1.0f : 0.0f;
    if (ctx->reduced_motion) {
        cancel(ctx, id);
        sw->position = target;
    } else {
        pd_animator_start(ctx->animator, owner_of(id), sw->position, target,
                          pd_curve_timing(SWITCH_MS, PD_EASING_EASE_IN_OUT), 0, ctx->now_ms);
    }
}

/* Track colour and thumb position for the current animated position. */
static void paint_switch(controls *c, pd_ctx *ctx, pd_node_id id) {
    const switch_state *sw = pd_idmap_get(&c->switches, id);
    if (!sw) {
        return;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    bool enabled = pd_props_flag_or(props, PD_KEY_ENABLED, true);
    pd_color off, on, thumb_color;
    if (!pd_props_color(props, PD_KEY_SWITCH_TRACK_COLOR_FALSE, &off)) {
        off = pd_color_from_argb(c->dark ? SWITCH_TRACK_OFF_DARK : SWITCH_TRACK_OFF);
    }
    if (!pd_props_color(props, PD_KEY_SWITCH_TRACK_COLOR_TRUE, &on)) {
        on = pd_color_from_argb(SWITCH_TRACK_ON);
    }
    if (!pd_props_color(props, PD_KEY_SWITCH_THUMB_COLOR, &thumb_color)) {
        thumb_color = pd_color_from_argb(SWITCH_THUMB);
    }
    pd_node_id thumb = sw->thumb;
    float position = sw->position;

    pd_propmap track = {0};
    pd_propmap_insert_owned(&track, PD_KEY_BACKGROUND_COLOR,
                            pd_value_integer((int64_t)pd_color_to_argb(pd_color_lerp(off, on, position))));
    pd_propmap_insert_owned(&track, PD_KEY_BORDER_RADIUS, pd_value_float((double)(frame.height / 2.0f)));
    pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, &track);
    pd_propmap_free(&track);
    pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
    layer.opacity = enabled ? 1.0f : DISABLED_OPACITY;
    pd_scene_set_layer_override(ctx->scene, id, PD_LAYER_SLOT_PRESENTER, layer);

    float diameter = pd_maxf(frame.height - SWITCH_THUMB_INSET * 2.0f, 0.0f);
    float travel = pd_maxf(frame.width - diameter - SWITCH_THUMB_INSET * 2.0f, 0.0f);
    pd_scene_set_synthetic_frame(
        ctx->scene, thumb,
        pd_rect_new(frame.x + SWITCH_THUMB_INSET, frame.y + SWITCH_THUMB_INSET, diameter, diameter));
    pam_value background = pd_value_integer((int64_t)pd_color_to_argb(thumb_color));
    pd_scene_set_prop(ctx->scene, thumb, PD_KEY_BACKGROUND_COLOR, &background);
    pam_value radius = pd_value_float((double)(diameter / 2.0f));
    pd_scene_set_prop(ctx->scene, thumb, PD_KEY_BORDER_RADIUS, &radius);
    pd_layer_override moved = PD_LAYER_OVERRIDE_NONE;
    moved.transform = pd_affine_translation(travel * position, 0.0f);
    pd_scene_set_layer_override(ctx->scene, thumb, PD_LAYER_SLOT_PRESENTER, moved);
}

static int64_t spinner_dot_color(int64_t color, uint32_t index) {
    uint32_t argb = (uint32_t)color;
    uint32_t alpha = as_u32(pd_roundf((float)(argb >> 24) * (1.0f - (float)index * 0.095f)));
    return (int64_t)((alpha << 24) | (argb & 0x00FFFFFFu));
}

static pd_rect spinner_dot_frame(pd_rect frame, float size, float dot_size, uint32_t index) {
    float angle = (float)index * TAU_F32 / 8.0f - FRAC_PI_2_F32;
    float radius = size * 0.35f;
    float center_x = frame.x + frame.width / 2.0f;
    float center_y = frame.y + frame.height / 2.0f;
    return pd_rect_new(center_x + cosf(angle) * radius - dot_size / 2.0f,
                       center_y + sinf(angle) * radius - dot_size / 2.0f, dot_size, dot_size);
}

static pd_node_id add_dot(pd_ctx *ctx, pd_node_id id, int64_t color, uint32_t index, float radius, pd_rect frame) {
    pd_propmap props = {0};
    pd_propmap_insert_owned(&props, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
    pd_propmap_insert_owned(&props, PD_KEY_ACCESSIBLE, pd_value_boolean(false));
    pd_propmap_insert_owned(&props, PD_KEY_BACKGROUND_COLOR, pd_value_integer(spinner_dot_color(color, index)));
    pd_propmap_insert_owned(&props, PD_KEY_BORDER_RADIUS, pd_value_float((double)radius));
    pd_node_id dot = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &props, frame, index + 1, NULL);
    pd_propmap_free(&props);
    return dot;
}

static void sync_spinner(controls *c, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    pd_node_id parent = node->parent;
    float size = pd_minf(frame.width, frame.height);
    bool animating = pd_props_flag_or(props, PD_KEY_ACTIVITY_ANIMATING, true);
    bool parent_visible = parent == 0 || pd_scene_is_effectively_visible(ctx->scene, parent);
    bool visible = pd_props_flag_or(props, PD_KEY_VISIBLE, true) && parent_visible;
    bool hidden = !(visible && (animating || !pd_props_flag_or(props, PD_KEY_ACTIVITY_HIDES_WHEN_STOPPED, true)));
    bool hides_when_stopped = pd_props_flag_or(props, PD_KEY_ACTIVITY_HIDES_WHEN_STOPPED, true);
    int64_t color = pd_props_integer_or(props, PD_KEY_PROGRESS_COLOR, (int64_t)SPINNER_COLOR);
    spinner_state *spinner = pd_idmap_get(&c->spinners, id);
    if (!spinner) {
        return;
    }
    spinner->dirty = false;

    bool spin = animating && !hidden && !ctx->reduced_motion && size > 0.0f;
    bool show_dots = visible && size > 0.0f && (animating || !hides_when_stopped);
    float dot_size = pd_clampf(size * 0.12f, 2.0f, 3.0f);
    if (show_dots && spinner->dots.len == 0) {
        for (uint32_t index = 0; index < 8; index++) {
            pd_node_id dot = add_dot(ctx, id, color, index, dot_size / 2.0f,
                                     spinner_dot_frame(frame, size, dot_size, index));
            pdx_ids_push(&spinner->dots, dot);
        }
    } else if (!show_dots && spinner->dots.len > 0) {
        remove_dots(ctx, &spinner->dots);
    } else if (show_dots) {
        for (size_t index = 0; index < spinner->dots.len; index++) {
            pd_scene_set_synthetic_frame(ctx->scene, spinner->dots.items[index],
                                         spinner_dot_frame(frame, size, dot_size, (uint32_t)index));
        }
    }
    if (spin && !spinner->spinning) {
        spin_from_zero(ctx, id);
    } else if (!spin && spinner->spinning) {
        cancel(ctx, id);
    }
    spinner->spinning = spin;
    pd_propmap clear_surface = {0};
    pd_propmap_insert_owned(&clear_surface, PD_KEY_BACKGROUND_COLOR, pd_value_integer(0));
    pd_propmap_insert_owned(&clear_surface, PD_KEY_BORDER_WIDTH, pd_value_float(0.0));
    pd_propmap_insert_owned(&clear_surface, PD_KEY_BORDER_COLOR, pd_value_integer(0));
    pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, &clear_surface);
    pd_propmap_free(&clear_surface);
}

/* A loading Button keeps its accessible label and busy state while a native
 * dot indicator occupies the label area. */
static void sync_button_spinner(controls *c, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    bool loading = pd_props_flag_or(props, PD_KEY_LOADING, false);
    pd_str text = pd_props_text_or_empty(props, PD_KEY_TEXT);
    char *label = pd_xstrndup(text.ptr ? text.ptr : "", text.len);
    size_t label_len = text.len;
    int64_t color = pd_props_integer_or(props, PD_KEY_TEXT_COLOR, 0xFFFFFFFF);
    float size = pd_clampf(node->frame.height, 12.0f, 18.0f);
    pd_rect node_frame = node->frame;
    spinner_state *button = pd_idmap_get(&c->button_spinners, id);
    if (!button) {
        free(label);
        return;
    }
    button->dirty = false;

    if (loading) {
        float dot_size = pd_clampf(size * 0.12f, 2.0f, 3.0f);
        if (button->dots.len == 0) {
            for (uint32_t index = 0; index < 8; index++) {
                pd_node_id dot = add_dot(ctx, id, color, index, dot_size / 2.0f,
                                         spinner_dot_frame(node_frame, size, dot_size, index));
                pdx_ids_push(&button->dots, dot);
            }
        } else {
            for (size_t index = 0; index < button->dots.len; index++) {
                pd_node_id dot = button->dots.items[index];
                pd_scene_set_synthetic_frame(ctx->scene, dot,
                                             spinner_dot_frame(node_frame, size, dot_size, (uint32_t)index));
                pam_value background = pd_value_integer(spinner_dot_color(color, (uint32_t)index));
                pd_scene_set_prop(ctx->scene, dot, PD_KEY_BACKGROUND_COLOR, &background);
            }
        }
        bool spin = pd_scene_is_effectively_visible(ctx->scene, id) && !ctx->reduced_motion;
        if (spin && !button->spinning) {
            spin_from_zero(ctx, id);
        } else if (!spin && button->spinning) {
            cancel(ctx, id);
        }
        button->spinning = spin;
        pd_propmap overlay = {0};
        pam_value empty = pd_value_string(pd_str_make("", 0));
        pd_propmap_insert(&overlay, PD_KEY_TEXT, &empty);
        pam_value accessible = pd_value_string(pd_str_make(label, label_len));
        pd_propmap_insert(&overlay, PD_KEY_ACCESSIBILITY_LABEL, &accessible);
        pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, &overlay);
        pd_propmap_free(&overlay);
    } else {
        cancel(ctx, id);
        button->spinning = false;
        pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, NULL);
        remove_dots(ctx, &button->dots);
    }
    free(label);
}

/* The ids of `map` (iteration order) whose entry passes `keep`. */
typedef bool (*keep_fn)(const void *value, bool flag);

static pd_node_id *collect(const pd_idmap *map, keep_fn keep, bool flag, size_t *count) {
    pd_node_id *ids = pd_xcalloc(pd_idmap_len(map) + 1, sizeof *ids);
    size_t n = 0, position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(map, &position, &key, &value)) {
        if (!keep || keep(value, flag)) {
            ids[n++] = key;
        }
    }
    *count = n;
    return ids;
}

static bool switch_dirty(const void *value, bool flag) {
    (void)flag;
    return ((const switch_state *)value)->dirty;
}

static bool spinner_dirty(const void *value, bool visibility_dirty) {
    return ((const spinner_state *)value)->dirty || visibility_dirty;
}

void pd_controls_after_commit(pd_controller *self, pd_ctx *ctx) {
    controls *c = (controls *)self;
    if (!c->dirty) {
        return;
    }
    c->dirty = false;
    size_t count;
    pd_node_id *switches = collect(&c->switches, switch_dirty, false, &count);
    for (size_t i = 0; i < count; i++) {
        pd_node_id id = switches[i];
        bool authored = checked(ctx, id);
        switch_state *sw = pd_idmap_get(&c->switches, id);
        if (!sw) {
            continue;
        }
        sw->dirty = false;
        /* A value from PHP overrides what the user flipped. */
        bool changed = sw->checked_changed;
        sw->checked_changed = false;
        if (changed && sw->on != authored) {
            sw->on = authored;
            animate(ctx, id, sw);
        }
        paint_switch(c, ctx, id);
    }
    free(switches);
    bool visibility_dirty = c->visibility_dirty;
    c->visibility_dirty = false;
    pd_node_id *spinners = collect(&c->spinners, spinner_dirty, visibility_dirty, &count);
    for (size_t i = 0; i < count; i++) {
        sync_spinner(c, ctx, spinners[i]);
    }
    free(spinners);
    pd_node_id *buttons = collect(&c->button_spinners, spinner_dirty, visibility_dirty, &count);
    for (size_t i = 0; i < count; i++) {
        sync_button_spinner(c, ctx, buttons[i]);
    }
    free(buttons);
}

/* Appearance changed: default colours follow. */
void pd_controls_refresh(pd_controller *self, pd_ctx *ctx) {
    controls *c = (controls *)self;
    size_t count;
    pd_node_id *ids = collect(&c->switches, NULL, false, &count);
    for (size_t i = 0; i < count; i++) {
        paint_switch(c, ctx, ids[i]);
    }
    free(ids);
}

/* The user flipped the switch: it moves at once and PHP hears about it. */
void pd_controls_toggle(pd_controller *self, pd_ctx *ctx, uint64_t id) {
    controls *c = (controls *)self;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    bool enabled = node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true);
    switch_state *sw = pd_idmap_get(&c->switches, id);
    if (!sw) {
        return;
    }
    if (!enabled) {
        return;
    }
    sw->on = !sw->on;
    bool on = sw->on;
    animate(ctx, id, sw);
    paint_switch(c, ctx, id);
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_TOGGLE, PD_EVENT_TOGGLE, (const uint8_t *)(on ? "1" : "0"), 1);
}

static void shade_spinner_dots(pd_ctx *ctx, const pd_id_vec *dots, int64_t color, float value) {
    float phase = rem_euclid(value, 360.0f) / 45.0f;
    for (size_t index = 0; index < dots->len; index++) {
        float distance = pd_minf(rem_euclid((float)index - phase, 8.0f), rem_euclid(phase - (float)index, 8.0f));
        float alpha = pd_clampf(1.0f - distance / 8.0f, 0.25f, 1.0f);
        uint32_t argb = (uint32_t)color;
        uint32_t a = as_u32(pd_roundf((float)(argb >> 24) * alpha));
        int64_t shaded = (int64_t)((a << 24) | (argb & 0x00FFFFFFu));
        pam_value background = pd_value_integer(shaded);
        pd_scene_set_prop(ctx->scene, dots->items[index], PD_KEY_BACKGROUND_COLOR, &background);
    }
}

static void animate_button_spinner(controls *c, pd_ctx *ctx, pd_node_id id, float value, bool finished) {
    const spinner_state *button = pd_idmap_get(&c->button_spinners, id);
    if (!button || !button->spinning) {
        return;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    int64_t color =
        node ? pd_props_integer_or(pd_scene_node_props(node), PD_KEY_TEXT_COLOR, 0xFFFFFFFF) : 0xFFFFFFFF;
    shade_spinner_dots(ctx, &button->dots, color, value);
    if (finished) {
        spin_from_zero(ctx, id);
    }
}

/* Frame-clock sample of a switch position or a spinner angle. */
void pd_controls_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
    controls *c = (controls *)self;
    if (pd_idmap_contains(&c->button_spinners, id)) {
        animate_button_spinner(c, ctx, id, value, finished);
        return;
    }
    switch_state *sw = pd_idmap_get(&c->switches, id);
    if (sw) {
        sw->position = pd_clampf(value, 0.0f, 1.0f);
        paint_switch(c, ctx, id);
        return;
    }
    const spinner_state *spinner = pd_idmap_get(&c->spinners, id);
    if (!spinner || !spinner->spinning) {
        return;
    }
    /* Shade the native dots instead of transforming their container. GTK
     * embeds native children beneath this node; rotating that surface can
     * produce an invalid GSK node instead of the progress glyph. */
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    int64_t color = node ? pd_props_integer_or(pd_scene_node_props(node), PD_KEY_PROGRESS_COLOR, (int64_t)SPINNER_COLOR)
                         : (int64_t)SPINNER_COLOR;
    shade_spinner_dots(ctx, &spinner->dots, color, value);
    if (finished) {
        spin_from_zero(ctx, id);
    }
}

/* ---- tests ------------------------------------------------------------------------- */

const pd_id_vec *pd_controls_dots(const pd_controller *self, uint64_t id, bool button) {
    const controls *c = (const controls *)self;
    const spinner_state *s = pd_idmap_get(button ? &c->button_spinners : &c->spinners, id);
    return s ? &s->dots : NULL;
}

bool pd_controls_spinning(const pd_controller *self, uint64_t id, bool button) {
    const controls *c = (const controls *)self;
    const spinner_state *s = pd_idmap_get(button ? &c->button_spinners : &c->spinners, id);
    return s && s->spinning;
}

/* `TextEllipsizeMode::Marquee` (marquee.rs): a line that does not fit its box
 * slides from its start to its end and back, resting at each end.
 *
 * The text node stops painting its own text. Inside its padding sits a
 * clipping box with a copy as wide as the whole line, which the frame clock
 * moves. Nothing moves while the line rests, while it is off screen or
 * hidden, or under reduced motion (the line is then cut with an ellipsis,
 * like `Tail`). */
#include <math.h>
#include <stdlib.h>

#include "pd_chrome_controllers.h"
#include "pd_hash.h"
#include "pd_keys.h"
#include "pd_text.h"

/* How long the line rests at each end. */
#define REST_MS 1200
/* Logical units per second. */
#define SPEED 30.0f
/* How often a line that cannot be seen checks whether it can again. */
#define RECHECK_MS 1000

/* What makes the copy look like the text it stands for. */
static const uint16_t TEXT_KEYS[17] = {
    PD_KEY_TEXT,
    PD_KEY_TEXT_SPANS,
    PD_KEY_TEXT_SPAN_BOXES,
    PD_KEY_FONT_FAMILY,
    PD_KEY_FONT_FEATURE_SETTINGS,
    PD_KEY_FONT_SIZE,
    PD_KEY_FONT_STYLE,
    PD_KEY_FONT_WEIGHT,
    PD_KEY_LETTER_SPACING,
    PD_KEY_LINE_HEIGHT,
    PD_KEY_TEXT_TRANSFORM,
    PD_KEY_TEXT_COLOR,
    PD_KEY_TEXT_DECORATION,
    PD_KEY_TEXT_SHADOW_COLOR,
    PD_KEY_TEXT_SHADOW_OFFSET_X,
    PD_KEY_TEXT_SHADOW_OFFSET_Y,
    PD_KEY_TEXT_SHADOW_RADIUS,
};

typedef struct line {
    /* The clipping box and the sliding copy in it; none while the text fits. */
    bool has_copy;
    pd_node_id clip, copy;
    float distance; /* how far the copy travels */
    float offset;   /* 0 (the start shows) to `distance` (the end shows) */
    bool forward;   /* which way it goes next */
    bool dirty;
} line;

typedef struct marquees {
    pd_idmap lines; /* line */
    bool dirty;
} marquees;

static pd_owner owner_of(pd_node_id id) { return pd_owner_make(PD_OWNER_MARQUEE, id, 0); }
static pd_timer timer_of(pd_node_id id) { return pd_timer_make(PD_TIMER_MARQUEE, id); }

static void place(pd_ctx *ctx, pd_node_id copy, float offset) {
    pd_layer_override value = PD_LAYER_OVERRIDE_NONE;
    value.transform = pd_affine_translation(-offset, 0.0f);
    pd_scene_set_layer_override(ctx->scene, copy, PD_LAYER_SLOT_PRESENTER, value);
}

pd_controller *pd_marquees_new(const pd_controller_env *env) {
    (void)env;
    marquees *m = pd_xcalloc(1, sizeof *m);
    pd_idmap_init(&m->lines, sizeof(line));
    return (pd_controller *)m;
}

void pd_marquees_free(pd_controller *self) {
    marquees *m = (marquees *)self;
    pd_idmap_free(&m->lines);
    free(m);
}

/* The text paints itself again and nothing moves. */
static void still(marquees *m, pd_ctx *ctx, pd_node_id id) {
    pd_timers_cancel(ctx->timers, timer_of(id));
    float ignored;
    pd_animator_cancel(ctx->animator, owner_of(id), ctx->now_ms, &ignored);
    line *l = pd_idmap_get(&m->lines, id);
    if (!l) {
        return;
    }
    if (l->has_copy) {
        l->has_copy = false;
        pd_scene_remove_synthetic(ctx->scene, l->clip);
        pd_scene_set_text_painted(ctx->scene, id, true);
    }
}

void pd_marquees_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    marquees *m = (marquees *)self;
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (change->node_kind != PD_KIND_TEXT) {
            break;
        }
        /* fall through */
    case PD_CHANGE_UPDATED: {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        int64_t mode;
        bool wanted = node && node->kind == PD_KIND_TEXT && !pd_scene_node_is_synthetic(node) &&
                      pd_props_integer(pd_scene_node_props(node), PD_KEY_TEXT_ELLIPSIZE_MODE, &mode) &&
                      mode == PD_MARQUEE;
        if (wanted) {
            bool inserted;
            line *l = pd_idmap_entry(&m->lines, id, &inserted);
            l->dirty = true;
            m->dirty = true;
        } else if (pd_idmap_contains(&m->lines, id)) {
            still(m, ctx, id);
            pd_idmap_remove(&m->lines, id, NULL);
        }
        break;
    }
    case PD_CHANGE_FRAME: {
        line *l = pd_idmap_get(&m->lines, id);
        if (l) {
            l->dirty = true;
            m->dirty = true;
        }
        break;
    }
    case PD_CHANGE_REMOVED:
        if (pd_idmap_remove(&m->lines, id, NULL)) {
            pd_timers_cancel(ctx->timers, timer_of(id));
        }
        break;
    default:
        break;
    }
}

void pd_marquees_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
    marquees *m = (marquees *)self;
    if (!m->dirty) {
        return;
    }
    m->dirty = false;
    pd_node_id *ids = NULL;
    size_t count = 0, cap = 0;
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&m->lines, &position, &key, &value)) {
        if (((line *)value)->dirty) {
            PD_VEC_PUSH(ids, count, cap, key);
        }
    }
    for (size_t i = 0; i < count; i++) {
        pd_node_id id = ids[i];
        line *l = pd_idmap_get(&m->lines, id);
        if (l) {
            l->dirty = false;
        }
        /* Measured again from scratch: the text, its style or its box changed. */
        still(m, ctx, id);
        if (ctx->reduced_motion) {
            continue;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        pd_text_block block;
        if (!pd_scene_text_block(ctx->scene, id, &block)) {
            continue;
        }
        /* A marquee is one line; a paragraph that wraps has nothing to slide. */
        if (block.max_lines != 1) {
            pd_text_block_free(&block);
            continue;
        }
        pd_props props = pd_scene_node_props(node);
        pd_insets padding = pd_props_padding(props);
        const float *border = node->decoration.border.widths;
        pd_rect frame = node->frame;
        float left = padding.left + border[0], top = padding.top + border[1];
        float available = frame.width - left - padding.right - border[2];
        float height = frame.height - top - padding.bottom - border[3];
        if (available <= 0.0f || height <= 0.0f) {
            pd_text_block_free(&block);
            continue;
        }
        block.ellipsize = PD_ELLIPSIZE_CLIP;
        block.align = PD_ALIGN_START;
        pd_text_metrics metrics = {0};
        measure->measure(measure->context, &block, INFINITY, &metrics);
        pd_text_block_free(&block);
        float natural = ceilf(metrics.width);
        if (natural <= available + 0.5f) {
            continue;
        }

        pd_propmap copied = {0};
        for (size_t k = 0; k < 17; k++) {
            const pam_value *raw = pd_props_raw(props, TEXT_KEYS[k]);
            if (raw) {
                pd_propmap_insert(&copied, TEXT_KEYS[k], raw);
            }
        }
        pd_props_put_int(&copied, PD_KEY_NUMBER_OF_LINES, 1);
        pd_props_put_int(&copied, PD_KEY_TEXT_ELLIPSIZE_MODE, 4);
        pd_props_put_int(&copied, PD_KEY_TEXT_ALIGN, 1);
        /* The text node itself is what is pressed and read out. */
        pd_props_put_int(&copied, PD_KEY_POINTER_EVENTS, 2);
        pd_props_put_int(&copied, PD_KEY_ACCESSIBILITY_IMPORTANCE, 4);
        /* The line slides inside the padding, not under it. */
        pd_rect content = pd_rect_new(frame.x + left, frame.y + top, available, height);
        pd_propmap clipping = {0};
        pd_props_put_int(&clipping, PD_KEY_OVERFLOW, 2);
        pd_props_put_int(&clipping, PD_KEY_POINTER_EVENTS, 2);
        pd_node_id clip = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &clipping, content, 0, NULL);
        /* A little wider than measured, so that rounding never wraps it. */
        pd_node_id copy = pd_scene_add_synthetic(ctx->scene, clip, PD_KIND_TEXT, &copied,
                                                 pd_rect_new(content.x, content.y, natural + 1.0f, height), 0, NULL);
        pd_scene_set_text_painted(ctx->scene, id, false);
        place(ctx, copy, 0.0f);
        l = pd_idmap_get(&m->lines, id);
        if (l) {
            l->has_copy = true;
            l->clip = clip;
            l->copy = copy;
            l->distance = natural - available;
            l->offset = 0.0f;
            l->forward = true;
            l->dirty = false;
        }
        pd_timers_schedule(ctx->timers, timer_of(id), ctx->now_ms + REST_MS);
    }
    free(ids);
}

void pd_marquees_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id) {
    marquees *m = (marquees *)self;
    line *l = pd_idmap_get(&m->lines, id);
    if (!l || !l->has_copy) {
        return;
    }
    bool seen =
        pd_scene_is_effectively_visible(ctx->scene, id) && pd_scene_visible_fraction(ctx->scene, id, (pd_size){ctx->viewport.width, ctx->viewport.height}) > 0.0f;
    if (!seen) {
        /* Nothing runs for a line nobody sees. */
        pd_timers_schedule(ctx->timers, timer_of(id), ctx->now_ms + RECHECK_MS);
        return;
    }
    float target = l->forward ? l->distance : 0.0f;
    uint32_t duration = pd_f32_as_u32(roundf(fabsf(target - l->offset) / SPEED * 1000.0f));
    pd_animator_start(ctx->animator, owner_of(id), l->offset, target,
                      pd_curve_timing(duration > 1 ? duration : 1, pd_easing_simple(PD_EASING_LINEAR)), 0, ctx->now_ms);
}

static float clamp_distance(float value, float distance) {
    if (value < 0.0f) {
        value = 0.0f;
    }
    if (value > distance) {
        value = distance;
    }
    return value;
}

void pd_marquees_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
    marquees *m = (marquees *)self;
    line *l = pd_idmap_get(&m->lines, id);
    if (!l || !l->has_copy) {
        return;
    }
    pd_node_id copy = l->copy;
    /* The line moves a whole unit at a time: at this speed that is every
     * other frame, and the frames in between repaint nothing. */
    float offset = finished ? clamp_distance(value, l->distance) : roundf(clamp_distance(value, l->distance));
    bool moved = offset != l->offset;
    l->offset = offset;
    if (finished) {
        l->forward = !l->forward;
        pd_timers_schedule(ctx->timers, timer_of(id), ctx->now_ms + REST_MS);
    }
    if (moved) {
        place(ctx, copy, offset);
    }
}

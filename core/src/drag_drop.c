/* dragdrop.rs: text drags between elements and other applications. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ctl_util.h"
#include "pd_drag_drop.h"
#include "pd_keys.h"
#include "pd_module_support.h"
#include "pd_props.h"
#include "pd_scene.h"

typedef struct active_drag {
    pd_node_id source;
    pam_desktop_window_id window;
    int64_t kind;
    char *data;
    size_t data_len;
    char nonce[37];
} active_drag;

typedef struct drag_drop {
    /* A press on a draggable node that may still become a drag. */
    bool has_candidate;
    pd_node_id candidate;
    pd_point candidate_start;
    bool has_active;
    active_drag active;
    bool has_hovered;
    pd_node_id hovered;
    bool has_position;
    pd_point position;
} drag_drop;

static void active_clear(drag_drop *d) {
    if (d->has_active) {
        free(d->active.data);
    }
    memset(&d->active, 0, sizeof d->active);
    d->has_active = false;
}

/* `ActiveDrag::payload` */
static pdx_bytes active_payload(const active_drag *active) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_integer(&map, "type", active->kind);
    pd_wiremap_insert_text(&map, "data", pd_str_make(active->data, active->data_len));
    return pdx_encode(&map);
}

static void emit_if_payload(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t kind, const active_drag *active) {
    pdx_bytes payload = active_payload(active);
    pd_ctx_emit_if(ctx, node, marker, kind, payload.ptr, payload.len);
    pdx_bytes_free(&payload);
}

static pd_point point_of(pam_desktop_point p) {
    pd_point out = {p.x, p.y};
    return out;
}

static bool accepts_drop(const pd_scene_node *node, bool typed, int64_t kind) {
    pd_props props = pd_scene_node_props(node);
    return pd_props_flag_or(props, PD_KEY_DROP_ENABLED, false) && pd_props_flag_or(props, PD_KEY_ENABLED, true) &&
           (!typed || pd_props_integer_or(props, PD_KEY_DROP_TYPE, 0) == kind);
}

/* `nearest`: the nearest node at or above `id` that accepts the drop. */
static bool nearest(const pd_scene *scene, pd_node_id id, bool typed, int64_t kind, pd_node_id *out) {
    pd_node_id current = id;
    for (;;) {
        const pd_scene_node *node = pd_scene_node_get(scene, current);
        if (!node) {
            return false;
        }
        if (accepts_drop(node, typed, kind)) {
            *out = current;
            return true;
        }
        if (node->parent == 0) {
            return false;
        }
        current = node->parent;
    }
}

static void cancel_timer(pd_ctx *ctx) { pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_DRAG_SCROLL, 0)); }

static void schedule_timer(pd_ctx *ctx) {
    pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_DRAG_SCROLL, 0), ctx->now_ms + 40);
}

pd_controller *pd_drag_drop_new(const pd_controller_env *env) {
    (void)env;
    return (pd_controller *)pd_xcalloc(1, sizeof(drag_drop));
}

void pd_drag_drop_free(pd_controller *self) {
    drag_drop *d = (drag_drop *)self;
    if (!d) {
        return;
    }
    active_clear(d);
    free(d);
}

void pd_drag_drop_reset(pd_controller *self) {
    drag_drop *d = (drag_drop *)self;
    active_clear(d);
    memset(d, 0, sizeof *d);
}

bool pd_drag_drop_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    drag_drop *d = (drag_drop *)self;
    pd_point position = point_of(pointer->position);
    switch (pointer->phase) {
    case PAM_DESKTOP_POINTER_DOWN: {
        if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY) {
            return false;
        }
        d->has_candidate = false;
        pd_node_id hit;
        if (!pd_scene_hit_test(ctx->scene, position, &hit)) {
            return false;
        }
        pd_node_id current = hit;
        for (;;) {
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
            if (!node) {
                break;
            }
            pd_props props = pd_scene_node_props(node);
            if (pd_props_flag_or(props, PD_KEY_DRAGGABLE, false) && pd_props_flag_or(props, PD_KEY_ENABLED, true)) {
                d->has_candidate = true;
                d->candidate = current;
                d->candidate_start = position;
                break;
            }
            /* A pressable inside a drag source (a clickable card) drags it
             * once the pointer travels; a click stays a press. Text fields
             * keep their selection. */
            if (node->view_class == PAM_DESKTOP_VIEW_INPUT || node->view_class == PAM_DESKTOP_VIEW_TEXT_AREA ||
                node->parent == 0) {
                break;
            }
            current = node->parent;
        }
        return false;
    }
    case PAM_DESKTOP_POINTER_MOVE: {
        if (!d->has_candidate) {
            return false;
        }
        pd_node_id id = d->candidate;
        pd_point start = d->candidate_start;
        if (hypotf(position.x - start.x, position.y - start.y) < PD_DRAG_THRESHOLD) {
            return false;
        }
        d->has_candidate = false;
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            return false;
        }
        pd_props props = pd_scene_node_props(node);
        pd_str text;
        if (!pd_props_text(props, PD_KEY_DRAG_DATA, &text)) {
            text = pd_str_make("", 0);
        }
        if (text.len > 65536) {
            return false;
        }
        int64_t kind = pd_props_integer_or(props, PD_KEY_DRAG_TYPE, 0);
        char *drag_text;
        size_t drag_len;
        if (kind > 0) {
            if (kind > 65535 || text.len > 512) {
                return false;
            }
            active_clear(d);
            d->has_active = true;
            d->active.source = id;
            d->active.window = pointer->window;
            d->active.kind = kind;
            d->active.data = pd_xstrndup(text.ptr, text.len);
            d->active.data_len = text.len;
            pd_uuid(d->active.nonce);
            emit_if_payload(ctx, id, PD_KEY_ON_DRAG_START, PD_EVENT_DRAG_START, &d->active);
            drag_len = strlen(d->active.nonce);
            drag_text = pd_xstrndup(d->active.nonce, drag_len);
        } else {
            drag_text = pd_xstrndup(text.ptr, text.len);
            drag_len = text.len;
            active_clear(d);
            pd_ctx_emit_if(ctx, id, PD_KEY_ON_DRAG_START, PD_EVENT_DRAG_START, NULL, 0);
        }
        pd_host_command command;
        memset(&command, 0, sizeof command);
        command.kind = PD_COMMAND_BEGIN_TEXT_DRAG;
        command.window = pointer->window;
        command.has_id = true;
        command.id = id;
        command.text = drag_text;
        command.text_len = drag_len;
        pd_ctx_push_command(ctx, &command);
        return true;
    }
    case PAM_DESKTOP_POINTER_UP:
    case PAM_DESKTOP_POINTER_CANCEL:
        d->has_candidate = false;
        return false;
    default:
        return false;
    }
}

void pd_drag_drop_on_text_dropped(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window,
                                  pam_desktop_point position, pam_desktop_str text) {
    drag_drop *d = (drag_drop *)self;
    if (text.len > 65536) {
        return;
    }
    pd_node_id hit, target;
    if (!pd_scene_hit_test(ctx->scene, point_of(position), &hit) || !nearest(ctx->scene, hit, false, 0, &target)) {
        return;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, target);
    int64_t kind = node ? pd_props_integer_or(pd_scene_node_props(node), PD_KEY_DROP_TYPE, 0) : 0;
    if (kind > 0) {
        const active_drag *active = &d->active;
        if (d->has_active && active->kind == kind && active->window == window &&
            strlen(active->nonce) == text.len && memcmp(active->nonce, text.ptr, text.len) == 0 &&
            pd_scene_is_effectively_visible(ctx->scene, active->source)) {
            emit_if_payload(ctx, target, PD_KEY_ON_DROP, PD_EVENT_DROP, active);
        }
        return;
    }
    /* An opaque internal drag must never leak its token to an untyped target. */
    if (d->has_active) {
        return;
    }
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "data", pd_str_make(text.ptr, text.len));
    pdx_emit_map_if(ctx, target, PD_KEY_ON_DROP, PD_EVENT_DROP, &map);
}

static void on_motion(drag_drop *d, pd_ctx *ctx, pam_desktop_window_id window, bool has_position, pd_point position) {
    d->has_position = has_position;
    d->position = position;
    cancel_timer(ctx);
    if (!d->has_active) {
        return;
    }
    /* `self.active.clone()`: the copy outlives the hover changes below. */
    active_drag active = d->active;
    if (has_position && active.window == window) {
        schedule_timer(ctx);
    }
    bool has_target = false;
    pd_node_id target = 0;
    if (active.window == window && pd_scene_is_effectively_visible(ctx->scene, active.source) && has_position) {
        pd_node_id hit;
        if (pd_scene_hit_test(ctx->scene, position, &hit)) {
            has_target = nearest(ctx->scene, hit, true, active.kind, &target);
        }
    }
    if (has_target == d->has_hovered && (!has_target || target == d->hovered)) {
        return;
    }
    if (d->has_hovered) {
        d->has_hovered = false;
        emit_if_payload(ctx, d->hovered, PD_KEY_ON_DRAG_LEAVE, PD_EVENT_DRAG_LEAVE, &active);
    }
    d->has_hovered = has_target;
    d->hovered = target;
    if (has_target) {
        emit_if_payload(ctx, target, PD_KEY_ON_DRAG_ENTER, PD_EVENT_DRAG_ENTER, &active);
    }
}

void pd_drag_drop_on_motion(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window, bool has_position,
                            pam_desktop_point position) {
    on_motion((drag_drop *)self, ctx, window, has_position, has_position ? point_of(position) : PD_POINT_ZERO);
}

void pd_drag_drop_cancel(pd_controller *self, pd_ctx *ctx) {
    drag_drop *d = (drag_drop *)self;
    d->has_candidate = false;
    if (d->has_active) {
        pd_drag_drop_on_drag_finished(self, ctx, d->active.source);
    } else {
        cancel_timer(ctx);
    }
}

void pd_drag_drop_scrolled(pd_controller *self, pd_ctx *ctx) {
    drag_drop *d = (drag_drop *)self;
    if (d->has_active) {
        on_motion(d, ctx, d->active.window, d->has_position, d->position);
    }
}

bool pd_drag_drop_window(const pd_controller *self, pam_desktop_window_id *window) {
    const drag_drop *d = (const drag_drop *)self;
    if (!d->has_active) {
        return false;
    }
    *window = d->active.window;
    return true;
}

void pd_drag_drop_scroll_tick(pd_controller *self, pd_ctx *ctx, pd_scrolling *scrolling) {
    drag_drop *d = (drag_drop *)self;
    if (!d->has_active || !d->has_position) {
        return;
    }
    pd_point position = d->position;
    if (!pd_scene_is_effectively_visible(ctx->scene, d->active.source)) {
        return;
    }
    pd_node_id current = 0;
    if (!pd_scene_hit_test(ctx->scene, position, &current)) {
        current = 0;
    }
    pd_point delta = PD_POINT_ZERO;
    const pd_scene_node *node;
    while ((node = pd_scene_node_get(ctx->scene, current)) != NULL) {
        pd_props props = pd_scene_node_props(node);
        if (node->view_class == PAM_DESKTOP_VIEW_SCROLL && pd_props_flag_or(props, PD_KEY_SCROLL_ENABLED, true)) {
            pd_point origin = pd_scene_window_origin(ctx->scene, current);
            bool horizontal = pd_props_flag_or(props, PD_KEY_SCROLL_HORIZONTAL, false) ||
                              pd_props_flag_or(props, PD_KEY_LIST_HORIZONTAL, false);
            float point = horizontal ? position.x : position.y;
            float start = horizontal ? origin.x : origin.y;
            float size = horizontal ? node->frame.width : node->frame.height;
            float edge = pd_minf(32.0f, size / 4.0f);
            float amount = point < start + edge ? -12.0f : point > start + size - edge ? 12.0f : 0.0f;
            if (horizontal && delta.x == 0.0f) {
                delta.x = amount;
            } else if (!horizontal && delta.y == 0.0f) {
                delta.y = amount;
            }
        }
        current = node->parent;
    }
    if ((delta.x != 0.0f || delta.y != 0.0f) && pd_scrolling_on_wheel(scrolling, ctx, position, delta)) {
        schedule_timer(ctx);
    }
}

void pd_drag_drop_on_drag_finished(pd_controller *self, pd_ctx *ctx, uint64_t source) {
    drag_drop *d = (drag_drop *)self;
    d->has_position = false;
    d->position = PD_POINT_ZERO;
    cancel_timer(ctx);
    if (d->has_active) {
        if (d->has_hovered) {
            d->has_hovered = false;
            emit_if_payload(ctx, d->hovered, PD_KEY_ON_DRAG_LEAVE, PD_EVENT_DRAG_LEAVE, &d->active);
        }
        active_clear(d);
    }
    pd_ctx_emit_if(ctx, source, PD_KEY_ON_DRAG_END, PD_EVENT_DRAG_END, NULL, 0);
}

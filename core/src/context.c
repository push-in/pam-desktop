/* The controller context, host commands and timers (context.rs, the
 * `Timers` of animator.rs). */
#include "pd_context.h"

#include <stdlib.h>

#include "pd_scene.h"

/* ---- timers ---------------------------------------------------------------------------- */

void pd_timers_free(pd_timers *timers) {
    free(timers->at);
    free(timers->timers);
    memset(timers, 0, sizeof *timers);
}

bool pd_timers_cancel(pd_timers *timers, pd_timer timer) {
    size_t kept = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (!pd_timer_eq(timers->timers[i], timer)) {
            timers->timers[kept] = timers->timers[i];
            timers->at[kept] = timers->at[i];
            kept++;
        }
    }
    bool cancelled = kept != timers->len;
    timers->len = kept;
    return cancelled;
}

void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms) {
    pd_timers_cancel(timers, timer);
    if (timers->len == timers->cap) {
        timers->cap = timers->cap ? timers->cap * 2 : 8;
        timers->at = pd_xrealloc(timers->at, sizeof *timers->at * timers->cap);
        timers->timers = pd_xrealloc(timers->timers, sizeof *timers->timers * timers->cap);
    }
    timers->at[timers->len] = at_ms;
    timers->timers[timers->len] = timer;
    timers->len++;
}

bool pd_timers_is_pending(const pd_timers *timers, pd_timer timer) {
    for (size_t i = 0; i < timers->len; i++) {
        if (pd_timer_eq(timers->timers[i], timer)) {
            return true;
        }
    }
    return false;
}

pd_timer *pd_timers_take_due(pd_timers *timers, uint64_t now_ms, size_t *count) {
    pd_timer *due = NULL;
    uint64_t *due_at = NULL;
    size_t n = 0, kept = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (timers->at[i] <= now_ms) {
            due = pd_xrealloc(due, sizeof *due * (n + 1));
            due_at = pd_xrealloc(due_at, sizeof *due_at * (n + 1));
            due[n] = timers->timers[i];
            due_at[n] = timers->at[i];
            n++;
        } else {
            timers->timers[kept] = timers->timers[i];
            timers->at[kept] = timers->at[i];
            kept++;
        }
    }
    timers->len = kept;
    /* `sort_by_key` is stable: insertion sort keeps equal deadlines in order. */
    for (size_t i = 1; i < n; i++) {
        pd_timer timer = due[i];
        uint64_t at = due_at[i];
        size_t j = i;
        while (j > 0 && due_at[j - 1] > at) {
            due[j] = due[j - 1];
            due_at[j] = due_at[j - 1];
            j--;
        }
        due[j] = timer;
        due_at[j] = at;
    }
    free(due_at);
    *count = n;
    return due;
}

bool pd_timers_next_deadline(const pd_timers *timers, uint64_t *out) {
    if (timers->len == 0) {
        return false;
    }
    uint64_t earliest = timers->at[0];
    for (size_t i = 1; i < timers->len; i++) {
        if (timers->at[i] < earliest) {
            earliest = timers->at[i];
        }
    }
    *out = earliest;
    return true;
}

/* ---- events ------------------------------------------------------------------------------ */

void pd_out_events_push(pd_out_events *events, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len) {
    pd_out_event event = {node, kind, pd_xmalloc(len ? len : 1), len};
    if (len) {
        memcpy(event.payload, payload, len);
    }
    PD_VEC_PUSH(events->items, events->len, events->cap, event);
}

void pd_out_events_clear(pd_out_events *events) {
    for (size_t i = 0; i < events->len; i++) {
        free(events->items[i].payload);
    }
    events->len = 0;
}

void pd_out_events_free(pd_out_events *events) {
    pd_out_events_clear(events);
    free(events->items);
    memset(events, 0, sizeof *events);
}

void pd_ctx_emit(pd_ctx *ctx, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len) {
    pd_out_events_push(ctx->events, node, kind, payload, len);
}

bool pd_ctx_emit_if(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, const uint8_t *payload, size_t len) {
    const pd_scene_node *found = pd_scene_node_get(ctx->scene, node);
    bool handled = found && pd_scene_node_handles(found, marker);
    if (handled) {
        pd_ctx_emit(ctx, node, kind, payload, len);
    }
    return handled;
}

void pd_ctx_emit_owned(pd_ctx *ctx, uint64_t node, uint16_t kind, uint8_t *payload, size_t len) {
    if (!payload) {
        payload = pd_xmalloc(1);
    }
    pd_out_event event = {node, kind, payload, len};
    PD_VEC_PUSH(ctx->events->items, ctx->events->len, ctx->events->cap, event);
}

bool pd_ctx_emit_if_owned(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, uint8_t *payload, size_t len) {
    const pd_scene_node *found = pd_scene_node_get(ctx->scene, node);
    bool handled = found && pd_scene_node_handles(found, marker);
    if (handled) {
        pd_ctx_emit_owned(ctx, node, kind, payload, len);
    } else {
        free(payload);
    }
    return handled;
}

void pd_ctx_push_command(pd_ctx *ctx, const pd_host_command *command) {
    pd_host_commands_push(ctx->commands, command);
}

/* ---- host commands ------------------------------------------------------------------------ */

void pd_host_commands_push(pd_host_commands *commands, const pd_host_command *command) {
    PD_VEC_PUSH(commands->items, commands->len, commands->cap, *command);
}

void pd_host_command_free(pd_host_command *command) {
    free(command->text);
    if (command->payload && command->free_payload) {
        command->free_payload(command->payload);
    }
    memset(command, 0, sizeof *command);
}

void pd_host_commands_clear(pd_host_commands *commands) {
    for (size_t i = 0; i < commands->len; i++) {
        pd_host_command_free(&commands->items[i]);
    }
    commands->len = 0;
}

void pd_host_commands_free(pd_host_commands *commands) {
    pd_host_commands_clear(commands);
    free(commands->items);
    memset(commands, 0, sizeof *commands);
}

void pd_host_command_apply(pam_desktop_backend *backend, const pd_host_command *c) {
    const pam_desktop_backend_vtable *v = backend->vtable;
    void *self = backend->self;
    pam_desktop_str text = {c->text ? c->text : "", c->text ? c->text_len : 0};
    switch (c->kind) {
    case PD_COMMAND_FOCUS:
        v->focus(self, c->has_id, c->id);
        return;
    case PD_COMMAND_SCROLL_TO:
        if (v->scroll_to) {
            v->scroll_to(self, c->id, c->point, c->flag);
        }
        return;
    case PD_COMMAND_INPUT_TEXT:
        v->set_input_text(self, c->id, text, c->has_range, c->start, c->end);
        return;
    case PD_COMMAND_INPUT_SELECTION:
        v->set_input_selection(self, c->id, c->start, c->end);
        return;
    case PD_COMMAND_BEGIN_WINDOW_DRAG:
        v->begin_window_drag(self, PAM_DESKTOP_MAIN_WINDOW);
        return;
    case PD_COMMAND_RELEASE_IMAGE:
        v->release_image(self, c->id);
        return;
    case PD_COMMAND_SET_TEXT_SELECTION:
        if (v->set_text_selection) {
            v->set_text_selection(self, c->id, c->has_range, c->start, c->end);
        }
        return;
    case PD_COMMAND_BEGIN_TEXT_DRAG:
        if (v->begin_text_drag) {
            v->begin_text_drag(self, c->window, c->id, text);
        }
        return;
    case PD_COMMAND_SET_WINDOW_ROOT:
        v->set_window_root(self, c->window, c->has_id, c->id);
        return;
    case PD_COMMAND_CLOSE_WINDOW:
        v->close_window(self, c->window);
        return;
    case PD_COMMAND_INPUT_CONFIG:
    case PD_COMMAND_LOAD_IMAGE:
    case PD_COMMAND_SET_IMAGE:
    case PD_COMMAND_SET_DRAWING:
    case PD_COMMAND_SET_MEDIA:
    case PD_COMMAND_OPEN_WINDOW:
    case PD_COMMAND_SET_WEB_VIEW:
        if (c->apply) {
            c->apply(backend, c);
        }
        return;
    }
}

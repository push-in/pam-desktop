/* ASSUMED: context.rs `Ctx`/`OutEvent`/`HostCommand` (stage 5b) and
 * animator.rs `Timers` (stage 5d), as the stage 5e controllers use them.
 * See pd_ctx_assumed.h; to reconcile at merge time. */
#include "pd_ctx_assumed.h"

#include <stdlib.h>

/* ---- events ----------------------------------------------------------------- */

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

/* ---- commands --------------------------------------------------------------- */

void pd_host_command_free(pd_host_command *command) {
    if (command->kind == PD_HOST_INPUT_CONFIG) {
        pd_input_config_free(&command->config);
    }
    pd_string_free(&command->text);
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

/* ---- timers ----------------------------------------------------------------- */

static bool timer_eq(pd_timer a, pd_timer b) { return a.kind == b.kind && a.node == b.node; }

void pd_timers_free(pd_timers *timers) {
    free(timers->pending);
    memset(timers, 0, sizeof *timers);
}

bool pd_timers_cancel(pd_timers *timers, pd_timer timer) {
    size_t kept = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (!timer_eq(timers->pending[i].timer, timer)) {
            timers->pending[kept++] = timers->pending[i];
        }
    }
    bool removed = kept != timers->len;
    timers->len = kept;
    return removed;
}

void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms) {
    pd_timers_cancel(timers, timer);
    pd_timer_entry entry = {at_ms, timer};
    PD_VEC_PUSH(timers->pending, timers->len, timers->cap, entry);
}

bool pd_timers_is_pending(const pd_timers *timers, pd_timer timer) {
    for (size_t i = 0; i < timers->len; i++) {
        if (timer_eq(timers->pending[i].timer, timer)) {
            return true;
        }
    }
    return false;
}

pd_timer *pd_timers_take_due(pd_timers *timers, uint64_t now_ms, size_t *count) {
    pd_timer_entry *due = pd_xmalloc(sizeof(pd_timer_entry) * (timers->len + 1));
    size_t n = 0, kept = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (timers->pending[i].at_ms <= now_ms) {
            due[n++] = timers->pending[i];
        } else {
            timers->pending[kept++] = timers->pending[i];
        }
    }
    timers->len = kept;
    /* `sort_by_key` is stable: insertion sort. */
    for (size_t i = 1; i < n; i++) {
        pd_timer_entry entry = due[i];
        size_t j = i;
        while (j > 0 && due[j - 1].at_ms > entry.at_ms) {
            due[j] = due[j - 1];
            j--;
        }
        due[j] = entry;
    }
    pd_timer *out = pd_xmalloc(sizeof(pd_timer) * (n + 1));
    for (size_t i = 0; i < n; i++) {
        out[i] = due[i].timer;
    }
    free(due);
    *count = n;
    return out;
}

bool pd_timers_next_deadline(const pd_timers *timers, uint64_t *out) {
    if (timers->len == 0) {
        return false;
    }
    uint64_t earliest = timers->pending[0].at_ms;
    for (size_t i = 1; i < timers->len; i++) {
        if (timers->pending[i].at_ms < earliest) {
            earliest = timers->pending[i].at_ms;
        }
    }
    *out = earliest;
    return true;
}

/* ---- Ctx -------------------------------------------------------------------- */

void pd_ctx_emit(pd_ctx *ctx, pd_node_id node, uint16_t kind, uint8_t *payload, size_t length) {
    pd_out_event event = {node, kind, payload, length};
    PD_VEC_PUSH(ctx->events->items, ctx->events->len, ctx->events->cap, event);
}

bool pd_ctx_emit_if(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t kind, uint8_t *payload,
                    size_t length) {
    const pd_scene_node *found = pd_scene_node_get(ctx->scene, node);
    bool handled = found && pd_scene_node_handles(found, marker);
    if (handled) {
        pd_ctx_emit(ctx, node, kind, payload, length);
    } else {
        free(payload);
    }
    return handled;
}

void pd_ctx_push_command(pd_ctx *ctx, pd_host_command command) {
    PD_VEC_PUSH(ctx->commands->items, ctx->commands->len, ctx->commands->cap, command);
}

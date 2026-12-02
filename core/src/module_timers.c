/* `timers`: one-shot delays (modules/timers.rs). Intervals are re-armed by
 * PHP after every tick. One thread, started with the first call, answers
 * every delay when its deadline passes. */
#include <stdio.h>
#include <stdlib.h>

#include "pd_core_modules.h"
#include "pd_thread.h"

#define MAX_DELAY_MS 86400000

typedef struct deadline {
    uint64_t at_ns;
    uint64_t sequence;
} deadline;

typedef struct pending {
    uint64_t sequence;
    pd_reply reply;
    bool has_timer;
    int64_t timer; /* the PHP timer id, when the delay belongs to one */
} pending;

typedef struct armed {
    int64_t timer;
    uint64_t sequence;
} armed;

typedef struct timers_state {
    pd_mutex lock;
    pd_cond wake;
    deadline *queue; /* min-heap: earliest deadline, then lowest sequence */
    size_t queue_len, queue_cap;
    pending *pending;
    size_t pending_len, pending_cap;
    armed *by_timer;
    size_t by_timer_len, by_timer_cap;
    uint64_t next;
    bool closed;
    size_t references;
} timers_state;

typedef struct timers_module {
    pd_host_module base;
    timers_state *state;
    bool started;
} timers_module;

static bool earlier(const deadline *a, const deadline *b) {
    return a->at_ns != b->at_ns ? a->at_ns < b->at_ns : a->sequence < b->sequence;
}

static void queue_push(timers_state *s, deadline item) {
    PD_VEC_PUSH(s->queue, s->queue_len, s->queue_cap, item);
    size_t at = s->queue_len - 1;
    while (at > 0) {
        size_t parent = (at - 1) / 2;
        if (!earlier(&s->queue[at], &s->queue[parent])) {
            break;
        }
        deadline swap = s->queue[at];
        s->queue[at] = s->queue[parent];
        s->queue[parent] = swap;
        at = parent;
    }
}

static void queue_pop(timers_state *s) {
    s->queue[0] = s->queue[--s->queue_len];
    size_t at = 0;
    for (;;) {
        size_t left = at * 2 + 1, right = left + 1, best = at;
        if (left < s->queue_len && earlier(&s->queue[left], &s->queue[best])) {
            best = left;
        }
        if (right < s->queue_len && earlier(&s->queue[right], &s->queue[best])) {
            best = right;
        }
        if (best == at) {
            break;
        }
        deadline swap = s->queue[at];
        s->queue[at] = s->queue[best];
        s->queue[best] = swap;
        at = best;
    }
}

/* `pending.remove(&sequence)` */
static bool take_pending(timers_state *s, uint64_t sequence, pending *out) {
    for (size_t i = 0; i < s->pending_len; i++) {
        if (s->pending[i].sequence == sequence) {
            *out = s->pending[i];
            s->pending[i] = s->pending[--s->pending_len];
            return true;
        }
    }
    return false;
}

static armed *find_armed(timers_state *s, int64_t timer) {
    for (size_t i = 0; i < s->by_timer_len; i++) {
        if (s->by_timer[i].timer == timer) {
            return &s->by_timer[i];
        }
    }
    return NULL;
}

static void remove_armed(timers_state *s, armed *item) { *item = s->by_timer[--s->by_timer_len]; }

static void clear_state(timers_state *s, pd_reply **dropped, size_t *count) {
    *dropped = pd_xmalloc(sizeof(pd_reply) * (s->pending_len ? s->pending_len : 1));
    for (size_t i = 0; i < s->pending_len; i++) {
        (*dropped)[i] = s->pending[i].reply;
    }
    *count = s->pending_len;
    s->queue_len = 0;
    s->pending_len = 0;
    s->by_timer_len = 0;
}

static void state_release(timers_state *s) {
    pd_mutex_lock(&s->lock);
    bool last = --s->references == 0;
    pd_mutex_unlock(&s->lock);
    if (!last) {
        return;
    }
    for (size_t i = 0; i < s->pending_len; i++) {
        pd_reply_drop(s->pending[i].reply);
    }
    free(s->queue);
    free(s->pending);
    free(s->by_timer);
    pd_cond_destroy(&s->wake);
    pd_mutex_destroy(&s->lock);
    free(s);
}

static void run(void *argument) {
    timers_state *s = argument;
    pd_mutex_lock(&s->lock);
    for (;;) {
        if (s->closed) {
            break;
        }
        uint64_t now = pd_monotonic_ns();
        /* Deliver everything that is due, in deadline order. */
        pd_reply *due = NULL;
        size_t due_len = 0, due_cap = 0;
        while (s->queue_len > 0 && s->queue[0].at_ns <= now) {
            uint64_t sequence = s->queue[0].sequence;
            queue_pop(s);
            pending item;
            if (take_pending(s, sequence, &item)) {
                if (item.has_timer) {
                    armed *current = find_armed(s, item.timer);
                    if (current && current->sequence == sequence) {
                        remove_armed(s, current);
                    }
                }
                PD_VEC_PUSH(due, due_len, due_cap, item.reply);
            }
        }
        if (due_len > 0) {
            pd_mutex_unlock(&s->lock);
            for (size_t i = 0; i < due_len; i++) {
                pd_reply_done(due[i]);
            }
            free(due);
            pd_mutex_lock(&s->lock);
            continue;
        }
        free(due);
        if (s->queue_len > 0) {
            uint64_t at = s->queue[0].at_ns;
            uint64_t current = pd_monotonic_ns();
            uint64_t wait_ns = at > current ? at - current : 0;
            pd_cond_wait_ms(&s->wake, &s->lock, (wait_ns + 999999) / 1000000);
        } else {
            pd_cond_wait(&s->wake, &s->lock);
        }
    }
    pd_mutex_unlock(&s->lock);
    state_release(s);
}

static void start(timers_module *module) {
    if (module->started) {
        return;
    }
    module->started = true;
    timers_state *s = module->state;
    pd_mutex_lock(&s->lock);
    s->references++;
    pd_mutex_unlock(&s->lock);
    if (!pd_thread_spawn("pam-timers", run, s)) {
        module->started = false;
        pd_mutex_lock(&s->lock);
        s->references--;
        pd_mutex_unlock(&s->lock);
    }
}

static void timers_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    timers_module *module = (timers_module *)self;
    timers_state *s = module->state;
    pd_wiremap request;
    const char *error = NULL;
    if (!pd_request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    start(module);
    if (pd_str_eq_c(method, "after")) {
        int64_t delay = 0;
        pd_wiremap_integer(&request, "milliseconds", &delay);
        delay = delay < 0 ? 0 : delay > MAX_DELAY_MS ? MAX_DELAY_MS : delay;
        int64_t timer = 0;
        bool has_timer = pd_wiremap_integer(&request, "timer", &timer);
        pd_mutex_lock(&s->lock);
        s->next++;
        uint64_t sequence = s->next;
        if (has_timer) {
            /* Re-arming a timer replaces its pending delay without answering it. */
            armed *previous = find_armed(s, timer);
            if (previous) {
                pending replaced;
                if (take_pending(s, previous->sequence, &replaced)) {
                    pd_reply_drop(replaced.reply);
                }
                previous->sequence = sequence;
            } else {
                armed item = {timer, sequence};
                PD_VEC_PUSH(s->by_timer, s->by_timer_len, s->by_timer_cap, item);
            }
        }
        pending item = {sequence, reply, has_timer, timer};
        PD_VEC_PUSH(s->pending, s->pending_len, s->pending_cap, item);
        deadline at = {pd_monotonic_ns() + (uint64_t)delay * 1000000u, sequence};
        queue_push(s, at);
        pd_mutex_unlock(&s->lock);
        pd_cond_signal(&s->wake);
    } else if (pd_str_eq_c(method, "cancel")) {
        int64_t timer;
        if (!pd_wiremap_integer(&request, "timer", &timer)) {
            pd_reply_failure(reply, "Timer id is required");
        } else {
            pd_mutex_lock(&s->lock);
            armed *current = find_armed(s, timer);
            pending cancelled;
            bool found = false;
            if (current) {
                uint64_t sequence = current->sequence;
                remove_armed(s, current);
                found = take_pending(s, sequence, &cancelled);
            }
            pd_mutex_unlock(&s->lock);
            if (found) {
                pd_reply_failure(cancelled.reply, "Timer cancelled");
            }
            pd_reply_done(reply);
        }
    } else {
        pd_string message = {0};
        pd_string_push(&message, "Unknown timers method ", 22);
        pd_string_push_str(&message, method);
        char *text = pd_string_finish(&message);
        pd_reply_failure(reply, text);
        free(text);
    }
    pd_wiremap_free(&request);
}

static void timers_reset(pd_host_module *self) {
    timers_state *s = ((timers_module *)self)->state;
    /* Delays of the previous worker are dropped without an answer. */
    pd_mutex_lock(&s->lock);
    pd_reply *dropped;
    size_t count;
    clear_state(s, &dropped, &count);
    pd_mutex_unlock(&s->lock);
    for (size_t i = 0; i < count; i++) {
        pd_reply_drop(dropped[i]);
    }
    free(dropped);
}

static void timers_free(pd_host_module *self) {
    timers_module *module = (timers_module *)self;
    timers_state *s = module->state;
    pd_mutex_lock(&s->lock);
    s->closed = true;
    pd_mutex_unlock(&s->lock);
    pd_cond_signal(&s->wake);
    state_release(s);
    free(module);
}

pd_host_module *pd_timers_module_new(void) {
    timers_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = timers_call;
    module->base.reset = timers_reset;
    module->base.free = timers_free;
    module->state = pd_xcalloc(1, sizeof *module->state);
    pd_mutex_init(&module->state->lock);
    pd_cond_init(&module->state->wake);
    module->state->references = 1;
    return &module->base;
}

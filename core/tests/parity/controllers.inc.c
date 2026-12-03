/* Stage 5d sessions: interaction, gestures, scrolling, motion and the
 * animator driven like runtime.rs routes them, over one scene. Included by
 * driver.c (it uses its writers, tokenizer, query and read_mutation);
 * mirrors recorder/src/controllers.rs line for line. */
#include "pd_gestures.h"
#include "pd_interaction.h"
#include "pd_motion.h"
#include "pd_scrolling.h"

typedef struct session {
    pd_scene scene;
    pd_animator animator;
    pd_timers timers;
    pd_out_events events;
    pd_host_commands commands;
    uint64_t now;
    pam_desktop_size viewport;
    bool reduced;
    pd_interaction *interaction;
    pd_gestures *gestures;
    pd_scrolling *scrolling;
    pd_motion *motion;
} session;

static pd_ctx s_ctx(session *s) {
    pd_ctx ctx;
    ctx.scene = &s->scene;
    ctx.animator = &s->animator;
    ctx.timers = &s->timers;
    ctx.events = &s->events;
    ctx.commands = &s->commands;
    ctx.now_ms = s->now;
    ctx.viewport = s->viewport;
    ctx.reduced_motion = s->reduced;
    return ctx;
}

/* Two floats in order (argument evaluation order is unspecified in C). */
static pd_point t_point(tok *t) {
    float px = t_f32(t);
    float py = t_f32(t);
    return pd_point_new(px, py);
}

static void w_opt_action(bool has, const pd_action *a) {
    if (!has) {
        w_none();
        return;
    }
    w_u((uint64_t)a->kind);
    switch (a->kind) {
    case PD_ACTION_TAB_SELECT:
        w_u(a->node);
        w_u(a->index);
        break;
    case PD_ACTION_CHROME:
        w_u(a->command);
        break;
    default:
        w_u(a->node);
        break;
    }
}

static void w_owner(pd_owner owner) {
    w_u((uint64_t)owner.kind);
    w_u(owner.node);
    w_u(owner.detail);
}

static void w_timer(pd_timer timer) {
    w_u((uint64_t)timer.kind);
    w_u(timer.node);
}

static void w_ou(bool has, uint64_t value) {
    if (has) {
        w_u(value);
    } else {
        w_none();
    }
}

static pam_desktop_modifiers t_modifiers(tok *t) {
    pam_desktop_modifiers m;
    m.shift = t_u64(t) == 1;
    m.control = t_u64(t) == 1;
    m.alt = t_u64(t) == 1;
    m.meta = t_u64(t) == 1;
    return m;
}

static pam_desktop_gesture_phase gesture_phase(uint64_t value) {
    switch (value) {
    case 0:
        return PAM_DESKTOP_GESTURE_BEGIN;
    case 1:
        return PAM_DESKTOP_GESTURE_UPDATE;
    case 2:
        return PAM_DESKTOP_GESTURE_END;
    default:
        return PAM_DESKTOP_GESTURE_CANCEL;
    }
}

/* runtime.rs `settle`, for the controllers of this stage. */
static void s_settle(session *s) {
    for (int round = 0; round < 8; round++) {
        size_t count;
        pd_change *changes = pd_scene_take_changes(&s->scene, &count);
        if (count == 0) {
            free(changes);
            break;
        }
        pd_ctx ctx = s_ctx(s);
        for (size_t i = 0; i < count; i++) {
            const pd_change *change = &changes[i];
            if (change->kind == PD_CHANGE_REMOVED) {
                pd_animator_forget(ctx.animator, change->id);
            }
            pd_interaction_on_change(s->interaction, &ctx, change);
            pd_motion_on_change(s->motion, &ctx, change);
            pd_scrolling_on_change(s->scrolling, &ctx, change);
            pd_gestures_on_change(s->gestures, &ctx, change);
        }
        pd_motion_after_commit(s->motion, &ctx);
        pd_scrolling_after_commit(s->scrolling, &ctx);
        pd_gestures_after_commit(s->gestures, &ctx);
        free(changes);
    }
}

static void s_pointer(session *s, const pam_desktop_pointer_event *pointer) {
    pd_ctx ctx = s_ctx(s);
    pd_gesture_outcome outcome = pd_gestures_on_pointer(s->gestures, &ctx, pointer);
    w_word("ptr");
    pd_action action;
    switch (outcome) {
    case PD_GESTURE_IGNORED: {
        w_u(0);
        bool has = pd_interaction_on_pointer(s->interaction, &ctx, pointer, &action);
        w_opt_action(has, &action);
        break;
    }
    case PD_GESTURE_RECOGNISED: {
        w_u(1);
        pam_desktop_pointer_event cancel = *pointer;
        cancel.phase = PAM_DESKTOP_POINTER_CANCEL;
        bool has = pd_interaction_on_pointer(s->interaction, &ctx, &cancel, &action);
        w_opt_action(has, &action);
        break;
    }
    case PD_GESTURE_CONSUMED:
        w_u(2);
        break;
    }
    w_end();
}

static bool is_modifier_key(pd_str key) {
    static const char *const names[] = {"Shift", "Control", "Alt", "Meta", "AltGraph", "CapsLock"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (pd_str_eq_c(key, names[i])) {
            return true;
        }
    }
    return false;
}

static void s_key(session *s, const pam_desktop_key_event *key) {
    w_word("key");
    pd_ctx ctx = s_ctx(s);
    pd_str name = pd_str_make(key->key.ptr, key->key.len);
    if (key->pressed && !is_modifier_key(name)) {
        pd_interaction_set_keyboard_modality(s->interaction, &ctx, true);
    }
    if (key->pressed && pd_interaction_capture_key(s->interaction, &ctx, key)) {
        w_word("captured");
        w_end();
        return;
    }
    if (key->pressed && !key->repeat && pd_scrolling_on_key(s->scrolling, &ctx, key)) {
        w_word("refresh");
        w_end();
        return;
    }
    pd_interaction_report_key(s->interaction, &ctx, key);
    pd_action action;
    bool has = pd_interaction_on_key(s->interaction, &ctx, key, &action);
    w_opt_action(has, &action);
    w_end();
}

static void s_tick(session *s) {
    size_t count;
    pd_sample *samples = pd_animator_tick(&s->animator, s->now, &count);
    w_word("tick");
    pd_ctx ctx = s_ctx(s);
    for (size_t i = 0; i < count; i++) {
        pd_sample sample = samples[i];
        w_owner(sample.owner);
        w_f(sample.value);
        w_b(sample.finished);
        switch (sample.owner.kind) {
        case PD_OWNER_PRESS:
            pd_interaction_on_press_sample(s->interaction, &ctx, sample.owner.node, sample.value);
            break;
        case PD_OWNER_SCROLL:
            pd_scrolling_on_sample(s->scrolling, &ctx, sample.owner.node, sample.value);
            break;
        case PD_OWNER_GESTURE:
            pd_gestures_on_sample(s->gestures, &ctx, sample.owner.node, sample.value, sample.finished);
            break;
        case PD_OWNER_GESTURE_POSE:
            pd_gestures_on_pose_sample(s->gestures, &ctx, sample.owner.node, sample.value, sample.finished);
            break;
        case PD_OWNER_TRANSITION:
        case PD_OWNER_MOTION:
        case PD_OWNER_STYLE:
            pd_motion_on_sample(s->motion, &ctx, sample.owner, sample.value, sample.finished);
            break;
        default:
            break;
        }
    }
    free(samples);
    w_end();
}

static void s_wake(session *s) {
    size_t count;
    pd_timer *due = pd_timers_take_due(&s->timers, s->now, &count);
    w_word("wake");
    pd_ctx ctx = s_ctx(s);
    for (size_t i = 0; i < count; i++) {
        pd_timer timer = due[i];
        w_timer(timer);
        switch (timer.kind) {
        case PD_TIMER_GESTURE_IDLE:
            pd_gestures_on_idle(s->gestures, &ctx);
            break;
        case PD_TIMER_GESTURE_HOLD: {
            bool held = pd_gestures_on_hold(s->gestures, &ctx);
            w_b(held);
            if (held) {
                pam_desktop_pointer_event cancel;
                memset(&cancel, 0, sizeof cancel);
                cancel.window = 0;
                cancel.phase = PAM_DESKTOP_POINTER_CANCEL;
                cancel.button = PAM_DESKTOP_POINTER_PRIMARY;
                cancel.click_count = 1;
                cancel.time_ms = ctx.now_ms;
                pd_action action;
                bool has = pd_interaction_on_pointer(s->interaction, &ctx, &cancel, &action);
                w_opt_action(has, &action);
            }
            break;
        }
        case PD_TIMER_SCROLL_REST:
        case PD_TIMER_LIST_WINDOW:
        case PD_TIMER_REFRESH_FALLBACK:
            pd_scrolling_on_timer(s->scrolling, &ctx, timer);
            break;
        default:
            pd_interaction_on_timer(s->interaction, &ctx, timer);
            break;
        }
    }
    free(due);
    w_end();
}

static int cmp_ids(const void *a, const void *b) {
    pd_node_id x = *(const pd_node_id *)a, y = *(const pd_node_id *)b;
    return x < y ? -1 : x > y;
}

/* Events, host commands (fed back like a backend would), timers and focus. */
static void s_out(session *s) {
    w_word("events");
    for (size_t i = 0; i < s->events.len; i++) {
        const pd_out_event *event = &s->events.items[i];
        w_u(event->node);
        w_u(event->kind);
        w_y(event->payload, event->payload_len);
    }
    pd_out_events_clear(&s->events);
    w_end();
    w_word("commands");
    pd_host_commands commands = s->commands;
    memset(&s->commands, 0, sizeof s->commands);
    for (size_t i = 0; i < commands.len; i++) {
        const pd_host_command *command = &commands.items[i];
        switch (command->kind) {
        case PD_COMMAND_FOCUS:
            w_word("focus");
            w_ou(command->has_id, command->id);
            break;
        case PD_COMMAND_SCROLL_TO:
            w_word("scrollto");
            w_u(command->id);
            w_point(pd_point_new(command->point.x, command->point.y));
            w_b(command->flag);
            break;
        case PD_COMMAND_BEGIN_WINDOW_DRAG:
            w_word("windowdrag");
            break;
        default:
            w_word("other");
            break;
        }
    }
    w_end();
    for (size_t i = 0; i < commands.len; i++) {
        const pd_host_command *command = &commands.items[i];
        pd_ctx ctx = s_ctx(s);
        if (command->kind == PD_COMMAND_FOCUS) {
            pd_node_id focused;
            if (command->has_id) {
                pd_interaction_on_focus(s->interaction, &ctx, command->id, true);
            } else if (pd_interaction_focused(s->interaction, &focused)) {
                pd_interaction_on_focus(s->interaction, &ctx, focused, false);
            }
        } else if (command->kind == PD_COMMAND_SCROLL_TO) {
            if (pd_scene_node_get(&s->scene, command->id)) {
                pd_scrolling_on_scroll(s->scrolling, &ctx, command->id,
                                       pd_point_new(command->point.x, command->point.y));
            }
        }
    }
    pd_host_commands_free(&commands);
    s_settle(s);
    w_word("timers");
    uint64_t deadline;
    bool has_deadline = pd_timers_next_deadline(&s->timers, &deadline);
    w_ou(has_deadline, deadline);
    pd_node_id *ids = NULL;
    size_t id_len = 0, id_cap = 0, position = 0;
    const pd_scene_node *node;
    while ((node = pd_scene_nodes_next(&s->scene, &position)) != NULL) {
        PD_VEC_PUSH(ids, id_len, id_cap, node->id);
    }
    if (id_len > 1) {
        qsort(ids, id_len, sizeof ids[0], cmp_ids);
    }
    static const pd_timer_kind kinds[6] = {PD_TIMER_LONG_PRESS, PD_TIMER_DEFERRED_PRESS, PD_TIMER_PRESS_IN,
                                           PD_TIMER_LIST_WINDOW, PD_TIMER_SCROLL_REST, PD_TIMER_REFRESH_FALLBACK};
    for (size_t i = 0; i < id_len; i++) {
        for (int k = 0; k < 6; k++) {
            pd_timer timer = pd_timer_make(kinds[k], ids[i]);
            if (pd_timers_is_pending(&s->timers, timer)) {
                w_timer(timer);
            }
        }
    }
    free(ids);
    w_b(pd_timers_is_pending(&s->timers, pd_timer_make(PD_TIMER_GESTURE_HOLD, 0)));
    w_b(pd_timers_is_pending(&s->timers, pd_timer_make(PD_TIMER_GESTURE_IDLE, 0)));
    w_b(pd_animator_is_idle(&s->animator));
    pd_node_id focused = 0;
    bool has_focus = pd_interaction_focused(s->interaction, &focused);
    w_ou(has_focus, focused);
    w_end();
}

static void session_script(char **lines, size_t count) {
    session s;
    memset(&s, 0, sizeof s);
    pd_scene_init(&s.scene);
    pd_animator_init(&s.animator);
    s.viewport.width = 800.0f;
    s.viewport.height = 600.0f;
    s.interaction = pd_interaction_new(false);
    s.gestures = pd_gestures_new();
    s.scrolling = pd_scrolling_new();
    s.motion = pd_motion_new();
    pd_trace trace;
    pd_trace_init(&trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    bool echo = getenv("PD_ECHO") != NULL;
    size_t i = 0;
    while (i < count) {
        if (echo && strncmp(lines[i], "m ", 2) != 0) {
            w_raw("# ");
            w_raw(lines[i]);
            w_raw("\n");
        }
        tok t = {lines[i++]};
        char *op = t_tok(&t);
        if (strcmp(op, "env") == 0) {
            s.reduced = t_u64(&t) == 1;
            pd_interaction_free(s.interaction);
            s.interaction = pd_interaction_new(t_u64(&t) == 1);
            s.viewport.width = t_f32(&t);
            s.viewport.height = t_f32(&t);
        } else if (strcmp(op, "apply") == 0) {
            size_t n = (size_t)t_u64(&t);
            batch b;
            memset(&b, 0, sizeof b);
            b.items = pd_xcalloc(n ? n : 1, sizeof(pam_mutation));
            b.nodes = pd_xcalloc(n ? n : 1, sizeof(pam_node));
            b.maps = pd_xcalloc(n ? n : 1, sizeof(pd_propmap));
            b.values = pd_xcalloc(n ? n : 1, sizeof(pam_value));
            for (size_t k = 0; k < n; k++) {
                read_mutation(&b, lines[i++]);
            }
            pd_scene_apply(&s.scene, b.items, b.len);
            for (size_t k = 0; k < b.node_len; k++) {
                pd_propmap_free(&b.maps[k]);
            }
            for (size_t k = 0; k < b.value_len; k++) {
                pd_value_release(&b.values[k]);
            }
            free(b.items);
            free(b.nodes);
            free(b.maps);
            free(b.values);
            s_settle(&s);
        } else if (strcmp(op, "t") == 0) {
            s.now = t_u64(&t);
        } else if (strcmp(op, "dark") == 0) {
            pd_interaction_set_dark(s.interaction, t_u64(&t) == 1);
            pd_ctx ctx = s_ctx(&s);
            pd_interaction_refresh_defaults(s.interaction, &ctx);
            s_settle(&s);
        } else if (strcmp(op, "ptr") == 0) {
            pam_desktop_pointer_event pointer;
            memset(&pointer, 0, sizeof pointer);
            uint64_t phase = t_u64(&t);
            pointer.phase = phase == 0   ? PAM_DESKTOP_POINTER_DOWN
                            : phase == 1 ? PAM_DESKTOP_POINTER_UP
                            : phase == 2 ? PAM_DESKTOP_POINTER_MOVE
                            : phase == 3 ? PAM_DESKTOP_POINTER_CANCEL
                                         : PAM_DESKTOP_POINTER_LEAVE;
            pointer.position.x = t_f32(&t);
            pointer.position.y = t_f32(&t);
            uint64_t button = t_u64(&t);
            pointer.button = button == 0   ? PAM_DESKTOP_POINTER_PRIMARY
                             : button == 1 ? PAM_DESKTOP_POINTER_SECONDARY
                                           : PAM_DESKTOP_POINTER_MIDDLE;
            pointer.modifiers = t_modifiers(&t);
            pointer.click_count = (uint8_t)t_u64(&t);
            pointer.time_ms = s.now;
            s_pointer(&s, &pointer);
            s_settle(&s);
        } else if (strcmp(op, "wheel") == 0) {
            pd_point position = t_point(&t);
            float dx = t_f32(&t), dy = t_f32(&t);
            bool control = t_u64(&t) == 1;
            pd_ctx ctx = s_ctx(&s);
            bool taken = control ? pd_gestures_on_wheel_zoom(s.gestures, &ctx, position, dy)
                                 : pd_scrolling_on_wheel(s.scrolling, &ctx, position, pd_point_new(dx, dy));
            w_word("wheel");
            w_b(taken);
            w_end();
            s_settle(&s);
        } else if (strcmp(op, "magnify") == 0 || strcmp(op, "rotate") == 0) {
            pd_point position = t_point(&t);
            pam_desktop_gesture_phase phase = gesture_phase(t_u64(&t));
            float value = t_f32(&t);
            pd_ctx ctx = s_ctx(&s);
            if (op[0] == 'm') {
                pd_gestures_on_magnify(s.gestures, &ctx, position, phase, value);
            } else {
                pd_gestures_on_rotate(s.gestures, &ctx, position, phase, value);
            }
            s_settle(&s);
        } else if (strcmp(op, "key") == 0) {
            pam_desktop_key_event key;
            memset(&key, 0, sizeof key);
            key.pressed = t_u64(&t) == 1;
            key.repeat = t_u64(&t) == 1;
            owned_str name = t_string(&t);
            key.key.ptr = name.ptr ? name.ptr : "";
            key.key.len = name.len;
            key.modifiers = t_modifiers(&t);
            s_key(&s, &key);
            free(name.ptr);
            s_settle(&s);
        } else if (strcmp(op, "focus") == 0) {
            pd_node_id id = t_u64(&t);
            bool focused = t_u64(&t) == 1;
            pd_ctx ctx = s_ctx(&s);
            pd_interaction_on_focus(s.interaction, &ctx, id, focused);
            s_settle(&s);
        } else if (strcmp(op, "scroll") == 0) {
            pd_node_id id = t_u64(&t);
            pd_point offset = t_point(&t);
            pd_ctx ctx = s_ctx(&s);
            pd_scrolling_on_scroll(s.scrolling, &ctx, id, offset);
            s_settle(&s);
        } else if (strcmp(op, "tick") == 0) {
            s_tick(&s);
            s_settle(&s);
        } else if (strcmp(op, "wake") == 0) {
            s_wake(&s);
            s_settle(&s);
        } else if (strcmp(op, "flush") == 0) {
            pd_ctx ctx = s_ctx(&s);
            pd_interaction_flush(s.interaction, &ctx);
            pd_gestures_flush(s.gestures, &ctx);
            pd_scrolling_flush(s.scrolling, &ctx);
            pd_scene_flush(&s.scene, &backend, 0);
        } else if (strcmp(op, "out") == 0) {
            s_out(&s);
        } else if (strcmp(op, "query") == 0) {
            query(&s.scene);
        } else {
            fprintf(stderr, "bad session op %s\n", op);
            exit(2);
        }
        drain(&trace);
    }
    pd_interaction_free(s.interaction);
    pd_gestures_free(s.gestures);
    pd_scrolling_free(s.scrolling);
    pd_motion_free(s.motion);
    pd_out_events_free(&s.events);
    pd_host_commands_free(&s.commands);
    pd_timers_free(&s.timers);
    pd_animator_release(&s.animator);
    pd_scene_free(&s.scene);
    pd_trace_free(&trace);
}

/* Presenter ops of the parity scene scripts (stage 5c), included by
 * driver.c; recorder/src/presenters.rs prints the same for the Rust core.
 *
 *   p_env NOW REDUCED DARK BOXES VW VH   context clock, motion, appearance,
 *                                        backend backdrop boxes, viewport
 *   p_locale S:hex                       i18n::set_locale
 *   p_settle                             runtime.rs `settle` with the presenters
 *   p_tick NOW                           runtime.rs `tick` with the presenters
 *   p_select HOST INDEX                  tabs.select
 *   p_pointer PHASE BUTTON X Y           modals.on_pointer
 *   p_close_top | p_backdrop ID | p_scroll ID
 *   p_state                              every presenter query
 * Each op prints one line: its name, its results, then " ev NODE KIND yHEX"
 * per event queued for PHP. */
#include "pd_presenter.h"

typedef struct pstate {
    pd_navigation navigation;
    pd_headers headers;
    pd_tabs tabs;
    pd_modals modals;
    pd_coverage coverage;
    pd_shared_elements shared;
    struct pd_animator *animator;
    pd_out_events events;
    uint64_t now;
    pam_desktop_size viewport;
    bool reduced, dark;
} pstate;

static void p_init(pstate *p) {
    memset(p, 0, sizeof *p);
    pd_navigation_init(&p->navigation);
    pd_headers_init(&p->headers);
    pd_tabs_init(&p->tabs);
    pd_modals_init(&p->modals);
    pd_coverage_init(&p->coverage);
    pd_shared_elements_init(&p->shared);
    p->animator = pd_animator_new();
    p->viewport.width = 400.0f;
    p->viewport.height = 300.0f;
}

static void p_free(pstate *p) {
    pd_navigation_free(&p->navigation);
    pd_headers_free(&p->headers);
    pd_tabs_free(&p->tabs);
    pd_modals_free(&p->modals);
    pd_coverage_free(&p->coverage);
    pd_shared_elements_free(&p->shared);
    pd_animator_free(p->animator);
    pd_out_events_free(&p->events);
}

static pd_ctx p_ctx(pstate *p, pd_scene *scene) {
    pd_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.scene = scene;
    ctx.animator = p->animator;
    ctx.events = &p->events;
    ctx.now_ms = p->now;
    ctx.viewport = p->viewport;
    ctx.reduced_motion = p->reduced;
    return ctx;
}

static void p_events(pstate *p) {
    for (size_t i = 0; i < p->events.len; i++) {
        w_word("ev");
        w_u(p->events.items[i].node);
        w_u(p->events.items[i].kind);
        w_y(p->events.items[i].payload, p->events.items[i].payload_len);
    }
    pd_out_events_clear(&p->events);
}

static void p_roots(pstate *p) {
    size_t count;
    const pd_node_id *roots = pd_shared_elements_roots(&p->shared, &count);
    w_word("roots");
    w_u(count);
    for (size_t i = 0; i < count; i++) {
        w_u(roots[i]);
    }
}

static void p_settle(pstate *p, pd_scene *scene) {
    bool flights_changed = false;
    int rounds = 0;
    for (int round = 0; round < 8; round++) {
        size_t count;
        pd_change *changes = pd_scene_take_changes(scene, &count);
        if (count == 0) {
            free(changes);
            break;
        }
        rounds++;
        pd_ctx ctx = p_ctx(p, scene);
        for (size_t i = 0; i < count; i++) {
            const pd_change *change = &changes[i];
            if (change->kind == PD_CHANGE_REMOVED) {
                pd_animator_forget(ctx.animator, change->id);
            }
            pd_navigation_on_change(&p->navigation, &ctx, change);
            pd_headers_on_change(&p->headers, &ctx, change);
            pd_tabs_on_change(&p->tabs, &ctx, change);
            pd_modals_on_change(&p->modals, &ctx, change);
            pd_coverage_on_change(&p->coverage, &ctx, change);
        }
        free(changes);
        pd_navigation_after_commit(&p->navigation, &ctx);
        pd_flight_start started;
        if (pd_navigation_take_started(&p->navigation, &started)) {
            flights_changed |= pd_shared_elements_start(&p->shared, &ctx, started.outgoing, started.incoming,
                                                        started.pop, started.duration);
        }
        pd_headers_after_commit(&p->headers, &ctx, p->dark);
        pd_tabs_after_commit(&p->tabs, &ctx);
        pd_modals_after_commit(&p->modals, &ctx);
        pd_coverage_invalidate(&p->coverage);
    }
    pd_ctx ctx = p_ctx(p, scene);
    pd_coverage_evaluate(&p->coverage, &ctx);
    w_u((uint64_t)rounds);
    w_b(flights_changed);
    p_roots(p);
}

/* The recorder's numbering of `Owner` (recorder/src/presenters.rs `owner_kind`). */
static uint64_t owner_number(pd_owner_kind kind) {
    switch (kind) {
    case PD_OWNER_NAVIGATION: return 0;
    case PD_OWNER_MODAL_BACKDROP: return 1;
    case PD_OWNER_MODAL_CONTENT: return 2;
    case PD_OWNER_PRESS: return 3;
    case PD_OWNER_CONTROL: return 4;
    case PD_OWNER_SCROLL: return 5;
    case PD_OWNER_IMAGE: return 6;
    case PD_OWNER_SHEET_DRAG: return 7;
    case PD_OWNER_MEDIA_BAR: return 8;
    case PD_OWNER_GESTURE: return 9;
    case PD_OWNER_GESTURE_POSE: return 10;
    case PD_OWNER_MARQUEE: return 11;
    case PD_OWNER_SHARED_FLIGHT: return 12;
    case PD_OWNER_TOAST: return 13;
    case PD_OWNER_TRANSITION: return 14;
    case PD_OWNER_MOTION: return 15;
    case PD_OWNER_STYLE: return 16;
    }
    return 99;
}

static void p_tick(pstate *p, pd_scene *scene) {
    size_t count;
    pd_sample *samples = pd_animator_tick(p->animator, p->now, &count);
    bool changed = false;
    pd_ctx ctx = p_ctx(p, scene);
    for (size_t i = 0; i < count; i++) {
        pd_sample s = samples[i];
        w_word("s");
        w_u(owner_number(s.owner.kind));
        w_u(pd_owner_node(s.owner));
        w_f(s.value);
        w_b(s.finished);
        switch (s.owner.kind) {
        case PD_OWNER_NAVIGATION:
            pd_navigation_on_sample(&p->navigation, &ctx, s.owner.node, s.value, s.finished);
            if (s.finished) {
                pd_coverage_invalidate(&p->coverage);
            }
            break;
        case PD_OWNER_MODAL_BACKDROP:
        case PD_OWNER_MODAL_CONTENT: pd_modals_on_sample(&p->modals, &ctx, s.owner, s.value, s.finished); break;
        case PD_OWNER_SHEET_DRAG: pd_modals_on_sheet_sample(&p->modals, &ctx, s.owner.node, s.value); break;
        case PD_OWNER_SHARED_FLIGHT: changed |= pd_shared_elements_on_sample(&p->shared, &ctx, s.value, s.finished); break;
        default: break;
        }
    }
    free(samples);
    w_word("changed");
    w_b(changed);
    w_b(pd_animator_is_idle(p->animator));
}

static void p_state(pstate *p, pd_scene *scene) {
    size_t count;
    pd_node_id *order = pd_scene_nodes_in_order(scene, &count);
    for (size_t i = 0; i < count; i++) {
        const pd_scene_node *node = pd_scene_node_get(scene, order[i]);
        if (!node) {
            continue;
        }
        pd_node_id id = order[i], found;
        uint32_t selected;
        switch (node->kind) {
        case PD_KIND_NAVIGATION_HOST:
            w_word("nav");
            w_u(id);
            if (pd_navigation_active_route(&p->navigation, id, &found)) {
                w_u(found);
            } else {
                w_none();
            }
            w_b(pd_navigation_is_transitioning(&p->navigation, id));
            break;
        case PD_KIND_TAB_HOST:
            w_word("tab");
            w_u(id);
            if (pd_tabs_selected(&p->tabs, id, &selected)) {
                w_u(selected);
            } else {
                w_none();
            }
            break;
        case PD_KIND_MODAL:
            w_word("modal");
            w_u(id);
            w_b(pd_modals_is_presented(&p->modals, id));
            break;
        case PD_KIND_INPUT:
            if (pd_headers_search_host(&p->headers, id, &found)) {
                w_word("search");
                w_u(id);
                w_u(found);
            }
            break;
        default: break;
        }
    }
    free(order);
    pd_node_id top;
    w_word("top");
    if (pd_modals_top(&p->modals, &top)) {
        w_u(top);
    } else {
        w_none();
    }
    w_b(pd_animator_is_idle(p->animator));
    p_roots(p);
}

/* Returns false for an op that is not a presenter op. */
static bool presenter_op(pstate *p, pd_scene *scene, const char *op, tok *t) {
    if (strncmp(op, "p_", 2) != 0) {
        return false;
    }
    w_raw(op);
    if (strcmp(op, "p_env") == 0) {
        p->now = t_u64(t);
        p->reduced = t_u64(t) == 1;
        p->dark = t_u64(t) == 1;
        uint64_t boxes = t_u64(t);
        scene->environment.backdrop_boxes = boxes == 1   ? PAM_DESKTOP_BACKDROP_BOXES_TOPMOST
                                            : boxes == 2 ? PAM_DESKTOP_BACKDROP_BOXES_ALL
                                                         : PAM_DESKTOP_BACKDROP_BOXES_NONE;
        p->viewport.width = t_f32(t);
        p->viewport.height = t_f32(t);
    } else if (strcmp(op, "p_locale") == 0) {
        owned_str tag = t_string(t);
        pd_i18n_set_locale(view(tag));
        free(tag.ptr);
    } else if (strcmp(op, "p_settle") == 0) {
        p_settle(p, scene);
    } else if (strcmp(op, "p_tick") == 0) {
        p->now = t_u64(t);
        p_tick(p, scene);
    } else if (strcmp(op, "p_select") == 0) {
        pd_node_id host = t_u64(t);
        uint32_t index = (uint32_t)t_u64(t);
        pd_ctx ctx = p_ctx(p, scene);
        pd_tabs_select(&p->tabs, &ctx, host, index);
        pd_coverage_invalidate(&p->coverage);
    } else if (strcmp(op, "p_pointer") == 0) {
        pam_desktop_pointer_event pointer;
        memset(&pointer, 0, sizeof pointer);
        pointer.window = 1;
        pointer.phase = (pam_desktop_pointer_phase)t_u64(t);
        pointer.button = (pam_desktop_pointer_button)t_u64(t);
        pointer.position.x = t_f32(t);
        pointer.position.y = t_f32(t);
        pointer.click_count = 1;
        pointer.time_ms = p->now;
        pd_ctx ctx = p_ctx(p, scene);
        w_i((int64_t)pd_modals_on_pointer(&p->modals, &ctx, &pointer));
    } else if (strcmp(op, "p_close_top") == 0) {
        pd_ctx ctx = p_ctx(p, scene);
        w_b(pd_modals_request_close_top(&p->modals, &ctx));
    } else if (strcmp(op, "p_backdrop") == 0) {
        pd_ctx ctx = p_ctx(p, scene);
        pd_modals_backdrop_pressed(&p->modals, &ctx, t_u64(t));
    } else if (strcmp(op, "p_scroll") == 0) {
        pd_ctx ctx = p_ctx(p, scene);
        pd_modals_on_scroll(&p->modals, &ctx, t_u64(t));
    } else if (strcmp(op, "p_state") == 0) {
        p_state(p, scene);
    } else {
        fprintf(stderr, "bad presenter op %s\n", op);
        exit(2);
    }
    p_events(p);
    w_end();
    return true;
}

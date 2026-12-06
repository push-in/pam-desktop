/* C ports of the presenters' tests: presenter/shared.rs #[cfg(test)], the
 * modal tests of tests/controllers.rs (on testing.rs's `Harness`), the
 * animator.rs tests (the animator is assumed from stage 5d) and checks of the
 * other presenters on the same harness. */
#include <float.h>
#include <stdlib.h>

#include "../parity/trace.h"
#include "pd_keys.h"
#include "pd_presenter.h"
#include "pd_wiremap.h"
#include "test.h"

/* `Curve`'s PartialEq. */
static bool curve_eq(const pd_curve *a, const pd_curve *b) {
    return a->kind == b->kind && a->duration_ms == b->duration_ms && pd_easing_eq(a->easing, b->easing) &&
           (a->kind != PD_CURVE_SPRING || pd_spring_eq(a->spring, b->spring));
}

/* ---- testing.rs `Harness` ------------------------------------------------------- */

typedef struct tree_node {
    pd_node_id id, parent;
    uint8_t kind;
    pd_propmap props; /* taken */
    pd_rect frame;
} tree_node;

typedef struct harness {
    pd_scene scene;
    struct pd_animator *animator;
    pd_out_events events;
    uint64_t now_ms;
    pam_desktop_size viewport;
    bool reduced_motion;
} harness;

/* A scene holding `nodes` in creation order; the first one is the root. */
static void harness_init(harness *h, tree_node *nodes, size_t count) {
    memset(h, 0, sizeof *h);
    pd_scene_init(&h->scene);
    h->animator = pd_animator_new();
    pam_mutation *mutations = pd_xcalloc(count * 2 + 1, sizeof(pam_mutation));
    pam_node *created = pd_xcalloc(count + 1, sizeof(pam_node));
    size_t n = 0;
    if (count > 0) {
        mutations[n].kind = PAM_MUTATION_SET_ROOT;
        mutations[n++].id = nodes[0].id;
    }
    for (size_t i = 0; i < count; i++) {
        uint32_t index = 0;
        for (size_t k = 0; k < i; k++) {
            if (nodes[k].parent == nodes[i].parent) {
                index++;
            }
        }
        created[i].id = nodes[i].id;
        created[i].parent = nodes[i].parent;
        created[i].index = index;
        created[i].kind = nodes[i].kind;
        created[i].properties = nodes[i].props.items;
        created[i].property_count = (uint16_t)nodes[i].props.len;
        mutations[n].kind = PAM_MUTATION_CREATE;
        mutations[n++].u.node = &created[i];
    }
    for (size_t i = 0; i < count; i++) {
        mutations[n].kind = PAM_MUTATION_LAYOUT;
        mutations[n].id = nodes[i].id;
        mutations[n].u.frame.x = nodes[i].frame.x;
        mutations[n].u.frame.y = nodes[i].frame.y;
        mutations[n].u.frame.width = nodes[i].frame.width;
        mutations[n++].u.frame.height = nodes[i].frame.height;
    }
    pd_scene_apply(&h->scene, mutations, n);
    for (size_t i = 0; i < count; i++) {
        pd_propmap_free(&nodes[i].props);
    }
    free(mutations);
    free(created);
    if (count > 0) {
        h->viewport.width = nodes[0].frame.width;
        h->viewport.height = nodes[0].frame.height;
    }
}

static void harness_free(harness *h) {
    pd_scene_free(&h->scene);
    pd_animator_free(h->animator);
    pd_out_events_free(&h->events);
}

static pd_ctx harness_ctx(harness *h) {
    pd_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.scene = &h->scene;
    ctx.animator = h->animator;
    ctx.events = &h->events;
    ctx.now_ms = h->now_ms;
    ctx.viewport = h->viewport;
    ctx.reduced_motion = h->reduced_motion;
    return ctx;
}

typedef void (*react_fn)(void *controller, pd_ctx *ctx, const pd_change *change);

/* Feeds the pending scene changes to `react`, like the runtime does after a commit. */
static void harness_settle(harness *h, react_fn react, void *controller) {
    size_t count;
    pd_change *changes = pd_scene_take_changes(&h->scene, &count);
    for (size_t i = 0; i < count; i++) {
        pd_ctx ctx = harness_ctx(h);
        react(controller, &ctx, &changes[i]);
    }
    free(changes);
}

static void react_modals(void *c, pd_ctx *ctx, const pd_change *change) { pd_modals_on_change(c, ctx, change); }
static void react_navigation(void *c, pd_ctx *ctx, const pd_change *change) {
    pd_navigation_on_change(c, ctx, change);
}
static void react_tabs(void *c, pd_ctx *ctx, const pd_change *change) { pd_tabs_on_change(c, ctx, change); }
static void react_headers(void *c, pd_ctx *ctx, const pd_change *change) { pd_headers_on_change(c, ctx, change); }
static void react_coverage(void *c, pd_ctx *ctx, const pd_change *change) { pd_coverage_on_change(c, ctx, change); }

static pd_propmap props0(void) {
    pd_propmap map = {NULL, 0, 0};
    return map;
}

static bool hit(const pd_scene *scene, float x, float y, pd_node_id *out) {
    return pd_scene_hit_test(scene, pd_point_new(x, y), out);
}

static bool ids_are(const pd_node_id *ids, size_t count, const pd_node_id *want, size_t want_count) {
    if (count != want_count) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (ids[i] != want[i]) {
            return false;
        }
    }
    return true;
}

/* ---- shared.rs --------------------------------------------------------------------- */

static void flights_read_their_timing(void) {
    pd_curve curve;
    uint32_t duration = pd_shared_timing(pd_str_c("{\"durationMs\":320,\"easing\":1}"), false, 240, &curve);
    pd_curve want = pd_curve_timing(320, pd_easing_simple(PD_EASING_LINEAR));
    CHECK(duration == 320 && curve_eq(&curve, &want));
    /* The way back uses its own curve when given. */
    duration = pd_shared_timing(
        pd_str_c("{\"durationMs\":320,\"easing\":1,\"returnDurationMs\":190,\"returnEasing\":4}"), true, 240, &curve);
    want = pd_curve_timing(190, pd_easing_simple(PD_EASING_IN_CUBIC));
    CHECK(duration == 190 && curve_eq(&curve, &want));
    /* Without a configuration the flight lasts as long as the navigation. */
    CHECK(pd_shared_timing(pd_str_c(""), false, 240, &curve) == 240);
    pd_shared_timing(pd_str_c("{\"easing\":3}"), false, 240, &curve);
    CHECK(curve.kind == PD_CURVE_SPRING);
}

static void elements_read_their_resize_mode_and_cross_fade(void) {
    bool scale, fade;
    pd_shared_element_style(pd_str_c(""), &scale, &fade);
    CHECK(scale && fade);
    pd_shared_element_style(pd_str_c("{\"resizeMode\":1,\"crossFade\":true}"), &scale, &fade);
    CHECK(scale && fade);
    pd_shared_element_style(pd_str_c("{\"resizeMode\":3,\"crossFade\":false}"), &scale, &fade);
    CHECK(!scale && !fade);
    pd_shared_element_style(pd_str_c("{\"resizeMode\":2}"), &scale, &fade);
    CHECK(!scale && fade);
}

static pd_rect shown_at(const pd_scene *scene, pd_node_id id, pd_rect rest) {
    pd_layer_override o = pd_scene_layer_override(scene, id, PD_LAYER_SLOT_PRESENTER);
    pd_rect bounds = pd_affine_bounds(&o.transform, pd_rect_new(0.0f, 0.0f, rest.width, rest.height));
    return pd_rect_translate(bounds, rest.x, rest.y);
}

static void copies_follow_the_frame_in_flight(void) {
    pd_scene scene;
    pd_scene_init(&scene);
    pd_rect from = pd_rect_new(10.0f, 20.0f, 100.0f, 50.0f), to = pd_rect_new(0.0f, 100.0f, 400.0f, 200.0f);
    pd_propmap a = props0(), b = props0();
    pd_node_id leaving = pd_scene_add_synthetic(&scene, 0, PD_KIND_VIEW, &a, from, 0, NULL);
    pd_node_id arriving = pd_scene_add_synthetic(&scene, 0, PD_KIND_VIEW, &b, to, 0, NULL);
    pd_flight flight;
    memset(&flight, 0, sizeof flight);
    flight.kind = PD_FLIGHT_ELEMENTS;
    flight.arriving = arriving;
    flight.has_leaving = true;
    flight.leaving = leaving;
    flight.scale = true;
    flight.from = from;
    flight.to = to;

    pd_flight_place(&flight, &scene, 0.0f);
    CHECK(pd_rect_eq(shown_at(&scene, arriving, to), from));
    CHECK(pd_rect_eq(shown_at(&scene, leaving, from), from));
    CHECK(pd_scene_layer_override(&scene, arriving, PD_LAYER_SLOT_PRESENTER).opacity == 0.0f);
    CHECK(pd_scene_layer_override(&scene, leaving, PD_LAYER_SLOT_PRESENTER).opacity == 1.0f);

    pd_flight_place(&flight, &scene, 0.5f);
    pd_rect middle = pd_rect_new(5.0f, 60.0f, 250.0f, 125.0f);
    CHECK(pd_rect_eq(shown_at(&scene, arriving, to), middle));
    CHECK(pd_rect_eq(shown_at(&scene, leaving, from), middle));
    /* Never see-through: one of the two is opaque at every point. */
    CHECK(pd_scene_layer_override(&scene, arriving, PD_LAYER_SLOT_PRESENTER).opacity == 1.0f);
    CHECK(pd_scene_layer_override(&scene, leaving, PD_LAYER_SLOT_PRESENTER).opacity == 1.0f);

    pd_flight_place(&flight, &scene, 1.0f);
    CHECK(pd_rect_eq(shown_at(&scene, arriving, to), to));
    CHECK(pd_scene_layer_override(&scene, leaving, PD_LAYER_SLOT_PRESENTER).opacity == 0.0f);
    pd_node_id roots[2];
    size_t n = pd_flight_roots(&flight, roots);
    pd_node_id want[2] = {leaving, arriving};
    CHECK(ids_are(roots, n, want, 2));
    pd_scene_free(&scene);
}

/* ---- tests/controllers.rs (modals) ------------------------------------------------------ */

static void a_window_layer_modal_stays_above_dialogs_and_lets_presses_through(void) {
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    tree_node nodes[6] = {
        {1, 0, PD_KIND_COLUMN, props0(), window},
        {2, 1, PD_KIND_MODAL, props0(), window},
        {3, 2, PD_KIND_COLUMN, props0(), window},
        {4, 3, PD_KIND_COLUMN, props0(), pd_rect_new(280.0f, 10.0f, 110.0f, 40.0f)},
        {5, 1, PD_KIND_MODAL, props0(), window},
        {6, 5, PD_KIND_COLUMN, props0(), pd_rect_new(100.0f, 50.0f, 200.0f, 200.0f)},
    };
    /* The window layer is mounted first (the toast stack), the dialog later. */
    pm_int(&nodes[1].props, PD_KEY_MODAL_PRESENTATION, 4);
    pm_int(&nodes[1].props, PD_KEY_POINTER_EVENTS, 3);
    pm_int(&nodes[2].props, PD_KEY_POINTER_EVENTS, 3);
    pm_int(&nodes[4].props, PD_KEY_MODAL_PRESENTATION, 2);
    harness h;
    harness_init(&h, nodes, 6);
    pd_modals modals;
    pd_modals_init(&modals);
    harness_settle(&h, react_modals, &modals);
    pd_ctx ctx = harness_ctx(&h);
    pd_modals_after_commit(&modals, &ctx);
    size_t count;
    const pd_node_id *overlays = pd_scene_overlays(&h.scene, &count);
    pd_node_id want[2] = {5, 2};
    CHECK(ids_are(overlays, count, want, 2)); /* the layer is above the dialog */
    pd_node_id top;
    CHECK(pd_modals_top(&modals, &top) && top == 5); /* Escape and sheets see the dialog */
    /* The toast takes its own press; elsewhere the press reaches the dialog. */
    pd_node_id at;
    CHECK(hit(&h.scene, 300.0f, 20.0f, &at) && at == 4);
    CHECK(hit(&h.scene, 150.0f, 100.0f, &at) && at == 6);
    CHECK(hit(&h.scene, 10.0f, 290.0f, &at) && pd_scene_is_within(&h.scene, at, 5));
    /* Escape closes the dialog, never the layer. */
    ctx = harness_ctx(&h);
    CHECK(pd_modals_request_close_top(&modals, &ctx));
    CHECK(pd_modals_is_presented(&modals, 2));
    ctx = harness_ctx(&h);
    CHECK(!pd_modals_request_close_top(&modals, &ctx));
    CHECK(hit(&h.scene, 10.0f, 290.0f, &at) && at == 1);
    pd_modals_free(&modals);
    harness_free(&h);
}

static pd_node_id backdrop_of(const pd_scene *scene, pd_node_id modal, pd_node_id content) {
    const pd_scene_node *node = pd_scene_node_get(scene, modal);
    for (size_t i = 0; node && i < node->children.len; i++) {
        if (node->children.items[i] != content) {
            return node->children.items[i];
        }
    }
    return 0;
}

static void dialog_shadow_and_fills_move_onto_a_compositing_backdrop(void) {
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    char shadows[64];
    snprintf(shadows, sizeof shadows, "[[0,24,64,0,%u]]", 0xAD000000u);
    tree_node nodes[6] = {
        {1, 0, PD_KIND_COLUMN, props0(), window},
        {2, 1, PD_KIND_MODAL, props0(), window},
        {3, 2, PD_KIND_COLUMN, props0(), window},
        {4, 3, PD_KIND_COLUMN, props0(), pd_rect_new(100.0f, 50.0f, 200.0f, 150.0f)},
        {5, 4, PD_KIND_VIEW, props0(), pd_rect_new(110.0f, 60.0f, 80.0f, 40.0f)},
        {6, 4, PD_KIND_PRESSABLE, props0(), pd_rect_new(110.0f, 110.0f, 80.0f, 30.0f)},
    };
    pm_int(&nodes[1].props, PD_KEY_MODAL_PRESENTATION, 2);
    pm_int(&nodes[1].props, PD_KEY_MODAL_ANIMATION_TYPE, 1);
    pm_int(&nodes[1].props, PD_KEY_MODAL_BACKDROP_COLOR, 0xB3020618);
    pm_float(&nodes[1].props, PD_KEY_BACKDROP_BLUR_RADIUS, 8.0);
    pm_int(&nodes[3].props, PD_KEY_BACKGROUND_COLOR, 0xF2020618);
    pm_float(&nodes[3].props, PD_KEY_BORDER_RADIUS, 8.0);
    pm_str(&nodes[3].props, PD_KEY_BOX_SHADOWS, shadows);
    pm_int(&nodes[4].props, PD_KEY_BACKGROUND_COLOR, 0x0DFFFFFF);
    pm_int(&nodes[5].props, PD_KEY_BACKGROUND_COLOR, 0x0DFFFFFF);
    harness h;
    harness_init(&h, nodes, 6);
    h.scene.environment.backdrop_boxes = PAM_DESKTOP_BACKDROP_BOXES_TOPMOST;
    pd_modals modals;
    pd_modals_init(&modals);
    harness_settle(&h, react_modals, &modals);
    pd_ctx ctx = harness_ctx(&h);
    pd_modals_after_commit(&modals, &ctx);
    pd_node_id backdrop = backdrop_of(&h.scene, 2, 3);
    CHECK(backdrop != 0);
    size_t count;
    const pd_backdrop_box *boxes = pd_scene_backdrop_boxes(&h.scene, backdrop, &count);
    CHECK(count == 2); /* the dialog and its card */
    if (count == 2) {
        CHECK(pd_rect_eq(boxes[0].rect, pd_rect_new(100.0f, 50.0f, 200.0f, 150.0f)));
        CHECK(boxes[0].has_shadow && boxes[0].fill.some);
        CHECK(pd_rect_eq(boxes[1].rect, pd_rect_new(110.0f, 60.0f, 80.0f, 40.0f)));
    }
    pd_props effective;
    pd_str text;
    CHECK(pd_scene_effective_props(&h.scene, 4, &effective) && pd_props_text(effective, PD_KEY_BOX_SHADOWS, &text) &&
          pd_str_eq_c(text, "[]")); /* the dialog paints no shadow */
    CHECK(pd_scene_fill_composited(&h.scene, 4) && pd_scene_fill_composited(&h.scene, 5));
    CHECK(!pd_scene_fill_composited(&h.scene, 6)); /* pressables restyle on hover */
    pd_modals_free(&modals);
    harness_free(&h);

    /* Without a compositing backend nothing moves. */
    tree_node plain_nodes[4] = {
        {1, 0, PD_KIND_COLUMN, props0(), window},
        {2, 1, PD_KIND_MODAL, props0(), window},
        {3, 2, PD_KIND_COLUMN, props0(), window},
        {4, 3, PD_KIND_COLUMN, props0(), pd_rect_new(100.0f, 50.0f, 200.0f, 150.0f)},
    };
    pm_int(&plain_nodes[1].props, PD_KEY_MODAL_PRESENTATION, 2);
    pm_int(&plain_nodes[1].props, PD_KEY_MODAL_ANIMATION_TYPE, 1);
    pm_int(&plain_nodes[1].props, PD_KEY_MODAL_BACKDROP_COLOR, 0xB3020618);
    pm_float(&plain_nodes[1].props, PD_KEY_BACKDROP_BLUR_RADIUS, 8.0);
    pm_int(&plain_nodes[3].props, PD_KEY_BACKGROUND_COLOR, 0xF2020618);
    pm_float(&plain_nodes[3].props, PD_KEY_BORDER_RADIUS, 8.0);
    pm_str(&plain_nodes[3].props, PD_KEY_BOX_SHADOWS, shadows);
    harness plain;
    harness_init(&plain, plain_nodes, 4);
    pd_modals_init(&modals);
    harness_settle(&plain, react_modals, &modals);
    ctx = harness_ctx(&plain);
    pd_modals_after_commit(&modals, &ctx);
    CHECK(!pd_scene_fill_composited(&plain.scene, 4));
    pd_modals_free(&modals);
    harness_free(&plain);
}

static void dialogs_shown_in_one_commit_stack_in_tree_order(void) {
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    /* A detail, a dialog opened from it and a third on top, all in one render
     * (ids deliberately out of tree order). */
    tree_node nodes[7] = {
        {1, 0, PD_KIND_COLUMN, props0(), window},
        {9, 1, PD_KIND_MODAL, props0(), window},
        {10, 9, PD_KIND_COLUMN, props0(), pd_rect_new(10.0f, 10.0f, 380.0f, 280.0f)},
        {3, 1, PD_KIND_MODAL, props0(), window},
        {4, 3, PD_KIND_COLUMN, props0(), pd_rect_new(100.0f, 50.0f, 200.0f, 200.0f)},
        {7, 1, PD_KIND_MODAL, props0(), window},
        {8, 7, PD_KIND_COLUMN, props0(), pd_rect_new(150.0f, 100.0f, 100.0f, 100.0f)},
    };
    pm_int(&nodes[1].props, PD_KEY_MODAL_PRESENTATION, 2);
    pm_int(&nodes[3].props, PD_KEY_MODAL_PRESENTATION, 2);
    pm_int(&nodes[5].props, PD_KEY_MODAL_PRESENTATION, 2);
    harness h;
    harness_init(&h, nodes, 7);
    pd_modals modals;
    pd_modals_init(&modals);
    harness_settle(&h, react_modals, &modals);
    pd_ctx ctx = harness_ctx(&h);
    pd_modals_after_commit(&modals, &ctx);
    size_t count;
    const pd_node_id *overlays = pd_scene_overlays(&h.scene, &count);
    pd_node_id want[3] = {9, 3, 7};
    CHECK(ids_are(overlays, count, want, 3)); /* later siblings above */
    pd_node_id top, at;
    CHECK(pd_modals_top(&modals, &top) && top == 7); /* Escape reaches the last one */
    CHECK(hit(&h.scene, 200.0f, 150.0f, &at) && at == 8);
    ctx = harness_ctx(&h);
    CHECK(pd_modals_request_close_top(&modals, &ctx));
    pd_modals_free(&modals);
    harness_free(&h);
}

/* ---- animator.rs (assumed from 5d) -------------------------------------------------------- */

static void easing_tokens_match_their_definitions(void) {
    CHECK(pd_easing_apply(pd_easing_simple(PD_EASING_LINEAR), 0.3f) == 0.3f);
    CHECK(fabsf(pd_easing_apply(pd_easing_simple(PD_EASING_OUT_QUAD), 0.5f) - 0.75f) < 1e-6f);
    CHECK(fabsf(pd_easing_apply(pd_easing_simple(PD_EASING_IN_CUBIC), 0.5f) - 0.125f) < 1e-6f);
    /* CSS ease-in-out is symmetric around the midpoint. */
    CHECK(fabsf(pd_easing_apply(PD_EASING_EASE_IN_OUT, 0.5f) - 0.5f) < 1e-3f);
    CHECK(pd_easing_apply(PD_EASING_EASE_OUT, 0.25f) > 0.25f && pd_easing_apply(PD_EASING_EASE_IN, 0.25f) < 0.25f);
    /* The overshooting curve goes past the target before settling. */
    CHECK(pd_easing_apply(PD_EASING_EASE_OUT_BACK, 0.7f) > 1.0f);
    pd_easing all[4] = {PD_EASING_EASE, PD_EASING_EASE_OUT_BACK, pd_easing_simple(PD_EASING_IN_OUT_CUBIC),
                        pd_easing_decelerate(1.75f)};
    for (int i = 0; i < 4; i++) {
        CHECK(pd_easing_apply(all[i], 0.0f) == 0.0f);
        CHECK(fabsf(pd_easing_apply(all[i], 1.0f) - 1.0f) < 1e-6f);
    }
}

static void spring_settles_on_the_target(void) {
    pd_spring spring = {100.0f, 10.0f, 1.0f, 0.0f};
    uint32_t duration = pd_spring_duration_ms(spring, 0.0f, 100.0f);
    CHECK(duration > 200 && duration < 3000);
    CHECK(fabsf(pd_spring_position(spring, 0.0f, 100.0f, (float)duration) - 100.0f) < 0.3f);
    /* Underdamped: it overshoots on the way. */
    float peak = 0.0f;
    for (uint32_t ms = 0; ms < duration; ms++) {
        peak = pd_maxf(peak, pd_spring_position(spring, 0.0f, 100.0f, (float)ms));
    }
    CHECK(peak > 100.0f);
    CHECK(pd_spring_duration_ms(spring, 5.0f, 5.0f) == 0);
}

static void tweens_sample_delay_progress_and_finish_once(void) {
    struct pd_animator *animator = pd_animator_new();
    pd_owner owner = pd_owner_make(PD_OWNER_NAVIGATION, 7, 0);
    pd_animator_start(animator, owner, 0.0f, 1.0f, pd_curve_timing(100, pd_easing_simple(PD_EASING_LINEAR)), 50, 1000);
    size_t n;
    pd_sample *samples = pd_animator_tick(animator, 1020, &n);
    CHECK(n == 1 && pd_owner_eq(samples[0].owner, owner) && samples[0].value == 0.0f && !samples[0].finished);
    free(samples);
    samples = pd_animator_tick(animator, 1100, &n);
    CHECK(n == 1 && fabsf(samples[0].value - 0.5f) < 1e-6f && !samples[0].finished);
    free(samples);
    samples = pd_animator_tick(animator, 1200, &n);
    CHECK(n == 1 && samples[0].value == 1.0f && samples[0].finished);
    free(samples);
    CHECK(pd_animator_is_idle(animator));
    pd_animator_free(animator);
}

static void starting_again_replaces_and_cancel_reports_the_current_value(void) {
    struct pd_animator *animator = pd_animator_new();
    pd_owner owner = pd_owner_make(PD_OWNER_PRESS, 1, 0);
    pd_animator_start(animator, owner, 0.0f, 1.0f, pd_curve_timing(100, pd_easing_simple(PD_EASING_LINEAR)), 0, 0);
    pd_animator_start(animator, owner, 0.5f, 0.0f, pd_curve_timing(100, pd_easing_simple(PD_EASING_LINEAR)), 0, 50);
    size_t n;
    free(pd_animator_tick(animator, 50, &n));
    CHECK(n == 1);
    float value = -1.0f;
    CHECK(pd_animator_cancel(animator, owner, 100, &value) && fabsf(value - 0.25f) < 1e-6f);
    CHECK(!pd_animator_cancel(animator, owner, 100, &value));
    pd_owner transition = {PD_OWNER_TRANSITION, 9, 0};
    pd_animator_start(animator, transition, 0.0f, 1.0f, pd_curve_timing(10, pd_easing_simple(PD_EASING_LINEAR)), 0, 0);
    pd_animator_forget(animator, 9);
    CHECK(pd_animator_is_idle(animator));
    pd_animator_free(animator);
}

/* ---- navigation, tabs, headers, coverage ---------------------------------------------------- */

static size_t count_events(const harness *h, uint16_t kind) {
    size_t n = 0;
    for (size_t i = 0; i < h->events.len; i++) {
        n += h->events.items[i].kind == kind;
    }
    return n;
}

static void a_push_slides_the_new_route_in_and_reports_the_end(void) {
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    tree_node nodes[3] = {
        {1, 0, PD_KIND_NAVIGATION_HOST, props0(), window},
        {2, 1, PD_KIND_COLUMN, props0(), window},
        {3, 1, PD_KIND_COLUMN, props0(), window},
    };
    pm_int(&nodes[0].props, PD_KEY_NAVIGATION_REVISION, 1);
    pm_bool(&nodes[0].props, PD_KEY_ON_ANIMATION_COMPLETE, true);
    harness h;
    harness_init(&h, nodes, 3);
    pd_navigation navigation;
    pd_navigation_init(&navigation);
    harness_settle(&h, react_navigation, &navigation);
    pd_ctx ctx = harness_ctx(&h);
    pd_navigation_after_commit(&navigation, &ctx);
    pd_node_id active;
    CHECK(pd_navigation_active_route(&navigation, 1, &active) && active == 3);
    CHECK(pd_scene_layer_override(&h.scene, 2, PD_LAYER_SLOT_PRESENTER).hidden);
    /* PHP pushes: the revision changes with the operation. */
    pam_value push = pd_value_integer(2), revision = pd_value_integer(2);
    pd_scene_set_prop(&h.scene, 1, PD_KEY_NAVIGATION_OPERATION, &push);
    pd_scene_set_prop(&h.scene, 1, PD_KEY_NAVIGATION_REVISION, &revision);
    pd_propmap fresh = props0();
    pam_mutation mutations[2];
    pam_node created;
    memset(mutations, 0, sizeof mutations);
    memset(&created, 0, sizeof created);
    created.id = 4;
    created.parent = 1;
    created.index = 2;
    created.kind = PD_KIND_COLUMN;
    mutations[0].kind = PAM_MUTATION_CREATE;
    mutations[0].u.node = &created;
    mutations[1].kind = PAM_MUTATION_LAYOUT;
    mutations[1].id = 4;
    mutations[1].u.frame.width = 400.0f;
    mutations[1].u.frame.height = 300.0f;
    pd_scene_apply(&h.scene, mutations, 2);
    pd_propmap_free(&fresh);
    harness_settle(&h, react_navigation, &navigation);
    ctx = harness_ctx(&h);
    pd_navigation_after_commit(&navigation, &ctx);
    CHECK(pd_navigation_is_transitioning(&navigation, 1));
    pd_flight_start started;
    CHECK(pd_navigation_take_started(&navigation, &started) && started.outgoing == 3 && started.incoming == 4 &&
          !started.pop && started.duration == 240);
    CHECK(!pd_navigation_take_started(&navigation, &started));
    /* The incoming route starts a window width to the side. */
    CHECK(pd_scene_layer_override(&h.scene, 4, PD_LAYER_SLOT_PRESENTER).transform.tx == 400.0f);
    h.now_ms = 240;
    size_t n;
    pd_sample *samples = pd_animator_tick(h.animator, h.now_ms, &n);
    CHECK(n == 1 && samples[0].finished);
    ctx = harness_ctx(&h);
    for (size_t i = 0; i < n; i++) {
        pd_navigation_on_sample(&navigation, &ctx, samples[i].owner.node, samples[i].value, samples[i].finished);
    }
    free(samples);
    CHECK(!pd_navigation_is_transitioning(&navigation, 1));
    CHECK(pd_navigation_active_route(&navigation, 1, &active) && active == 4);
    CHECK(pd_scene_layer_override(&h.scene, 3, PD_LAYER_SLOT_PRESENTER).hidden);
    CHECK(count_events(&h, PD_EVENT_ANIMATION_COMPLETE) == 1);
    pd_navigation_free(&navigation);
    harness_free(&h);
}

static void tabs_build_a_bar_and_switch_scenes(void) {
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    tree_node nodes[3] = {
        {1, 0, PD_KIND_TAB_HOST, props0(), window},
        {2, 1, PD_KIND_COLUMN, props0(), window},
        {3, 1, PD_KIND_COLUMN, props0(), window},
    };
    pm_str(&nodes[0].props, PD_KEY_TAB_ITEMS, "[{\"name\":\"a\",\"label\":\"Home\"},{\"label\":\"Inbox\",\"badge\":\"3\"}]");
    pm_bool(&nodes[0].props, PD_KEY_ON_CHANGE, true);
    harness h;
    harness_init(&h, nodes, 3);
    pd_tabs tabs;
    pd_tabs_init(&tabs);
    harness_settle(&h, react_tabs, &tabs);
    pd_ctx ctx = harness_ctx(&h);
    pd_tabs_after_commit(&tabs, &ctx);
    uint32_t selected;
    CHECK(pd_tabs_selected(&tabs, 1, &selected) && selected == 1);
    CHECK(!pd_scene_layer_override(&h.scene, 2, PD_LAYER_SLOT_PRESENTER).hidden);
    CHECK(pd_scene_layer_override(&h.scene, 3, PD_LAYER_SLOT_PRESENTER).hidden);
    /* The bar sits at the bottom with one cell per item. */
    pd_node_id cell;
    CHECK(hit(&h.scene, 300.0f, 280.0f, &cell) && pd_scene_node_is_synthetic(pd_scene_node_get(&h.scene, cell)));
    pd_str text;
    CHECK(pd_props_text(pd_scene_node_props(pd_scene_node_get(&h.scene, cell)), PD_KEY_TEXT, &text) &&
          pd_str_eq_c(text, "Inbox\n3"));
    ctx = harness_ctx(&h);
    pd_tabs_select(&tabs, &ctx, 1, 2);
    CHECK(pd_scene_layer_override(&h.scene, 2, PD_LAYER_SLOT_PRESENTER).hidden);
    CHECK(!pd_scene_layer_override(&h.scene, 3, PD_LAYER_SLOT_PRESENTER).hidden);
    CHECK(h.events.len == 1 && h.events.items[0].kind == PD_EVENT_CHANGE && h.events.items[0].payload_len == 1 &&
          h.events.items[0].payload[0] == '2');
    pd_tabs_free(&tabs);
    harness_free(&h);
}

static void a_header_shows_the_title_and_a_back_button(void) {
    pd_i18n_set_locale(pd_str_c("pt-BR"));
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    tree_node nodes[3] = {
        {1, 0, PD_KIND_NAVIGATION_HOST, props0(), window},
        {2, 1, PD_KIND_COLUMN, props0(), window},
        {3, 1, PD_KIND_COLUMN, props0(), window},
    };
    pm_bool(&nodes[0].props, PD_KEY_NAVIGATION_HEADER_SHOWN, true);
    pm_str(&nodes[0].props, PD_KEY_NAVIGATION_TITLE, "Detail");
    harness h;
    harness_init(&h, nodes, 3);
    pd_headers headers;
    pd_headers_init(&headers);
    harness_settle(&h, react_headers, &headers);
    pd_ctx ctx = harness_ctx(&h);
    pd_headers_after_commit(&headers, &ctx, false);
    pd_node_id back;
    CHECK(hit(&h.scene, 20.0f, 20.0f, &back));
    const pd_scene_node *node = pd_scene_node_get(&h.scene, back);
    CHECK(node && node->has_action && node->action.kind == PD_ACTION_NAVIGATION_BACK && node->action.node == 1);
    /* A search field instead of the title, with the default placeholder. */
    pam_value on = pd_value_boolean(true);
    pd_scene_set_prop(&h.scene, 1, PD_KEY_NAVIGATION_HEADER_SEARCH_ENABLED, &on);
    harness_settle(&h, react_headers, &headers);
    ctx = harness_ctx(&h);
    pd_headers_after_commit(&headers, &ctx, true);
    pd_node_id input, host;
    CHECK(hit(&h.scene, 200.0f, 20.0f, &input) && pd_headers_search_host(&headers, input, &host) && host == 1);
    pd_str placeholder;
    CHECK(pd_props_text(pd_scene_node_props(pd_scene_node_get(&h.scene, input)), PD_KEY_PLACEHOLDER, &placeholder) &&
          pd_str_eq_c(placeholder, "Buscar"));
    pd_i18n_set_locale(pd_str_c("en"));
    pd_headers_free(&headers);
    harness_free(&h);
}

static void covered_listeners_hear_once_per_change(void) {
    pd_rect window = pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f);
    tree_node nodes[3] = {
        {1, 0, PD_KIND_COLUMN, props0(), window},
        {2, 1, PD_KIND_COLUMN, props0(), window},
        {3, 2, PD_KIND_VIEW, props0(), pd_rect_new(0.0f, 0.0f, 10.0f, 10.0f)},
    };
    pm_bool(&nodes[2].props, PD_KEY_ON_ROUTE_COVERED, true);
    pm_bool(&nodes[2].props, PD_KEY_ON_ROUTE_FOCUSED, true);
    harness h;
    harness_init(&h, nodes, 3);
    pd_coverage coverage;
    pd_coverage_init(&coverage);
    harness_settle(&h, react_coverage, &coverage);
    pd_ctx ctx = harness_ctx(&h);
    pd_coverage_evaluate(&coverage, &ctx);
    CHECK(h.events.len == 0); /* visible: still focused */
    pd_scene_set_layer_override(&h.scene, 2, PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_HIDDEN);
    pd_trace trace;
    pd_trace_init(&trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    pd_scene_flush(&h.scene, &backend, 1);
    pd_trace_free(&trace);
    pd_coverage_invalidate(&coverage);
    ctx = harness_ctx(&h);
    pd_coverage_evaluate(&coverage, &ctx);
    pd_coverage_invalidate(&coverage);
    pd_coverage_evaluate(&coverage, &ctx);
    CHECK(count_events(&h, PD_EVENT_ROUTE_COVERED) == 1);
    pd_coverage_free(&coverage);
    harness_free(&h);
}

static void snap_points_read_a_count_and_fractions(void) {
    size_t n;
    float *snaps = pd_modal_snap_points(NULL, 0, false, &n);
    CHECK(n == 2 && snaps[0] == 0.5f && snaps[1] == 0.9f);
    free(snaps);
    uint8_t bytes[2 + 24];
    memset(bytes, 0, sizeof bytes);
    bytes[0] = 3;
    double values[3] = {0.25, 2.0, 1.0};
    for (int i = 0; i < 3; i++) {
        uint64_t bits = pd_f64_bits(values[i]);
        for (int b = 0; b < 8; b++) {
            bytes[2 + i * 8 + b] = (uint8_t)(bits >> (8 * b));
        }
    }
    snaps = pd_modal_snap_points(bytes, sizeof bytes, true, &n);
    CHECK(n == 2 && snaps[0] == 0.25f && snaps[1] == 1.0f); /* 2.0 is out of range */
    free(snaps);
}

const pd_test pd_presenter_tests[] = {
    {"shared::flights_read_their_timing", flights_read_their_timing},
    {"shared::elements_read_their_resize_mode_and_cross_fade", elements_read_their_resize_mode_and_cross_fade},
    {"shared::copies_follow_the_frame_in_flight", copies_follow_the_frame_in_flight},
    {"controllers::a_window_layer_modal_stays_above_dialogs_and_lets_presses_through",
     a_window_layer_modal_stays_above_dialogs_and_lets_presses_through},
    {"controllers::dialog_shadow_and_fills_move_onto_a_compositing_backdrop",
     dialog_shadow_and_fills_move_onto_a_compositing_backdrop},
    {"controllers::dialogs_shown_in_one_commit_stack_in_tree_order", dialogs_shown_in_one_commit_stack_in_tree_order},
    {"animator::easing_tokens_match_their_definitions", easing_tokens_match_their_definitions},
    {"animator::spring_settles_on_the_target", spring_settles_on_the_target},
    {"animator::tweens_sample_delay_progress_and_finish_once", tweens_sample_delay_progress_and_finish_once},
    {"animator::starting_again_replaces_and_cancel_reports_the_current_value",
     starting_again_replaces_and_cancel_reports_the_current_value},
    {"navigation::a_push_slides_the_new_route_in_and_reports_the_end",
     a_push_slides_the_new_route_in_and_reports_the_end},
    {"tabs::tabs_build_a_bar_and_switch_scenes", tabs_build_a_bar_and_switch_scenes},
    {"header::a_header_shows_the_title_and_a_back_button", a_header_shows_the_title_and_a_back_button},
    {"coverage::covered_listeners_hear_once_per_change", covered_listeners_hear_once_per_change},
    {"modal::snap_points_read_a_count_and_fractions", snap_points_read_a_count_and_fractions},
};
const size_t pd_presenter_test_count = sizeof pd_presenter_tests / sizeof pd_presenter_tests[0];

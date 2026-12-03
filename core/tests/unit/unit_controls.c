/* C ports of the #[cfg(test)] tests of controls.rs, driven over a scene as
 * testing.rs `Harness` does. The private fields the Rust tests read
 * (`dots`, `spinning`) come through pd_controls_dots / pd_controls_spinning. */
#include "../parity/trace.h"
#include "pd_controls.h"
#include "pd_keys.h"
#include "test.h"

typedef struct tree_node {
    uint64_t id, parent;
    uint8_t kind;
    pd_propmap props; /* borrowed by the mutation */
    pd_rect frame;
} tree_node;

typedef struct harness {
    pd_scene scene;
    pd_animator animator;
    pd_timers timers;
    pd_out_events events;
    pd_host_commands commands;
    uint64_t now_ms;
    pam_desktop_size viewport;
} harness;

static void harness_init(harness *h, tree_node *nodes, size_t count) {
    memset(h, 0, sizeof *h);
    pd_scene_init(&h->scene);
    pd_animator_init(&h->animator);
    pam_mutation *mutations = pd_xcalloc(count * 2 + 1, sizeof(pam_mutation));
    pam_node *created = pd_xcalloc(count, sizeof(pam_node));
    size_t n = 0;
    mutations[n].kind = PAM_MUTATION_SET_ROOT;
    mutations[n++].id = nodes[0].id;
    for (size_t i = 0; i < count; i++) {
        uint32_t index = 0;
        for (size_t j = 0; j < i; j++) {
            index += nodes[j].parent == nodes[i].parent;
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
    free(mutations);
    free(created);
    for (size_t i = 0; i < count; i++) {
        pd_propmap_free(&nodes[i].props);
    }
    h->viewport.width = nodes[0].frame.width;
    h->viewport.height = nodes[0].frame.height;
}

static void harness_free(harness *h) {
    pd_scene_free(&h->scene);
    pd_animator_release(&h->animator);
    pd_timers_free(&h->timers);
    pd_out_events_free(&h->events);
    pd_host_commands_free(&h->commands);
}

static pd_ctx harness_ctx(harness *h) {
    pd_ctx ctx = {&h->scene, &h->animator, &h->timers, &h->events, &h->commands, h->now_ms, h->viewport, false};
    return ctx;
}

/* controls.rs tests `settle` */
static void settle(harness *h, pd_controller *controls) {
    for (int round = 0; round < 4; round++) {
        size_t count;
        pd_change *changes = pd_scene_take_changes(&h->scene, &count);
        if (count == 0) {
            free(changes);
            break;
        }
        for (size_t i = 0; i < count; i++) {
            pd_ctx ctx = harness_ctx(h);
            pd_controls_on_change(controls, &ctx, &changes[i]);
        }
        free(changes);
        pd_ctx ctx = harness_ctx(h);
        pd_controls_after_commit(controls, &ctx);
    }
}

static void flush(harness *h) {
    pd_trace trace;
    pd_trace_init(&trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    pd_scene_flush(&h->scene, &backend, 1);
    pd_trace_free(&trace);
}

static void set_bool(harness *h, uint64_t id, uint16_t key, bool value) {
    pam_value v = pd_value_boolean(value);
    pd_scene_set_prop(&h->scene, id, key, &v);
}

/* Copies the dots: the controller may free its vector. */
static size_t copy_dots(pd_controller *controls, uint64_t id, bool button, pd_node_id out[8]) {
    const pd_id_vec *dots = pd_controls_dots(controls, id, button);
    size_t n = dots ? dots->len : 0;
    for (size_t i = 0; i < n && i < 8; i++) {
        out[i] = dots->items[i];
    }
    return n;
}

static int64_t background_of(harness *h, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(&h->scene, id);
    int64_t value = -1;
    if (node) {
        pd_props_integer(pd_scene_node_props(node), PD_KEY_BACKGROUND_COLOR, &value);
    }
    return value;
}

static void loading_button_uses_native_spinner_and_restores_its_label(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_VIEW, {0}, pd_rect_new(0.0f, 0.0f, 240.0f, 80.0f)},
        {2, 1, PD_KIND_BUTTON, {0}, pd_rect_new(0.0f, 0.0f, 240.0f, 48.0f)},
    };
    pm_str(&nodes[1].props, PD_KEY_TEXT, "Save");
    pm_bool(&nodes[1].props, PD_KEY_LOADING, true);
    pm_int(&nodes[1].props, PD_KEY_TEXT_COLOR, 0xFFFFFFFF);
    harness h;
    harness_init(&h, nodes, 2);
    pd_controller *controls = pd_controls_create(true);
    settle(&h, controls);

    pd_node_id dots[8];
    size_t count = copy_dots(controls, 2, true, dots);
    flush(&h);
    CHECK(count == 8);
    bool all = count == 8;
    for (size_t i = 0; i < count && all; i++) {
        const pd_scene_node *node = pd_scene_node_get(&h.scene, dots[i]);
        all = node && node->kind == PD_KIND_VIEW && node->parent == 2;
    }
    CHECK(all);
    if (count == 8) {
        CHECK(!pd_rect_eq(pd_scene_node_get(&h.scene, dots[0])->frame, pd_scene_node_get(&h.scene, dots[4])->frame));
    }
    CHECK(pd_controls_spinning(controls, 2, true));
    pd_text_block block;
    bool has_text = pd_scene_text_block(&h.scene, 2, &block);
    if (has_text) {
        pd_text_block_free(&block);
    }
    CHECK(!has_text);

    set_bool(&h, 2, PD_KEY_LOADING, false);
    settle(&h, controls);
    bool gone = true;
    for (size_t i = 0; i < count; i++) {
        gone = gone && pd_scene_node_get(&h.scene, dots[i]) == NULL;
    }
    CHECK(gone);
    has_text = pd_scene_text_block(&h.scene, 2, &block);
    CHECK(has_text);
    if (has_text) {
        pd_string plain = {0};
        pd_text_block_plain_text(&block, &plain);
        CHECK(plain.len == 4 && memcmp(plain.ptr, "Save", 4) == 0);
        free(plain.ptr);
        pd_text_block_free(&block);
    }
    pd_controls_free(controls);
    harness_free(&h);
}

static void activity_indicator_animates_dots_without_transforming_native_container(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_VIEW, {0}, pd_rect_new(0.0f, 0.0f, 100.0f, 42.0f)},
        {2, 1, PD_KIND_ACTIVITY_INDICATOR, {0}, pd_rect_new(12.0f, 12.0f, 16.0f, 16.0f)},
    };
    pm_int(&nodes[1].props, PD_KEY_PROGRESS_COLOR, 0xFF022C22);
    harness h;
    harness_init(&h, nodes, 2);
    pd_controller *controls = pd_controls_create(true);
    settle(&h, controls);
    pd_node_id dots[8];
    size_t count = copy_dots(controls, 2, false, dots);
    CHECK(count == 8);
    pd_ctx ctx = harness_ctx(&h);
    pd_controls_on_sample(controls, &ctx, 2, 90.0f, false);
    CHECK(pd_affine_eq(pd_scene_layer_override(&h.scene, 2, PD_LAYER_SLOT_PRESENTER).transform, PD_AFFINE_IDENTITY));
    if (count == 8) {
        int64_t first = background_of(&h, dots[0]);
        int64_t active = background_of(&h, dots[2]);
        CHECK(active == 0xFF022C22);
        CHECK(first != active);
    }
    set_bool(&h, 2, PD_KEY_ACTIVITY_ANIMATING, false);
    settle(&h, controls);
    CHECK(!pd_controls_spinning(controls, 2, false));
    bool gone = true;
    for (size_t i = 0; i < count; i++) {
        gone = gone && pd_scene_node_get(&h.scene, dots[i]) == NULL;
    }
    CHECK(gone);
    pd_controls_free(controls);
    harness_free(&h);
}

static void stopped_activity_indicator_can_restart_after_its_own_hidden_state(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_VIEW, {0}, pd_rect_new(0.0f, 0.0f, 80.0f, 40.0f)},
        {2, 1, PD_KIND_ACTIVITY_INDICATOR, {0}, pd_rect_new(0.0f, 0.0f, 20.0f, 20.0f)},
    };
    pm_bool(&nodes[1].props, PD_KEY_ACTIVITY_ANIMATING, false);
    harness h;
    harness_init(&h, nodes, 2);
    pd_controller *controls = pd_controls_create(true);
    settle(&h, controls);
    CHECK(!pd_controls_spinning(controls, 2, false));

    set_bool(&h, 2, PD_KEY_ACTIVITY_ANIMATING, true);
    settle(&h, controls);
    CHECK(pd_controls_spinning(controls, 2, false));
    const pd_id_vec *dots = pd_controls_dots(controls, 2, false);
    CHECK(dots && dots->len == 8);
    pd_controls_free(controls);
    harness_free(&h);
}

const pd_test pd_controls_tests[] = {
    {"controls::loading_button_uses_native_spinner_and_restores_its_label",
     loading_button_uses_native_spinner_and_restores_its_label},
    {"controls::activity_indicator_animates_dots_without_transforming_native_container",
     activity_indicator_animates_dots_without_transforming_native_container},
    {"controls::stopped_activity_indicator_can_restart_after_its_own_hidden_state",
     stopped_activity_indicator_can_restart_after_its_own_hidden_state},
};
const size_t pd_controls_test_count = sizeof pd_controls_tests / sizeof pd_controls_tests[0];

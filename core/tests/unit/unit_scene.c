/* C ports of scene.rs's #[cfg(test)] tests. The Rust RecordingBackend does
 * not record set_text_geometry, set_key_capture and set_text_input (trait
 * defaults), so `take()` below leaves those lines out. */
#include <float.h>

#include "../parity/trace.h"
#include "pd_frame_dump.h"
#include "pd_keys.h"
#include "pd_scene.h"
#include "test.h"

/* ---- mutation batches ----------------------------------------------------------- */

typedef struct batch {
    pam_mutation items[64];
    size_t len;
    pam_node nodes[16];
    size_t node_count;
    pam_property properties[16][8];
    pam_value values[16];
    size_t value_count;
} batch;

static pam_property prop_int(uint16_t key, int64_t value) {
    pam_property p = {key, pd_value_integer(value)};
    return p;
}
static pam_property prop_float(uint16_t key, double value) {
    pam_property p = {key, pd_value_float(value)};
    return p;
}
static pam_property prop_str(uint16_t key, const char *text) {
    pam_property p = {key, pd_value_string(pd_str_c(text))};
    return p;
}

static pam_mutation *next(batch *b, uint8_t kind) {
    pam_mutation *m = &b->items[b->len++];
    memset(m, 0, sizeof *m);
    m->kind = kind;
    return m;
}

static void b_node(batch *b, uint64_t id, uint64_t parent, uint32_t index, uint8_t kind, const pam_property *props,
                   size_t count) {
    size_t at = b->node_count++;
    pam_node *node = &b->nodes[at];
    memset(node, 0, sizeof *node);
    node->id = id;
    node->parent = parent;
    node->index = index;
    node->kind = kind;
    for (size_t i = 0; i < count; i++) {
        b->properties[at][i] = props[i];
    }
    node->properties = b->properties[at];
    node->property_count = (uint16_t)count;
    next(b, PAM_MUTATION_CREATE)->u.node = node;
}

static void b_layout(batch *b, uint64_t id, float x, float y, float width, float height) {
    pam_mutation *m = next(b, PAM_MUTATION_LAYOUT);
    m->id = id;
    m->u.frame.x = x;
    m->u.frame.y = y;
    m->u.frame.width = width;
    m->u.frame.height = height;
}

static void b_root(batch *b, uint64_t id) { next(b, PAM_MUTATION_SET_ROOT)->id = id; }
static void b_remove(batch *b, uint64_t id) { next(b, PAM_MUTATION_REMOVE)->id = id; }

static void b_update(batch *b, uint64_t id, uint16_t key, const pam_value *value) {
    pam_mutation *m = next(b, PAM_MUTATION_UPDATE);
    m->id = id;
    m->key = key;
    if (value) {
        b->values[b->value_count] = *value;
        m->has_value = 1;
        m->u.value = &b->values[b->value_count++];
    }
}

static void b_move(batch *b, uint64_t id, uint64_t parent, uint32_t index) {
    pam_mutation *m = next(b, PAM_MUTATION_MOVE);
    m->id = id;
    m->parent = parent;
    m->index = index;
}

static void b_apply(batch *b, pd_scene *scene) {
    pd_scene_apply(scene, b->items, b->len);
    memset(b, 0, sizeof *b);
}

/* ---- expectations over the trace ------------------------------------------------ */

static const char *line_frame(uint64_t id, float x, float y, float w, float h) {
    static char buffer[128];
    snprintf(buffer, sizeof buffer, "frame %llu %08x %08x %08x %08x", (unsigned long long)id, pd_f32_bits(x),
             pd_f32_bits(y), pd_f32_bits(w), pd_f32_bits(h));
    return buffer;
}

static const char *prefix(const char *name, uint64_t id) {
    static char buffer[64];
    snprintf(buffer, sizeof buffer, "%s %llu ", name, (unsigned long long)id);
    return buffer;
}

/* Lines RecordingBackend would have recorded, joined by '|', then clears. */
static char *take(pd_trace *trace) {
    pd_string out = {NULL, 0, 0};
    pd_string_push(&out, "", 0);
    const char *p = trace->lines.ptr;
    while (*p) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        bool skipped = (len >= 9 && memcmp(p, "textgeom ", 9) == 0) || (len >= 5 && memcmp(p, "keys ", 5) == 0) ||
                       (len >= 10 && memcmp(p, "textinput ", 10) == 0);
        if (!skipped) {
            if (out.len) {
                pd_string_push(&out, "|", 1);
            }
            pd_string_push(&out, p, len);
        }
        p += len + (end ? 1 : 0);
    }
    pd_trace_clear(trace);
    return pd_string_finish(&out);
}

static bool has_line(const pd_trace *trace, const char *line) { return pd_trace_position(trace, line) >= 0; }

/* Views created and not destroyed (RecordingBackend::views). */
static size_t live_views(const pd_trace *trace) {
    long created = (long)pd_trace_count(trace, "create "), destroyed = (long)pd_trace_count(trace, "destroy ");
    return (size_t)(created - destroyed);
}

static void mounted(pd_scene *scene, pd_trace *trace) {
    pd_scene_init(scene);
    pd_trace_init(trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_root(&b, 1);
    pam_property white[] = {prop_int(PD_KEY_BACKGROUND_COLOR, 0xFFFFFFFF)};
    b_node(&b, 1, 0, 0, PD_KIND_COLUMN, white, 1);
    pam_property hello[] = {prop_str(PD_KEY_TEXT, "Hello")};
    b_node(&b, 2, 1, 0, PD_KIND_TEXT, hello, 1);
    pam_property go[] = {prop_str(PD_KEY_TEXT, "Go")};
    b_node(&b, 3, 1, 1, PD_KIND_BUTTON, go, 1);
    b_layout(&b, 1, 0, 0, 400, 300);
    b_layout(&b, 2, 16, 16, 368, 20);
    b_layout(&b, 3, 16, 52, 368, 48);
    b_apply(&b, scene);
    pam_desktop_backend backend = pd_trace_backend(trace);
    pd_scene_flush(scene, &backend, PAM_DESKTOP_MAIN_WINDOW);
}

static void flush(pd_scene *scene, pd_trace *trace) {
    pam_desktop_backend backend = pd_trace_backend(trace);
    pd_scene_flush(scene, &backend, PAM_DESKTOP_MAIN_WINDOW);
}

static void done(pd_scene *scene, pd_trace *trace) {
    pd_scene_free(scene);
    pd_trace_free(trace);
}

static bool hit(const pd_scene *scene, float x, float y, uint64_t expected) {
    pd_node_id out;
    return pd_scene_hit_test(scene, pd_point_new(x, y), &out) && out == expected;
}

/* ---- tests ------------------------------------------------------------------------ */

static void mounts_a_tree_with_minimal_commands(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    CHECK(pd_scene_len(&scene) == 3);
    CHECK_STR(pd_trace_last(&trace, "children 1 "), "children 1 2 2 3");
    CHECK_STR(pd_trace_last(&trace, "frame 2 "), line_frame(2, 16, 16, 368, 20));
    CHECK_STR(pd_trace_last(&trace, "frame 3 "), line_frame(3, 16, 52, 368, 48));
    CHECK_STR(pd_trace_text(&trace, 2), "Hello");
    CHECK(pd_trace_count(&trace, "decoration ") == 1);
    CHECK(has_line(&trace, "root 1 1"));
    long p1 = pd_trace_position(&trace, "create 1 0"), p2 = pd_trace_position(&trace, "create 2 0"),
         p3 = pd_trace_position(&trace, "create 3 0");
    CHECK(p1 >= 0 && p1 < p2 && p2 < p3);
    done(&scene, &trace);
}

static void frame_dump_lists_layout_and_painted_frames(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    pd_string document = {NULL, 0, 0};
    pd_frame_dump_document(&scene, PAM_DESKTOP_MAIN_WINDOW, &document);
    const char *expected_hello =
        "{\"content\":[16.0,16.0,368.0,20.0],\"id\":2,\"kind\":\"Text\",\"label\":\"\",\"layout\":[16.0,16.0,368.0,20.0],"
        "\"painted\":[16.0,16.0,368.0,20.0],\"parent\":1,\"radius\":[0.0,0.0,0.0,0.0],\"testId\":\"\",\"text\":\"Hello\"}";
    CHECK(strstr(document.ptr, expected_hello) != NULL);
    size_t nodes = 0;
    for (const char *p = document.ptr; (p = strstr(p, "\"id\":")) != NULL; p++) {
        nodes++;
    }
    CHECK(nodes == 3);
    CHECK(!pd_frame_dump_enabled());
    pd_string_free(&document);
    done(&scene, &trace);
}

static void a_text_update_touches_only_that_view(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    free(take(&trace));
    batch b;
    memset(&b, 0, sizeof b);
    pam_value bye = pd_value_string(pd_str_c("Bye"));
    b_update(&b, 2, PD_KEY_TEXT, &bye);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    char *taken = take(&trace);
    CHECK(strncmp(taken, "text 2 ", 7) == 0 && strchr(taken, '|') == NULL);
    free(taken);
    CHECK_STR(pd_trace_text(&trace, 2), "Bye");
    pam_value white = pd_value_integer(0xFFFFFFFF);
    b_update(&b, 1, PD_KEY_BACKGROUND_COLOR, &white);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    taken = take(&trace);
    CHECK_STR(taken, "");
    free(taken);
    done(&scene, &trace);
}

static void children_frames_are_relative_to_their_parent(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    free(take(&trace));
    batch b;
    memset(&b, 0, sizeof b);
    b_layout(&b, 1, 10, 20, 400, 300);
    b_layout(&b, 2, 26, 36, 368, 20);
    b_layout(&b, 3, 26, 72, 368, 48);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    char *taken = take(&trace);
    CHECK_STR(taken, line_frame(1, 10, 20, 400, 300));
    free(taken);
    b_layout(&b, 1, 0, 0, 400, 300);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK(has_line(&trace, line_frame(2, 26, 36, 368, 20)));
    done(&scene, &trace);
}

static void removes_subtrees_children_first_and_reorders_by_z_index(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_node(&b, 4, 3, 0, PD_KIND_VIEW, NULL, 0);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    free(take(&trace));
    b_remove(&b, 3);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    char *taken = take(&trace);
    CHECK_STR(taken, "destroy 4|destroy 3|children 1 1 2");
    free(taken);
    CHECK(pd_scene_len(&scene) == 2);
    b_node(&b, 5, 1, 1, PD_KIND_VIEW, NULL, 0);
    pam_value z = pd_value_integer(3);
    b_update(&b, 2, PD_KEY_Z_INDEX, &z);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK_STR(pd_trace_last(&trace, "children 1 "), "children 1 2 5 2");
    done(&scene, &trace);
}

static void moves_a_node_between_parents(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_node(&b, 4, 1, 2, PD_KIND_VIEW, NULL, 0);
    b_layout(&b, 4, 0, 100, 400, 100);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    b_move(&b, 2, 4, 0);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK_STR(pd_trace_last(&trace, "children 4 "), "children 4 1 2");
    CHECK_STR(pd_trace_last(&trace, "children 1 "), "children 1 2 3 4");
    CHECK_STR(pd_trace_last(&trace, "frame 2 "), line_frame(2, 16, -84, 368, 20));
    done(&scene, &trace);
}

static void scroll_views_receive_their_content_extent(void) {
    pd_scene scene;
    pd_trace trace;
    pd_scene_init(&scene);
    pd_trace_init(&trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_root(&b, 1);
    pam_property padding[] = {prop_int(PD_KEY_PADDING_BOTTOM, 24)};
    b_node(&b, 1, 0, 0, PD_KIND_SCROLL, padding, 1);
    b_node(&b, 2, 1, 0, PD_KIND_COLUMN, NULL, 0);
    b_layout(&b, 1, 0, 0, 300, 200);
    b_layout(&b, 2, 0, 0, 300, 900);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK(has_line(&trace, "create 1 1"));
    char line[96];
    snprintf(line, sizeof line, "scrollcontent 1 %08x %08x", pd_f32_bits(300), pd_f32_bits(924));
    CHECK(has_line(&trace, line));
    free(take(&trace));
    b_layout(&b, 2, 0, 0, 300, 1200);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    snprintf(line, sizeof line, "scrollcontent 1 %08x %08x", pd_f32_bits(300), pd_f32_bits(1224));
    CHECK(has_line(&trace, line));
    done(&scene, &trace);
}

static void unaligned_text_follows_its_flex_parent(void) {
    pd_scene scene;
    pd_trace trace;
    pd_scene_init(&scene);
    pd_trace_init(&trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_root(&b, 1);
    pam_property column[] = {prop_int(PD_KEY_ALIGN_ITEMS, 2)};
    b_node(&b, 1, 0, 0, PD_KIND_COLUMN, column, 1);
    pam_property centered[] = {prop_str(PD_KEY_TEXT, "Centered")};
    b_node(&b, 2, 1, 0, PD_KIND_TEXT, centered, 1);
    pam_property end[] = {prop_str(PD_KEY_TEXT, "End"), prop_int(PD_KEY_TEXT_ALIGN, 3)};
    b_node(&b, 3, 1, 1, PD_KIND_TEXT, end, 2);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK(pd_trace_text_align(&trace, 2) == PAM_DESKTOP_TEXT_ALIGN_CENTER);
    CHECK(pd_trace_text_align(&trace, 3) == PAM_DESKTOP_TEXT_ALIGN_END);
    b_update(&b, 1, PD_KEY_ALIGN_ITEMS, NULL);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK(pd_trace_text_align(&trace, 2) == PAM_DESKTOP_TEXT_ALIGN_START);
    done(&scene, &trace);
}

static void clearing_destroys_every_view(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    pd_scene_clear(&scene, &backend);
    CHECK(pd_scene_is_empty(&scene));
    CHECK(live_views(&trace) == 0);
    done(&scene, &trace);
}

static void layer_overrides_compose_with_properties(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    free(take(&trace));
    pd_layer_override presenter = {0.5f, pd_affine_translation(100, 0), false};
    pd_scene_set_layer_override(&scene, 2, PD_LAYER_SLOT_PRESENTER, presenter);
    batch b;
    memset(&b, 0, sizeof b);
    pam_value half = pd_value_float(0.5);
    b_update(&b, 2, PD_KEY_OPACITY, &half);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    pd_layer_state layer = pd_scene_node_get(&scene, 2)->layer;
    CHECK(layer.opacity == 0.25f);
    CHECK(pd_affine_eq(layer.transform, pd_affine_translation(100, 0)));
    pd_scene_set_layer_override(&scene, 2, PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_HIDDEN);
    flush(&scene, &trace);
    CHECK(!pd_scene_node_get(&scene, 2)->layer.visible);
    CHECK(hit(&scene, 20, 20, 1));
    pd_scene_set_layer_override(&scene, 2, PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_NONE);
    flush(&scene, &trace);
    CHECK(hit(&scene, 20, 20, 2));
    done(&scene, &trace);
}

static void synthetic_nodes_paint_above_engine_children_and_carry_actions(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    pd_propmap props = {NULL, 0, 0};
    pm_int(&props, PD_KEY_BACKGROUND_COLOR, 0xFF112233);
    pd_action action = {PD_ACTION_TAB_SELECT, 1, 2, 0};
    pd_node_id bar = pd_scene_add_synthetic(&scene, 1, PD_KIND_VIEW, &props, pd_rect_new(0, 236, 400, 64), 0, &action);
    flush(&scene, &trace);
    char line[128];
    snprintf(line, sizeof line, "children 1 3 2 3 %llu", (unsigned long long)bar);
    CHECK_STR(pd_trace_last(&trace, "children 1 "), line);
    CHECK_STR(pd_trace_last(&trace, prefix("frame", bar)), line_frame(bar, 0, 236, 400, 64));
    CHECK(hit(&scene, 10, 250, bar));
    CHECK(pd_scene_node_is_pressable(pd_scene_node_get(&scene, bar)));
    pd_scene_remove_synthetic(&scene, bar);
    flush(&scene, &trace);
    CHECK_STR(pd_trace_last(&trace, "children 1 "), "children 1 2 2 3");
    snprintf(line, sizeof line, "destroy %llu", (unsigned long long)bar);
    CHECK(has_line(&trace, line));
    done(&scene, &trace);
}

static void modals_are_presented_as_window_overlays(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_node(&b, 9, 3, 0, PD_KIND_MODAL, NULL, 0);
    b_node(&b, 10, 9, 0, PD_KIND_VIEW, NULL, 0);
    b_layout(&b, 9, 0, 0, 400, 300);
    b_layout(&b, 10, 100, 100, 200, 100);
    b_apply(&b, &scene);
    pd_node_id overlays[] = {9};
    pd_scene_set_overlays(&scene, overlays, 1);
    flush(&scene, &trace);
    const char *children3 = pd_trace_last(&trace, "children 3 ");
    CHECK(children3 == NULL || strcmp(children3, "children 3 0") == 0);
    CHECK_STR(pd_trace_last(&trace, "frame 9 "), line_frame(9, 0, 0, 400, 300));
    CHECK(has_line(&trace, "overlays 1 1 9"));
    CHECK(hit(&scene, 150, 150, 10));
    CHECK(hit(&scene, 10, 10, 9));
    b_remove(&b, 9);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    size_t count;
    pd_scene_overlays(&scene, &count);
    CHECK(count == 0);
    done(&scene, &trace);
}

static void pointer_events_updates_reach_native_targeting(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    const char *expected[] = {"pointer 3 1 1", "pointer 3 0 0", "pointer 3 0 1", "pointer 3 1 0"};
    for (int mode = 1; mode <= 4; mode++) {
        pam_value value = pd_value_integer(mode);
        pd_scene_set_prop(&scene, 3, PD_KEY_POINTER_EVENTS, &value);
        pd_trace_clear(&trace);
        flush(&scene, &trace);
        CHECK(has_line(&trace, expected[mode - 1]));
    }
    pd_scene_set_prop(&scene, 3, PD_KEY_POINTER_EVENTS, NULL);
    pd_trace_clear(&trace);
    flush(&scene, &trace);
    CHECK(has_line(&trace, "pointer 3 1 1"));
    done(&scene, &trace);
}

static void hit_testing_honours_scroll_offsets_pointer_events_and_transforms(void) {
    pd_scene scene;
    pd_trace trace;
    pd_scene_init(&scene);
    pd_trace_init(&trace);
    batch b;
    memset(&b, 0, sizeof b);
    b_root(&b, 1);
    b_node(&b, 1, 0, 0, PD_KIND_SCROLL, NULL, 0);
    pam_property box_none[] = {prop_int(PD_KEY_POINTER_EVENTS, 3)};
    b_node(&b, 2, 1, 0, PD_KIND_COLUMN, box_none, 1);
    b_node(&b, 3, 2, 0, PD_KIND_VIEW, NULL, 0);
    pam_property moved[] = {prop_float(PD_KEY_TRANSLATION_X, 50.0)};
    b_node(&b, 4, 2, 1, PD_KIND_VIEW, moved, 1);
    b_layout(&b, 1, 0, 0, 200, 100);
    b_layout(&b, 2, 0, 0, 200, 400);
    b_layout(&b, 3, 0, 300, 100, 50);
    b_layout(&b, 4, 0, 0, 40, 40);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    CHECK(hit(&scene, 150, 80, 1));
    CHECK(hit(&scene, 10, 10, 1));
    CHECK(hit(&scene, 60, 10, 4));
    pd_scene_set_scroll_offset(&scene, 1, pd_point_new(0, 290));
    CHECK(hit(&scene, 10, 20, 3));
    CHECK(pd_point_eq(pd_scene_window_origin(&scene, 3), pd_point_new(0, 10)));
    for (uint64_t id = 3; id <= 4; id++) {
        pd_rect frame = pd_scene_node_get(&scene, id)->frame;
        pd_point center = pd_point_new(frame.x + frame.width / 2.0f, frame.y + frame.height / 2.0f);
        pd_point shown = pd_scene_window_point(&scene, id, center);
        if (shown.y >= 0.0f) {
            CHECK(hit(&scene, shown.x, shown.y, id));
        }
    }
    done(&scene, &trace);
}

static void style_overlays_win_while_resolving_paint_state(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    free(take(&trace));
    pd_propmap overlay = {NULL, 0, 0};
    pm_int(&overlay, PD_KEY_BACKGROUND_COLOR, 0xFF0000FF);
    pd_scene_set_style_overlay(&scene, 1, PD_STYLE_LAYER_INTERACTION, &overlay);
    flush(&scene, &trace);
    CHECK(pd_color_eq(pd_scene_node_get(&scene, 1)->decoration.background, pd_color_from_argb(0xFF0000FFu)));
    pd_scene_set_style_overlay(&scene, 1, PD_STYLE_LAYER_INTERACTION, NULL);
    flush(&scene, &trace);
    CHECK(pd_color_eq(pd_scene_node_get(&scene, 1)->decoration.background, PD_COLOR_WHITE));
    done(&scene, &trace);
}

static bool has_motion(const pd_change *changes, size_t count, uint64_t id, pd_motion_property property,
                       bool has_previous, float previous) {
    for (size_t i = 0; i < count; i++) {
        if (changes[i].kind == PD_CHANGE_MOTION && changes[i].id == id && changes[i].property == property &&
            changes[i].has_previous == has_previous && (!has_previous || changes[i].previous == previous)) {
            return true;
        }
    }
    return false;
}

static void motion_values_replace_properties_and_report_previous_values(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    size_t count;
    free(pd_scene_take_changes(&scene, &count));
    batch b;
    memset(&b, 0, sizeof b);
    pam_value value = pd_value_float(0.4);
    b_update(&b, 2, PD_KEY_OPACITY, &value);
    b_apply(&b, &scene);
    pd_change *changes = pd_scene_take_changes(&scene, &count);
    CHECK(has_motion(changes, count, 2, PD_MOTION_OPACITY, false, 0));
    free(changes);
    value = pd_value_float(0.8);
    b_update(&b, 2, PD_KEY_OPACITY, &value);
    b_apply(&b, &scene);
    changes = pd_scene_take_changes(&scene, &count);
    CHECK(has_motion(changes, count, 2, PD_MOTION_OPACITY, true, 0.4f));
    free(changes);
    CHECK(pd_scene_displayed(&scene, 2, PD_MOTION_OPACITY) == 0.8f);
    CHECK(pd_scene_displayed(&scene, 2, PD_MOTION_SCALE_X) == 1.0f);
    pd_motion_values motion;
    memset(&motion, 0, sizeof motion);
    pd_motion_values_set(&motion, PD_MOTION_OPACITY, true, 0.1f);
    pd_motion_values_set(&motion, PD_MOTION_TRANSLATE_X, true, 30.0f);
    pd_scene_set_motion(&scene, 2, motion);
    flush(&scene, &trace);
    pd_layer_state layer = pd_scene_node_get(&scene, 2)->layer;
    CHECK(layer.opacity == 0.1f);
    CHECK(pd_affine_eq(layer.transform, pd_affine_translation(30, 0)));
    CHECK(pd_scene_displayed(&scene, 2, PD_MOTION_OPACITY) == 0.1f);
    memset(&motion, 0, sizeof motion);
    pd_scene_set_motion(&scene, 2, motion);
    flush(&scene, &trace);
    CHECK(pd_scene_node_get(&scene, 2)->layer.opacity == 0.8f);
    done(&scene, &trace);
}

static void changes_are_reported_once(void) {
    pd_scene scene;
    pd_trace trace;
    mounted(&scene, &trace);
    size_t count;
    pd_change *changes = pd_scene_take_changes(&scene, &count);
    bool created = false, framed = false;
    for (size_t i = 0; i < count; i++) {
        created |= changes[i].kind == PD_CHANGE_CREATED && changes[i].id == 2 && changes[i].node_kind == PD_KIND_TEXT;
        framed |= changes[i].kind == PD_CHANGE_FRAME && changes[i].id == 3;
    }
    CHECK(created && framed);
    free(changes);
    batch b;
    memset(&b, 0, sizeof b);
    pam_value hello = pd_value_string(pd_str_c("Hello"));
    pam_value size = pd_value_integer(20);
    b_update(&b, 2, PD_KEY_TEXT, &hello);
    b_update(&b, 2, PD_KEY_FONT_SIZE, &size);
    b_remove(&b, 3);
    b_apply(&b, &scene);
    changes = pd_scene_take_changes(&scene, &count);
    CHECK(count == 3);
    if (count == 3) {
        CHECK(changes[0].kind == PD_CHANGE_UPDATED && changes[0].id == 2 && changes[0].key == PD_KEY_FONT_SIZE);
        CHECK(changes[1].kind == PD_CHANGE_CHILDREN && changes[1].id == 1);
        CHECK(changes[2].kind == PD_CHANGE_REMOVED && changes[2].id == 3 && changes[2].node_kind == PD_KIND_BUTTON);
    }
    free(changes);
    changes = pd_scene_take_changes(&scene, &count);
    CHECK(count == 0);
    free(changes);
    done(&scene, &trace);
}

/* Border widths of the last decoration pushed for `id` (zero when none). */
static void last_border(const pd_trace *trace, uint64_t id, float widths[4]) {
    memset(widths, 0, sizeof(float) * 4);
    const char *line = pd_trace_last(trace, prefix("decoration", id));
    if (!line) {
        return;
    }
    /* decoration <id> #bg <gradient count 0> <radii x4> <widths x4> ... */
    char tokens[64][24];
    int n = 0;
    for (const char *p = line; *p && n < 64;) {
        while (*p == ' ') {
            p++;
        }
        int k = 0;
        while (*p && *p != ' ' && k < 23) {
            tokens[n][k++] = *p++;
        }
        tokens[n][k] = '\0';
        n++;
    }
    if (n < 12 || strcmp(tokens[3], "0") != 0) {
        return;
    }
    for (int i = 0; i < 4; i++) {
        uint32_t bits = (uint32_t)strtoul(tokens[8 + i], NULL, 16);
        widths[i] = pd_f32_from_bits(bits);
    }
}

static void collapsed_grid_lines_are_painted_by_the_cell_holding_their_pixels(void) {
    pd_scene scene;
    pd_trace trace;
    pd_scene_init(&scene);
    pd_trace_init(&trace);
    batch b;
    memset(&b, 0, sizeof b);
    pam_property cell[] = {prop_int(PD_KEY_TABLE_DISPLAY, 4), prop_int(PD_KEY_BORDER_BOTTOM_WIDTH, 1),
                           prop_int(PD_KEY_BORDER_BOTTOM_COLOR, 0xFF1F2A36)};
    pam_property table[] = {prop_int(PD_KEY_TABLE_DISPLAY, 1), prop_int(PD_KEY_BORDER_COLLAPSE, 2)};
    pam_property row[] = {prop_int(PD_KEY_TABLE_DISPLAY, 3)};
    b_root(&b, 1);
    b_node(&b, 1, 0, 0, PD_KIND_COLUMN, table, 2);
    b_node(&b, 2, 1, 0, PD_KIND_ROW, row, 1);
    b_node(&b, 3, 1, 1, PD_KIND_ROW, row, 1);
    b_node(&b, 4, 2, 0, PD_KIND_COLUMN, cell, 3);
    b_node(&b, 5, 3, 0, PD_KIND_COLUMN, cell, 3);
    b_layout(&b, 1, 0, 0, 400, 300);
    b_layout(&b, 2, 0, 16.42f, 400, 61);
    b_layout(&b, 3, 0, 77.42f, 400, 61);
    b_layout(&b, 4, 0, 16.42f, 400, 61);
    b_layout(&b, 5, 0, 77.42f, 400, 61);
    b_apply(&b, &scene);
    flush(&scene, &trace);
    float widths[4];
    last_border(&trace, 4, widths);
    CHECK(widths[0] == 0 && widths[1] == 0 && widths[2] == 0 && widths[3] == 0);
    last_border(&trace, 5, widths);
    CHECK(widths[1] == 1.0f);
    CHECK(widths[3] == 1.0f);
    done(&scene, &trace);
}

#define T(name) {#name, name}

const pd_test pd_scene_tests[] = {
    T(mounts_a_tree_with_minimal_commands),
    T(frame_dump_lists_layout_and_painted_frames),
    T(a_text_update_touches_only_that_view),
    T(children_frames_are_relative_to_their_parent),
    T(removes_subtrees_children_first_and_reorders_by_z_index),
    T(moves_a_node_between_parents),
    T(scroll_views_receive_their_content_extent),
    T(unaligned_text_follows_its_flex_parent),
    T(clearing_destroys_every_view),
    T(layer_overrides_compose_with_properties),
    T(synthetic_nodes_paint_above_engine_children_and_carry_actions),
    T(modals_are_presented_as_window_overlays),
    T(pointer_events_updates_reach_native_targeting),
    T(hit_testing_honours_scroll_offsets_pointer_events_and_transforms),
    T(style_overlays_win_while_resolving_paint_state),
    T(motion_values_replace_properties_and_report_previous_values),
    T(changes_are_reported_once),
    T(collapsed_grid_lines_are_painted_by_the_cell_holding_their_pixels),
};
const size_t pd_scene_test_count = sizeof pd_scene_tests / sizeof pd_scene_tests[0];

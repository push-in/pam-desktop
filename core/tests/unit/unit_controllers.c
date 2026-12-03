/* C ports of crates/pam-desktop-ui/tests/controllers.rs: controllers driven
 * directly over a scene (the toast, marquee and observer cases are in
 * unit_chrome.c, the dialog cases in unit_presenter.c). */
#include "../parity/trace.h"
#include "harness.h"
#include "pd_drag_drop.h"
#include "pd_gestures.h"
#include "pd_interaction.h"
#include "pd_keys.h"
#include "pd_motion.h"
#include "pd_scrolling.h"
#include "pd_windows.h"
#include "pd_wiremap.h"
#include "test.h"

#define MAIN PAM_DESKTOP_MAIN_WINDOW

static pd_rect R(float x, float y, float w, float h) { return pd_rect_new(x, y, w, h); }

/* `Harness::pointer`: a primary-button event at a window position. */
static pam_desktop_pointer_event pointer(const harness *h, pam_desktop_pointer_phase phase, float x, float y) {
    pam_desktop_pointer_event event;
    memset(&event, 0, sizeof event);
    event.window = MAIN;
    event.phase = phase;
    event.position.x = x;
    event.position.y = y;
    event.button = PAM_DESKTOP_POINTER_PRIMARY;
    event.click_count = 1;
    event.time_ms = h->now_ms;
    return event;
}

static pd_point P(float x, float y) {
    pd_point p = {x, y};
    return p;
}

static pam_desktop_point AP(float x, float y) {
    pam_desktop_point p = {x, y};
    return p;
}

static pam_desktop_str S(const char *text) {
    pam_desktop_str s = {text, strlen(text)};
    return s;
}

static bool kinds(const harness *h, const uint16_t *expected, size_t count) {
    if (h->events.len != count) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (h->events.items[i].kind != expected[i]) {
            return false;
        }
    }
    return true;
}

static bool has_scroll_to(const harness *h, uint64_t id, float x, float y) {
    for (size_t i = 0; i < h->commands.len; i++) {
        const pd_host_command *c = &h->commands.items[i];
        if (c->kind == PD_COMMAND_SCROLL_TO && c->id == id && c->point.x == x && c->point.y == y && !c->flag) {
            return true;
        }
    }
    return false;
}

static bool int_prop(harness *h, uint64_t id, uint16_t key, int64_t *out) {
    pd_props props;
    return pd_scene_effective_props(&h->scene, id, &props) && pd_props_integer(props, key, out);
}

static bool num_prop(harness *h, uint64_t id, uint16_t key, float *out) {
    pd_props props;
    return pd_scene_effective_props(&h->scene, id, &props) && pd_props_number(props, key, out);
}

static bool has_prop(harness *h, uint64_t id, uint16_t key) {
    pd_props props;
    return pd_scene_effective_props(&h->scene, id, &props) && pd_props_has(props, key);
}

static void set_bool(harness *h, uint64_t id, uint16_t key, bool value) {
    pam_value v = pd_value_boolean(value);
    pd_scene_set_prop(&h->scene, id, key, &v);
}

static void set_int(harness *h, uint64_t id, uint16_t key, int64_t value) {
    pam_value v = pd_value_integer(value);
    pd_scene_set_prop(&h->scene, id, key, &v);
}

static void flush_scene(harness *h) {
    pd_trace trace;
    pd_trace_init(&trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    pd_scene_flush(&h->scene, &backend, MAIN);
    pd_trace_free(&trace);
}

static void drop_changes(harness *h) {
    size_t count;
    free(pd_scene_take_changes(&h->scene, &count));
}

static pd_change change(pd_change_kind kind, uint64_t id, uint8_t node_kind, uint16_t key) {
    pd_change c;
    memset(&c, 0, sizeof c);
    c.kind = kind;
    c.id = id;
    c.node_kind = node_kind;
    c.key = key;
    return c;
}

/* ---- tests -------------------------------------------------------------------------- */

static void unused_native_wheel_reaches_scroller_below_transparent_portal(void) {
    tree_node nodes[4] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_SCROLL, {0}, R(0, 0, 400, 300)},
        {3, 2, PD_KIND_COLUMN, {0}, R(0, 0, 400, 900)},
        {4, 1, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
    };
    pm_int(&nodes[3].props, PD_KEY_POINTER_EVENTS, 3);
    harness h;
    harness_init(&h, nodes, 4);
    pd_scrolling *scrolling = pd_scrolling_new();
    pd_ctx ctx = harness_ctx(&h);
    CHECK(pd_scrolling_on_wheel(scrolling, &ctx, P(200, 150), P(0, 100)));
    CHECK(has_scroll_to(&h, 2, 0, 100));
    pd_host_commands_clear(&h.commands);
    ctx = harness_ctx(&h);
    CHECK(!pd_scrolling_on_wheel(scrolling, &ctx, P(200, 150), P(0, -100)));
    CHECK(h.commands.len == 0);
    ctx = harness_ctx(&h);
    CHECK(!pd_scrolling_on_wheel(scrolling, &ctx, P(200, 150), P(0, NAN)));
    set_bool(&h, 2, PD_KEY_SCROLL_ENABLED, false);
    ctx = harness_ctx(&h);
    CHECK(!pd_scrolling_on_wheel(scrolling, &ctx, P(200, 150), P(0, 100)));
    set_bool(&h, 2, PD_KEY_SCROLL_ENABLED, true);
    set_int(&h, 4, PD_KEY_POINTER_EVENTS, 1);
    /* An opaque overlay must block underlying scrolling. */
    ctx = harness_ctx(&h);
    CHECK(!pd_scrolling_on_wheel(scrolling, &ctx, P(200, 150), P(0, 100)));
    pd_scrolling_free(scrolling);
    harness_free(&h);
}

static void a_draggable_node_starts_a_drag_past_the_threshold_and_a_target_receives_the_drop(void) {
    tree_node nodes[3] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_PRESSABLE, {0}, R(10, 10, 100, 40)},
        {3, 1, PD_KIND_PRESSABLE, {0}, R(200, 10, 150, 200)},
    };
    pm_bool(&nodes[1].props, PD_KEY_DRAGGABLE, true);
    pm_str(&nodes[1].props, PD_KEY_DRAG_DATA, "card-7");
    pm_bool(&nodes[1].props, PD_KEY_ON_DRAG_START, true);
    pm_bool(&nodes[1].props, PD_KEY_ON_DRAG_END, true);
    pm_bool(&nodes[2].props, PD_KEY_DROP_ENABLED, true);
    pm_bool(&nodes[2].props, PD_KEY_ON_DROP, true);
    harness h;
    harness_init(&h, nodes, 3);
    pd_controller *drag = pd_drag_drop_new(NULL);
    pam_desktop_pointer_event down = pointer(&h, PAM_DESKTOP_POINTER_DOWN, 20, 20);
    pam_desktop_pointer_event small = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 22, 21);
    pam_desktop_pointer_event far = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 40, 30);
    pd_ctx ctx = harness_ctx(&h);
    CHECK(!pd_drag_drop_on_pointer(drag, &ctx, &down));
    CHECK(!pd_drag_drop_on_pointer(drag, &ctx, &small)); /* a small movement is still a press */
    CHECK(pd_drag_drop_on_pointer(drag, &ctx, &far));    /* past the threshold the drag starts */
    uint16_t started[] = {PD_EVENT_DRAG_START};
    CHECK(kinds(&h, started, 1));
    CHECK(h.commands.len == 1 && h.commands.items[0].kind == PD_COMMAND_BEGIN_TEXT_DRAG &&
          h.commands.items[0].window == MAIN && h.commands.items[0].id == 2 &&
          h.commands.items[0].text_len == 6 && memcmp(h.commands.items[0].text, "card-7", 6) == 0);
    pd_drag_drop_on_text_dropped(drag, &ctx, MAIN, AP(250, 100), S("card-7"));
    pd_drag_drop_on_drag_finished(drag, &ctx, 2);
    uint16_t all[] = {PD_EVENT_DRAG_START, PD_EVENT_DROP, PD_EVENT_DRAG_END};
    CHECK(kinds(&h, all, 3));
    pd_wiremap expected = {0};
    pd_wiremap_insert_text(&expected, "data", pd_str_c("card-7"));
    size_t len;
    uint8_t *bytes = pd_wiremap_encode(&expected, &len);
    CHECK(h.events.len == 3 && h.events.items[1].node == 3 && h.events.items[1].payload_len == len &&
          memcmp(h.events.items[1].payload, bytes, len) == 0);
    free(bytes);
    pd_wiremap_free(&expected);
    /* Text dropped where nothing accepts it is ignored. */
    pd_drag_drop_on_text_dropped(drag, &ctx, MAIN, AP(20, 250), S("elsewhere"));
    CHECK(h.events.len == 3);
    pd_drag_drop_free(drag);
    harness_free(&h);
}

static void a_pan_detector_recognises_after_its_distance_and_reports_begin_update_end(void) {
    tree_node nodes[3] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_PRESSABLE, {0}, R(0, 0, 400, 100)},
        {3, 2, PD_KIND_VIEW, {0}, R(0, 0, 400, 100)},
    };
    pm_int(&nodes[1].props, PD_KEY_GESTURE_TYPE, 2);
    pm_float(&nodes[1].props, PD_KEY_GESTURE_MIN_DISTANCE, 8.0);
    pm_bool(&nodes[1].props, PD_KEY_ON_GESTURE_BEGIN, true);
    pm_bool(&nodes[1].props, PD_KEY_ON_GESTURE_UPDATE, true);
    pm_bool(&nodes[1].props, PD_KEY_ON_GESTURE_END, true);
    harness h;
    harness_init(&h, nodes, 3);
    flush_scene(&h);
    pd_gestures *gestures = pd_gestures_new();
    SETTLE(&h, pd_gestures_on_change, gestures);
    pd_ctx ctx = harness_ctx(&h);
    pd_gestures_after_commit(gestures, &ctx);
    pam_desktop_pointer_event e = pointer(&h, PAM_DESKTOP_POINTER_DOWN, 50, 50);
    CHECK(pd_gestures_on_pointer(gestures, &ctx, &e) == PD_GESTURE_IGNORED);
    h.now_ms = 16;
    ctx = harness_ctx(&h);
    e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 54, 50);
    CHECK(pd_gestures_on_pointer(gestures, &ctx, &e) == PD_GESTURE_IGNORED); /* below the minimum distance */
    h.now_ms = 32;
    ctx = harness_ctx(&h);
    e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 70, 52);
    CHECK(pd_gestures_on_pointer(gestures, &ctx, &e) == PD_GESTURE_RECOGNISED);
    h.now_ms = 48;
    ctx = harness_ctx(&h);
    e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 90, 52);
    CHECK(pd_gestures_on_pointer(gestures, &ctx, &e) == PD_GESTURE_CONSUMED);
    pd_gestures_flush(gestures, &ctx);
    h.now_ms = 64;
    ctx = harness_ctx(&h);
    e = pointer(&h, PAM_DESKTOP_POINTER_UP, 90, 52);
    CHECK(pd_gestures_on_pointer(gestures, &ctx, &e) == PD_GESTURE_CONSUMED);
    uint16_t expected[] = {PD_EVENT_GESTURE_BEGIN, PD_EVENT_GESTURE_UPDATE, PD_EVENT_GESTURE_END};
    CHECK(kinds(&h, expected, 3));
    pd_gestures_free(gestures);
    harness_free(&h);
}

/* What the backend is asked to open (the OpenWindow payload is the controller's). */
static struct {
    pam_desktop_window_id window;
    char title[64];
    pam_desktop_size size;
    int count;
} opened;

static void record_open_window(void *self, pam_desktop_window_id window, const pam_desktop_window_config *config) {
    (void)self;
    opened.window = window;
    snprintf(opened.title, sizeof opened.title, "%.*s", (int)config->title.len, config->title.ptr);
    opened.size = config->size;
    opened.count++;
}

static void a_window_surface_opens_resizes_and_closes_a_native_window(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_MODAL, {0}, R(0, 0, 360, 260)},
    };
    pm_bool(&nodes[1].props, PD_KEY_WINDOW_SURFACE, true);
    pm_str(&nodes[1].props, PD_KEY_WINDOW_TITLE, "Inspector");
    pm_float(&nodes[1].props, PD_KEY_WINDOW_WIDTH, 360.0);
    pm_float(&nodes[1].props, PD_KEY_WINDOW_HEIGHT, 260.0);
    pm_bool(&nodes[1].props, PD_KEY_ON_MODAL_REQUEST_CLOSE, true);
    harness h;
    harness_init(&h, nodes, 2);
    pd_controller *windows = pd_windows_new(NULL);
    SETTLE(&h, pd_windows_on_change, windows);
    pd_ctx ctx = harness_ctx(&h);
    pd_windows_after_commit(windows, &ctx);
    static pam_desktop_backend_vtable vtable;
    vtable.open_window = record_open_window;
    pam_desktop_backend backend = {&vtable, NULL};
    memset(&opened, 0, sizeof opened);
    bool rooted = false;
    for (size_t i = 0; i < h.commands.len; i++) {
        const pd_host_command *c = &h.commands.items[i];
        if (c->kind == PD_COMMAND_OPEN_WINDOW && opened.count == 0) {
            pd_host_command_apply(&backend, c);
        }
        rooted = rooted || (c->kind == PD_COMMAND_SET_WINDOW_ROOT && c->has_id && c->id == 2);
    }
    CHECK(opened.count == 1); /* the window must open */
    pam_desktop_window_id id = opened.window;
    CHECK(id != MAIN);
    CHECK(strcmp(opened.title, "Inspector") == 0 && opened.size.width == 360.0f && opened.size.height == 260.0f);
    bool root_command = false;
    for (size_t i = 0; i < h.commands.len; i++) {
        const pd_host_command *c = &h.commands.items[i];
        root_command = root_command || (c->kind == PD_COMMAND_SET_WINDOW_ROOT && c->window == id && c->has_id && c->id == 2);
    }
    CHECK(rooted && root_command);
    uint64_t root = 0;
    CHECK(pd_windows_root_of(windows, id, &root) && root == 2);
    size_t count = 0;
    pd_surface_size *resized = pd_windows_take_resized(windows, &count);
    CHECK(count == 1 && resized[0].surface == 2 && resized[0].has_size && resized[0].size.width == 360.0f &&
          resized[0].size.height == 260.0f);
    free(resized);
    /* The user resizes it, then asks to close it: the application decides. */
    pam_desktop_size larger = {500.0f, 400.0f};
    pd_windows_on_resized(windows, id, larger);
    resized = pd_windows_take_resized(windows, &count);
    CHECK(count == 1 && resized[0].surface == 2 && resized[0].has_size && resized[0].size.width == 500.0f &&
          resized[0].size.height == 400.0f);
    free(resized);
    ctx = harness_ctx(&h);
    pd_windows_on_close_requested(windows, &ctx, id);
    uint16_t expected[] = {PD_EVENT_MODAL_REQUEST_CLOSE};
    CHECK(kinds(&h, expected, 1));
    pd_windows_free(windows);
    harness_free(&h);
}

static void composite_key_capture_precedes_default_activation_and_ignores_unlisted_keys(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_PRESSABLE, {0}, R(0, 0, 200, 40)},
    };
    pm_bool(&nodes[1].props, PD_KEY_ON_KEY_DOWN, true);
    pm_bool(&nodes[1].props, PD_KEY_ON_PRESS, true);
    pm_str(&nodes[1].props, PD_KEY_CAPTURE_KEYS, "Enter,Space,Escape,ArrowDown");
    harness h;
    harness_init(&h, nodes, 2);
    pd_interaction *interaction = pd_interaction_new(false);
    pd_ctx ctx = harness_ctx(&h);
    pd_interaction_on_focus(interaction, &ctx, 2, true);
    pam_desktop_key_event key;
    memset(&key, 0, sizeof key);
    key.window = MAIN;
    key.pressed = true;
    const char *captured[] = {"Enter", " ", "Escape", "ArrowDown"};
    for (size_t i = 0; i < 4; i++) {
        key.key = S(captured[i]);
        CHECK(pd_interaction_capture_key(interaction, &ctx, &key));
    }
    uint16_t expected[] = {PD_EVENT_KEY_DOWN, PD_EVENT_KEY_DOWN, PD_EVENT_KEY_DOWN, PD_EVENT_KEY_DOWN};
    CHECK(kinds(&h, expected, 4));
    key.key = S("Tab");
    CHECK(!pd_interaction_capture_key(interaction, &ctx, &key));
    key.key = S("Enter");
    key.modifiers.control = true;
    CHECK(!pd_interaction_capture_key(interaction, &ctx, &key));
    pd_interaction_on_focus(interaction, &ctx, 2, false);
    key.modifiers.control = false;
    CHECK(!pd_interaction_capture_key(interaction, &ctx, &key));
    pd_interaction_free(interaction);
    harness_free(&h);
}

static void typed_drag_uses_opaque_nonce_and_rejects_external_wrong_type_and_cross_window_drops(void) {
    tree_node nodes[3] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_COLUMN, {0}, R(10, 10, 100, 40)},
        {3, 1, PD_KIND_COLUMN, {0}, R(200, 10, 150, 200)},
    };
    pm_bool(&nodes[1].props, PD_KEY_DRAGGABLE, true);
    pm_str(&nodes[1].props, PD_KEY_DRAG_DATA, "order-7");
    pm_int(&nodes[1].props, PD_KEY_DRAG_TYPE, 1);
    pm_bool(&nodes[1].props, PD_KEY_ON_DRAG_START, true);
    pm_bool(&nodes[2].props, PD_KEY_DROP_ENABLED, true);
    pm_int(&nodes[2].props, PD_KEY_DROP_TYPE, 1);
    pm_bool(&nodes[2].props, PD_KEY_ON_DROP, true);
    pm_bool(&nodes[2].props, PD_KEY_ON_DRAG_ENTER, true);
    pm_bool(&nodes[2].props, PD_KEY_ON_DRAG_LEAVE, true);
    harness h;
    harness_init(&h, nodes, 3);
    pd_controller *drag = pd_drag_drop_new(NULL);
    pam_desktop_pointer_event down = pointer(&h, PAM_DESKTOP_POINTER_DOWN, 20, 20);
    pam_desktop_pointer_event movement = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 40, 30);
    pd_ctx ctx = harness_ctx(&h);
    pd_drag_drop_on_pointer(drag, &ctx, &down);
    CHECK(pd_drag_drop_on_pointer(drag, &ctx, &movement));
    char token[128] = "";
    if (h.commands.len > 0 && h.commands.items[0].kind == PD_COMMAND_BEGIN_TEXT_DRAG) {
        snprintf(token, sizeof token, "%.*s", (int)h.commands.items[0].text_len, h.commands.items[0].text);
    } else {
        CHECK(!"Missing native drag");
    }
    CHECK(strcmp(token, "order-7") != 0);
    pd_drag_drop_on_text_dropped(drag, &ctx, MAIN, AP(250, 100), S("order-7"));
    CHECK(h.events.len == 1);
    pd_drag_drop_on_text_dropped(drag, &ctx, MAIN + 1, AP(250, 100), S(token));
    CHECK(h.events.len == 1);
    pd_drag_drop_on_motion(drag, &ctx, MAIN, true, AP(250, 100));
    pd_drag_drop_on_motion(drag, &ctx, MAIN, true, AP(260, 100));
    uint16_t entered[] = {PD_EVENT_DRAG_START, PD_EVENT_DRAG_ENTER};
    CHECK(kinds(&h, entered, 2));
    pd_drag_drop_on_text_dropped(drag, &ctx, MAIN, AP(250, 100), S(token));
    pd_wiremap drop = {0};
    CHECK(h.events.len >= 3 && pd_wiremap_decode(h.events.items[2].payload, h.events.items[2].payload_len, &drop) ==
                                   PD_WIREMAP_OK);
    pd_str data = {0};
    int64_t type = 0;
    CHECK(pd_wiremap_text(&drop, "data", &data) && pd_str_eq_c(data, "order-7"));
    CHECK(pd_wiremap_integer(&drop, "type", &type) && type == 1);
    pd_wiremap_free(&drop);
    pd_drag_drop_on_drag_finished(drag, &ctx, 2);
    CHECK(h.events.len > 0 && h.events.items[h.events.len - 1].kind == PD_EVENT_DRAG_LEAVE);
    pd_drag_drop_on_text_dropped(drag, &ctx, MAIN, AP(250, 100), S(token));
    CHECK(h.events.len == 4);
    pd_drag_drop_free(drag);
    harness_free(&h);
}

static void typed_drag_edge_scroll_stops_when_cancelled(void) {
    tree_node nodes[4] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_SCROLL, {0}, R(0, 0, 400, 300)},
        {3, 2, PD_KIND_ROW, {0}, R(0, 0, 1200, 300)},
        {4, 3, PD_KIND_COLUMN, {0}, R(10, 10, 100, 40)},
    };
    pm_bool(&nodes[1].props, PD_KEY_SCROLL_HORIZONTAL, true);
    pm_bool(&nodes[3].props, PD_KEY_DRAGGABLE, true);
    pm_str(&nodes[3].props, PD_KEY_DRAG_DATA, "order-7");
    pm_int(&nodes[3].props, PD_KEY_DRAG_TYPE, 1);
    harness h;
    harness_init(&h, nodes, 4);
    pd_controller *drag = pd_drag_drop_new(NULL);
    pd_scrolling *scrolling = pd_scrolling_new();
    pam_desktop_pointer_event down = pointer(&h, PAM_DESKTOP_POINTER_DOWN, 20, 20);
    pam_desktop_pointer_event movement = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 40, 30);
    pd_ctx ctx = harness_ctx(&h);
    pd_drag_drop_on_pointer(drag, &ctx, &down);
    CHECK(pd_drag_drop_on_pointer(drag, &ctx, &movement));
    pd_drag_drop_on_motion(drag, &ctx, MAIN, true, AP(390, 150));
    CHECK(pd_timers_is_pending(&h.timers, pd_timer_make(PD_TIMER_DRAG_SCROLL, 0)));
    pd_drag_drop_scroll_tick(drag, &ctx, scrolling);
    CHECK(has_scroll_to(&h, 2, 12, 0));
    pd_drag_drop_cancel(drag, &ctx);
    CHECK(!pd_timers_is_pending(&h.timers, pd_timer_make(PD_TIMER_DRAG_SCROLL, 0)));
    pd_host_commands_clear(&h.commands);
    pd_drag_drop_scroll_tick(drag, &ctx, scrolling);
    CHECK(h.commands.len == 0);
    pd_scrolling_free(scrolling);
    pd_drag_drop_free(drag);
    harness_free(&h);
}

static void focus_within_tracks_descendants_siblings_blur_removal_and_style_rebuild(void) {
    const char *styles = "{\"10\":{\"37\":4278255360,\"480\":4278255360,\"481\":4278255360,\"482\":4278255360,"
                         "\"483\":4278255360}}";
    tree_node nodes[5] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_ROW, {0}, R(0, 0, 300, 40)},
        {3, 2, PD_KIND_INPUT, {0}, R(0, 0, 200, 40)},
        {4, 2, PD_KIND_PRESSABLE, {0}, R(200, 0, 40, 40)},
        {5, 1, PD_KIND_INPUT, {0}, R(0, 80, 200, 40)},
    };
    static const uint16_t sides[4] = {PD_KEY_BORDER_TOP_COLOR, PD_KEY_BORDER_RIGHT_COLOR, PD_KEY_BORDER_BOTTOM_COLOR,
                                      PD_KEY_BORDER_LEFT_COLOR};
    pm_str(&nodes[1].props, PD_KEY_NATIVE_STATE_STYLES, styles);
    for (int i = 0; i < 4; i++) {
        pm_int(&nodes[1].props, sides[i], 4278190080LL + i);
    }
    harness h;
    harness_init(&h, nodes, 5);
    pd_interaction *interaction = pd_interaction_new(false);
    pd_ctx ctx = harness_ctx(&h);
    pd_change c = change(PD_CHANGE_CREATED, 2, PD_KIND_ROW, 0);
    pd_interaction_on_change(interaction, &ctx, &c);
    int64_t color = 0;
    CHECK(!int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color));
    pd_interaction_on_focus(interaction, &ctx, 3, true);
    CHECK(int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color) && color == 4278255360LL);
    for (int i = 0; i < 4; i++) {
        CHECK(int_prop(&h, 2, sides[i], &color) && color == 4278255360LL);
    }
    c = change(PD_CHANGE_UPDATED, 2, 0, PD_KEY_NATIVE_STATE_STYLES);
    pd_interaction_on_change(interaction, &ctx, &c);
    CHECK(int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color) && color == 4278255360LL);
    pd_interaction_on_focus(interaction, &ctx, 4, true);
    pd_interaction_on_focus(interaction, &ctx, 3, false); /* a late blur must not erase sibling focus */
    CHECK(int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color) && color == 4278255360LL);
    pd_interaction_on_focus(interaction, &ctx, 5, true);
    CHECK(!int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color));
    pd_interaction_on_focus(interaction, &ctx, 3, true);
    pam_mutation m;
    memset(&m, 0, sizeof m);
    m.kind = PAM_MUTATION_REMOVE;
    m.id = 3;
    pd_scene_apply(&h.scene, &m, 1);
    c = change(PD_CHANGE_REMOVED, 3, PD_KIND_INPUT, 0);
    pd_interaction_on_change(interaction, &ctx, &c);
    CHECK(!int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color));
    pd_interaction_on_focus(interaction, &ctx, 4, true);
    pd_interaction_on_focus(interaction, &ctx, 4, false);
    pam_node node;
    memset(&node, 0, sizeof node);
    node.id = 3;
    node.parent = 2;
    node.index = 0;
    node.kind = PD_KIND_INPUT;
    memset(&m, 0, sizeof m);
    m.kind = PAM_MUTATION_CREATE;
    m.u.node = &node;
    pd_scene_apply(&h.scene, &m, 1);
    c = change(PD_CHANGE_CREATED, 3, PD_KIND_INPUT, 0);
    pd_interaction_on_change(interaction, &ctx, &c);
    pd_interaction_on_focus(interaction, &ctx, 3, true);
    CHECK(int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color) && color == 4278255360LL);
    pd_interaction_on_focus(interaction, &ctx, 3, false);
    CHECK(!int_prop(&h, 2, PD_KEY_BORDER_COLOR, &color));
    for (int i = 0; i < 4; i++) {
        CHECK(int_prop(&h, 2, sides[i], &color) && color == 4278190080LL + i);
    }
    pd_interaction_free(interaction);
    harness_free(&h);
}

static void group_hover_styles_descendants_of_the_hovered_group_only(void) {
    const char *group = "{\"g\":1}";
    const char *member = "{\"12\":{\"38\":1.0}}";
    tree_node nodes[5] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_ROW, {0}, R(0, 0, 400, 40)},
        {3, 2, PD_KIND_ROW, {0}, R(300, 0, 80, 30)},
        {4, 1, PD_KIND_ROW, {0}, R(0, 60, 400, 40)},
        {5, 4, PD_KIND_ROW, {0}, R(300, 0, 80, 30)},
    };
    pm_str(&nodes[1].props, PD_KEY_NATIVE_STATE_STYLES, group);
    pm_str(&nodes[2].props, PD_KEY_NATIVE_STATE_STYLES, member);
    pm_float(&nodes[2].props, PD_KEY_OPACITY, 0.0);
    pm_str(&nodes[3].props, PD_KEY_NATIVE_STATE_STYLES, group);
    pm_str(&nodes[4].props, PD_KEY_NATIVE_STATE_STYLES, member);
    pm_float(&nodes[4].props, PD_KEY_OPACITY, 0.0);
    harness h;
    harness_init(&h, nodes, 5);
    pd_interaction *interaction = pd_interaction_new(false);
    pd_ctx ctx = harness_ctx(&h);
    for (uint64_t id = 2; id <= 5; id++) {
        pd_change c = change(PD_CHANGE_CREATED, id, PD_KIND_ROW, 0);
        pd_interaction_on_change(interaction, &ctx, &c);
    }
    float a = -1, b = -1;
    CHECK(num_prop(&h, 3, PD_KEY_OPACITY, &a) && num_prop(&h, 5, PD_KEY_OPACITY, &b) && a == 0.0f && b == 0.0f);
    pd_action action;
    pam_desktop_pointer_event e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 50, 20);
    pd_interaction_on_pointer(interaction, &ctx, &e, &action);
    CHECK(num_prop(&h, 3, PD_KEY_OPACITY, &a) && num_prop(&h, 5, PD_KEY_OPACITY, &b) && a == 1.0f && b == 0.0f);
    e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 50, 80);
    pd_interaction_on_pointer(interaction, &ctx, &e, &action);
    CHECK(num_prop(&h, 3, PD_KEY_OPACITY, &a) && num_prop(&h, 5, PD_KEY_OPACITY, &b) && a == 0.0f && b == 1.0f);
    e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 50, 250);
    pd_interaction_on_pointer(interaction, &ctx, &e, &action);
    CHECK(num_prop(&h, 3, PD_KEY_OPACITY, &a) && num_prop(&h, 5, PD_KEY_OPACITY, &b) && a == 0.0f && b == 0.0f);
    pd_interaction_free(interaction);
    harness_free(&h);
}

static void a_pressable_inside_a_drag_source_drags_it_past_the_threshold(void) {
    tree_node nodes[4] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_VIEW, {0}, R(10, 10, 200, 60)},
        {3, 2, PD_KIND_PRESSABLE, {0}, R(0, 0, 200, 60)},
        {4, 1, PD_KIND_INPUT, {0}, R(10, 100, 200, 30)},
    };
    pm_bool(&nodes[1].props, PD_KEY_DRAGGABLE, true);
    pm_str(&nodes[1].props, PD_KEY_DRAG_DATA, "card-9");
    pm_bool(&nodes[1].props, PD_KEY_ON_DRAG_START, true);
    pm_bool(&nodes[2].props, PD_KEY_ON_PRESS, true);
    harness h;
    harness_init(&h, nodes, 4);
    pd_controller *drag = pd_drag_drop_new(NULL);
    pam_desktop_pointer_event down = pointer(&h, PAM_DESKTOP_POINTER_DOWN, 50, 30);
    pam_desktop_pointer_event far = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 80, 40);
    pd_ctx ctx = harness_ctx(&h);
    CHECK(!pd_drag_drop_on_pointer(drag, &ctx, &down));
    CHECK(pd_drag_drop_on_pointer(drag, &ctx, &far)); /* a card that is pressable still drags its source */
    uint16_t started[] = {PD_EVENT_DRAG_START};
    CHECK(kinds(&h, started, 1));
    pd_drag_drop_free(drag);
    drag = pd_drag_drop_new(NULL);
    pam_desktop_pointer_event in_field = pointer(&h, PAM_DESKTOP_POINTER_DOWN, 50, 110);
    pam_desktop_pointer_event away = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 90, 115);
    pd_drag_drop_on_pointer(drag, &ctx, &in_field);
    CHECK(!pd_drag_drop_on_pointer(drag, &ctx, &away)); /* a text field selects, it never drags */
    pd_drag_drop_free(drag);
    harness_free(&h);
}

static void tick_motion(harness *h, pd_motion *motion, uint64_t now) {
    size_t count = 0;
    pd_sample *samples = pd_animator_tick(&h->animator, now, &count);
    for (size_t i = 0; i < count; i++) {
        pd_ctx ctx = harness_ctx(h);
        pd_motion_on_sample(motion, &ctx, samples[i].owner, samples[i].value, samples[i].finished);
    }
    free(samples);
}

static void a_hover_style_runs_the_node_transition_from_what_shows(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_ROW, {0}, R(0, 0, 400, 40)},
    };
    pm_str(&nodes[1].props, PD_KEY_NATIVE_STATE_STYLES, "{\"3\":{\"38\":1.0}}");
    pm_float(&nodes[1].props, PD_KEY_OPACITY, 0.2);
    pm_str(&nodes[1].props, PD_KEY_TRANSITION_SPEC, "@property opacity\n@duration 200\n@timing linear");
    harness h;
    harness_init(&h, nodes, 2);
    pd_interaction *interaction = pd_interaction_new(false);
    pd_motion *motion = pd_motion_new();
    pd_ctx ctx = harness_ctx(&h);
    pd_change c = change(PD_CHANGE_CREATED, 2, PD_KIND_ROW, 0);
    pd_interaction_on_change(interaction, &ctx, &c);
    drop_changes(&h);
    pd_action action;
    pam_desktop_pointer_event e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 50, 20);
    pd_interaction_on_pointer(interaction, &ctx, &e, &action);
    SETTLE(&h, pd_motion_on_change, motion);
    CHECK(!pd_animator_is_idle(&h.animator)); /* the hover starts a transition */
    CHECK(pd_scene_displayed(&h.scene, 2, PD_MOTION_OPACITY) == 0.2f);
    /* Halfway through, the pointer leaves: it turns back from 0.6. */
    h.now_ms += 100;
    ctx = harness_ctx(&h);
    e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 50, 250);
    pd_interaction_on_pointer(interaction, &ctx, &e, &action);
    SETTLE(&h, pd_motion_on_change, motion);
    CHECK(!pd_animator_is_idle(&h.animator)); /* leaving animates back */
    float displayed = pd_scene_displayed(&h.scene, 2, PD_MOTION_OPACITY);
    CHECK(fabsf(displayed - 0.6f) < 0.01f);
    pd_motion_free(motion);
    pd_interaction_free(interaction);
    harness_free(&h);
}

static void a_hover_background_fades_through_the_transition_layer_and_lands_on_the_style(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_ROW, {0}, R(0, 0, 400, 40)},
    };
    pm_str(&nodes[1].props, PD_KEY_NATIVE_STATE_STYLES, "{\"3\":{\"10\":4294967295}}");
    pm_int(&nodes[1].props, PD_KEY_BACKGROUND_COLOR, 0xFF000000LL);
    pm_str(&nodes[1].props, PD_KEY_TRANSITION_SPEC, "@property background-color\n@duration 200\n@timing linear");
    harness h;
    harness_init(&h, nodes, 2);
    pd_interaction *interaction = pd_interaction_new(false);
    pd_motion *motion = pd_motion_new();
    pd_ctx ctx = harness_ctx(&h);
    pd_change c = change(PD_CHANGE_CREATED, 2, PD_KIND_ROW, 0);
    pd_interaction_on_change(interaction, &ctx, &c);
    drop_changes(&h);
    pd_action action;
    pam_desktop_pointer_event e = pointer(&h, PAM_DESKTOP_POINTER_MOVE, 50, 20);
    pd_interaction_on_pointer(interaction, &ctx, &e, &action);
    SETTLE(&h, pd_motion_on_change, motion);
    int64_t background = 0;
    CHECK(int_prop(&h, 2, PD_KEY_BACKGROUND_COLOR, &background) && (uint32_t)background == 0xFF000000u);
    tick_motion(&h, motion, 100);
    CHECK(int_prop(&h, 2, PD_KEY_BACKGROUND_COLOR, &background) && (uint32_t)background == 0xFF808080u); /* halfway */
    tick_motion(&h, motion, 300);
    CHECK(int_prop(&h, 2, PD_KEY_BACKGROUND_COLOR, &background) && (uint32_t)background == 0xFFFFFFFFu);
    CHECK(pd_animator_is_idle(&h.animator));
    pd_motion_free(motion);
    pd_interaction_free(interaction);
    harness_free(&h);
}

static void a_corner_radius_change_from_php_transitions_and_clips_while_it_runs(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, R(0, 0, 400, 300)},
        {2, 1, PD_KIND_ROW, {0}, R(0, 0, 100, 100)},
    };
    pm_float(&nodes[1].props, PD_KEY_BORDER_RADIUS, 0.0);
    pm_str(&nodes[1].props, PD_KEY_TRANSITION_SPEC, "@property border-radius\n@duration 100\n@timing linear");
    harness h;
    harness_init(&h, nodes, 2);
    pd_motion *motion = pd_motion_new();
    drop_changes(&h);
    pam_value radius_value = pd_value_float(20.0);
    pam_mutation m;
    memset(&m, 0, sizeof m);
    m.kind = PAM_MUTATION_UPDATE;
    m.id = 2;
    m.key = PD_KEY_BORDER_RADIUS;
    m.has_value = 1;
    m.u.value = &radius_value;
    pd_scene_apply(&h.scene, &m, 1);
    SETTLE(&h, pd_motion_on_change, motion);
    float radius = -1;
    CHECK(num_prop(&h, 2, PD_KEY_BORDER_RADIUS, &radius) && radius == 0.0f);
    tick_motion(&h, motion, 50);
    CHECK(num_prop(&h, 2, PD_KEY_BORDER_RADIUS, &radius) && radius == 10.0f);
    CHECK(has_prop(&h, 2, PD_KEY_OVERFLOW));
    tick_motion(&h, motion, 200);
    CHECK(num_prop(&h, 2, PD_KEY_BORDER_RADIUS, &radius) && radius == 20.0f);
    CHECK(!has_prop(&h, 2, PD_KEY_OVERFLOW));
    pd_motion_free(motion);
    harness_free(&h);
}

#define T(name) {#name, name}
const pd_test pd_controllers_tests[] = {
    T(unused_native_wheel_reaches_scroller_below_transparent_portal),
    T(a_draggable_node_starts_a_drag_past_the_threshold_and_a_target_receives_the_drop),
    T(a_pan_detector_recognises_after_its_distance_and_reports_begin_update_end),
    T(a_window_surface_opens_resizes_and_closes_a_native_window),
    T(composite_key_capture_precedes_default_activation_and_ignores_unlisted_keys),
    T(typed_drag_uses_opaque_nonce_and_rejects_external_wrong_type_and_cross_window_drops),
    T(typed_drag_edge_scroll_stops_when_cancelled),
    T(focus_within_tracks_descendants_siblings_blur_removal_and_style_rebuild),
    T(group_hover_styles_descendants_of_the_hovered_group_only),
    T(a_pressable_inside_a_drag_source_drags_it_past_the_threshold),
    T(a_hover_style_runs_the_node_transition_from_what_shows),
    T(a_hover_background_fades_through_the_transition_layer_and_lands_on_the_style),
    T(a_corner_radius_change_from_php_transitions_and_clips_while_it_runs),
};
const size_t pd_controllers_test_count = sizeof pd_controllers_tests / sizeof pd_controllers_tests[0];

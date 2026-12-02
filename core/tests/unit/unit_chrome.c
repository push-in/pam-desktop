/* C ports of the stage 5h chrome tests: error_overlay.rs and inspector.rs
 * #[cfg(test)] tests, and the toast, marquee and observer cases of
 * tests/controllers.rs (driven over a scene, as `Harness` does). Rust tests
 * that read private fields (`overlay.view`, `queue`) check the same facts
 * through the public functions. */
#include "../parity/trace.h"
#include "pd_chrome_controllers.h"
#include "pd_keys.h"
#include "test.h"

/* ---- harness (testing.rs `Harness`) -------------------------------------------- */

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

typedef void (*react_fn)(pd_controller *controller, pd_ctx *ctx, const pd_change *change);

static void settle(harness *h, pd_controller *controller, react_fn react) {
    size_t count;
    pd_change *changes = pd_scene_take_changes(&h->scene, &count);
    for (size_t i = 0; i < count; i++) {
        pd_ctx ctx = harness_ctx(h);
        react(controller, &ctx, &changes[i]);
    }
    free(changes);
}

/* controllers.rs `measure`: seven units per character, one 18-unit line. */
static void measure7(void *context, const pd_text_block *block, float width, pd_text_metrics *out) {
    (void)context;
    (void)width;
    size_t characters = 0;
    for (size_t i = 0; i < block->run_count; i++) {
        const pd_string *text = &block->runs[i].text;
        for (size_t b = 0; b < text->len; b++) {
            characters += ((unsigned char)text->ptr[b] & 0xC0) != 0x80;
        }
    }
    out->width = (float)characters * 7.0f;
    out->height = 18.0f;
    out->first_baseline = 14.0f;
    out->line_count = 1;
}

static pd_wiremap request_of(const char *title, const char *message) {
    pd_wiremap map = {0};
    if (title) {
        pd_wiremap_insert_text(&map, "title", pd_str_c(title));
    }
    if (message) {
        pd_wiremap_insert_text(&map, "message", pd_str_c(message));
    }
    return map;
}

/* ---- tests/controllers.rs ------------------------------------------------------- */

static void observers_report_once_when_installed_and_then_only_changes(void) {
    tree_node nodes[2] = {
        {1, 0, PD_KIND_COLUMN, {0}, pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f)},
        {2, 1, PD_KIND_VIEW, {0}, pd_rect_new(0.0f, 0.0f, 100.0f, 50.0f)},
    };
    pm_bool(&nodes[1].props, PD_KEY_ON_INTERSECT, true);
    pm_bool(&nodes[1].props, PD_KEY_ON_RESIZE, true);
    harness h;
    harness_init(&h, nodes, 2);
    /* The first flush resolves layers, which visibility depends on. */
    pd_trace trace;
    pd_trace_init(&trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    pd_scene_flush(&h.scene, &backend, 1);
    pd_trace_free(&trace);
    pd_controller *observers = pd_observers_new(NULL);
    settle(&h, observers, pd_observers_on_change);
    pd_ctx ctx = harness_ctx(&h);
    pd_observers_evaluate(observers, &ctx);
    CHECK(h.events.len == 2);
    CHECK(h.events.len == 2 && h.events.items[0].kind == PD_EVENT_INTERSECT &&
          h.events.items[1].kind == PD_EVENT_RESIZE);
    CHECK(h.events.len >= 1 && h.events.items[0].payload_len == 1 && h.events.items[0].payload[0] == '1');
    pd_wiremap expected = {0};
    pd_wiremap_insert_float(&expected, "width", 100.0);
    pd_wiremap_insert_float(&expected, "height", 50.0);
    size_t len;
    uint8_t *bytes = pd_wiremap_encode(&expected, &len);
    CHECK(h.events.len == 2 && h.events.items[1].payload_len == len &&
          memcmp(h.events.items[1].payload, bytes, len) == 0);
    free(bytes);
    pd_wiremap_free(&expected);
    /* Nothing changed: nothing is reported again. */
    pd_observers_invalidate(observers);
    ctx = harness_ctx(&h);
    pd_observers_evaluate(observers, &ctx);
    CHECK(h.events.len == 2);
    pd_observers_free(observers);
    harness_free(&h);
}

static void a_toast_is_host_chrome_that_goes_away_when_dismissed(void) {
    tree_node nodes[1] = {{1, 0, PD_KIND_COLUMN, {0}, pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f)}};
    harness h;
    harness_init(&h, nodes, 1);
    pd_controller *toasts = pd_toasts_new(NULL);
    pd_measure measure = {measure7, NULL};
    pd_wiremap request = request_of("Saved", "All good");
    size_t before = pd_scene_len(&h.scene);
    pd_ctx ctx = harness_ctx(&h);
    pd_toasts_show(toasts, &ctx, &measure, &request);
    pd_wiremap_free(&request);
    size_t roots;
    pd_toasts_roots(toasts, &roots);
    CHECK(roots == 1);
    CHECK(pd_scene_len(&h.scene) > before); /* the card is made of scene nodes */
    /* A second toast replaces the first. */
    request = request_of(NULL, "Copied");
    ctx = harness_ctx(&h);
    pd_toasts_show(toasts, &ctx, &measure, &request);
    pd_wiremap_free(&request);
    pd_toasts_roots(toasts, &roots);
    CHECK(roots == 1);
    ctx = harness_ctx(&h);
    pd_toasts_remove(toasts, &ctx);
    pd_toasts_roots(toasts, &roots);
    CHECK(roots == 0);
    CHECK(pd_scene_len(&h.scene) == before);
    pd_toasts_free(toasts);
    harness_free(&h);
}

static void marquee_line(pd_propmap *props, const char *text) {
    pm_str(props, PD_KEY_TEXT, text);
    pm_int(props, PD_KEY_NUMBER_OF_LINES, 1);
    pm_int(props, PD_KEY_TEXT_ELLIPSIZE_MODE, 5);
}

static void a_marquee_line_slides_only_when_it_does_not_fit(void) {
    /* 50 characters are 350 wide here; the box is 200. */
    tree_node nodes[3] = {
        {1, 0, PD_KIND_COLUMN, {0}, pd_rect_new(0.0f, 0.0f, 400.0f, 300.0f)},
        {2, 1, PD_KIND_TEXT, {0}, pd_rect_new(10.0f, 10.0f, 200.0f, 20.0f)},
        {3, 1, PD_KIND_TEXT, {0}, pd_rect_new(10.0f, 40.0f, 200.0f, 20.0f)},
    };
    marquee_line(&nodes[1].props, "A line that is much too long for the box it got...");
    marquee_line(&nodes[2].props, "Fits");
    harness h;
    harness_init(&h, nodes, 3);
    pd_controller *marquees = pd_marquees_new(NULL);
    pd_measure measure = {measure7, NULL};
    settle(&h, marquees, pd_marquees_on_change);
    size_t count = pd_scene_len(&h.scene);
    pd_ctx ctx = harness_ctx(&h);
    pd_marquees_evaluate(marquees, &ctx, &measure);

    /* The long line got a clipping box with a copy in it; the short one nothing. */
    CHECK(pd_scene_len(&h.scene) == count + 2);
    const pd_scene_node *line = pd_scene_node_get(&h.scene, 2);
    CHECK(line && line->children.len == 1);
    pd_node_id clip = line->children.items[0];
    const pd_scene_node *clip_node = pd_scene_node_get(&h.scene, clip);
    CHECK(clip_node && clip_node->children.len == 1);
    pd_node_id copy = clip_node->children.items[0];
    CHECK(clip_node->frame.width == 200.0f);
    CHECK(pd_scene_node_get(&h.scene, copy)->frame.width > 350.0f);
    CHECK(pd_scene_node_get(&h.scene, 3)->children.len == 0);
    CHECK(pd_timers_is_pending(&h.timers, pd_timer_make(PD_TIMER_MARQUEE, 2)));
    CHECK(pd_animator_is_idle(&h.animator)); /* nothing moves while the line rests */

    /* After the rest it slides by what does not fit, at 30 units a second. */
    h.now_ms = 1200;
    size_t due_count;
    pd_timer *due = pd_timers_take_due(&h.timers, 1200, &due_count);
    for (size_t i = 0; i < due_count; i++) {
        if (due[i].kind == PD_TIMER_MARQUEE) {
            ctx = harness_ctx(&h);
            pd_marquees_on_timer(marquees, &ctx, due[i].node);
        }
    }
    free(due);
    CHECK(pd_animator_is_running(&h.animator, pd_owner_make(PD_OWNER_MARQUEE, 2, 0)));
    h.now_ms = 1200 + 5000 + 16;
    size_t sample_count;
    pd_sample *samples = pd_animator_tick(&h.animator, h.now_ms, &sample_count);
    for (size_t i = 0; i < sample_count; i++) {
        ctx = harness_ctx(&h);
        pd_marquees_on_sample(marquees, &ctx, 2, samples[i].value, samples[i].finished);
    }
    free(samples);
    pd_layer_override placed = pd_scene_layer_override(&h.scene, copy, PD_LAYER_SLOT_PRESENTER);
    pd_affine expected = pd_affine_translation(-150.0f, 0.0f);
    CHECK(memcmp(&placed.transform, &expected, sizeof expected) == 0);
    /* It rests again at the end, with nothing running. */
    CHECK(pd_animator_is_idle(&h.animator));
    CHECK(pd_timers_is_pending(&h.timers, pd_timer_make(PD_TIMER_MARQUEE, 2)));

    /* A text that fits paints itself again. */
    pam_value shorter = pd_value_string(pd_str_c("Short"));
    pd_scene_set_prop(&h.scene, 2, PD_KEY_TEXT, &shorter);
    settle(&h, marquees, pd_marquees_on_change);
    ctx = harness_ctx(&h);
    pd_marquees_evaluate(marquees, &ctx, &measure);
    CHECK(pd_scene_len(&h.scene) == count);
    CHECK(!pd_timers_is_pending(&h.timers, pd_timer_make(PD_TIMER_MARQUEE, 2)));
    pd_marquees_free(marquees);
    harness_free(&h);
}

/* ---- inspector.rs ----------------------------------------------------------------- */

static bool has_line(char **lines, size_t count, const char *needle) {
    for (size_t i = 0; i < count; i++) {
        if (strstr(lines[i], needle)) {
            return true;
        }
    }
    return false;
}

static void values_read_like_css(void) {
    tree_node nodes[1] = {{1, 0, PD_KIND_VIEW, {0}, pd_rect_new(0.0f, 0.0f, 10.0f, 10.0f)}};
    pm_int(&nodes[0].props, PD_KEY_BACKGROUND_COLOR, 0xFF112233);
    pm_float(&nodes[0].props, PD_KEY_OPACITY, 0.333333);
    pm_str(&nodes[0].props, PD_KEY_NATIVE_STATE_STYLES, "{\"3\":{},\"g\":1}");
    harness h;
    harness_init(&h, nodes, 1);
    size_t count;
    char **lines = pd_inspector_describe(&h.scene, 1, &count);
    CHECK(has_line(lines, count, "BackgroundColor #FF112233"));
    CHECK(has_line(lines, count, "Opacity 0.33"));
    CHECK(has_line(lines, count, "states: hover hover-group"));
    pd_inspector_lines_free(lines, count);
    harness_free(&h);
}

/* ---- error_overlay.rs --------------------------------------------------------------- */

static const char REPORT[] =
    "PAMERR1\n{\"version\":2,\"type\":\"App\\\\Broken\",\"message\":\"Boom\",\"file\":\"index.php\",\"line\":12,"
    "\"phase\":\"event\",\"fatal\":false,\"frames\":[{\"file\":\"vendor/x.php\",\"line\":3,\"call\":\"X::run()\","
    "\"kind\":\"framework\"},{\"file\":\"index.php\",\"line\":12,\"call\":\"Home->press()\",\"kind\":\"app\"}],"
    "\"appFrame\":1,\"snippet\":{\"file\":\"index.php\",\"line\":12,\"start\":11,\"lines\":[\"a();\",\"b();\"]},"
    "\"fingerprint\":\"abc\"}";

/* `str::replace`, malloc'd. */
static char *replace(const char *text, const char *from, const char *to) {
    pd_string out = {0};
    size_t n = strlen(from);
    const char *p = text, *hit;
    while ((hit = strstr(p, from))) {
        pd_string_push(&out, p, (size_t)(hit - p));
        pd_string_push(&out, to, strlen(to));
        p = hit + n;
    }
    pd_string_push(&out, p, strlen(p));
    return pd_string_finish(&out);
}

static pd_controller *overlay_new(bool development) {
    pd_controller_env env = {NULL, NULL, NULL, development, false};
    return pd_error_overlay_new(&env);
}

static bool report(pd_controller *overlay, const char *raw, uint32_t *delay) {
    return pd_error_overlay_report(overlay, raw, strlen(raw), delay);
}

/* The overlay's text after a rebuild contains `needle` in some node. */
static bool shows(pd_controller *overlay, const char *needle) {
    tree_node nodes[1] = {{1, 0, PD_KIND_VIEW, {0}, pd_rect_new(0.0f, 0.0f, 800.0f, 600.0f)}};
    harness h;
    harness_init(&h, nodes, 1);
    pd_measure measure = {measure7, NULL};
    pd_ctx ctx = harness_ctx(&h);
    pd_error_overlay_rebuild(overlay, &ctx, &measure, false);
    bool found = false;
    size_t position = 0;
    const pd_scene_node *node;
    while ((node = pd_scene_nodes_next(&h.scene, &position))) {
        pd_str text;
        if (pd_props_text(pd_scene_node_props(node), PD_KEY_TEXT, &text)) {
            pd_string copy = {0};
            pd_string_push_str(&copy, text);
            found = found || (copy.ptr && strstr(copy.ptr, needle));
            pd_string_free(&copy);
        }
    }
    ctx = harness_ctx(&h);
    pd_error_overlay_rebuild(overlay, &ctx, &measure, false); /* drops the nodes it made */
    harness_free(&h);
    return found;
}

static char *copy_of(pd_controller *overlay) {
    pd_overlay_effect effect = pd_error_overlay_run(overlay, PD_OVERLAY_COPY);
    return effect.kind == PD_OVERLAY_EFFECT_COPY ? effect.text : NULL;
}

static void reports_are_parsed(void) {
    uint32_t delay;
    pd_controller *overlay = overlay_new(true);
    report(overlay, REPORT, &delay);
    pd_error_overlay_run(overlay, PD_OVERLAY_OPEN);
    char *text = copy_of(overlay);
    CHECK(text && strncmp(text, "App\\Broken: Boom\n  at index.php:12 (event)\n", 43) == 0);
    CHECK(text && strstr(text, ">    12 | b();"));
    CHECK(text && strstr(text, "#0 vendor/x.php(3): X::run()\n#1 index.php(12): Home->press()\n"));
    free(text);
    CHECK(shows(overlay, "Event handler error"));
    CHECK(shows(overlay, "Minimize"));
    pd_error_overlay_free(overlay);

    char *template = replace(REPORT, "App\\\\Broken", "Pam\\\\Desktop\\\\TemplateException");
    overlay = overlay_new(true);
    report(overlay, template, &delay);
    pd_error_overlay_run(overlay, PD_OVERLAY_OPEN);
    CHECK(shows(overlay, "Template error"));
    pd_error_overlay_free(overlay);
    free(template);
    char *syntax = replace(REPORT, "App\\\\Broken", "ParseError");
    overlay = overlay_new(true);
    report(overlay, syntax, &delay);
    pd_error_overlay_run(overlay, PD_OVERLAY_OPEN);
    CHECK(shows(overlay, "Syntax error"));
    pd_error_overlay_free(overlay);
    free(syntax);

    overlay = overlay_new(true);
    pd_error_overlay_worker_stopped(overlay);
    CHECK(pd_error_overlay_is_blocking(overlay)); /* fatal */
    CHECK(shows(overlay, "PHP worker stopped"));
    text = copy_of(overlay);
    CHECK(text && strncmp(text, "WorkerStopped: The PHP worker stopped.", 38) == 0);
    free(text);
    pd_error_overlay_free(overlay);

    overlay = overlay_new(true);
    report(overlay, "it crashed", &delay);
    CHECK(pd_error_overlay_is_blocking(overlay)); /* fatal */
    text = copy_of(overlay);
    CHECK_STR(text, "NativeRuntimeError: it crashed\n  at Native runtime (native, fatal)\n");
    free(text);
    pd_error_overlay_free(overlay);
}

static void a_stopped_worker_is_reported_once(void) {
    uint32_t delay;
    pd_controller *overlay = overlay_new(true);
    pd_error_overlay_worker_stopped(overlay);
    CHECK(pd_error_overlay_is_blocking(overlay));
    /* One report: dismissing it empties the queue. */
    pd_error_overlay_run(overlay, PD_OVERLAY_DISMISS);
    CHECK(!pd_error_overlay_is_visible(overlay));
    pd_error_overlay_free(overlay);

    overlay = overlay_new(true);
    char *worker = replace(REPORT, "\"phase\":\"event\",\"fatal\":false", "\"phase\":\"worker\",\"fatal\":true");
    report(overlay, worker, &delay);
    pd_error_overlay_worker_stopped(overlay);
    pd_error_overlay_run(overlay, PD_OVERLAY_DISMISS);
    CHECK(!pd_error_overlay_is_visible(overlay)); /* the queue held one report */
    free(worker);
    pd_error_overlay_free(overlay);
}

static void development_queues_counts_and_suppresses(void) {
    uint32_t delay = 0;
    pd_controller *overlay = overlay_new(true);
    CHECK(!report(overlay, REPORT, &delay));
    CHECK(pd_error_overlay_is_visible(overlay) && !pd_error_overlay_is_blocking(overlay)); /* the toast */
    report(overlay, REPORT, &delay);
    CHECK(shows(overlay, "Broken  x2")); /* one queued report, counted twice */
    pd_overlay_effect effect = pd_error_overlay_run(overlay, PD_OVERLAY_OPEN);
    CHECK(effect.kind == PD_OVERLAY_EFFECT_NONE);
    CHECK(pd_error_overlay_is_blocking(overlay));
    char *text = copy_of(overlay);
    CHECK(text && strncmp(text, "App\\Broken: Boom", 16) == 0);
    free(text);
    pd_error_overlay_run(overlay, PD_OVERLAY_DISMISS);
    CHECK(!pd_error_overlay_is_visible(overlay));
    /* A dismissed error stays quiet until the next reload. */
    report(overlay, REPORT, &delay);
    CHECK(!pd_error_overlay_is_visible(overlay));
    pd_error_overlay_reset(overlay);
    char *fatal = replace(REPORT, "\"fatal\":false", "\"fatal\":true");
    report(overlay, fatal, &delay);
    CHECK(pd_error_overlay_is_blocking(overlay)); /* the panel */
    effect = pd_error_overlay_run(overlay, PD_OVERLAY_RELOAD);
    CHECK(effect.kind == PD_OVERLAY_EFFECT_RELOAD);
    free(fatal);
    pd_error_overlay_free(overlay);
}

static void production_recovers_then_falls_back(void) {
    char *fatal = replace(REPORT, "\"fatal\":false", "\"fatal\":true");
    pd_controller *overlay = overlay_new(false);
    uint32_t delay = 0;
    CHECK(!report(overlay, REPORT, &delay));
    CHECK(!pd_error_overlay_is_visible(overlay));
    CHECK(report(overlay, fatal, &delay) && delay == 250);
    CHECK(report(overlay, fatal, &delay) && delay == 500);
    CHECK(report(overlay, fatal, &delay) && delay == 1000);
    CHECK(!report(overlay, fatal, &delay));
    CHECK(pd_error_overlay_is_blocking(overlay)); /* the fallback */
    CHECK(pd_error_overlay_frame_committed(overlay));
    CHECK(!pd_error_overlay_is_visible(overlay));
    CHECK(report(overlay, fatal, &delay) && delay == 250);
    free(fatal);
    pd_error_overlay_free(overlay);
}

/* ---- chrome.rs helpers ------------------------------------------------------------- */

static void floats_display_like_rust(void) {
    static const struct {
        double value;
        bool single;
        const char *text;
    } CASES[] = {
        {2.0, true, "2"},      {0.5, true, "0.5"},     {6.0, true, "6"},           {0.1, true, "0.1"},
        {-0.0, true, "-0"},    {1e21, false, "1000000000000000000000"},         {1e-7, false, "0.0000001"},
        {0.33, false, "0.33"}, {123.456, true, "123.456"}, {3.4028235e38, true, "340282350000000000000000000000000000000"},
    };
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        pd_string out = {0};
        if (CASES[i].single) {
            pd_display_f32(&out, (float)CASES[i].value);
        } else {
            pd_display_f64(&out, CASES[i].value);
        }
        CHECK_STR(out.ptr, CASES[i].text);
        pd_string_free(&out);
    }
}

const pd_test pd_chrome_tests[] = {
    {"observers_report_once_when_installed_and_then_only_changes", observers_report_once_when_installed_and_then_only_changes},
    {"a_toast_is_host_chrome_that_goes_away_when_dismissed", a_toast_is_host_chrome_that_goes_away_when_dismissed},
    {"a_marquee_line_slides_only_when_it_does_not_fit", a_marquee_line_slides_only_when_it_does_not_fit},
    {"values_read_like_css", values_read_like_css},
    {"reports_are_parsed", reports_are_parsed},
    {"a_stopped_worker_is_reported_once", a_stopped_worker_is_reported_once},
    {"development_queues_counts_and_suppresses", development_queues_counts_and_suppresses},
    {"production_recovers_then_falls_back", production_recovers_then_falls_back},
    {"floats_display_like_rust", floats_display_like_rust},
};
const size_t pd_chrome_test_count = sizeof pd_chrome_tests / sizeof pd_chrome_tests[0];

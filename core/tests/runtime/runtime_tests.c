/* Unit tests of stage 5b: the `.pdt` codec, the trace script, the timers,
 * the event queue and inbox, the worker channel against a real child
 * process, the settings and the script driver's parser. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pd_context.h"
#include "pd_driver.h"
#include "pd_platform.h"
#include "pd_runtime.h"
#include "pd_shell.h"
#include "pd_trace.h"
#include "pd_trace_hooks.h"
#include "pd_trace_types.h"
#include "pd_wiremap.h"
#include "pd_worker.h"

static int failures = 0;
static int checks = 0;

#define CHECK(condition)                                                                                         \
    do {                                                                                                         \
        checks++;                                                                                                \
        if (!(condition)) {                                                                                      \
            failures++;                                                                                          \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition);                        \
        }                                                                                                        \
    } while (0)

#define CHECK_STR(actual, expected)                                                                              \
    do {                                                                                                         \
        checks++;                                                                                                \
        if (strcmp((actual), (expected)) != 0) {                                                                 \
            failures++;                                                                                          \
            fprintf(stderr, "%s:%d: got\n  %s\nexpected\n  %s\n", __FILE__, __LINE__, (actual), (expected));     \
        }                                                                                                        \
    } while (0)


/* ---- files ------------------------------------------------------------------------------- */

static char *temporary_path(const char *name) {
    char *directory = pd_temporary_directory();
    size_t len = strlen(directory) + strlen(name) + 32;
    char *path = malloc(len);
    snprintf(path, len, "%s/%s-%ld", directory, name, pd_process_id());
    free(directory);
    return path;
}

static char *read_whole(const char *path, size_t *len) {
    FILE *file = fopen(path, "rb");
    pd_string text = {0};
    if (file) {
        char buffer[4096];
        size_t n;
        while ((n = fread(buffer, 1, sizeof buffer, file)) > 0) {
            pd_string_push(&text, buffer, n);
        }
        fclose(file);
    }
    pd_string_push(&text, "", 0);
    *len = text.len;
    return text.ptr ? text.ptr : calloc(1, 1);
}

/* ---- codec -------------------------------------------------------------------------- */

static void test_writer_escapes_like_rust(void) {
    pdt_writer w;
    pdt_writer_init(&w, "m");
    pdt_string(&w, "a\"b\\c\nd\te\rf\x01g\x7f", 14);
    pdt_string(&w, "\xc3\xa9", 2);         /* valid UTF-8 stays */
    pdt_string(&w, "\xff\xc3", 2);         /* invalid bytes escape */
    pdt_string(&w, "\xe2\x82", 2);         /* a cut sequence escapes every byte */
    pdt_hex(&w, (const uint8_t *)"\x00\xab", 2);
    pdt_hex(&w, NULL, 0);
    pdt_u64(&w, 18446744073709551615ull);
    pdt_i64(&w, -5);
    pdt_bool(&w, true);
    pdt_f32(&w, 1.0f);
    pdt_f64(&w, -2.0);
    pam_desktop_color color = {0x3a, 0x3a, 0x3c, 0xff};
    pdt_color(&w, color);
    pdt_none(&w);
    pdt_open(&w, '{');
    pdt_u64(&w, 1);
    pdt_open(&w, '[');
    pdt_close(&w, ']');
    pdt_close(&w, '}');
    CHECK_STR(w.text.ptr, "m \"a\\\"b\\\\c\\nd\\te\\rf\\x01g\\x7f\" \"\xc3\xa9\" \"\\xff\\xc3\" \"\\xe2\\x82\" x00ab x "
                          "18446744073709551615 -5 1 #3f800000 ##c000000000000000 %3a3a3cff - {1 []}");
    pdt_writer_free(&w);
}

static void test_reader_round_trips(void) {
    const char *text = "\"a\\\"b\\x01\\n\" x00ab +7 #3f800000 ##c000000000000000 %3a3a3cff - {1 [2]}";
    pdt_reader r;
    CHECK(pdt_reader_init(&r, text, strlen(text)));
    pd_str s;
    CHECK(pdt_r_string(&r, &s));
    CHECK(s.len == 5 && memcmp(s.ptr, "a\"b\x01\n", 5) == 0);
    uint8_t *bytes = NULL;
    size_t len = 0;
    CHECK(pdt_r_hex(&r, &bytes, &len));
    CHECK(len == 2 && bytes[0] == 0 && bytes[1] == 0xab);
    free(bytes);
    uint64_t value = 0;
    CHECK(pdt_r_u64(&r, &value) && value == 7);
    float f = 0;
    CHECK(pdt_r_f32(&r, &f) && f == 1.0f);
    double d = 0;
    CHECK(pdt_r_f64(&r, &d) && d == -2.0);
    pam_desktop_color color;
    CHECK(pdt_r_color(&r, &color) && color.r == 0x3a && color.a == 0xff);
    bool some = true;
    CHECK(pdt_r_none(&r, &some) && !some);
    CHECK(pdt_r_open(&r, '{') && pdt_r_u64(&r, &value) && value == 1);
    CHECK(pdt_r_open(&r, '[') && pdt_r_u64(&r, &value) && value == 2 && pdt_r_close(&r, ']'));
    CHECK(pdt_r_close(&r, '}') && pdt_r_at_end(&r));
    pdt_reader_free(&r);

    CHECK(!pdt_reader_init(&r, "\"open", 5));
    pdt_reader_free(&r);
}

static void test_events_round_trip(void) {
    const char *lines[] = {
        "pointer {1 down {#41200000 #41a00000} primary {0 1 0 0} 2 403}",
        "focus-changed 29757589732198854 1",
        "window-focus-changed 1 1",
        "key {1 1 \"a\" {0 0 0 1} 0}",
    };
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        pdt_reader r;
        pam_desktop_backend_event event;
        bool ok = pdt_reader_init(&r, lines[i], strlen(lines[i])) && pdt_get_event(&r, &event);
        if (!ok) {
            fprintf(stderr, "event %zu: %s\n", i, r.error);
        }
        CHECK(ok);
        pdt_reader_free(&r);
        if (!ok) {
            continue;
        }
        pam_desktop_backend_event copy;
        pd_event_clone(&event, &copy);
        pd_event_free(&event);
        pdt_writer w;
        pdt_writer_init(&w, "");
        pdt_put_event(&w, &copy);
        CHECK_STR(w.text.ptr, lines[i]);
        pdt_writer_free(&w);
        pd_event_free(&copy);
    }
}

/* ---- script and inbox lines ------------------------------------------------------------- */

static void test_inbox_lines_round_trip(void) {
    const char *lines[] = {
        "worker 1 commit x504e",       "worker 2 call 7 \"text\" \"measure\" x",
        "worker 1 call-typed 3 10 x01", "worker 1 error \"boom\"",
        "worker 1 ready",              "worker 1 exited 0",
        "result 1 7 1 x",              "context-menu 5 \"copy\"",
        "open-url \"pam://x\"",        "image-progress 3 10 20",
        "image-fetched 3 ok {file \"/a.png\"}", "image-fetched 3 err \"404\"",
        "media-stored 4 9 ok \"/m\" 12", "terminal 8",
    };
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        char error[256] = "";
        pd_inbound *item = pd_trace_parse_inbound(lines[i], strlen(lines[i]), error, sizeof error);
        CHECK(item != NULL);
        if (!item) {
            fprintf(stderr, "inbox %zu: %s\n", i, error);
            continue;
        }
        pd_string line = {0};
        pd_trace_inbound_line(item, &line);
        char expected[256];
        snprintf(expected, sizeof expected, "< %s", lines[i]);
        CHECK_STR(line.ptr, expected);
        pd_string_free(&line);
        pd_inbound_free(item);
    }
}

static void test_driving_consumes_inputs_after_their_outputs(void) {
    const char *trace = "PDT1\n"
                        "@platform \"macos\"\n"
                        "> window_metrics 1 => {{#44480000 #44160000} #3f800000 #3f800000 0 #42700000 0}\n"
                        "< pump 5\n"
                        "< event window-focus-changed 1 1\n"
                        "> request_frame\n"
                        "< inbox\n"
                        "< worker 1 ready\n"
                        "< capture\n";
    char error[128] = "";
    pd_trace_header header;
    pd_trace_header_init(&header);
    CHECK(pd_trace_header_parse(&header, trace, strlen(trace), error, sizeof error));
    CHECK(header.platform.len == 5 && memcmp(header.platform.ptr, "macos", 5) == 0);
    pd_trace_script *script = pd_trace_script_parse(trace, strlen(trace), error, sizeof error);
    CHECK(script != NULL);
    char *trace_path = temporary_path("pd-trace-test");
    FILE *out = fopen(trace_path, "wb");
    pd_trace_start_driving(out, true, &header, script);
    pd_trace_input_kind kind;
    uint64_t time;
    bool events_only;
    CHECK(pd_trace_next_input(&kind, &time, &events_only) && kind == PD_TRACE_INPUT_PUMP && time == 5);
    /* One output recorded before the event: not due yet. */
    CHECK(!pd_trace_events_pending(false));
    pdt_writer w;
    pdt_writer_init(&w, "window_metrics 1");
    pd_trace_output(w.text.ptr, w.text.len);
    pdt_writer_free(&w);
    CHECK(pd_trace_events_pending(false));
    pam_desktop_backend_event event;
    CHECK(pd_trace_script_event(&event));
    CHECK(event.kind == PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED && event.u.window_focus_changed.focused);
    pd_event_free(&event);
    /* The inbox waits for the second output; real items are dropped. */
    CHECK(pd_trace_take_inbox(pd_inbound_new(PD_INBOUND_RELOAD)) == NULL);
    pd_trace_output("request_frame", 13);
    pd_inbound *items = pd_trace_take_inbox(NULL);
    CHECK(items && items->kind == PD_INBOUND_WORKER && items->message.kind == PD_MESSAGE_READY && !items->next);
    pd_inbound_list_free(items);
    pdt_reader r;
    CHECK(pd_trace_recorded_answer("window_metrics", &r));
    pam_desktop_window_metrics metrics;
    CHECK(pdt_get_window_metrics(&r, &metrics) && metrics.size.width == 800.0f && metrics.refresh_rate == 60.0f);
    pdt_reader_free(&r);
    CHECK(!pd_trace_recorded_answer("window_metrics", &r));
    CHECK(pd_trace_next_input(&kind, &time, &events_only) && kind == PD_TRACE_INPUT_CAPTURE);
    CHECK(!pd_trace_next_input(&kind, &time, &events_only));
    pd_trace_finish();
    pd_trace_header_free(&header);
    size_t size = 0;
    char *buffer = read_whole(trace_path, &size);
    remove(trace_path);
    free(trace_path);
    CHECK(strstr(buffer, "PDT1\n@window ") == buffer);
    CHECK(strstr(buffer, "> window_metrics 1\n< event window-focus-changed 1 1\n> request_frame\n< inbox\n< worker 1 "
                         "ready\n") != NULL);
    free(buffer);
}

/* ---- timers ---------------------------------------------------------------------------- */

static void test_timers_fire_in_order_and_can_be_replaced(void) {
    pd_timers timers = {0};
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_LONG_PRESS, 1), 300);
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_PRESS_IN, 2), 100);
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_SCRIPT, 0), 100);
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_LONG_PRESS, 1), 200); /* replaces 300 */
    uint64_t deadline = 0;
    CHECK(pd_timers_next_deadline(&timers, &deadline) && deadline == 100);
    CHECK(pd_timers_is_pending(&timers, pd_timer_make(PD_TIMER_LONG_PRESS, 1)));
    size_t count = 0;
    pd_timer *due = pd_timers_take_due(&timers, 250, &count);
    CHECK(count == 3);
    CHECK(pd_timer_eq(due[0], pd_timer_make(PD_TIMER_PRESS_IN, 2)));
    CHECK(pd_timer_eq(due[1], pd_timer_make(PD_TIMER_SCRIPT, 0)));
    CHECK(pd_timer_eq(due[2], pd_timer_make(PD_TIMER_LONG_PRESS, 1)));
    free(due);
    CHECK(!pd_timers_next_deadline(&timers, &deadline));
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_MARQUEE, 9), 10);
    CHECK(pd_timers_cancel(&timers, pd_timer_make(PD_TIMER_MARQUEE, 9)));
    CHECK(!pd_timers_cancel(&timers, pd_timer_make(PD_TIMER_MARQUEE, 9)));
    pd_timers_free(&timers);
}

/* ---- event queue and inbox ------------------------------------------------------------------ */

static int wakes = 0;
static void count_wake(void *context) {
    (void)context;
    wakes++;
}

/* A queue that never held an event has no buffer: taking from it must not
 * touch a NULL source (UBSan found memcpy(dst, NULL, 0) here). */
static void test_take_all_from_an_empty_queue(void) {
    pam_desktop_event_queue *queue = pam_desktop_event_queue_new();
    size_t count = 99;
    pam_desktop_backend_event *events = pd_event_queue_take_all(queue, &count);
    CHECK(events != NULL && count == 0);
    free(events);
    events = pd_event_queue_take_all(queue, &count);
    CHECK(count == 0);
    free(events);
    pam_desktop_event_queue_free(queue);
}

static void test_queue_and_inbox(void) {
    pam_desktop_event_queue *queue = pam_desktop_event_queue_new();
    char text[] = "hello";
    pam_desktop_backend_event event;
    memset(&event, 0, sizeof event);
    event.kind = PAM_DESKTOP_EVENT_MENU_ACTION;
    event.u.menu_action.id.ptr = text;
    event.u.menu_action.id.len = 5;
    for (int i = 0; i < 40; i++) {
        pam_desktop_event_queue_push(queue, &event); /* no runtime installed: no drain */
    }
    text[0] = 'j'; /* the queue holds its own copy */
    size_t count = 0;
    pam_desktop_backend_event *events = pd_event_queue_take_all(queue, &count);
    CHECK(count == 40);
    CHECK(events[39].u.menu_action.id.len == 5 && memcmp(events[39].u.menu_action.id.ptr, "hello", 5) == 0);
    for (size_t i = 0; i < count; i++) {
        pd_event_free(&events[i]);
    }
    free(events);
    pam_desktop_event_queue_push_deferred(queue, &event);
    pam_desktop_event_queue_free(queue); /* frees the queued copy */

    pd_inbox *inbox = pd_inbox_new(count_wake, NULL);
    pd_inbox_post(inbox, pd_inbound_new(PD_INBOUND_RELOAD));
    pd_inbox_post(inbox, pd_inbound_new(PD_INBOUND_TERMINAL));
    CHECK(wakes == 1); /* one wake until the UI thread takes the batch */
    pd_reply reply = pd_reply_new(inbox, 3, 11);
    pd_reply_failure(reply, "nope");
    pd_inbox_release(inbox); /* the posted items go with the last reference */
}

/* ---- worker ---------------------------------------------------------------------------------- */

typedef struct received {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    int kinds[8];
    int count;
    bool exited;
} received;

static void sink(void *context, pd_worker_message *message) {
    received *r = context;
    pthread_mutex_lock(&r->lock);
    if (r->count < 8) {
        r->kinds[r->count++] = message->kind;
    }
    if (message->kind == PD_MESSAGE_EXITED) {
        r->exited = true;
    }
    pd_worker_message_free(message);
    pthread_cond_broadcast(&r->changed);
    pthread_mutex_unlock(&r->lock);
}

/* The child reads the first host frame into $PD_TEST_OUT, answers a ready
 * and a call frame and exits: /bin/sh on POSIX, or PHP when $PD_TEST_PHP
 * names a php executable (the only choice on Windows). */
#ifndef _WIN32
static const char FRAMES_SH[] = "printf '\\001\\000\\000\\000\\005';"
                                " printf '\\027\\000\\000\\000\\002\\007\\000\\000\\000\\000\\000\\000\\000\\004\\000\\004\\000"
                                "textmeas\\001\\002'";
#endif
static const char FRAMES_PHP[] =
    "<?php\n"
    "$in = '';\n"
    "while (strlen($in) < 5 && !feof(STDIN)) { $in .= fread(STDIN, 5 - strlen($in)); }\n"
    "file_put_contents(getenv('PD_TEST_OUT'), $in);\n"
    "fwrite(STDOUT, \"\\x01\\x00\\x00\\x00\\x05\");\n"
    "fwrite(STDOUT, \"\\x17\\x00\\x00\\x00\\x02\\x07\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x04\\x00\\x04\\x00textmeas\\x01\\x02\");\n"
    "exit(basename($argv[0]) === basename(getenv('PD_TEST_ENTRY')) ? 0 : 3);\n";

static void test_worker_frames_with_a_child(void) {
    char *out_path = temporary_path("pd-worker-test");
    char *script_path = NULL;
    const char *php = getenv("PD_TEST_PHP");
    pd_worker_command command;
    if (php && *php) {
        script_path = temporary_path("pd-worker-test-php");
        FILE *script = fopen(script_path, "wb");
        CHECK(script != NULL);
        if (script) {
            fputs(FRAMES_PHP, script);
            fclose(script);
        }
        pd_worker_command_init(&command, php, script_path);
        pd_worker_command_set_env(&command, "PD_TEST_ENTRY", script_path);
    } else {
#ifdef _WIN32
        fprintf(stderr, "worker test skipped: set PD_TEST_PHP to a php.exe\n");
        free(out_path);
        return;
#else
        char script[512];
        snprintf(script, sizeof script, "head -c 5 > \"$PD_TEST_OUT\"; %s; test \"$1\" = entry.php", FRAMES_SH);
        pd_worker_command_init(&command, "/bin/sh", "entry.php");
        pd_worker_command_add_argument(&command, "-c");
        pd_worker_command_add_argument(&command, script);
        pd_worker_command_add_argument(&command, "worker");
#endif
    }
    pd_worker_command_set_env(&command, "PD_TEST_OUT", out_path);
    received r;
    memset(&r, 0, sizeof r);
    pthread_mutex_init(&r.lock, NULL);
    pthread_cond_init(&r.changed, NULL);
    char error[256] = "";
    pd_worker *worker = pd_worker_spawn(&command, sink, &r, error, sizeof error);
    CHECK(worker != NULL);
    if (worker) {
        pd_worker_resynchronize(worker);
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += 20;
        pthread_mutex_lock(&r.lock);
        while (!r.exited) {
            if (pthread_cond_timedwait(&r.changed, &r.lock, &deadline) != 0) {
                break;
            }
        }
        pthread_mutex_unlock(&r.lock);
        CHECK(r.exited);
        CHECK(r.count == 3 && r.kinds[0] == PD_MESSAGE_READY && r.kinds[1] == PD_MESSAGE_CALL &&
              r.kinds[2] == PD_MESSAGE_EXITED);
        pd_worker_free(worker);
    } else {
        fprintf(stderr, "spawn: %s\n", error);
    }
    size_t n = 0;
    char *bytes = read_whole(out_path, &n);
    CHECK(n == 5 && bytes[0] == 1 && bytes[1] == 0 && bytes[4] == PD_HOST_RESYNC);
    free(bytes);
    remove(out_path);
    free(out_path);
    if (script_path) {
        remove(script_path);
        free(script_path);
    }
    pd_worker_command_free(&command);
    pthread_cond_destroy(&r.changed);
    pthread_mutex_destroy(&r.lock);
}

static void test_worker_decode_rejects_short_calls(void) {
    pd_worker_message message;
    const uint8_t ready[1] = {0};
    CHECK(pd_worker_decode(PD_WORKER_READY, ready, 0, &message) && message.kind == PD_MESSAGE_READY);
    pd_worker_message_free(&message);
    const uint8_t short_call[4] = {1, 2, 3, 4};
    CHECK(!pd_worker_decode(PD_WORKER_CALL, short_call, 4, &message));
    const uint8_t invalid[2] = {0xff, 'a'};
    CHECK(pd_worker_decode(PD_WORKER_ERROR, invalid, 2, &message) && message.kind == PD_MESSAGE_ERROR);
    CHECK(message.payload_len == 4 && memcmp(message.payload, "\xef\xbf\xbd" "a", 4) == 0);
    pd_worker_message_free(&message);
}

/* ---- misc ---------------------------------------------------------------------------------- */

static void test_environment_json(void) {
    pam_desktop_window_metrics metrics = {{800.0f, 600.5f}, 1.25f, 1.0f, false, 60.0f, true};
    char *json = pd_boot_metrics_json(&metrics);
    CHECK_STR(json, "{\"width\":800,\"height\":600.5,\"density\":1.25,\"fontScale\":1,\"safeAreaTop\":0,"
                    "\"safeAreaRight\":0,\"safeAreaBottom\":0,\"safeAreaLeft\":0,\"refreshRate\":60,"
                    "\"reducedMotion\":true,\"deviceType\":\"desktop\",\"pointer\":\"fine\",\"inputMode\":\"mouse\","
                    "\"displayMode\":\"window\"}");
    free(json);
    char *contract = pd_renderer_contract_json();
    CHECK_STR(contract, "{\"abi\":1,\"events\":[80,2011],\"properties\":[543,2052],\"protocol\":[1,1]}");
    free(contract);
    const char report[] = "PAMERR1\n{\"type\":\"Error\",\"phase\":\"render\",\"message\":\"boom\",\"file\":\"a.php\","
                          "\"line\":3,\"frames\":[{\"call\":\"f()\",\"file\":\"b.php\",\"line\":9}]}";
    char *description = pd_describe_php_error(report, sizeof report - 1);
    CHECK_STR(description, "PHP Error in render phase: boom\n    at a.php:3\n    f() (b.php:9)");
    free(description);
    description = pd_describe_php_error("plain", 5);
    CHECK_STR(description, "PHP error: plain");
    free(description);
}

static void test_driver_parses_steps(void) {
    char *error = NULL;
    pd_driver *driver = pd_driver_parse(
        pd_str_c("{\"steps\":[{\"wait\":\"#a\"},{\"doubleClick\":\"Go\",\"timeout\":5},{\"type\":\"hi\",\"into\":\"@f\"},"
                 "{\"sleep\":90000},{\"expectNot\":\"x\"}]}"),
        &error);
    CHECK(driver != NULL && pd_driver_steps(driver) == 5);
    pd_driver_free(driver);
    driver = pd_driver_parse(pd_str_c("[{\"jump\":1}]"), &error);
    CHECK(driver == NULL && error && strstr(error, "step 1 is not one the driver knows") == error);
    free(error);
    error = NULL;
    driver = pd_driver_parse(pd_str_c("{\"a\":1}"), &error);
    CHECK(driver == NULL && error && strcmp(error, "a script is a list of steps") == 0);
    free(error);
}

/* ---- shell ---------------------------------------------------------------------------------- */

static bool accelerator(const char *text, const char *key, pam_desktop_modifiers *modifiers) {
    char *parsed = NULL;
    pam_desktop_modifiers ignored;
    if (!pd_accelerator_parse(pd_str_c(text), &parsed, modifiers ? modifiers : &ignored)) {
        return key == NULL;
    }
    bool same = key && strcmp(parsed, key) == 0;
    free(parsed);
    return same;
}

static void test_accelerators_parse_like_rust(void) {
    pam_desktop_modifiers save;
    CHECK(accelerator("Ctrl+Shift+S", "s", &save));
    CHECK(save.control && save.shift && !save.alt && !save.meta);
    pam_desktop_str upper = {"S", 1}, lower = {"s", 1};
    pam_desktop_modifiers none = {0};
    CHECK(pd_accelerator_matches(lower, save, upper, save));
    CHECK(!pd_accelerator_matches(lower, save, lower, none));
    CHECK(accelerator("Alt+F4", "F4", NULL));
    CHECK(accelerator("CmdOrCtrl+KeyP", "p", NULL));
    CHECK(accelerator("Ctrl++", "+", NULL));
    CHECK(accelerator("Ctrl+Plus", "+", NULL));
    CHECK(accelerator("Esc", "Escape", NULL));
    CHECK(accelerator("Shift+Left", "ArrowLeft", NULL));
    CHECK(accelerator(" Ctrl + Digit1 ", "1", NULL));
    CHECK(accelerator("F", "f", NULL));
    /* char::to_lowercase beyond ASCII (shell.rs:111), one char to two included. */
    CHECK(accelerator("Ctrl+\xC3\x89", "\xC3\xA9", NULL));
    CHECK(accelerator("Ctrl+\xCE\xA3", "\xCF\x83", NULL));
    CHECK(accelerator("Ctrl+\xC4\xB0", "i\xCC\x87", NULL));
    pam_desktop_modifiers portable;
    CHECK(accelerator("CmdOrCtrl+N", "n", &portable));
#ifdef __APPLE__
    CHECK(portable.meta && !portable.control);
#else
    CHECK(portable.control && !portable.meta);
#endif
    CHECK(accelerator("Ctrl", NULL, NULL));
    CHECK(accelerator("Ctrl+A+B", NULL, NULL));
    CHECK(accelerator("Ctrl+F99", NULL, NULL));
    CHECK(accelerator("Ctrl++A", NULL, NULL));
    CHECK(accelerator("", NULL, NULL));
}

static void test_menus_decode_like_rust(void) {
    pam_desktop_menu menu;
    CHECK(pd_menu_parse(pd_str_c("[{\"label\":\"File\",\"children\":[{\"id\":\"new\",\"label\":\"New\",\"shortcut\":"
                                 "\"CmdOrCtrl+N\"},{\"separator\":true},{\"id\":\"wrap\",\"label\":\"Wrap\",\"checked\":"
                                 "true,\"enabled\":false},{\"role\":\"quit\",\"label\":\"Quit\"}]}]"),
                        &menu));
    CHECK(menu.count == 1 && menu.nodes[0].kind == PAM_DESKTOP_MENU_SUBMENU && menu.nodes[0].child_count == 4);
    if (menu.count == 1 && menu.nodes[0].child_count == 4) {
        const pam_desktop_menu_node *children = menu.nodes[0].children;
        CHECK(children[0].has_accelerator && strcmp(children[0].id.ptr, "new") == 0);
        CHECK(children[1].kind == PAM_DESKTOP_MENU_SEPARATOR);
        CHECK(children[2].checked == 1 && !children[2].enabled);
        CHECK(children[3].role == PAM_DESKTOP_MENU_ROLE_QUIT && children[3].checked == PAM_DESKTOP_UNSET);
    }
    pd_menu_free(&menu);
    CHECK(!pd_menu_parse(pd_str_c("[{\"label\":\"Broken\"}]"), &menu));
    CHECK(!pd_menu_parse(pd_str_c("{}"), &menu));
    char deep[2048] = "{\"id\":\"leaf\",\"label\":\"Leaf\"}";
    for (int i = 0; i < 8; i++) {
        char next[2048];
        snprintf(next, sizeof next, "{\"label\":\"Level\",\"children\":[%s]}", deep);
        strcpy(deep, next);
    }
    char wrapped[2100];
    snprintf(wrapped, sizeof wrapped, "[%s]", deep);
    CHECK(!pd_menu_parse(pd_str_c(wrapped), &menu));

    const char context[] = "[{\"id\":\"copy\",\"title\":\"Copy\"},{\"id\":\"delete\",\"title\":\"Delete\","
                           "\"destructive\":true,\"disabled\":true},{\"title\":\"No id\"}]";
    CHECK(pd_context_menu_parse((const uint8_t *)context, sizeof context - 1, &menu));
    CHECK(menu.count == 2 && menu.nodes[1].destructive && !menu.nodes[1].enabled);
    pd_menu_free(&menu);
    CHECK(!pd_context_menu_parse((const uint8_t *)"[]", 2, &menu));
}

static void test_shell_events_queue_until_php_polls(void) {
    pd_inbox *inbox = pd_inbox_new(count_wake, NULL);
    pd_controller *shell = pd_shell_new(NULL);
    for (int i = 0; i < 80; i++) {
        char id[8];
        snprintf(id, sizeof id, "%d", i);
        pd_shell_emit(shell, "menu", pd_str_c(id), pd_str_c("{}"));
    }
    /* 64 kept: `next` gets "16" first. */
    pd_shell_desktop_module(NULL, shell, pd_str_c("next"), NULL, 0, pd_reply_new(inbox, 1, 1));
    pd_inbound *items = pd_inbox_take(inbox);
    CHECK(items && items->kind == PD_INBOUND_MODULE_RESULT && items->status == PD_MODULE_SUCCESS);
    if (items) {
        pd_wiremap map;
        pd_str id;
        CHECK(pd_wiremap_decode(items->payload, items->payload_len, &map) == PD_WIREMAP_OK &&
              pd_wiremap_text(&map, "id", &id) && pd_str_eq_c(id, "16"));
        pd_wiremap_free(&map);
    }
    pd_inbound_list_free(items);
    pd_shell_reset(shell);
    pd_shell_desktop_module(NULL, shell, pd_str_c("next"), NULL, 0, pd_reply_new(inbox, 1, 2));
    pd_shell_desktop_module(NULL, shell, pd_str_c("next"), NULL, 0, pd_reply_new(inbox, 1, 3));
    items = pd_inbox_take(inbox); /* the second listener is refused */
    CHECK(items && items->request == 3 && items->status != PD_MODULE_SUCCESS && !items->next);
    pd_inbound_list_free(items);
    pd_shell_emit(shell, "shortcut", pd_str_c("search"), pd_str_c("{}"));
    items = pd_inbox_take(inbox);
    CHECK(items && items->request == 2 && items->status == PD_MODULE_SUCCESS);
    pd_inbound_list_free(items);
    pd_shell_free(shell);
    pd_inbox_release(inbox);
}

/* ---- a worker that ends before it boots ------------------------------------------------------- */

static char *path_in(const char *directory, const char *name) {
    size_t len = strlen(directory) + strlen(name) + 2;
    char *path = malloc(len);
    snprintf(path, len, "%s/%s", directory, name);
    return path;
}

static void ignore_wake(void *context) { (void)context; }

/* Runs a production or development runtime on the worker messages of
 * `inputs` (trace lines after the header), as core/tools/trace_driver.c
 * does; answers whether the runtime finished. */
static bool drive_worker_trace(bool development, const char *inputs) {
    char trace[512];
    snprintf(trace, sizeof trace, "PDT1\n@platform \"linux\"\n@development %d\n%s", development ? 1 : 0, inputs);
    char error[256] = "";
    pd_trace_header header;
    pd_trace_header_init(&header);
    CHECK(pd_trace_header_parse(&header, trace, strlen(trace), error, sizeof error));
    pd_trace_script *script = pd_trace_script_parse(trace, strlen(trace), error, sizeof error);
    CHECK(script != NULL);
    if (!script) {
        pd_trace_header_free(&header);
        return false;
    }
    char *scratch = temporary_path("pd-worker-boot");
    pam_desktop_runtime_config *config = pd_runtime_config_new();
    config->directories.data = path_in(scratch, "data");
    config->directories.cache = path_in(scratch, "cache");
    config->directories.state = path_in(scratch, "state");
    config->directories.assets = pd_xstrndup("", 0);
    CHECK(pd_make_dirs(config->directories.data) && pd_make_dirs(config->directories.cache) &&
          pd_make_dirs(config->directories.state));
    char *output = path_in(scratch, "out.pdt");
    pd_trace_start_driving(fopen(output, "wb"), true, &header, script);
    pd_worker_command_init(&config->worker, "pam-trace-worker", "index.php");
    config->platform = "linux";
    config->development = header.development;
    pd_trace_header_free(&header);
    pam_desktop_event_queue *events = pam_desktop_event_queue_new();
    pd_inbox *inbox = pd_inbox_new(ignore_wake, NULL);
    pd_scripted_backend scripted;
    pd_scripted_backend_init(&scripted);
    pd_tracing_backend tracing;
    tracing.inner = pd_scripted_backend_make(&scripted);
    pd_runtime *runtime = pd_runtime_new(pd_tracing_backend_make(&tracing), inbox, events, config, error, sizeof error);
    pd_inbox_release(inbox);
    CHECK(runtime != NULL);
    bool finished = false;
    if (runtime) {
        pd_trace_input_kind kind;
        uint64_t time;
        bool events_only;
        while (pd_trace_next_input(&kind, &time, &events_only)) {
            CHECK(kind == PD_TRACE_INPUT_PUMP);
            pd_trace_set_clock(time);
            pd_runtime_drain(runtime);
        }
        finished = pd_runtime_is_finished(runtime);
        pd_runtime_drop(runtime);
    }
    pd_trace_finish();
    pam_desktop_event_queue_free(events);
    pd_remove_tree(scratch);
    free(output);
    free(scratch);
    return finished;
}

/* Production ends with an error when PHP never booted (a runtime that
 * cannot start), and quietly once it did; development keeps the window. */
static void test_worker_that_never_boots_fails_the_run(void) {
    CHECK(!pd_runtime_worker_failed());
    CHECK(drive_worker_trace(false, "< pump 0\n< inbox\n< worker 1 ready\n< pump 1\n< inbox\n< worker 1 exited 0\n"
                                    "< pump 2\n"));
    CHECK(!pd_runtime_worker_failed());
    CHECK(!drive_worker_trace(true, "< pump 0\n< inbox\n< worker 1 exited 70\n< pump 1\n"));
    CHECK(!pd_runtime_worker_failed());
    /* Last: the failure is the process's and stays. */
    CHECK(drive_worker_trace(false, "< pump 0\n< inbox\n< worker 1 exited 70\n< pump 1\n"));
    CHECK(pd_runtime_worker_failed());
}

int main(void) {
    test_writer_escapes_like_rust();
    test_reader_round_trips();
    test_events_round_trip();
    test_inbox_lines_round_trip();
    test_driving_consumes_inputs_after_their_outputs();
    test_timers_fire_in_order_and_can_be_replaced();
    test_take_all_from_an_empty_queue();
    test_queue_and_inbox();
    test_worker_frames_with_a_child();
    test_worker_decode_rejects_short_calls();
    test_environment_json();
    test_driver_parses_steps();
    test_accelerators_parse_like_rust();
    test_menus_decode_like_rust();
    test_shell_events_queue_until_php_polls();
    test_worker_that_never_boots_fails_the_run();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* Glue between the PHP worker, the layout engine, the scene and a backend
 * (runtime.rs). Everything here runs on the UI thread except the inbox,
 * which other threads post into. */
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pam_native_protocol.h"
#include "pd_backend_view.h"
#include "pd_frame_dump.h"
#include "pd_json.h"
#include "pd_keys.h"
#include "pd_trace_hooks.h"
#include "runtime_internal.h"
#include "pd_watch.h"

static uint64_t script_poll_ms(uint64_t usual);

/* A ported controller: allocated and initialised in place. */
#define NEW_CONTROLLER(name, init)                                                                               \
    do {                                                                                                         \
        runtime->name = pd_xcalloc(1, sizeof *runtime->name);                                                    \
        init(runtime->name);                                                                                     \
    } while (0)

/* ---- inbox --------------------------------------------------------------------------- */

pd_inbound *pd_inbound_new(pd_inbound_kind kind) {
    pd_inbound *item = pd_xcalloc(1, sizeof *item);
    item->kind = kind;
    return item;
}

void pd_inbound_free(pd_inbound *item) {
    if (!item) {
        return;
    }
    pd_worker_message_free(&item->message);
    free(item->payload);
    free(item->text);
    free(item);
}

void pd_inbound_list_free(pd_inbound *list) {
    while (list) {
        pd_inbound *next = list->next;
        pd_inbound_free(list);
        list = next;
    }
}

struct pd_inbox {
    pthread_mutex_t lock;
    pd_inbound *head;
    pd_inbound **tail;
    atomic_bool wake_pending;
    atomic_size_t references;
    pam_desktop_waker waker;
    void *waker_context;
};

pd_inbox *pd_inbox_new(pam_desktop_waker waker, void *waker_context) {
    pd_inbox *inbox = pd_xcalloc(1, sizeof *inbox);
    pthread_mutex_init(&inbox->lock, NULL);
    inbox->tail = &inbox->head;
    atomic_init(&inbox->wake_pending, false);
    atomic_init(&inbox->references, 1);
    inbox->waker = waker;
    inbox->waker_context = waker_context;
    return inbox;
}

pd_inbox *pd_inbox_retain(pd_inbox *inbox) {
    atomic_fetch_add_explicit(&inbox->references, 1, memory_order_relaxed);
    return inbox;
}

void pd_inbox_release(pd_inbox *inbox) {
    if (!inbox || atomic_fetch_sub_explicit(&inbox->references, 1, memory_order_acq_rel) != 1) {
        return;
    }
    pd_inbound_list_free(inbox->head);
    pthread_mutex_destroy(&inbox->lock);
    free(inbox);
}

void pd_inbox_post(pd_inbox *inbox, pd_inbound *item) {
    item->next = NULL;
    pthread_mutex_lock(&inbox->lock);
    *inbox->tail = item;
    inbox->tail = &item->next;
    pthread_mutex_unlock(&inbox->lock);
    if (!atomic_exchange_explicit(&inbox->wake_pending, true, memory_order_acq_rel) && inbox->waker) {
        inbox->waker(inbox->waker_context);
    }
}

pd_inbound *pd_inbox_take(pd_inbox *inbox) {
    atomic_store_explicit(&inbox->wake_pending, false, memory_order_release);
    pthread_mutex_lock(&inbox->lock);
    pd_inbound *items = inbox->head;
    inbox->head = NULL;
    inbox->tail = &inbox->head;
    pthread_mutex_unlock(&inbox->lock);
    return pd_trace_take_inbox(items);
}

/* ---- the UI thread's pump ------------------------------------------------------------------ */

static _Thread_local pd_runtime *PUMP = NULL;
static _Thread_local bool EVENTS_ONLY = false;

bool pd_set_events_only(bool only) {
    bool previous = EVENTS_ONLY;
    EVENTS_ONLY = only;
    return previous;
}

void pd_runtime_install(pd_runtime *runtime) { PUMP = runtime; }

/* The AppKit backend's busy probe (backends/appkit/include/backend_assumed.h,
 * Rust's `Events::set_busy_probe`): an event that arrives while the runtime
 * drains, or before it is installed, waits for the next turn of the run loop
 * instead of pumping from inside the drain. */
bool pam_desktop_runtime_busy(void);
bool pam_desktop_runtime_busy(void) { return PUMP == NULL || PUMP->draining; }

void pam_desktop_pump(void) {
    if (PUMP) {
        pd_runtime_drain(PUMP);
    }
}

/* ---- event queue ------------------------------------------------------------------------------ */

struct pam_desktop_event_queue {
    pam_desktop_backend_event *items;
    size_t head, len, cap;
};

pam_desktop_event_queue *pam_desktop_event_queue_new(void) { return pd_xcalloc(1, sizeof(pam_desktop_event_queue)); }

void pam_desktop_event_queue_free(pam_desktop_event_queue *queue) {
    if (!queue) {
        return;
    }
    for (size_t i = queue->head; i < queue->len; i++) {
        pd_event_free(&queue->items[i]);
    }
    free(queue->items);
    free(queue);
}

void pam_desktop_event_queue_push_deferred(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event) {
    if (queue->head > 0 && queue->head == queue->len) {
        queue->head = queue->len = 0;
    }
    if (queue->len == queue->cap) {
        if (queue->head > 0) {
            memmove(queue->items, queue->items + queue->head, (queue->len - queue->head) * sizeof *queue->items);
            queue->len -= queue->head;
            queue->head = 0;
        }
        if (queue->len == queue->cap) {
            queue->cap = queue->cap ? queue->cap * 2 : 16;
            queue->items = pd_xrealloc(queue->items, queue->cap * sizeof *queue->items);
        }
    }
    pd_event_clone(event, &queue->items[queue->len++]);
}

void pam_desktop_event_queue_push(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event) {
    pam_desktop_event_queue_push_deferred(queue, event);
    bool outer = pd_set_events_only(true);
    pam_desktop_pump();
    pd_set_events_only(outer);
}

pam_desktop_backend_event *pd_event_queue_take_all(pam_desktop_event_queue *queue, size_t *count) {
    size_t n = queue->len - queue->head;
    pam_desktop_backend_event *events = pd_xmalloc((n ? n : 1) * sizeof *events);
    if (n) {
        memcpy(events, queue->items + queue->head, n * sizeof *events);
    }
    queue->head = queue->len = 0;
    *count = n;
    return events;
}

static bool queue_pop_real(pam_desktop_event_queue *queue, pam_desktop_backend_event *out) {
    if (queue->head == queue->len) {
        return false;
    }
    *out = queue->items[queue->head++];
    return true;
}

/* `EventQueue::pop` with its trace hook. */
static bool queue_pop(pam_desktop_event_queue *queue, pam_desktop_backend_event *out) {
    if (!pd_trace_active()) {
        return queue_pop_real(queue, out);
    }
    if (!pd_trace_driving()) {
        bool popped = queue_pop_real(queue, out);
        if (popped) {
            pd_trace_record_event(out);
        }
        return popped;
    }
    /* The real queue of a driven runtime stays empty (nothing pushes). */
    pam_desktop_backend_event dropped;
    if (queue_pop_real(queue, &dropped)) {
        pd_event_free(&dropped);
    }
    return pd_trace_script_event(out);
}

static bool queue_is_empty(const pam_desktop_event_queue *queue) {
    return !pd_trace_events_pending(queue->head != queue->len);
}

/* ---- configuration ------------------------------------------------------------------------------ */

void pd_set_string(char **slot, const char *value) {
    free(*slot);
    *slot = value ? pd_xstrndup(value, strlen(value)) : NULL;
}

pam_desktop_runtime_config *pd_runtime_config_new(void) {
    pam_desktop_runtime_config *config = pd_xcalloc(1, sizeof *config);
    config->platform = "linux";
    config->window.title = pd_str_dup("PAM Desktop", 11);
    config->window.size = pd_default_window_size();
    config->window.resizable = true;
    config->window.decorated = true;
    pd_set_string(&config->app_version, "");
    pd_set_string(&config->build_number, "");
    return config;
}

static void directories_free(pd_directories *directories) {
    free(directories->data);
    free(directories->cache);
    free(directories->state);
    free(directories->assets);
    memset(directories, 0, sizeof *directories);
}

void pd_runtime_config_free(pam_desktop_runtime_config *config) {
    if (!config) {
        return;
    }
    pd_worker_command_free(&config->worker);
    pd_str_release(&config->window.title);
    for (size_t i = 0; i < config->watch_count; i++) {
        free(config->watch[i]);
    }
    free(config->watch);
    directories_free(&config->directories);
    free(config->app_version);
    free(config->build_number);
    free(config->launch_url);
    for (size_t i = 0; i < config->module_count; i++) {
        free(config->module_names[i]);
        if (config->modules[i]) {
            config->modules[i]->free(config->modules[i]);
        }
    }
    free(config->module_names);
    free(config->modules);
    free(config->script);
    free(config);
}

const char *pam_desktop_runtime_config_launch_url(const pam_desktop_runtime_config *config) {
    return config->launch_url;
}

bool pam_desktop_runtime_config_single_instance(const pam_desktop_runtime_config *config) {
    return config->single_instance;
}

pam_desktop_size pd_default_window_size(void) {
    pam_desktop_size size = {960.0f, 640.0f};
    return size;
}

/* ---- JSON of the worker's environment ------------------------------------------------------------- */

/* Rust's `Display` of an f32 (`{}`): the shortest decimal that round-trips,
 * without an exponent. */
static void rust_display_f32(pd_string *out, float value) {
    if (isnan(value)) {
        pd_string_push(out, "NaN", 3);
        return;
    }
    if (isinf(value)) {
        pd_string_push(out, value < 0 ? "-inf" : "inf", value < 0 ? 4 : 3);
        return;
    }
    char digits[64];
    int precision = 1;
    for (; precision < 10; precision++) {
        snprintf(digits, sizeof digits, "%.*e", precision - 1, (double)value);
        if (strtof(digits, NULL) == value) {
            break;
        }
    }
    /* digits: d.ddde±x → plain decimal. */
    char mantissa[32];
    size_t m = 0;
    bool negative = digits[0] == '-';
    const char *p = digits + (negative ? 1 : 0);
    for (; *p && *p != 'e'; p++) {
        if (*p != '.') {
            mantissa[m++] = *p;
        }
    }
    mantissa[m] = 0;
    int exponent = atoi(p + 1);
    while (m > 1 && mantissa[m - 1] == '0') {
        mantissa[--m] = 0;
    }
    if (negative && !(m == 1 && mantissa[0] == '0')) {
        pd_string_push(out, "-", 1);
    }
    int point = exponent + 1; /* digits before the decimal point */
    if (point <= 0) {
        pd_string_push(out, "0.", 2);
        for (int i = 0; i < -point; i++) {
            pd_string_push(out, "0", 1);
        }
        pd_string_push(out, mantissa, m);
    } else if ((size_t)point >= m) {
        pd_string_push(out, mantissa, m);
        for (size_t i = m; i < (size_t)point; i++) {
            pd_string_push(out, "0", 1);
        }
    } else {
        pd_string_push(out, mantissa, (size_t)point);
        pd_string_push(out, ".", 1);
        pd_string_push(out, mantissa + point, m - (size_t)point);
    }
}

char *pd_boot_metrics_json(const pam_desktop_window_metrics *metrics) {
    pd_string out = {0};
    pd_string_push(&out, "{\"width\":", 9);
    rust_display_f32(&out, metrics->size.width);
    pd_string_push(&out, ",\"height\":", 10);
    rust_display_f32(&out, metrics->size.height);
    pd_string_push(&out, ",\"density\":", 11);
    rust_display_f32(&out, metrics->scale);
    pd_string_push(&out, ",\"fontScale\":", 13);
    rust_display_f32(&out, metrics->font_scale);
    static const char middle[] =
        ",\"safeAreaTop\":0,\"safeAreaRight\":0,\"safeAreaBottom\":0,\"safeAreaLeft\":0,\"refreshRate\":";
    pd_string_push(&out, middle, sizeof middle - 1);
    rust_display_f32(&out, metrics->refresh_rate);
    const char *motion = metrics->reduced_motion ? ",\"reducedMotion\":true" : ",\"reducedMotion\":false";
    pd_string_push(&out, motion, strlen(motion));
    static const char tail[] =
        ",\"deviceType\":\"desktop\",\"pointer\":\"fine\",\"inputMode\":\"mouse\",\"displayMode\":\"window\"}";
    pd_string_push(&out, tail, sizeof tail - 1);
    return out.ptr;
}

/* pam-desktop-wire's versions and limits. */
#define PD_WIRE_PROTOCOL_VERSION 1
#define PD_WIRE_MINIMUM_PROTOCOL_VERSION 1
#define PD_WIRE_ABI_VERSION 1
#define PD_WIRE_CORE_PROPERTY_LIMIT 543
#define PD_WIRE_CORE_EVENT_LIMIT 80
#define PD_WIRE_DESKTOP_PROPERTY_CEILING 2052
#define PD_WIRE_DESKTOP_EVENT_CEILING 2011

char *pd_renderer_contract_json(void) {
    char buffer[160];
    snprintf(buffer, sizeof buffer,
             "{\"abi\":%d,\"events\":[%d,%d],\"properties\":[%d,%d],\"protocol\":[%d,%d]}", PD_WIRE_ABI_VERSION,
             PD_WIRE_CORE_EVENT_LIMIT, PD_WIRE_DESKTOP_EVENT_CEILING, PD_WIRE_CORE_PROPERTY_LIMIT,
             PD_WIRE_DESKTOP_PROPERTY_CEILING, PD_WIRE_MINIMUM_PROTOCOL_VERSION, PD_WIRE_PROTOCOL_VERSION);
    return pd_xstrndup(buffer, strlen(buffer));
}

static void push_json_text(pd_string *out, const pd_json *value, const char *key) {
    pd_str text = {"", 0};
    const pd_json *field = pd_json_get(value, key);
    if (field) {
        pd_json_as_str(field, &text);
    }
    pd_string_push(out, text.ptr, text.len);
}

static int64_t json_line(const pd_json *value) {
    int64_t line = 0;
    const pd_json *field = pd_json_get(value, "line");
    if (field && pd_json_as_i64(field, &line)) {
        return line;
    }
    return 0;
}

char *pd_describe_php_error(const char *report, size_t len) {
    pd_string out = {0};
    static const char prefix[] = "PAMERR1\n";
    if (len < sizeof prefix - 1 || memcmp(report, prefix, sizeof prefix - 1) != 0) {
        pd_string_push(&out, "PHP error: ", 11);
        pd_string_push(&out, report, len);
        return out.ptr;
    }
    pd_str json = pd_str_make(report + sizeof prefix - 1, len - (sizeof prefix - 1));
    pd_json error;
    if (!pd_json_parse(json, &error)) {
        pd_string_push(&out, "PHP error: ", 11);
        pd_string_push(&out, json.ptr, json.len);
        return out.ptr;
    }
    char number[32];
    pd_string_push(&out, "PHP ", 4);
    push_json_text(&out, &error, "type");
    pd_string_push(&out, " in ", 4);
    push_json_text(&out, &error, "phase");
    pd_string_push(&out, " phase: ", 8);
    push_json_text(&out, &error, "message");
    pd_string_push(&out, "\n    at ", 8);
    push_json_text(&out, &error, "file");
    snprintf(number, sizeof number, ":%" PRId64, json_line(&error));
    pd_string_push(&out, number, strlen(number));
    const pd_json *frames = pd_json_get(&error, "frames");
    if (pd_json_is_array(frames)) {
        size_t count = pd_json_len(frames);
        for (size_t i = 0; i < count && i < 6; i++) {
            const pd_json *frame = pd_json_at(frames, i);
            pd_string_push(&out, "\n    ", 5);
            push_json_text(&out, frame, "call");
            pd_string_push(&out, " (", 2);
            push_json_text(&out, frame, "file");
            snprintf(number, sizeof number, ":%" PRId64 ")", json_line(frame));
            pd_string_push(&out, number, strlen(number));
        }
    }
    pd_json_free(&error);
    return out.ptr;
}

/* ---- engine ---------------------------------------------------------------------------------- */

static pd_str request_text(const uint8_t *pointer, size_t length) {
    if (!pointer || length == 0) {
        return pd_str_make("", 0);
    }
    return pd_str_make((const char *)pointer, length);
}

static int32_t measure_trampoline(void *context, const PamDesktopTextMeasureRequest *request,
                                  PamDesktopTextMeasureResult *result) {
    pd_measure_context *measure = context;
    if (!measure->backend) {
        return 0;
    }
    pd_text_source source;
    memset(&source, 0, sizeof source);
    source.text = request_text(request->text, request->text_length);
    source.spans = request_text(request->spans, request->spans_length);
    source.boxes = request_text(request->span_boxes, request->span_boxes_length);
    source.family = request_text(request->font_family, request->font_family_length);
    source.features = request_text(request->font_features, request->font_features_length);
    source.font_size = request->font_size;
    source.font_scale = request->font_scale;
    source.letter_spacing = request->letter_spacing;
    source.line_height = request->line_height;
    source.weight = request->font_weight;
    source.italic = request->italic != 0;
    source.transform = request->text_transform;
    source.max_lines = request->max_lines;
    source.break_strategy = request->break_strategy;
    source.hyphenation = request->hyphenation;
    source.nowrap = false;
    /* An empty paragraph (an input without text) still occupies one line box. */
    bool empty = source.text.len == 0;
    if (empty) {
        source.text = pd_str_make(" ", 1);
        source.spans = pd_str_make("", 0);
        source.boxes = pd_str_make("", 0);
    }
    pd_text_block block = pd_text_source_measure_block(&source);
    float max_width = isfinite(request->available_width) && request->available_width > 0.0f
                          ? request->available_width
                          : INFINITY;
    pd_view_arena arena = {0};
    pam_desktop_text_block view;
    pd_view_text_block(&arena, &block, &view);
    pam_desktop_backend *backend = measure->backend;
    pam_desktop_text_metrics metrics;
    memset(&metrics, 0, sizeof metrics);
    backend->vtable->measure_text(backend->self, &view, max_width, &metrics);
    if (empty) {
        metrics.width = 0.0f;
    }
    pam_desktop_char_metrics characters = {0.0f, 0.0f};
    if (request->flags & PAM_DESKTOP_MEASURE_TEXT_CONTROL) {
        if (!backend->vtable->text_control_metrics ||
            !backend->vtable->text_control_metrics(backend->self, &view, &characters)) {
            characters.average = 0.0f;
            characters.maximum = 0.0f;
        }
    }
    pd_view_arena_free(&arena);
    pd_text_block_free(&block);
    result->width = metrics.width;
    result->height = metrics.height;
    result->first_baseline = metrics.first_baseline;
    result->line_count = metrics.line_count;
    result->avg_char_width = characters.average;
    result->max_char_width = characters.maximum;
    return 1;
}

static PamDesktopEngineHandle *new_engine(const pam_desktop_window_metrics *metrics, pd_measure_context *measure) {
    PamDesktopEngineHandle *engine = pam_desktop_engine_new();
    pam_desktop_engine_set_viewport(engine, metrics->size.width, metrics->size.height);
    pam_desktop_engine_set_text_scale(engine, metrics->font_scale);
    pam_desktop_engine_set_refresh_rate(engine, (double)metrics->refresh_rate);
    pam_desktop_engine_set_text_measurer(engine, measure_trampoline, measure);
    return engine;
}

static void engine_error(const pd_runtime *runtime, const char *what) {
    PamDesktopBuffer message = {0};
    if (pam_desktop_engine_last_error(runtime->engine, &message) == PAM_DESKTOP_STATUS_SUCCESS && message.data) {
        fprintf(stderr, "[pam-desktop] %s: %.*s\n", what, (int)message.length, (const char *)message.data);
    } else {
        fprintf(stderr, "[pam-desktop] %s\n", what);
    }
    pam_desktop_buffer_free(message);
}

/* `PAM_DESKTOP_PROFILE=1`: one stderr line per committed frame (layout and
   native apply times). Read once. */
static bool profile_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("PAM_DESKTOP_PROFILE");
        enabled = value && !strcmp(value, "1");
    }
    return enabled;
}

/* Wall clock in milliseconds modulo 100 s, to line host and worker lines up. */
static unsigned long long profile_clock(void) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return ((unsigned long long)now.tv_sec * 1000ULL + (unsigned long long)now.tv_nsec / 1000000ULL) % 100000ULL;
}

/* `PAM_DESKTOP_TIMELINE=1` (diagnostics): one stderr line per script poll,
   on the profile clock, to line the runtime up with the backend's frames. */
static bool timeline_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("PAM_DESKTOP_TIMELINE");
        enabled = value && !strcmp(value, "1");
    }
    return enabled;
}

/* `apply_batch`: decodes the engine's mutations into the scene. */
static bool apply_batch(pd_runtime *runtime, PamDesktopBuffer *batch) {
    if (!batch->data || batch->length == 0) {
        return true;
    }
    pam_batch decoded;
    pam_batch_init(&decoded);
    pam_protocol_error error;
    memset(&error, 0, sizeof error);
    bool ok = pam_batch_decode(&decoded, batch->data, batch->length, &error);
    if (ok) {
        pd_scene_apply(&runtime->scene, decoded.mutations, decoded.count);
    } else {
        fprintf(stderr, "[pam-desktop] mutation batch rejected: error %d\n", (int)error.code);
    }
    pam_batch_free(&decoded);
    return ok;
}

/* ---- context ----------------------------------------------------------------------------------- */

uint64_t pd_runtime_now_ms(const pd_runtime *runtime) { return pd_trace_now_ms(runtime->started_us); }

pd_ctx pd_runtime_ctx(pd_runtime *runtime) {
    pd_ctx ctx;
    ctx.scene = &runtime->scene;
    ctx.animator = runtime->animator;
    ctx.timers = &runtime->timers;
    ctx.events = &runtime->outbox;
    ctx.commands = &runtime->commands;
    ctx.now_ms = pd_runtime_now_ms(runtime);
    ctx.viewport = runtime->metrics.size;
    ctx.reduced_motion = runtime->metrics.reduced_motion;
    return ctx;
}

static void measure_with_backend(void *context, const struct pd_text_block *block, float max_width,
                                 struct pd_text_metrics *out) {
    pam_desktop_backend *backend = context;
    pd_view_arena arena = {0};
    pam_desktop_text_block view;
    pd_view_text_block(&arena, block, &view);
    pam_desktop_text_metrics metrics;
    memset(&metrics, 0, sizeof metrics);
    backend->vtable->measure_text(backend->self, &view, max_width, &metrics);
    pd_view_arena_free(&arena);
    out->width = metrics.width;
    out->height = metrics.height;
    out->first_baseline = metrics.first_baseline;
    out->line_count = metrics.line_count;
}

pd_measure pd_runtime_measure(pd_runtime *runtime) {
    pd_measure measure = {measure_with_backend, &runtime->backend};
    return measure;
}

void pd_runtime_send_event(pd_runtime *runtime, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len) {
    if (getenv("PAM_DIAG_CLICK")) fprintf(stderr, "[diag] @%llu event %u node %llu (%zu bytes)\n", profile_clock(), (unsigned)kind, (unsigned long long)node, len);
    pd_out_events_push(&runtime->outbox, node, kind, payload, len);
}

void pd_runtime_register_module(pd_runtime *runtime, const char *name, pd_host_module *module) {
    for (size_t i = 0; i < runtime->module_count; i++) {
        if (strcmp(runtime->modules[i].name, name) == 0) {
            runtime->modules[i].module->free(runtime->modules[i].module);
            runtime->modules[i].module = module;
            return;
        }
    }
    pd_module_entry entry = {pd_xstrndup(name, strlen(name)), module};
    PD_VEC_PUSH(runtime->modules, runtime->module_count, runtime->module_cap, entry);
}

pd_reply pd_runtime_reply(pd_runtime *runtime, uint64_t request) {
    return pd_reply_new(runtime->inbox, runtime->generation, request);
}

/* ---- worker ---------------------------------------------------------------------------------- */

typedef struct worker_sink_context {
    pd_inbox *inbox;
    uint64_t generation;
} worker_sink_context;

static void worker_sink(void *context, pd_worker_message *message) {
    worker_sink_context *sink = context;
    pd_inbound *item = pd_inbound_new(PD_INBOUND_WORKER);
    item->generation = sink->generation;
    item->message = *message;
    bool exited = message->kind == PD_MESSAGE_EXITED;
    memset(message, 0, sizeof *message);
    pd_inbox_post(sink->inbox, item);
    if (exited) {
        pd_inbox_release(sink->inbox);
        free(sink);
    }
}

/* ---- prestart ----------------------------------------------------------------------------------
 * PHP takes longer to start (interpreter, extensions, framework) than the
 * toolkit takes to open the window, yet the boot environment (window metrics,
 * appearance) is known only once the window exists. A worker whose bootstrap
 * understands PAM_BOOT_DEFERRED starts before the toolkit, waits for one
 * PD_HOST_BOOT message carrying that environment, and the first runtime
 * adopts it. Until then its messages wait in a holder. */

typedef struct pd_holder {
    pthread_mutex_t lock;
    pd_worker_sink sink; /* NULL until adopted */
    void *context;
    pd_worker_message *queued;
    size_t queued_count, queued_cap;
    int refs; /* the reader thread's and the prestart's */
} pd_holder;

static struct {
    pd_worker *worker;
    pd_holder *holder;
    bool background;
} prestarted;

static void holder_release(pd_holder *holder) {
    pthread_mutex_lock(&holder->lock);
    bool last = --holder->refs == 0;
    pthread_mutex_unlock(&holder->lock);
    if (!last) {
        return;
    }
    for (size_t i = 0; i < holder->queued_count; i++) {
        pd_worker_message_free(&holder->queued[i]);
    }
    free(holder->queued);
    pthread_mutex_destroy(&holder->lock);
    free(holder);
}

static void holder_sink(void *context, pd_worker_message *message) {
    pd_holder *holder = context;
    bool exited = message->kind == PD_MESSAGE_EXITED;
    pthread_mutex_lock(&holder->lock);
    if (holder->sink) {
        holder->sink(holder->context, message);
    } else {
        PD_VEC_PUSH(holder->queued, holder->queued_count, holder->queued_cap, *message);
        memset(message, 0, sizeof *message);
    }
    pthread_mutex_unlock(&holder->lock);
    if (exited) {
        holder_release(holder);
    }
}

/* The bootstrap script (the last interpreter argument) supports a deferred boot. */
static bool bootstrap_defers(const pd_worker_command *command) {
    if (command->argument_count == 0) {
        return false;
    }
    FILE *file = fopen(command->arguments[command->argument_count - 1], "rb");
    if (!file) {
        return false;
    }
    char text[8192];
    size_t len = fread(text, 1, sizeof text - 1, file);
    fclose(file);
    text[len] = '\0';
    return strstr(text, "PAM_BOOT_DEFERRED") != NULL;
}

static void base_worker_command(const pam_desktop_runtime_config *config, pd_worker_command *command) {
    pd_worker_command_clone(&config->worker, command);
    pd_worker_command_set_env(command, "PAM_DESKTOP_PLATFORM", config->platform);
    char *contract = pd_renderer_contract_json();
    pd_worker_command_set_env(command, "PAM_RENDERER_CONTRACT", contract);
    free(contract);
    pd_worker_command_set_env(command, "PAM_DESKTOP_MODE", config->development ? "development" : "production");
    if (config->launch_url) {
        pd_worker_command_set_env(command, "PAM_DESKTOP_LAUNCH_URL", config->launch_url);
    }
}

void pd_worker_prestart(const pam_desktop_runtime_config *config) {
    const char *disabled = getenv("PAM_DESKTOP_PRESTART");
    const char *trace = getenv("PAM_DESKTOP_TRACE");
    if (prestarted.worker || (disabled && !strcmp(disabled, "0")) || (trace && *trace) || pd_trace_active() ||
        pd_trace_driving() || !bootstrap_defers(&config->worker)) {
        return;
    }
    pd_worker_command command;
    base_worker_command(config, &command);
    pd_worker_command_set_env(&command, "PAM_BOOT_DEFERRED", "1");
    pd_holder *holder = pd_xcalloc(1, sizeof *holder);
    pthread_mutex_init(&holder->lock, NULL);
    holder->refs = 2;
    char error[256];
    pd_worker *worker = pd_worker_spawn(&command, holder_sink, holder, error, sizeof error);
    pd_worker_command_free(&command);
    if (!worker) {
        holder->refs = 1;
        holder_release(holder);
        return; /* the runtime spawns it as usual and reports the error */
    }
    prestarted.worker = worker;
    prestarted.holder = holder;
    /* On Intel Macs PHP starts in the background band (low CPU and I/O
       priority) and leaves it once the window exists: started beside the
       toolkit at the usual priority it brought the window about 100 ms
       sooner on the macOS Intel runner but cost 20-30 ms more CPU (host
       and PHP) on the small examples, the two contending at launch.
       PAM_DESKTOP_PRESTART_BACKGROUND=0 or 1 overrides it. */
    const char *background = getenv("PAM_DESKTOP_PRESTART_BACKGROUND");
#if defined(__APPLE__) && defined(__x86_64__)
    prestarted.background = !(background && !strcmp(background, "0"));
#else
    prestarted.background = background && !strcmp(background, "1");
#endif
    if (prestarted.background) {
        pd_worker_set_background(worker, true);
    }
}

void pd_worker_prestart_discard(void) {
    if (!prestarted.worker) {
        return;
    }
    pd_worker_free(prestarted.worker);
    holder_release(prestarted.holder);
    prestarted.worker = NULL;
    prestarted.holder = NULL;
}

static void boot_pair(pd_string *out, const char *name, const char *value) {
    pd_string_push(out, name, strlen(name) + 1);
    pd_string_push(out, value, strlen(value) + 1);
}

/* Hands the prestarted worker its boot environment and the runtime's sink. */
static pd_worker *adopt_prestarted(const char *boot, const char *mode, bool system_dark, bool dark, pd_inbox *inbox,
                                   uint64_t generation) {
    pd_worker *worker = prestarted.worker;
    pd_holder *holder = prestarted.holder;
    if (prestarted.background) {
        pd_worker_set_background(worker, false);
        prestarted.background = false;
    }
    prestarted.worker = NULL;
    prestarted.holder = NULL;
    pd_string env = {0};
    boot_pair(&env, "PAM_BOOT_METRICS", boot);
    boot_pair(&env, "PAM_APPEARANCE_MODE", mode);
    boot_pair(&env, "PAM_SYSTEM_APPEARANCE", system_dark ? "2" : "1");
    boot_pair(&env, "PAM_SYSTEM_DARK", dark ? "1" : "0");
    pd_worker_send_boot(worker, (const uint8_t *)env.ptr, env.len);
    free(env.ptr);
    worker_sink_context *sink = pd_xmalloc(sizeof *sink);
    sink->inbox = pd_inbox_retain(inbox);
    sink->generation = generation;
    pthread_mutex_lock(&holder->lock);
    for (size_t i = 0; i < holder->queued_count; i++) {
        worker_sink(sink, &holder->queued[i]);
    }
    holder->queued_count = 0;
    holder->sink = worker_sink;
    holder->context = sink;
    pthread_mutex_unlock(&holder->lock);
    holder_release(holder);
    return worker;
}

static pd_worker *spawn_worker(const pd_worker_command *base, const pam_desktop_window_metrics *metrics,
                               bool system_dark, uint8_t appearance_mode, pd_inbox *inbox, uint64_t generation,
                               char *error, size_t capacity) {
    if (generation == 1 && prestarted.worker) {
        char *boot = pd_boot_metrics_json(metrics);
        char mode[8];
        snprintf(mode, sizeof mode, "%u", (unsigned)appearance_mode);
        pd_worker *worker = adopt_prestarted(boot, mode, system_dark, metrics->dark, inbox, generation);
        free(boot);
        return worker;
    }
    pd_worker_command command;
    pd_worker_command_clone(base, &command);
    char *boot = pd_boot_metrics_json(metrics);
    pd_worker_command_set_env(&command, "PAM_BOOT_METRICS", boot);
    free(boot);
    char mode[8];
    snprintf(mode, sizeof mode, "%u", (unsigned)appearance_mode);
    pd_worker_command_set_env(&command, "PAM_APPEARANCE_MODE", mode);
    pd_worker_command_set_env(&command, "PAM_SYSTEM_APPEARANCE", system_dark ? "2" : "1");
    pd_worker_command_set_env(&command, "PAM_SYSTEM_DARK", metrics->dark ? "1" : "0");
    pd_worker *worker;
    if (pd_trace_driving()) {
        worker = pd_worker_detached();
    } else {
        worker_sink_context *sink = pd_xmalloc(sizeof *sink);
        sink->inbox = pd_inbox_retain(inbox);
        sink->generation = generation;
        worker = pd_worker_spawn(&command, worker_sink, sink, error, capacity);
        if (!worker) {
            pd_inbox_release(sink->inbox);
            free(sink);
        }
    }
    pd_worker_command_free(&command);
    return worker;
}

/* ---- construction ------------------------------------------------------------------------------- */

static pd_controller_env controller_env(const pd_runtime *runtime, const pam_desktop_runtime_config *config) {
    pd_controller_env env;
    env.directories = &runtime->directories;
    env.http = &config->http;
    env.inbox = runtime->inbox;
    env.development = config->development;
    env.dark = runtime->metrics.dark;
    return env;
}

static void add_module(void *context, const char *name, pd_host_module *module) {
    pd_runtime_register_module(context, name, module);
}

static char *dup_or_null(const char *text) { return text ? pd_xstrndup(text, strlen(text)) : NULL; }

pd_runtime *pd_runtime_new(pam_desktop_backend backend, pd_inbox *inbox, pam_desktop_event_queue *events,
                           pam_desktop_runtime_config *config, char *error, size_t error_capacity) {
    pd_runtime *runtime = pd_xcalloc(1, sizeof *runtime);
    runtime->backend = backend;
    runtime->config = config;
    const pam_desktop_backend_vtable *v = backend.vtable;
    const char *assets = config->directories.assets ? config->directories.assets : "";
    pam_desktop_str asset_root = {assets, strlen(assets)};
    if (v->set_asset_root) {
        v->set_asset_root(backend.self, asset_root);
    }
    runtime->has_window_memory = config->window.remember;
    if (runtime->has_window_memory) {
        pd_window_memory_load(&runtime->window_memory, config->directories.state ? config->directories.state : "");
    }
    pam_desktop_window_config window = config->window;
    bool maximize = runtime->has_window_memory && pd_window_memory_restore(&runtime->window_memory, &window);
    v->open_window(backend.self, PAM_DESKTOP_MAIN_WINDOW, &window);
    if (maximize) {
        pam_desktop_window_command command;
        memset(&command, 0, sizeof command);
        command.kind = PAM_DESKTOP_WINDOW_MAXIMIZE;
        v->window_command(backend.self, PAM_DESKTOP_MAIN_WINDOW, &command);
    }
    pam_desktop_window_metrics system;
    memset(&system, 0, sizeof system);
    v->window_metrics(backend.self, PAM_DESKTOP_MAIN_WINDOW, &system);
    pd_settings_load(&runtime->settings, config->directories.state ? config->directories.state : "");
    int8_t forced = pd_settings_forced_dark(&runtime->settings);
    v->set_appearance(backend.self, forced);
    /* The window as the application sees it: its own appearance and text
     * scale preferences layered over the system's. */
    runtime->metrics = system;
    runtime->metrics.dark = forced == PAM_DESKTOP_UNSET ? system.dark : forced != 0;
    runtime->metrics.font_scale = pd_settings_effective_font_scale(&runtime->settings, system.font_scale);
    runtime->measure = pd_xcalloc(1, sizeof *runtime->measure);
    runtime->engine = new_engine(&runtime->metrics, runtime->measure);

    pd_scene_init(&runtime->scene);
    runtime->scene.environment.scale = runtime->metrics.scale;
    runtime->scene.environment.backdrop_boxes =
        v->composites_backdrop_boxes ? v->composites_backdrop_boxes(backend.self) : PAM_DESKTOP_BACKDROP_BOXES_NONE;
    runtime->scene.environment.font_scale = runtime->metrics.font_scale;

    runtime->inbox = pd_inbox_retain(inbox);
    runtime->events = events;
    runtime->directories.data = dup_or_null(config->directories.data);
    runtime->directories.cache = dup_or_null(config->directories.cache);
    runtime->directories.state = dup_or_null(config->directories.state);
    runtime->directories.assets = dup_or_null(config->directories.assets);

    /* Modules: the core's own (`linking` among them), the network ones when
     * there is an HTTP client, then the host's. */
    const char *data = config->directories.data ? config->directories.data : "";
    const char *cache = config->directories.cache ? config->directories.cache : "";
    pd_core_modules_create(data, cache, config->launch_url, add_module, runtime, &runtime->linking);
    if (config->http.client) {
        char *files_root = pd_sandbox_root(data);
        const char *assets_root = config->directories.assets ? config->directories.assets : "";
        pd_runtime_register_module(runtime, "files", pd_files_module_new(data, assets_root, config->http));
        pd_runtime_register_module(runtime, "http", pd_http_module_new(files_root, config->http, config->development));
        pd_runtime_register_module(runtime, "image", pd_image_prefetch_new(cache, config->http));
        free(files_root);
    }
    runtime->controller_env = controller_env(runtime, config);
    runtime->images = pd_images_new(&runtime->controller_env);
    runtime->media = pd_media_new(&runtime->controller_env);
    for (size_t i = 0; i < config->module_count; i++) {
        pd_runtime_register_module(runtime, config->module_names[i], config->modules[i]);
        config->modules[i] = NULL;
    }

    base_worker_command(config, &runtime->worker_command);
    runtime->worker = spawn_worker(&runtime->worker_command, &runtime->metrics, system.dark,
                                   runtime->settings.appearance_mode, inbox, 1, error, error_capacity);
    runtime->development = config->development;
    runtime->platform = config->platform;
    runtime->generation = 1;
    runtime->system_dark = system.dark;
    runtime->system_font_scale = system.font_scale;
    runtime->app_version = dup_or_null(config->app_version ? config->app_version : "");
    runtime->build_number = dup_or_null(config->build_number ? config->build_number : "");
    if (!runtime->worker) {
        runtime->finished = true; /* freed below like a failed `?` */
        pd_runtime_drop(runtime);
        return NULL;
    }
    if (config->development && config->watch_count > 0) {
        pd_watch_start(config->watch, config->watch_count, runtime->inbox);
    }

    runtime->animator = pd_animator_new();
    NEW_CONTROLLER(navigation, pd_navigation_init);
    NEW_CONTROLLER(tabs, pd_tabs_init);
    NEW_CONTROLLER(modals, pd_modals_init);
    NEW_CONTROLLER(coverage, pd_coverage_init);
    runtime->interaction = pd_interaction_new(runtime->metrics.dark);
    NEW_CONTROLLER(inputs, pd_inputs_init);
    runtime->motion = pd_motion_new();
    runtime->controls = pd_controls_new(&runtime->controller_env);
    runtime->scrolling = pd_scrolling_new();
    runtime->drawings = pd_drawings_new(&runtime->controller_env);
    runtime->terminals = pd_terminals_new(&runtime->controller_env);
    runtime->web_views = pd_web_views_new(&runtime->controller_env);
    NEW_CONTROLLER(selection, pd_text_selection_init);
    runtime->drag_drop = pd_drag_drop_new(&runtime->controller_env);
    runtime->error_overlay = pd_error_overlay_new(&runtime->controller_env);
    runtime->inspector = pd_inspector_new(&runtime->controller_env);
    runtime->toasts = pd_toasts_new(&runtime->controller_env);
    runtime->observers = pd_observers_new(&runtime->controller_env);
    runtime->gestures = pd_gestures_new();
    NEW_CONTROLLER(headers, pd_headers_init);
    runtime->windows = pd_windows_new(&runtime->controller_env);
    NEW_CONTROLLER(text_layouts, pd_text_layouts_init);
    runtime->marquees = pd_marquees_new(&runtime->controller_env);
    NEW_CONTROLLER(shared_elements, pd_shared_elements_init);
    runtime->shell = pd_shell_new(&runtime->controller_env);
    runtime->active = true;
    runtime->reported_app_state = 1;
    runtime->started_us = pd_monotonic_us();

    if (config->script) {
        char *message = NULL;
        runtime->driver = pd_driver_load(config->script, &message);
        if (runtime->driver) {
            fprintf(stderr, "pam-desktop script: %llu steps from %s\n", (unsigned long long)pd_driver_steps(runtime->driver),
                    config->script);
            pd_timers_schedule(&runtime->timers, pd_timer_make(PD_TIMER_SCRIPT, 0), pd_runtime_now_ms(runtime) + script_poll_ms(300));
        } else {
            fprintf(stderr, "pam-desktop script: %s\n", message ? message : "");
            free(message);
            pd_driver_fail();
            runtime->finished = true;
        }
    }
    return runtime;
}

/* A ported controller: its deinit, then the allocation of NEW_CONTROLLER. */
#define DROP_CONTROLLER(name, deinit)                                                                            \
    do {                                                                                                         \
        if (runtime->name) {                                                                                     \
            deinit(runtime->name);                                                                               \
            free(runtime->name);                                                                                 \
        }                                                                                                        \
    } while (0)

#define FREE_CONTROLLER(name)                                                                                    \
    do {                                                                                                         \
        if (runtime->name) {                                                                                     \
            pd_##name##_free(runtime->name);                                                                     \
        }                                                                                                        \
    } while (0)

void pd_runtime_drop(pd_runtime *runtime) {
    if (!runtime) {
        return;
    }
    if (PUMP == runtime) {
        PUMP = NULL;
    }
    pd_worker_free(runtime->worker);
    runtime->worker = NULL;
    DROP_CONTROLLER(navigation, pd_navigation_free);
    DROP_CONTROLLER(tabs, pd_tabs_free);
    DROP_CONTROLLER(modals, pd_modals_free);
    DROP_CONTROLLER(coverage, pd_coverage_free);
    FREE_CONTROLLER(interaction);
    DROP_CONTROLLER(inputs, pd_inputs_free);
    FREE_CONTROLLER(motion);
    FREE_CONTROLLER(controls);
    FREE_CONTROLLER(scrolling);
    FREE_CONTROLLER(images);
    FREE_CONTROLLER(drawings);
    FREE_CONTROLLER(terminals);
    FREE_CONTROLLER(media);
    FREE_CONTROLLER(web_views);
    DROP_CONTROLLER(selection, pd_text_selection_free);
    FREE_CONTROLLER(drag_drop);
    FREE_CONTROLLER(error_overlay);
    FREE_CONTROLLER(inspector);
    FREE_CONTROLLER(toasts);
    FREE_CONTROLLER(observers);
    FREE_CONTROLLER(gestures);
    DROP_CONTROLLER(headers, pd_headers_free);
    FREE_CONTROLLER(windows);
    DROP_CONTROLLER(text_layouts, pd_text_layouts_free);
    FREE_CONTROLLER(marquees);
    DROP_CONTROLLER(shared_elements, pd_shared_elements_free);
    FREE_CONTROLLER(shell);
    if (runtime->animator) {
        pd_animator_free(runtime->animator);
    }
    for (size_t i = 0; i < runtime->module_count; i++) {
        free(runtime->modules[i].name);
        runtime->modules[i].module->free(runtime->modules[i].module);
    }
    free(runtime->modules);
    if (runtime->engine) {
        pam_desktop_engine_free(runtime->engine);
    }
    free(runtime->measure);
    pd_scene_free(&runtime->scene);
    pd_worker_command_free(&runtime->worker_command);
    pd_timers_free(&runtime->timers);
    pd_out_events_free(&runtime->outbox);
    pd_host_commands_free(&runtime->commands);
    directories_free(&runtime->directories);
    pd_settings_free(&runtime->settings);
    if (runtime->has_window_memory) {
        pd_window_memory_free(&runtime->window_memory);
    }
    pd_driver_free(runtime->driver);
    free(runtime->app_version);
    free(runtime->build_number);
    pd_inbox_release(runtime->inbox);
    pd_runtime_config_free(runtime->config);
    free(runtime);
}

pd_inbox *pd_runtime_inbox(pd_runtime *runtime) { return pd_inbox_retain(runtime->inbox); }
bool pd_runtime_is_finished(const pd_runtime *runtime) { return runtime->finished; }
pam_desktop_window_metrics pd_runtime_metrics(const pd_runtime *runtime) { return runtime->metrics; }
const struct pd_scene *pd_runtime_scene(const pd_runtime *runtime) { return &runtime->scene; }
uint64_t pd_runtime_uptime_ms(const pd_runtime *runtime) { return pd_runtime_now_ms(runtime); }
const char *pd_runtime_platform(const pd_runtime *runtime) { return runtime->platform; }

/* ---- core services of pam_desktop_backend.h --------------------------------------------------- */

pam_desktop_runtime *pam_desktop_runtime_start(pam_desktop_backend backend, pam_desktop_event_queue *events,
                                               pam_desktop_runtime_config *config, pam_desktop_waker waker,
                                               void *waker_context, char *error, size_t error_capacity) {
    pd_inbox *inbox = pd_inbox_new(waker, waker_context);
    pd_runtime *runtime = pd_runtime_new(backend, inbox, events, config, error, error_capacity);
    pd_inbox_release(inbox);
    if (runtime) {
        pd_runtime_install(runtime);
    }
    return runtime;
}

bool pam_desktop_runtime_finished(const pam_desktop_runtime *runtime) { return runtime && runtime->finished; }

void pam_desktop_runtime_free(pam_desktop_runtime *runtime) { pd_runtime_drop(runtime); }

/* ---- drain ------------------------------------------------------------------------------------- */

static void handle_backend_event(pd_runtime *runtime, const pam_desktop_backend_event *event);
static void handle_inbound(pd_runtime *runtime, pd_inbound *item);
static void settle(pd_runtime *runtime);
static void drain_pass(pd_runtime *runtime);

void pd_runtime_drain(pd_runtime *runtime) {
    if (runtime->draining) {
        return;
    }
    runtime->draining = true;
    pd_trace_drain_started(runtime->started_us, EVENTS_ONLY);
    /* Backends report from inside the calls of a pass (a scroll that lands,
     * a focus that moves): those events get a pass of their own. */
    for (int pass = 0; pass < 8; pass++) {
        drain_pass(runtime);
        if (queue_is_empty(runtime->events)) {
            break;
        }
    }
    runtime->draining = false;
    if (runtime->finished && !runtime->quit_requested) {
        runtime->quit_requested = true;
        if (runtime->has_window_memory && !pd_window_memory_save(&runtime->window_memory)) {
            fprintf(stderr, "pam-desktop: could not save the window size: %s\n", strerror(errno));
        }
        pd_worker_free(runtime->worker);
        runtime->worker = NULL;
        runtime->backend.vtable->quit(runtime->backend.self);
    }
}

static void drain_pass(pd_runtime *runtime) {
    for (;;) {
        bool progressed = false;
        pam_desktop_backend_event event;
        while (queue_pop(runtime->events, &event)) {
            handle_backend_event(runtime, &event);
            pd_event_free(&event);
            settle(runtime);
            progressed = true;
        }
        pd_inbound *inbound = EVENTS_ONLY ? NULL : pd_inbox_take(runtime->inbox);
        while (inbound) {
            pd_inbound *item = inbound;
            inbound = item->next;
            item->next = NULL;
            handle_inbound(runtime, item);
            pd_inbound_free(item);
            settle(runtime);
            progressed = true;
        }
        if (!progressed) {
            break;
        }
    }
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_interaction_flush(runtime->interaction, &ctx);
        pd_drawings_flush(runtime->drawings, &ctx);
        pd_gestures_flush(runtime->gestures, &ctx);
        pd_scrolling_flush(runtime->scrolling, &ctx);
    }
    uint64_t started = profile_enabled() ? pd_monotonic_us() : 0;
    pd_scene_flush(&runtime->scene, &runtime->backend, PAM_DESKTOP_MAIN_WINDOW);
    if (started && pd_monotonic_us() - started > 2000) {
        fprintf(stderr, "[pam-desktop profile] @%llu widgets %.1f ms\n", profile_clock(),
                (double)(pd_monotonic_us() - started) / 1000.0);
    }
    pd_host_commands commands = runtime->commands;
    memset(&runtime->commands, 0, sizeof runtime->commands);
    for (size_t i = 0; i < commands.len; i++) {
        pd_host_command_apply(&runtime->backend, &commands.items[i]);
    }
    pd_host_commands_free(&commands);
    if (runtime->worker) {
        for (size_t i = 0; i < runtime->outbox.len; i++) {
            pd_out_event *event = &runtime->outbox.items[i];
            /* The search field of a header speaks for its navigation host. */
            if (event->node & PD_SYNTHETIC_BIT) {
                uint64_t host;
                if (pd_headers_search_host(runtime->headers, event->node, &host) && event->kind == PD_EVENT_CHANGE) {
                    event->node = host;
                } else {
                    continue;
                }
            }
            pd_worker_send_event(runtime->worker, event->node, event->kind, event->payload, event->payload_len);
        }
        pd_out_events_clear(&runtime->outbox);
        pd_worker_flush(runtime->worker);
    } else {
        pd_out_events_clear(&runtime->outbox);
    }
    if (!pd_animator_is_idle(runtime->animator)) {
        runtime->backend.vtable->request_frame(runtime->backend.self);
    }
    uint64_t deadline = 0;
    bool has_deadline = pd_timers_next_deadline(&runtime->timers, &deadline);
    if (has_deadline != runtime->has_armed_wake || (has_deadline && deadline != runtime->armed_wake)) {
        runtime->has_armed_wake = has_deadline;
        runtime->armed_wake = deadline;
        if (has_deadline) {
            uint64_t now = pd_runtime_now_ms(runtime);
            uint64_t delay = deadline > now ? deadline - now : 0;
            if (delay > UINT32_MAX) {
                delay = UINT32_MAX;
            }
            runtime->backend.vtable->schedule_wake(runtime->backend.self, (uint32_t)delay);
        }
    }
}

static void apply_surface_sizes(pd_runtime *runtime);

/* Lets every controller react to what changed in the scene, until the
 * scene is quiet (controllers add chrome and overrides of their own). */
static void settle(pd_runtime *runtime) {
    bool flights_changed = false;
    for (int round = 0; round < 8; round++) {
        size_t count = 0;
        pd_change *changes = pd_scene_take_changes(&runtime->scene, &count);
        if (count == 0) {
            free(changes);
            break;
        }
        pd_ctx ctx = pd_runtime_ctx(runtime);
        for (size_t i = 0; i < count; i++) {
            const pd_change *change = &changes[i];
            if (change->kind == PD_CHANGE_REMOVED) {
                pd_animator_forget(ctx.animator, change->id);
            }
            pd_navigation_on_change(runtime->navigation, &ctx, change);
            pd_headers_on_change(runtime->headers, &ctx, change);
            pd_tabs_on_change(runtime->tabs, &ctx, change);
            pd_modals_on_change(runtime->modals, &ctx, change);
            pd_coverage_on_change(runtime->coverage, &ctx, change);
            pd_interaction_on_change(runtime->interaction, &ctx, change);
            pd_inputs_on_change(runtime->inputs, &ctx, change);
            pd_motion_on_change(runtime->motion, &ctx, change);
            pd_controls_on_change(runtime->controls, &ctx, change);
            pd_scrolling_on_change(runtime->scrolling, &ctx, change);
            pd_images_on_change(runtime->images, &ctx, change);
            pd_drawings_on_change(runtime->drawings, &ctx, change);
            pd_terminals_on_change(runtime->terminals, &ctx, change);
            pd_media_on_change(runtime->media, &ctx, change);
            pd_web_views_on_change(runtime->web_views, &ctx, change);
            pd_text_selection_on_change(runtime->selection, &ctx, change);
            pd_observers_on_change(runtime->observers, &ctx, change);
            pd_gestures_on_change(runtime->gestures, &ctx, change);
            pd_windows_on_change(runtime->windows, &ctx, change);
            pd_text_layouts_on_change(runtime->text_layouts, &ctx, change);
            pd_marquees_on_change(runtime->marquees, &ctx, change);
        }
        free(changes);
        pd_navigation_after_commit(runtime->navigation, &ctx);
        pd_flight_start flight;
        if (pd_navigation_take_started(runtime->navigation, &flight)) {
            flights_changed |= pd_shared_elements_start(runtime->shared_elements, &ctx, flight.outgoing, flight.incoming,
                                                        flight.pop, flight.duration);
        }
        pd_headers_after_commit(runtime->headers, &ctx, runtime->metrics.dark);
        pd_tabs_after_commit(runtime->tabs, &ctx);
        pd_modals_after_commit(runtime->modals, &ctx);
        pd_inputs_after_commit(runtime->inputs, &ctx);
        pd_motion_after_commit(runtime->motion, &ctx);
        pd_controls_after_commit(runtime->controls, &ctx);
        pd_scrolling_after_commit(runtime->scrolling, &ctx);
        pd_images_after_commit(runtime->images, &ctx);
        pd_drawings_after_commit(runtime->drawings, &ctx);
        size_t sizes_count = 0;
        pd_image_natural_size *sizes = pd_images_take_natural_sizes(runtime->images, &sizes_count);
        for (size_t i = 0; i < sizes_count; i++) {
            pd_drawings_set_natural_size(runtime->drawings, &ctx, sizes[i].id, sizes[i].has_size, sizes[i].size);
        }
        free(sizes);
        pd_gestures_after_commit(runtime->gestures, &ctx);
        pd_windows_after_commit(runtime->windows, &ctx);
        pd_web_views_after_commit(runtime->web_views, &ctx);
        pd_media_after_commit(runtime->media, &ctx);
        size_t poster_count = 0;
        pd_poster_change *posters = pd_media_take_poster_changes(runtime->media, &poster_count);
        for (size_t i = 0; i < poster_count; i++) {
            pd_images_set_suppressed(runtime->images, &ctx, posters[i].id, posters[i].hidden);
        }
        free(posters);
        pd_coverage_invalidate(runtime->coverage);
        pd_observers_invalidate(runtime->observers);
        pd_inputs_retry_autofocus(runtime->inputs);
    }
    {
        pd_measure measure = pd_runtime_measure(runtime);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_coverage_evaluate(runtime->coverage, &ctx);
        pd_observers_evaluate(runtime->observers, &ctx);
        pd_text_layouts_evaluate(runtime->text_layouts, &ctx, measure);
        pd_marquees_evaluate(runtime->marquees, &ctx, &measure);
        pd_terminals_evaluate(runtime->terminals, &ctx, &measure);
    }
    if (flights_changed) {
        pd_runtime_update_host_overlays(runtime);
    }
    /* A window that opened or changed size lays its surface out again. */
    if (pd_windows_has_resized(runtime->windows)) {
        apply_surface_sizes(runtime);
        settle(runtime);
    }
}

/* ---- inbound ----------------------------------------------------------------------------------- */

static void commit(pd_runtime *runtime, const uint8_t *frame, size_t len);
static void resynchronize(pd_runtime *runtime);

static void handle_inbound(pd_runtime *runtime, pd_inbound *item) {
    switch (item->kind) {
    case PD_INBOUND_WORKER: {
        if (item->generation != runtime->generation) {
            return;
        }
        pd_worker_message *m = &item->message;
        switch (m->kind) {
        case PD_MESSAGE_COMMIT:
            commit(runtime, m->payload, m->payload_len);
            return;
        case PD_MESSAGE_CALL:
            pd_runtime_call_module(runtime, m->request, pd_str_make(m->module, m->module_len),
                                   pd_str_make(m->method, m->method_len), m->payload, m->payload_len);
            return;
        case PD_MESSAGE_CALL_TYPED:
            pd_runtime_call_typed(runtime, m->request, m->operation, m->payload, m->payload_len);
            return;
        case PD_MESSAGE_ERROR: {
            char *description = pd_describe_php_error((const char *)m->payload, m->payload_len);
            fprintf(stderr, "[pam-desktop] %s\n", description);
            free(description);
            uint32_t delay = 0;
            if (pd_error_overlay_report(runtime->error_overlay, (const char *)m->payload, m->payload_len, &delay)) {
                /* Production: try to recover without bothering the user. */
                pd_timers_schedule(&runtime->timers, pd_timer_make(PD_TIMER_ERROR_RECOVERY, 0),
                                   pd_runtime_now_ms(runtime) + delay);
            }
            pd_runtime_refresh_error_overlay(runtime);
            return;
        }
        case PD_MESSAGE_READY:
        case PD_MESSAGE_IDLE:
            return;
        case PD_MESSAGE_EXITED:
            pd_worker_free(runtime->worker);
            runtime->worker = NULL;
            if (runtime->development) {
                /* Keep the last frame on screen; the next change restarts PHP. */
                fprintf(stderr, "[pam-desktop] the PHP worker stopped; waiting for a change to restart it\n");
                pd_error_overlay_worker_stopped(runtime->error_overlay);
                pd_runtime_refresh_error_overlay(runtime);
            } else {
                runtime->finished = true;
            }
            return;
        }
        return;
    }
    case PD_INBOUND_MODULE_RESULT:
        /* Results asked by a worker that was reloaded away are stale. */
        if (item->generation == runtime->generation && runtime->worker) {
            pd_worker_send_module_result(runtime->worker, item->request, item->status, item->payload,
                                         item->payload_len);
        }
        return;
    case PD_INBOUND_RELOAD:
        pd_runtime_reload(runtime);
        return;
    case PD_INBOUND_CONTEXT_MENU:
        pd_runtime_context_menu_chosen(runtime, item->node, pd_str_make(item->text, item->text_len));
        return;
    case PD_INBOUND_OPEN_URL:
        if (runtime->linking) {
            pd_linking_deliver(runtime->linking, pd_str_make(item->text, item->text_len));
        }
        return;
    case PD_INBOUND_IMAGE_PROGRESS:
    case PD_INBOUND_IMAGE_FETCHED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_images_on_inbound(runtime->images, &ctx, item);
        return;
    }
    case PD_INBOUND_MEDIA_PROGRESS:
    case PD_INBOUND_MEDIA_STORED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_media_on_inbound(runtime->media, &ctx, item);
        return;
    }
    case PD_INBOUND_TERMINAL: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_terminals_on_output(runtime->terminals, &ctx, item->node);
        return;
    }
    }
}

/* Restarts the PHP worker keeping the window: component state is
 * checkpointed, and the first frame of the new worker is diffed against
 * the tree that is already mounted. */
void pd_runtime_reload(pd_runtime *runtime) {
    if (runtime->worker) {
        pd_worker *worker = runtime->worker;
        runtime->worker = NULL;
        pd_worker_checkpoint(worker);
        pd_worker_shutdown(worker);
        pd_worker_free(worker);
    }
    runtime->generation++;
    pd_out_events_clear(&runtime->outbox);
    for (size_t i = 0; i < runtime->module_count; i++) {
        if (runtime->modules[i].module->reset) {
            runtime->modules[i].module->reset(runtime->modules[i].module);
        }
    }
    pd_drag_drop_reset(runtime->drag_drop);
    pd_timers_cancel(&runtime->timers, pd_timer_make(PD_TIMER_DRAG_SCROLL, 0));
    pd_shell_reset(runtime->shell);
    pd_error_overlay_reset(runtime->error_overlay);
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_toasts_remove(runtime->toasts, &ctx);
    }
    pd_runtime_refresh_error_overlay(runtime);
    char error[256] = "";
    runtime->worker = spawn_worker(&runtime->worker_command, &runtime->metrics, runtime->system_dark,
                                   runtime->settings.appearance_mode, runtime->inbox, runtime->generation, error,
                                   sizeof error);
    if (!runtime->worker) {
        fprintf(stderr, "[pam-desktop] could not restart the PHP worker: %s\n", error);
    }
}

/* Rebuilds the error overlay for its current state and the window size. */
void pd_runtime_refresh_error_overlay(pd_runtime *runtime) {
    bool dark = runtime->metrics.dark;
    pd_measure measure = pd_runtime_measure(runtime);
    pd_ctx ctx = pd_runtime_ctx(runtime);
    pd_error_overlay_rebuild(runtime->error_overlay, &ctx, &measure, dark);
    pd_runtime_update_host_overlays(runtime);
}

/* Rebuilds the inspector outline and card (development, F12). */
static void refresh_inspector(pd_runtime *runtime) {
    pd_measure measure = pd_runtime_measure(runtime);
    pd_ctx ctx = pd_runtime_ctx(runtime);
    pd_inspector_rebuild(runtime->inspector, &ctx, &measure);
    pd_runtime_update_host_overlays(runtime);
}

static void append_ids(pd_node_id **ids, size_t *len, size_t *cap, const uint64_t *more, size_t count) {
    for (size_t i = 0; i < count; i++) {
        PD_VEC_PUSH(*ids, *len, *cap, more[i]);
    }
}

/* Stacks the host chrome above the application: toasts, errors, the inspector. */
void pd_runtime_update_host_overlays(pd_runtime *runtime) {
    pd_node_id *ids = NULL;
    size_t len = 0, cap = 0, count = 0;
    const uint64_t *roots = pd_shared_elements_roots(runtime->shared_elements, &count);
    append_ids(&ids, &len, &cap, roots, count);
    roots = pd_toasts_roots(runtime->toasts, &count);
    append_ids(&ids, &len, &cap, roots, count);
    roots = pd_error_overlay_roots(runtime->error_overlay, &count);
    append_ids(&ids, &len, &cap, roots, count);
    roots = pd_inspector_roots(runtime->inspector, &count);
    append_ids(&ids, &len, &cap, roots, count);
    pd_scene_set_host_overlays(&runtime->scene, ids, len);
    free(ids);
}

/* Tells the engine the size of every surface shown in its own window and
 * lays the tree out again when one changed. */
static void apply_surface_sizes(pd_runtime *runtime) {
    size_t count = 0;
    pd_surface_size *resized = pd_windows_take_resized(runtime->windows, &count);
    if (count == 0) {
        free(resized);
        return;
    }
    bool changed = false;
    for (size_t i = 0; i < count; i++) {
        uint8_t surface_changed = 0;
        float width = resized[i].has_size ? resized[i].size.width : 0.0f;
        float height = resized[i].has_size ? resized[i].size.height : 0.0f;
        pam_desktop_engine_set_surface_size(resized[i].surface, width, height, &surface_changed);
        changed |= surface_changed != 0;
    }
    free(resized);
    if (changed) {
        pd_runtime_relayout(runtime);
    }
}

static void commit(pd_runtime *runtime, const uint8_t *frame, size_t len) {
    if (pd_error_overlay_frame_committed(runtime->error_overlay)) {
        pd_runtime_refresh_error_overlay(runtime);
    }
    uint64_t started = profile_enabled() ? pd_monotonic_us() : 0;
    runtime->measure->backend = &runtime->backend;
    PamDesktopBuffer batch = {0};
    PamDesktopStatus status = pam_desktop_engine_commit(runtime->engine, frame ? frame : (const uint8_t *)"",
                                                        len, &batch);
    runtime->measure->backend = NULL;
    uint64_t laid_out = started ? pd_monotonic_us() : 0;
    bool applied;
    if (status == PAM_DESKTOP_STATUS_SUCCESS) {
        applied = apply_batch(runtime, &batch);
    } else {
        engine_error(runtime, "frame rejected");
        applied = false;
    }
    if (started) {
        uint64_t done = pd_monotonic_us();
        fprintf(stderr, "[pam-desktop profile] @%llu host commit %zu bytes %.1f ms: layout %.1f, apply %.1f\n",
                profile_clock(), len, (double)(done - started) / 1000.0, (double)(laid_out - started) / 1000.0,
                (double)(done - laid_out) / 1000.0);
    }
    pam_desktop_buffer_free(batch);
    if (!applied) {
        resynchronize(runtime);
    }
    if (pd_inspector_enabled(runtime->inspector)) {
        /* The inspected node may have moved or gone. */
        refresh_inspector(runtime);
    }
}

/* Drops the mounted tree and asks PHP for a complete frame. */
static void resynchronize(pd_runtime *runtime) {
    pd_scene_clear(&runtime->scene, &runtime->backend);
    pd_runtime_refresh_error_overlay(runtime);
    pam_desktop_engine_free(runtime->engine);
    runtime->engine = new_engine(&runtime->metrics, runtime->measure);
    if (runtime->worker) {
        pd_worker_resynchronize(runtime->worker);
    }
}

void pd_runtime_relayout(pd_runtime *runtime) {
    runtime->measure->backend = &runtime->backend;
    PamDesktopBuffer batch = {0};
    PamDesktopStatus status =
        pam_desktop_engine_relayout_with_metrics(runtime->engine, runtime->metrics.size.width,
                                                 runtime->metrics.size.height, runtime->metrics.font_scale, &batch);
    runtime->measure->backend = NULL;
    if (status == PAM_DESKTOP_STATUS_SUCCESS) {
        apply_batch(runtime, &batch);
    } else {
        engine_error(runtime, "relayout failed");
    }
    pam_desktop_buffer_free(batch);
}

void pd_runtime_send_dimensions(pd_runtime *runtime) {
    pam_desktop_window_metrics metrics = runtime->metrics;
    pd_wiremap map = {0};
    pd_wiremap_insert_float(&map, "width", (double)metrics.size.width);
    pd_wiremap_insert_float(&map, "height", (double)metrics.size.height);
    pd_wiremap_insert_float(&map, "density", (double)metrics.scale);
    pd_wiremap_insert_integer(&map, "appearance", metrics.dark ? 2 : 1);
    pd_wiremap_insert_integer(&map, "appearanceMode", runtime->settings.appearance_mode);
    pd_wiremap_insert_integer(&map, "systemAppearance", runtime->system_dark ? 2 : 1);
    pd_wiremap_insert_float(&map, "fontScale", (double)metrics.font_scale);
    pd_wiremap_insert_float(&map, "safeAreaTop", 0.0);
    pd_wiremap_insert_float(&map, "safeAreaRight", 0.0);
    pd_wiremap_insert_float(&map, "safeAreaBottom", 0.0);
    pd_wiremap_insert_float(&map, "safeAreaLeft", 0.0);
    pd_wiremap_insert_float(&map, "refreshRate", (double)metrics.refresh_rate);
    pd_wiremap_insert_boolean(&map, "reducedMotion", metrics.reduced_motion);
    pd_wiremap_insert_text(&map, "deviceType", pd_str_c("desktop"));
    pd_wiremap_insert_text(&map, "pointer", pd_str_c("fine"));
    pd_wiremap_insert_text(&map, "inputMode", pd_str_c("mouse"));
    pd_wiremap_insert_text(&map, "displayMode", pd_str_c("window"));
    size_t len = 0;
    uint8_t *payload = pd_wiremap_encode(&map, &len);
    pd_wiremap_free(&map);
    pd_runtime_send_event(runtime, 0, PD_EVENT_DIMENSIONS, payload, len);
    free(payload);
}

/* ---- backend events ------------------------------------------------------------------------------ */

static void run_action(pd_runtime *runtime, const pd_action *action);
static void go_back(pd_runtime *runtime);
static bool select_text(pd_runtime *runtime, const pam_desktop_pointer_event *pointer);
static bool press_span(pd_runtime *runtime, const pam_desktop_pointer_event *pointer);
static void handle_key(pd_runtime *runtime, const pam_desktop_key_event *key);
static void tick(pd_runtime *runtime);
/* PAM_DESKTOP_SCRIPT_POLL_MS (benchmarks): the script looks at the screen
   this often, from the start, instead of 300 ms after it and then every
   50 ms. */
static uint64_t script_poll_ms(uint64_t usual) {
    const char *value = getenv("PAM_DESKTOP_SCRIPT_POLL_MS");
    if (!value || !*value) {
        return usual;
    }
    char *end = NULL;
    unsigned long long ms = strtoull(value, &end, 10);
    return end && !*end && ms > 0 && ms <= 1000 ? (uint64_t)ms : usual;
}

static void run_script(pd_runtime *runtime);

static pam_desktop_pointer_event cancelled(const pam_desktop_pointer_event *pointer) {
    pam_desktop_pointer_event cancel = *pointer;
    cancel.phase = PAM_DESKTOP_POINTER_CANCEL;
    return cancel;
}

/* The tree a window's events resolve in: none for the main window. False
 * when a secondary window has no tree. */
static bool window_root(pd_runtime *runtime, pam_desktop_window_id window, bool *has_root, uint64_t *root) {
    if (window == PAM_DESKTOP_MAIN_WINDOW) {
        *has_root = false;
        *root = 0;
        return true;
    }
    *has_root = true;
    return pd_windows_root_of(runtime->windows, window, root);
}

static void pointer_event(pd_runtime *runtime, const pam_desktop_pointer_event *pointer) {
    bool has_root;
    uint64_t root;
    /* A secondary window holds the tree of its own surface. */
    if (!window_root(runtime, pointer->window, &has_root, &root)) {
        return;
    }
    pd_scene_set_pointer_root(&runtime->scene, has_root, root);
    if (pd_inspector_enabled(runtime->inspector)) {
        /* Inspecting: the pointer picks nodes and never reaches the app. */
        if (pointer->window == PAM_DESKTOP_MAIN_WINDOW &&
            pd_inspector_pointer(runtime->inspector, &runtime->scene, pointer)) {
            refresh_inspector(runtime);
        }
        return;
    }
    if (select_text(runtime, pointer)) {
        return;
    }
    if (press_span(runtime, pointer)) {
        return;
    }
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (pd_drag_drop_on_pointer(runtime->drag_drop, &ctx, pointer)) {
            /* The system owns the pointer now: the press never completes. */
            pam_desktop_pointer_event cancel = cancelled(pointer);
            pd_action ignored;
            pd_interaction_on_pointer(runtime->interaction, &ctx, &cancel, &ignored);
            return;
        }
    }
    {
        /* A bottom sheet dragged by its top edge. */
        pd_ctx ctx = pd_runtime_ctx(runtime);
        int sheet = pd_modals_on_pointer(runtime->modals, &ctx, pointer);
        if (sheet == 1) {
            pam_desktop_pointer_event cancel = cancelled(pointer);
            pd_action ignored;
            pd_interaction_on_pointer(runtime->interaction, &ctx, &cancel, &ignored);
            return;
        }
        if (sheet == 0) {
            return;
        }
    }
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        switch (pd_gestures_on_pointer(runtime->gestures, &ctx, pointer)) {
        case PD_GESTURE_IGNORED:
            break;
        case PD_GESTURE_RECOGNISED: {
            /* The gesture took the pointer: no press completes. */
            pam_desktop_pointer_event cancel = cancelled(pointer);
            pd_action ignored;
            pd_interaction_on_pointer(runtime->interaction, &ctx, &cancel, &ignored);
            return;
        }
        case PD_GESTURE_CONSUMED:
            return;
        }
    }
    {
        /* A freehand canvas owns the pointer while a stroke is drawn. */
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (pd_drawings_on_pointer(runtime->drawings, &ctx, pointer)) {
            return;
        }
        /* A terminal selects with the pointer. */
        if (pd_terminals_on_pointer(runtime->terminals, &ctx, pointer)) {
            return;
        }
    }
    pd_action action;
    bool has_action;
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (pointer->phase == PAM_DESKTOP_POINTER_UP) {
            pd_inputs_flush_before_press(runtime->inputs, &ctx);
        }
        has_action = pd_interaction_on_pointer(runtime->interaction, &ctx, pointer, &action);
    }
    if (has_action) {
        run_action(runtime, &action);
    }
    if (pointer->phase == PAM_DESKTOP_POINTER_UP && pointer->button == PAM_DESKTOP_POINTER_SECONDARY) {
        pd_runtime_open_context_menu(runtime, pointer->window, pointer->position);
    }
}

static pd_point to_point(pam_desktop_point p) {
    pd_point out = {p.x, p.y};
    return out;
}

static void wake(pd_runtime *runtime) {
    runtime->has_armed_wake = false;
    size_t count = 0;
    pd_timer *due = pd_timers_take_due(&runtime->timers, pd_runtime_now_ms(runtime), &count);
    bool recover = false, toast_changed = false, script = false;
    pd_ctx ctx = pd_runtime_ctx(runtime);
    for (size_t i = 0; i < count; i++) {
        pd_timer timer = due[i];
        switch (timer.kind) {
        case PD_TIMER_DRAG_SCROLL: {
            pam_desktop_window_id window;
            uint64_t root = 0;
            bool has_root = pd_drag_drop_window(runtime->drag_drop, &window) &&
                            window != PAM_DESKTOP_MAIN_WINDOW && pd_windows_root_of(runtime->windows, window, &root);
            pd_scene_set_pointer_root(ctx.scene, has_root, root);
            pd_drag_drop_scroll_tick(runtime->drag_drop, &ctx, runtime->scrolling);
            break;
        }
        case PD_TIMER_INPUT_DEBOUNCE:
            pd_inputs_on_timer(runtime->inputs, &ctx, timer.node);
            break;
        case PD_TIMER_MARQUEE:
            pd_marquees_on_timer(runtime->marquees, &ctx, timer.node);
            break;
        case PD_TIMER_WEB_VIEW_TIMEOUT:
            pd_web_views_on_timer(runtime->web_views, &ctx, timer.node);
            break;
        case PD_TIMER_ERROR_RECOVERY:
            recover = true;
            break;
        case PD_TIMER_TOAST_DISMISS:
            toast_changed |= pd_toasts_dismiss(runtime->toasts, &ctx);
            break;
        case PD_TIMER_GESTURE_IDLE:
            pd_gestures_on_idle(runtime->gestures, &ctx);
            break;
        case PD_TIMER_GESTURE_HOLD:
            if (pd_gestures_on_hold(runtime->gestures, &ctx)) {
                /* The long press recognised: the press under it is over. */
                pam_desktop_pointer_event cancel;
                memset(&cancel, 0, sizeof cancel);
                cancel.window = PAM_DESKTOP_MAIN_WINDOW;
                cancel.phase = PAM_DESKTOP_POINTER_CANCEL;
                cancel.button = PAM_DESKTOP_POINTER_PRIMARY;
                cancel.click_count = 1;
                cancel.time_ms = ctx.now_ms;
                pd_action ignored;
                pd_interaction_on_pointer(runtime->interaction, &ctx, &cancel, &ignored);
            }
            break;
        case PD_TIMER_MEDIA_PROGRESS:
        case PD_TIMER_MEDIA_RELEASE: {
            const pam_desktop_backend_vtable *v = runtime->backend.vtable;
            double position = 0, duration = 0;
            bool known = v->media_position && v->media_position(runtime->backend.self, timer.node, &position, &duration);
            pd_media_on_timer(runtime->media, &ctx, timer, known, position, duration);
            size_t poster_count = 0;
            pd_poster_change *posters = pd_media_take_poster_changes(runtime->media, &poster_count);
            for (size_t j = 0; j < poster_count; j++) {
                pd_images_set_suppressed(runtime->images, &ctx, posters[j].id, posters[j].hidden);
            }
            free(posters);
            break;
        }
        case PD_TIMER_SCROLL_REST:
        case PD_TIMER_LIST_WINDOW:
        case PD_TIMER_REFRESH_FALLBACK:
            pd_scrolling_on_timer(runtime->scrolling, &ctx, timer);
            break;
        case PD_TIMER_SCRIPT:
            script = true;
            break;
        case PD_TIMER_TERMINAL_FRAME:
        case PD_TIMER_TERMINAL_RESIZE:
            pd_terminals_on_timer(runtime->terminals, &ctx, timer);
            break;
        default:
            pd_interaction_on_timer(runtime->interaction, &ctx, timer);
            break;
        }
    }
    free(due);
    if (toast_changed) {
        pd_runtime_update_host_overlays(runtime);
    }
    if (recover) {
        pd_runtime_reload(runtime);
    }
    if (script) {
        run_script(runtime);
    }
}

static void handle_backend_event(pd_runtime *runtime, const pam_desktop_backend_event *event) {
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    void *self = runtime->backend.self;
    if (event->kind != PAM_DESKTOP_EVENT_POINTER) {
        /* Only pointer events of a secondary window resolve in its tree. */
        pd_scene_set_pointer_root(&runtime->scene, false, 0);
    }
    switch (event->kind) {
    case PAM_DESKTOP_EVENT_POINTER:
        pointer_event(runtime, &event->u.pointer);
        return;
    case PAM_DESKTOP_EVENT_KEY:
        handle_key(runtime, &event->u.key);
        return;
    case PAM_DESKTOP_EVENT_BACK_REQUESTED:
        if (event->u.back_requested.window == PAM_DESKTOP_MAIN_WINDOW) {
            go_back(runtime);
        }
        return;
    case PAM_DESKTOP_EVENT_FOCUS_CHANGED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        uint64_t id = event->u.focus_changed.id;
        bool focused = event->u.focus_changed.focused;
        pd_inputs_on_focus(runtime->inputs, &ctx, id, focused);
        pd_interaction_on_focus(runtime->interaction, &ctx, id, focused);
        pd_terminals_on_focus(runtime->terminals, &ctx, id, focused);
        return;
    }
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_terminals_on_text(runtime->terminals, &ctx, event->u.text_committed.id, event->u.text_committed.text);
        return;
    }
    case PAM_DESKTOP_EVENT_INPUT: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_inputs_on_event(runtime->inputs, &ctx, event->u.input.id, &event->u.input.event);
        return;
    }
    case PAM_DESKTOP_EVENT_WINDOW_RESIZED: {
        pam_desktop_window_id window = event->u.window_resized.window;
        pam_desktop_size size = event->u.window_resized.size;
        float scale = event->u.window_resized.scale;
        if (window == PAM_DESKTOP_MAIN_WINDOW) {
            bool changed = runtime->metrics.size.width != size.width ||
                           runtime->metrics.size.height != size.height || runtime->metrics.scale != scale;
            if (!changed) {
                return;
            }
            bool scale_changed = runtime->metrics.scale != scale;
            if (runtime->has_window_memory) {
                pam_desktop_window_state state;
                memset(&state, 0, sizeof state);
                v->window_state(self, PAM_DESKTOP_MAIN_WINDOW, &state);
                pd_window_memory_resized(&runtime->window_memory, size, state);
            }
            runtime->metrics.size = size;
            runtime->metrics.scale = scale;
            runtime->scene.environment.scale = scale;
            if (scale_changed) {
                pd_scene_invalidate_all(&runtime->scene);
            }
            pam_desktop_engine_set_viewport(runtime->engine, size.width, size.height);
            pd_runtime_relayout(runtime);
            pd_runtime_send_dimensions(runtime);
            if (pd_error_overlay_is_visible(runtime->error_overlay)) {
                pd_runtime_refresh_error_overlay(runtime);
            }
        } else {
            pd_windows_on_resized(runtime->windows, window, size);
            apply_surface_sizes(runtime);
        }
        return;
    }
    case PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED: {
        pam_desktop_window_id window = event->u.window_close_requested.window;
        if (window == PAM_DESKTOP_MAIN_WINDOW) {
            pd_runtime_close_requested(runtime);
        } else {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            pd_windows_on_close_requested(runtime->windows, &ctx, window);
        }
        return;
    }
    case PAM_DESKTOP_EVENT_MENU_ACTION:
        pd_shell_emit(runtime->shell, "menu", pd_str_from_abi(event->u.menu_action.id), pd_str_c("{}"));
        return;
    case PAM_DESKTOP_EVENT_SHORTCUT:
        pd_shell_emit(runtime->shell, "shortcut", pd_str_from_abi(event->u.shortcut.id), pd_str_c("{}"));
        return;
    case PAM_DESKTOP_EVENT_TRAY_ACTIVATED:
        pd_shell_emit(runtime->shell, "tray", pd_str_c("activate"), pd_str_c("{}"));
        return;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED: {
        /* serde_json::json!({ "action": action }) */
        pd_string payload = {0};
        pd_string_push(&payload, "{\"action\":", 10);
        if (event->u.notification_activated.action) {
            pd_json_write_str(&payload, pd_str_from_abi(*event->u.notification_activated.action));
        } else {
            pd_string_push(&payload, "null", 4);
        }
        pd_string_push(&payload, "}", 1);
        pd_shell_emit(runtime->shell, "notification", pd_str_from_abi(event->u.notification_activated.id),
                      pd_str_make(payload.ptr, payload.len));
        pd_string_free(&payload);
        return;
    }
    case PAM_DESKTOP_EVENT_FILES_DROPPED:
        if (event->u.files_dropped.window == PAM_DESKTOP_MAIN_WINDOW) {
            pd_runtime_files_dropped(runtime, event->u.files_dropped.position, event->u.files_dropped.paths);
        }
        return;
    case PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED:
        if (event->u.window_state_changed.window == PAM_DESKTOP_MAIN_WINDOW) {
            pam_desktop_window_state state = event->u.window_state_changed.state;
            if (runtime->has_window_memory) {
                pd_window_memory_state_changed(&runtime->window_memory, state);
            }
            runtime->concealed = state.minimized;
            pd_runtime_report_app_state(runtime);
            pd_runtime_window_state_changed(runtime, state);
        }
        return;
    case PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED:
        if (event->u.window_focus_changed.window == PAM_DESKTOP_MAIN_WINDOW) {
            bool focused = event->u.window_focus_changed.focused;
            runtime->active = focused;
            if (focused) {
                runtime->concealed = false;
                runtime->hidden = false;
            }
            pd_runtime_report_app_state(runtime);
        }
        return;
    case PAM_DESKTOP_EVENT_APPEARANCE_CHANGED:
        runtime->system_dark = event->u.appearance_changed.dark;
        pd_runtime_apply_appearance(runtime);
        return;
    case PAM_DESKTOP_EVENT_OPEN_URL:
        if (runtime->linking) {
            pd_linking_deliver(runtime->linking, pd_str_from_abi(event->u.open_url.url));
        }
        return;
    case PAM_DESKTOP_EVENT_METRICS_CHANGED: {
        pam_desktop_window_metrics system;
        memset(&system, 0, sizeof system);
        v->window_metrics(self, PAM_DESKTOP_MAIN_WINDOW, &system);
        bool motion_changed = runtime->metrics.reduced_motion != system.reduced_motion;
        runtime->metrics.reduced_motion = system.reduced_motion;
        runtime->system_font_scale = system.font_scale;
        float before = runtime->metrics.font_scale;
        /* Tells PHP about the new metrics when the scale changed. */
        pd_runtime_apply_text_scale(runtime);
        if (motion_changed && fabsf(runtime->metrics.font_scale - before) < FLT_EPSILON) {
            pd_runtime_send_dimensions(runtime);
        }
        return;
    }
    case PAM_DESKTOP_EVENT_FRAME:
        tick(runtime);
        return;
    case PAM_DESKTOP_EVENT_WAKE:
        wake(runtime);
        return;
    case PAM_DESKTOP_EVENT_SCROLL_CHANGED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        uint64_t id = event->u.scroll_changed.id;
        pd_scrolling_on_scroll(runtime->scrolling, &ctx, id, pd_point_from_abi(event->u.scroll_changed.offset));
        pd_modals_on_scroll(runtime->modals, &ctx, id);
        pam_desktop_window_id window;
        if (pd_drag_drop_window(runtime->drag_drop, &window)) {
            uint64_t root = 0;
            bool has_root = window != PAM_DESKTOP_MAIN_WINDOW && pd_windows_root_of(runtime->windows, window, &root);
            pd_scene_set_pointer_root(ctx.scene, has_root, root);
            pd_drag_drop_scrolled(runtime->drag_drop, &ctx);
        }
        /* Players that start when scrolled into view follow the offset. */
        pd_media_on_scroll(runtime->media);
        pd_media_evaluate(runtime->media, &ctx);
        pd_observers_invalidate(runtime->observers);
        pd_observers_evaluate(runtime->observers, &ctx);
        return;
    }
    case PAM_DESKTOP_EVENT_WHEEL: {
        /* Control + wheel is the desktop pinch. */
        if (event->u.wheel.window != PAM_DESKTOP_MAIN_WINDOW) {
            return;
        }
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (event->u.wheel.modifiers.control) {
            pd_gestures_on_wheel_zoom(runtime->gestures, &ctx, pd_point_from_abi(event->u.wheel.position),
                                      event->u.wheel.delta.y);
        } else if (!pd_terminals_on_wheel(runtime->terminals, &ctx, event->u.wheel.position, event->u.wheel.delta)) {
            pd_scrolling_on_wheel(runtime->scrolling, &ctx, pd_point_from_abi(event->u.wheel.position),
                                  pd_point_from_abi(event->u.wheel.delta));
        }
        return;
    }
    case PAM_DESKTOP_EVENT_MAGNIFY:
        if (event->u.magnify.window == PAM_DESKTOP_MAIN_WINDOW) {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            pd_gestures_on_magnify(runtime->gestures, &ctx, pd_point_from_abi(event->u.magnify.position), event->u.magnify.phase,
                                   event->u.magnify.value);
        }
        return;
    case PAM_DESKTOP_EVENT_ROTATE:
        if (event->u.rotate.window == PAM_DESKTOP_MAIN_WINDOW) {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            pd_gestures_on_rotate(runtime->gestures, &ctx, pd_point_from_abi(event->u.rotate.position), event->u.rotate.phase,
                                  event->u.rotate.value);
        }
        return;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED: {
        bool has_root;
        uint64_t root;
        if (!window_root(runtime, event->u.text_dropped.window, &has_root, &root)) {
            return;
        }
        pd_scene_set_pointer_root(&runtime->scene, has_root, root);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_drag_drop_on_text_dropped(runtime->drag_drop, &ctx, event->u.text_dropped.window,
                                     event->u.text_dropped.position, event->u.text_dropped.text);
        return;
    }
    case PAM_DESKTOP_EVENT_DRAG_MOTION: {
        bool has_root;
        uint64_t root;
        if (!window_root(runtime, event->u.drag_motion.window, &has_root, &root)) {
            return;
        }
        pd_scene_set_pointer_root(&runtime->scene, has_root, root);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_drag_drop_on_motion(runtime->drag_drop, &ctx, event->u.drag_motion.window, event->u.drag_motion.has_position,
                               event->u.drag_motion.position);
        return;
    }
    case PAM_DESKTOP_EVENT_DRAG_FINISHED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_drag_drop_on_drag_finished(runtime->drag_drop, &ctx, event->u.drag_finished.source);
        return;
    }
    case PAM_DESKTOP_EVENT_WEB_VIEW: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_web_views_on_event(runtime->web_views, &ctx, event->u.web_view.id, &event->u.web_view.event);
        return;
    }
    case PAM_DESKTOP_EVENT_MEDIA: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_media_on_event(runtime->media, &ctx, event->u.media.id, &event->u.media.event);
        size_t poster_count = 0;
        pd_poster_change *posters = pd_media_take_poster_changes(runtime->media, &poster_count);
        for (size_t i = 0; i < poster_count; i++) {
            pd_images_set_suppressed(runtime->images, &ctx, posters[i].id, posters[i].hidden);
        }
        free(posters);
        return;
    }
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION: {
        pd_str name = pd_str_from_abi(event->u.accessibility_action.name);
        uint64_t id = event->u.accessibility_action.id;
        if (pd_str_eq_c(name, "activate")) {
            pd_action action;
            bool has_action;
            {
                pd_ctx ctx = pd_runtime_ctx(runtime);
                has_action = pd_interaction_activate(&ctx, id, &action);
            }
            if (has_action) {
                run_action(runtime, &action);
            }
        } else {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            pd_ctx_emit_if(&ctx, id, PD_KEY_ON_ACCESSIBILITY_ACTION, PD_EVENT_ACCESSIBILITY_ACTION,
                           (const uint8_t *)name.ptr, name.len);
        }
        return;
    }
    case PAM_DESKTOP_EVENT_IMAGE_LOADED:
    case PAM_DESKTOP_EVENT_IMAGE_FAILED: {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (event->kind == PAM_DESKTOP_EVENT_IMAGE_LOADED) {
            pd_images_loaded(runtime->images, &ctx, event->u.image_loaded.key, event->u.image_loaded.size);
        } else {
            pd_images_failed(runtime->images, &ctx, event->u.image_failed.key, event->u.image_failed.message);
        }
        size_t sizes_count = 0;
        pd_image_natural_size *sizes = pd_images_take_natural_sizes(runtime->images, &sizes_count);
        for (size_t i = 0; i < sizes_count; i++) {
            pd_drawings_set_natural_size(runtime->drawings, &ctx, sizes[i].id, sizes[i].has_size, sizes[i].size);
        }
        free(sizes);
        return;
    }
    }
}

static void tick(pd_runtime *runtime) {
    uint64_t now = pd_runtime_now_ms(runtime);
    size_t count = 0;
    pd_sample *samples = pd_animator_tick(runtime->animator, now, &count);
    bool toast_changed = false;
    pd_ctx ctx = pd_runtime_ctx(runtime);
    for (size_t i = 0; i < count; i++) {
        pd_sample *s = &samples[i];
        uint64_t id = s->owner.node;
        switch (s->owner.kind) {
        case PD_OWNER_NAVIGATION:
            pd_navigation_on_sample(runtime->navigation, &ctx, id, s->value, s->finished);
            if (s->finished) {
                pd_coverage_invalidate(runtime->coverage);
            }
            break;
        case PD_OWNER_MODAL_BACKDROP:
        case PD_OWNER_MODAL_CONTENT:
            pd_modals_on_sample(runtime->modals, &ctx, s->owner, s->value, s->finished);
            break;
        case PD_OWNER_PRESS:
            pd_interaction_on_press_sample(runtime->interaction, &ctx, id, s->value);
            break;
        case PD_OWNER_CONTROL:
            pd_controls_on_sample(runtime->controls, &ctx, id, s->value, s->finished);
            break;
        case PD_OWNER_SCROLL:
            pd_scrolling_on_sample(runtime->scrolling, &ctx, id, s->value);
            break;
        case PD_OWNER_IMAGE:
            pd_images_on_sample(runtime->images, &ctx, id, s->value);
            break;
        case PD_OWNER_SHEET_DRAG:
            pd_modals_on_sheet_sample(runtime->modals, &ctx, id, s->value);
            break;
        case PD_OWNER_MEDIA_BAR:
            pd_media_on_bar_sample(runtime->media, &ctx, id, s->value);
            break;
        case PD_OWNER_GESTURE:
            pd_gestures_on_sample(runtime->gestures, &ctx, id, s->value, s->finished);
            break;
        case PD_OWNER_GESTURE_POSE:
            pd_gestures_on_pose_sample(runtime->gestures, &ctx, id, s->value, s->finished);
            break;
        case PD_OWNER_MARQUEE:
            pd_marquees_on_sample(runtime->marquees, &ctx, id, s->value, s->finished);
            break;
        case PD_OWNER_SHARED_FLIGHT:
            toast_changed |= pd_shared_elements_on_sample(runtime->shared_elements, &ctx, s->value, s->finished);
            break;
        case PD_OWNER_TOAST:
            toast_changed |= pd_toasts_on_sample(runtime->toasts, &ctx, s->value, s->finished);
            break;
        case PD_OWNER_TRANSITION:
        case PD_OWNER_MOTION:
        case PD_OWNER_STYLE:
            pd_motion_on_sample(runtime->motion, &ctx, s->owner, s->value, s->finished);
            break;
        }
    }
    free(samples);
    if (toast_changed) {
        pd_runtime_update_host_overlays(runtime);
    }
}

static void run_action(pd_runtime *runtime, const pd_action *action) {
    pd_ctx ctx = pd_runtime_ctx(runtime);
    switch (action->kind) {
    case PD_ACTION_TAB_SELECT:
        pd_tabs_select(runtime->tabs, &ctx, action->node, action->index);
        pd_coverage_invalidate(runtime->coverage);
        return;
    case PD_ACTION_MODAL_BACKDROP:
        pd_modals_backdrop_pressed(runtime->modals, &ctx, action->node);
        return;
    case PD_ACTION_TOGGLE:
        pd_controls_toggle(runtime->controls, &ctx, action->node);
        return;
    case PD_ACTION_CHROME: {
        if (action->command == PD_TOAST_DISMISS) {
            if (pd_toasts_dismiss(runtime->toasts, &ctx)) {
                pd_runtime_update_host_overlays(runtime);
            }
            return;
        }
        pd_overlay_effect effect = pd_error_overlay_run(runtime->error_overlay, action->command);
        if (effect.kind == PD_OVERLAY_EFFECT_RELOAD) {
            free(effect.text);
            pd_runtime_reload(runtime);
            return;
        }
        if (effect.kind == PD_OVERLAY_EFFECT_COPY) {
            pam_desktop_str text = {effect.text ? effect.text : "", effect.text ? effect.text_len : 0};
            runtime->backend.vtable->clipboard_set_text(runtime->backend.self, text);
        }
        free(effect.text);
        pd_runtime_refresh_error_overlay(runtime);
        return;
    }
    case PD_ACTION_NAVIGATION_BACK:
        go_back(runtime);
        return;
    }
}

static void go_back(pd_runtime *runtime) {
    bool consumed;
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        consumed = pd_modals_request_close_top(runtime->modals, &ctx);
    }
    if (!consumed) {
        pd_runtime_send_event(runtime, 0, PD_EVENT_BACK, NULL, 0);
    }
}

/* `backend.text_index_at(id, pointer − origin)` */
static bool index_at(pd_runtime *runtime, const pam_desktop_pointer_event *pointer, uint64_t id, uint32_t *index) {
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    if (!v->text_index_at) {
        return false;
    }
    pd_point origin = pd_scene_window_origin(&runtime->scene, id);
    pam_desktop_point point = {pointer->position.x - origin.x, pointer->position.y - origin.y};
    return v->text_index_at(runtime->backend.self, id, point, index);
}

static bool select_text(pd_runtime *runtime, const pam_desktop_pointer_event *pointer) {
    if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY && pointer->phase != PAM_DESKTOP_POINTER_MOVE) {
        return false;
    }
    switch (pointer->phase) {
    case PAM_DESKTOP_POINTER_DOWN: {
        uint64_t hit = 0, target = 0;
        bool has_target = pd_scene_hit_test(&runtime->scene, to_point(pointer->position), &hit) &&
                          pd_text_selection_target(&runtime->scene, hit, &target);
        uint32_t index = 0;
        bool has_index = has_target && index_at(runtime, pointer, target, &index);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (has_target && has_index) {
            pd_text_selection_begin(runtime->selection, &ctx, target, index, pointer->click_count, pointer->modifiers.shift);
            return true;
        }
        pd_text_selection_clear(runtime->selection, &ctx);
        return false;
    }
    case PAM_DESKTOP_POINTER_MOVE:
        if (pd_text_selection_is_dragging(runtime->selection)) {
            uint64_t node = 0;
            uint32_t index = 0;
            if (pd_text_selection_node(runtime->selection, &node) && index_at(runtime, pointer, node, &index)) {
                pd_ctx ctx = pd_runtime_ctx(runtime);
                pd_text_selection_extend(runtime->selection, &ctx, index);
            }
            return true;
        }
        return false;
    case PAM_DESKTOP_POINTER_UP:
    case PAM_DESKTOP_POINTER_CANCEL:
        if (pd_text_selection_is_dragging(runtime->selection)) {
            pd_text_selection_end(runtime->selection);
            return true;
        }
        return false;
    default:
        return false;
    }
}

static bool press_span(pd_runtime *runtime, const pam_desktop_pointer_event *pointer) {
    if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY ||
        !(pointer->phase == PAM_DESKTOP_POINTER_DOWN || pointer->phase == PAM_DESKTOP_POINTER_UP ||
          pointer->phase == PAM_DESKTOP_POINTER_CANCEL)) {
        return false;
    }
    uint64_t id = 0;
    bool located = pd_scene_hit_test(&runtime->scene, to_point(pointer->position), &id);
    if (located) {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        located = pd_text_layouts_listens(&ctx, id);
    }
    uint32_t index = 0;
    if (located) {
        located = index_at(runtime, pointer, id, &index);
    }
    pd_ctx ctx = pd_runtime_ctx(runtime);
    switch (pointer->phase) {
    case PAM_DESKTOP_POINTER_DOWN:
        return located && pd_text_layouts_press_down(runtime->text_layouts, &ctx, id, index);
    case PAM_DESKTOP_POINTER_UP:
        return pd_text_layouts_press_up(runtime->text_layouts, &ctx, located, id, index);
    default:
        return pd_text_layouts_press_up(runtime->text_layouts, &ctx, false, 0, 0);
    }
}

static bool key_is(const pam_desktop_key_event *key, const char *name) {
    return pd_str_eq_c(pd_str_from_abi(key->key), name);
}

static bool key_is_ignore_case(const pam_desktop_key_event *key, const char *name) {
    size_t n = strlen(name);
    if (key->key.len != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char a = key->key.ptr[i], b = name[i];
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = (char)(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static bool selection_key(pd_runtime *runtime, const pam_desktop_key_event *key) {
    uint64_t node;
    if (!pd_text_selection_node(runtime->selection, &node)) {
        return false;
    }
#if defined(__APPLE__)
    bool command = key->modifiers.meta;
#else
    bool command = key->modifiers.control;
#endif
    if (command && key_is_ignore_case(key, "c")) {
        pd_string text = {0};
        if (!pd_text_selection_text(runtime->selection, &text)) {
            return false;
        }
        pam_desktop_str value = {text.ptr ? text.ptr : "", text.len};
        runtime->backend.vtable->clipboard_set_text(runtime->backend.self, value);
        pd_string_free(&text);
        return true;
    }
    if (command && key_is_ignore_case(key, "a")) {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_text_selection_select_all(runtime->selection, &ctx);
        return true;
    }
    if (key_is_ignore_case(key, "escape")) {
        pd_string text = {0};
        if (pd_text_selection_text(runtime->selection, &text)) {
            pd_string_free(&text);
            pd_ctx ctx = pd_runtime_ctx(runtime);
            pd_text_selection_clear(runtime->selection, &ctx);
            return true;
        }
    }
    return false;
}

uint8_t pd_runtime_app_state(const pd_runtime *runtime) {
    if (runtime->concealed || runtime->hidden) {
        return 3;
    }
    return runtime->active ? 1 : 2;
}

void pd_runtime_report_app_state(pd_runtime *runtime) {
    uint8_t state = pd_runtime_app_state(runtime);
    if (state == 3) {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_drag_drop_cancel(runtime->drag_drop, &ctx);
    }
    uint8_t previous = runtime->reported_app_state;
    runtime->reported_app_state = state;
    if (previous != state) {
        uint8_t digit = (uint8_t)('0' + state);
        pd_runtime_send_event(runtime, 0, PD_EVENT_APP_STATE, &digit, 1);
    }
}

static pam_desktop_pointer_event script_pointer(pam_desktop_pointer_phase phase, pd_point position, uint8_t count,
                                                uint64_t now) {
    pam_desktop_pointer_event pointer;
    memset(&pointer, 0, sizeof pointer);
    pointer.window = PAM_DESKTOP_MAIN_WINDOW;
    pointer.phase = phase;
    pointer.position.x = position.x;
    pointer.position.y = position.y;
    pointer.button = PAM_DESKTOP_POINTER_PRIMARY;
    pointer.click_count = count;
    pointer.time_ms = now;
    return pointer;
}

static void handle_pointer_as_event(pd_runtime *runtime, pam_desktop_pointer_event pointer) {
    pam_desktop_backend_event event;
    memset(&event, 0, sizeof event);
    event.kind = PAM_DESKTOP_EVENT_POINTER;
    event.u.pointer = pointer;
    handle_backend_event(runtime, &event);
}

static void run_script(pd_runtime *runtime) {
    for (int round = 0; round < 16; round++) {
        uint64_t now = pd_runtime_now_ms(runtime);
        if (!runtime->driver) {
            return;
        }
        pd_driver_action action = pd_driver_poll(runtime->driver, &runtime->scene, now);
        if (timeline_enabled()) {
            fprintf(stderr, "[pam-desktop timeline] @%llu script poll: %s\n", profile_clock(),
                    action.kind == PD_DRIVE_WAIT ? "waiting" : "acting");
        }
        bool again = false;
        switch (action.kind) {
        case PD_DRIVE_WAIT:
            break;
        case PD_DRIVE_NEXT:
            again = true;
            break;
        case PD_DRIVE_DONE:
            fprintf(stderr, "pam-desktop script: passed\n");
            pd_driver_free(runtime->driver);
            runtime->driver = NULL;
            runtime->finished = true;
            pd_driver_action_free(&action);
            return;
        case PD_DRIVE_FAIL:
            fprintf(stderr, "pam-desktop script: FAILED at %s\n", action.text ? action.text : "");
            pd_driver_free(runtime->driver);
            runtime->driver = NULL;
            runtime->finished = true;
            pd_driver_action_free(&action);
            return;
        case PD_DRIVE_HOVER:
            handle_pointer_as_event(runtime, script_pointer(PAM_DESKTOP_POINTER_MOVE, action.point, 0, now));
            break;
        case PD_DRIVE_SCROLL: {
            pam_desktop_backend_event wheel;
            memset(&wheel, 0, sizeof wheel);
            wheel.kind = PAM_DESKTOP_EVENT_WHEEL;
            wheel.u.wheel.window = PAM_DESKTOP_MAIN_WINDOW;
            wheel.u.wheel.position.x = action.point.x;
            wheel.u.wheel.position.y = action.point.y;
            wheel.u.wheel.delta.x = action.delta.x;
            wheel.u.wheel.delta.y = action.delta.y;
            handle_backend_event(runtime, &wheel);
            break;
        }
        case PD_DRIVE_CLICK:
            if (getenv("PAM_DIAG_CLICK")) {
                pd_node_id hit = 0;
                bool any = pd_scene_hit_test(&runtime->scene, action.point, &hit);
                fprintf(stderr, "[diag] @%llu click (%.1f, %.1f) wanted %llu hit %d %llu\n", profile_clock(),
                        action.point.x, action.point.y, (unsigned long long)action.node, any, (unsigned long long)hit);
                for (pd_node_id id = hit; id; ) {
                    const pd_scene_node *n = pd_scene_node_get(&runtime->scene, id);
                    if (!n) break;
                    pd_point o = pd_scene_window_origin(&runtime->scene, id);
                    pd_str text = {0};
                    pd_props props = pd_scene_node_props(n);
                    (void)pd_props_text(props, PD_KEY_TEXT, &text);
                    fprintf(stderr, "[diag]   node %llu kind %u at (%.1f, %.1f) %.1fx%.1f pressable %d '%.*s'\n",
                            (unsigned long long)id, n->kind, o.x, o.y, n->frame.width, n->frame.height,
                            pd_scene_node_is_pressable(n), (int)(text.len > 40 ? 40 : text.len), text.ptr ? text.ptr : "");
                    id = n->parent;
                }
                const pd_scene_node *w = pd_scene_node_get(&runtime->scene, action.node);
                if (w) {
                    pd_point o = pd_scene_window_origin(&runtime->scene, action.node);
                    pd_rect shown = {0};
                    bool vis = pd_scene_visible_rect(&runtime->scene, action.node, &shown);
                    fprintf(stderr, "[diag]   wanted at (%.1f, %.1f) %.1fx%.1f visible %d (%.1f, %.1f) %.1fx%.1f\n", o.x, o.y,
                            w->frame.width, w->frame.height, vis, shown.x, shown.y, shown.width, shown.height);
                }
            }
            for (uint8_t click = 1; click <= action.count; click++) {
                handle_pointer_as_event(runtime, script_pointer(PAM_DESKTOP_POINTER_MOVE, action.point, 0, now));
                handle_pointer_as_event(runtime, script_pointer(PAM_DESKTOP_POINTER_DOWN, action.point, click, now));
                handle_pointer_as_event(runtime, script_pointer(PAM_DESKTOP_POINTER_UP, action.point, click, now));
            }
            break;
        case PD_DRIVE_TYPE: {
            uint64_t target = action.node;
            bool has_target = action.has_node || pd_interaction_focused(runtime->interaction, &target);
            if (has_target) {
                const char *text = action.text ? action.text : "";
                uint32_t length = (uint32_t)pd_utf8_char_count(pd_str_c(text));
                pam_desktop_backend_event event;
                memset(&event, 0, sizeof event);
                event.kind = PAM_DESKTOP_EVENT_INPUT;
                event.u.input.id = target;
                event.u.input.event.kind = PAM_DESKTOP_INPUT_EDITED;
                event.u.input.event.text.ptr = text;
                event.u.input.event.text.len = strlen(text);
                event.u.input.event.start = length;
                event.u.input.event.end = length;
                handle_backend_event(runtime, &event);
            }
            break;
        }
        case PD_DRIVE_SUBMIT: {
            pam_desktop_backend_event event;
            memset(&event, 0, sizeof event);
            event.kind = PAM_DESKTOP_EVENT_INPUT;
            event.u.input.id = action.node;
            event.u.input.event.kind = PAM_DESKTOP_INPUT_SUBMITTED;
            event.u.input.event.text.ptr = "";
            handle_backend_event(runtime, &event);
            break;
        }
        case PD_DRIVE_KEY: {
            char *key = NULL;
            pam_desktop_modifiers modifiers;
            memset(&modifiers, 0, sizeof modifiers);
            if (pd_accelerator_parse(pd_str_c(action.text ? action.text : ""), &key, &modifiers)) {
                pam_desktop_str key_str = {key, strlen(key)};
                char *id = pd_shell_shortcut_for(runtime->shell, key_str, modifiers);
                if (id) {
                    pam_desktop_backend_event event;
                    memset(&event, 0, sizeof event);
                    event.kind = PAM_DESKTOP_EVENT_SHORTCUT;
                    event.u.shortcut.id.ptr = id;
                    event.u.shortcut.id.len = strlen(id);
                    handle_backend_event(runtime, &event);
                    free(id);
                } else {
                    for (int pressed = 1; pressed >= 0; pressed--) {
                        pam_desktop_key_event event;
                        memset(&event, 0, sizeof event);
                        event.window = PAM_DESKTOP_MAIN_WINDOW;
                        event.pressed = pressed != 0;
                        event.key = key_str;
                        event.modifiers = modifiers;
                        handle_key(runtime, &event);
                    }
                }
                free(key);
            }
            break;
        }
        }
        pd_driver_action_free(&action);
        if (!again) {
            break;
        }
    }
    pd_timers_schedule(&runtime->timers, pd_timer_make(PD_TIMER_SCRIPT, 0), pd_runtime_now_ms(runtime) + script_poll_ms(50));
}

static bool is_modifier_key(const pam_desktop_key_event *key) {
    static const char *const names[] = {"Shift", "Control", "Alt", "Meta", "AltGraph", "CapsLock"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        if (key_is(key, names[i])) {
            return true;
        }
    }
    return false;
}

static void paste_into_terminal(void *context, const pam_desktop_str *text) {
    pd_terminal_key_outcome *paste = context;
    if (text) {
        pd_terminal_paste(paste->channel, *text, paste->bracketed);
    }
    free(paste->channel);
    free(paste->text);
    free(paste);
}

static void handle_key(pd_runtime *runtime, const pam_desktop_key_event *key) {
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    uint64_t root;
    if (key->window != PAM_DESKTOP_MAIN_WINDOW && !pd_windows_root_of(runtime->windows, key->window, &root)) {
        return;
    }
    if (key->pressed && !is_modifier_key(key)) {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_interaction_set_keyboard_modality(runtime->interaction, &ctx, true);
    }
    if (runtime->development && key->pressed && !key->repeat && key->window == PAM_DESKTOP_MAIN_WINDOW) {
        bool toggle = key_is(key, "F12") ||
                      (key->modifiers.control && key->modifiers.shift && key_is_ignore_case(key, "i"));
        if (toggle || (key_is(key, "Escape") && pd_inspector_enabled(runtime->inspector))) {
            pd_inspector_toggle(runtime->inspector);
            refresh_inspector(runtime);
            return;
        }
    }
    if (key->pressed && !key->repeat && selection_key(runtime, key)) {
        return;
    }
    if (pd_error_overlay_is_blocking(runtime->error_overlay)) {
        if (key->pressed && key_is(key, "Escape") && pd_error_overlay_escape(runtime->error_overlay)) {
            pd_runtime_refresh_error_overlay(runtime);
        }
        return;
    }
    {
        uint64_t focused = 0;
        bool has_focused = pd_interaction_focused(runtime->interaction, &focused);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_terminal_key_outcome outcome = pd_terminals_on_key(runtime->terminals, &ctx, has_focused, focused, key);
        switch (outcome.kind) {
        case PD_TERMINAL_KEY_IGNORED:
            free(outcome.text);
            free(outcome.channel);
            break;
        case PD_TERMINAL_KEY_HANDLED:
            free(outcome.text);
            free(outcome.channel);
            return;
        case PD_TERMINAL_KEY_COPY: {
            pam_desktop_str text = {outcome.text ? outcome.text : "", outcome.text ? outcome.text_len : 0};
            v->clipboard_set_text(runtime->backend.self, text);
            free(outcome.text);
            free(outcome.channel);
            return;
        }
        case PD_TERMINAL_KEY_PASTE: {
            pd_terminal_key_outcome *paste = pd_xmalloc(sizeof *paste);
            *paste = outcome;
            v->clipboard_text(runtime->backend.self, paste_into_terminal, paste);
            return;
        }
        }
    }
    if (key->pressed) {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        if (pd_interaction_capture_key(runtime->interaction, &ctx, key)) {
            return;
        }
    }
    if (key->pressed && !key->repeat) {
        bool back;
#if defined(__APPLE__)
        back = (key_is(key, "[") && key->modifiers.meta) || key_is(key, "BrowserBack");
#else
        back = (key_is(key, "ArrowLeft") && key->modifiers.alt) || key_is(key, "BrowserBack");
#endif
        if (back) {
            go_back(runtime);
            return;
        }
        char *id = pd_shell_shortcut_for(runtime->shell, key->key, key->modifiers);
        if (id) {
            pd_shell_emit(runtime->shell, "shortcut", pd_str_c(id), pd_str_c("{}"));
            free(id);
            return;
        }
        uint64_t focused = 0;
        if ((key_is(key, "ContextMenu") || (key_is(key, "F10") && key->modifiers.shift)) &&
            pd_interaction_focused(runtime->interaction, &focused)) {
            pam_desktop_point none = {0, 0};
            if (pd_runtime_open_context_menu_of(runtime, key->window, focused, false, none)) {
                return;
            }
        }
        {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            if (pd_scrolling_on_key(runtime->scrolling, &ctx, key)) {
                return;
            }
        }
        if (key_is(key, "Escape")) {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            if (pd_drawings_cancel(runtime->drawings, &ctx)) {
                return;
            }
            if (pd_modals_request_close_top(runtime->modals, &ctx)) {
                return;
            }
        }
    }
    pd_action action;
    bool has_action;
    {
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_interaction_report_key(runtime->interaction, &ctx, key);
        has_action = pd_interaction_on_key(runtime->interaction, &ctx, key, &action);
    }
    if (has_action) {
        run_action(runtime, &action);
    }
}

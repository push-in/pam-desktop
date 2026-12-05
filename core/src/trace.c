/* Recording and driving `.pdt` traces (trace/mod.rs): the per-thread trace
 * state, the header, the script of a driven run and the runtime hooks. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pd_trace_hooks.h"
#include "pd_runtime.h"

/* ---- clock ------------------------------------------------------------------------------ */

/* pd_monotonic_ms is thread.c's. */

uint64_t pd_monotonic_us(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

/* ---- script ------------------------------------------------------------------------------ */

typedef struct pd_trace_input {
    uint64_t after; /* available once this many outputs were written */
    pd_trace_input_kind kind;
    uint64_t time;
    bool events_only;
    char *text;      /* EVENT: the rest of the line */
    char **items;    /* INBOX: item lines without `< ` */
    size_t item_count;
} pd_trace_input;

typedef struct pd_answer_queue {
    char *method;
    char **answers;
    size_t count, cap, next;
} pd_answer_queue;

struct pd_trace_script {
    pd_trace_input *inputs;
    size_t input_count, input_cap, next;
    pd_answer_queue *answers;
    size_t answer_count, answer_cap;
};

static void input_free(pd_trace_input *input) {
    free(input->text);
    for (size_t i = 0; i < input->item_count; i++) {
        free(input->items[i]);
    }
    free(input->items);
}

void pd_trace_script_free(pd_trace_script *script) {
    if (!script) {
        return;
    }
    for (size_t i = 0; i < script->input_count; i++) {
        input_free(&script->inputs[i]);
    }
    free(script->inputs);
    for (size_t i = 0; i < script->answer_count; i++) {
        pd_answer_queue *queue = &script->answers[i];
        free(queue->method);
        for (size_t j = 0; j < queue->count; j++) {
            free(queue->answers[j]);
        }
        free(queue->answers);
    }
    free(script->answers);
    free(script);
}

/* `str::lines`: split on `\n`, a trailing `\r` dropped, no final empty line. */
typedef struct line_iter {
    const char *text;
    size_t len, at;
} line_iter;

static bool next_line(line_iter *it, pd_str *line) {
    if (it->at >= it->len) {
        return false;
    }
    const char *start = it->text + it->at;
    const char *end = memchr(start, '\n', it->len - it->at);
    size_t length = end ? (size_t)(end - start) : it->len - it->at;
    it->at += length + (end ? 1 : 0);
    if (length > 0 && start[length - 1] == '\r') {
        length--;
    }
    *line = pd_str_make(start, length);
    return true;
}

static bool starts_with(pd_str s, const char *prefix) {
    size_t n = strlen(prefix);
    return s.len >= n && memcmp(s.ptr, prefix, n) == 0;
}

static pd_str first_word(pd_str s) {
    const char *space = memchr(s.ptr, ' ', s.len);
    return space ? pd_str_make(s.ptr, (size_t)(space - s.ptr)) : s;
}

static pd_answer_queue *answer_queue(pd_trace_script *script, pd_str method, bool create) {
    for (size_t i = 0; i < script->answer_count; i++) {
        if (pd_str_eq_c(method, script->answers[i].method)) {
            return &script->answers[i];
        }
    }
    if (!create) {
        return NULL;
    }
    pd_answer_queue queue = {pd_xstrndup(method.ptr, method.len), NULL, 0, 0, 0};
    PD_VEC_PUSH(script->answers, script->answer_count, script->answer_cap, queue);
    return &script->answers[script->answer_count - 1];
}

static const char *find_bytes(pd_str haystack, const char *needle) {
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= haystack.len; i++) {
        if (memcmp(haystack.ptr + i, needle, n) == 0) {
            return haystack.ptr + i;
        }
    }
    return NULL;
}

pd_trace_script *pd_trace_script_parse(const char *text, size_t len, char *error, size_t capacity) {
    pd_trace_script *script = pd_xcalloc(1, sizeof *script);
    uint64_t outputs = 0;
    line_iter it = {text, len, 0};
    pd_str line;
    bool have_peek = false;
    pd_str peek = {0};
    for (;;) {
        if (have_peek) {
            line = peek;
            have_peek = false;
        } else if (!next_line(&it, &line)) {
            break;
        }
        if (starts_with(line, "> ")) {
            outputs++;
            pd_str output = pd_str_make(line.ptr + 2, line.len - 2);
            const char *arrow = find_bytes(output, " => ");
            if (arrow) {
                pd_str call = pd_str_make(output.ptr, (size_t)(arrow - output.ptr));
                pd_str method = first_word(call);
                pd_answer_queue *queue = answer_queue(script, method, true);
                const char *answer = arrow + 4;
                char *copy = pd_xstrndup(answer, (size_t)(output.ptr + output.len - answer));
                PD_VEC_PUSH(queue->answers, queue->count, queue->cap, copy);
            }
            continue;
        }
        if (!starts_with(line, "< ")) {
            continue;
        }
        pd_str input = pd_str_make(line.ptr + 2, line.len - 2);
        pd_str name = first_word(input);
        pd_str rest = name.len < input.len ? pd_str_make(input.ptr + name.len + 1, input.len - name.len - 1)
                                           : pd_str_make(input.ptr + input.len, 0);
        pd_trace_input entry;
        memset(&entry, 0, sizeof entry);
        entry.after = outputs;
        if (pd_str_eq_c(name, "pump")) {
            pd_str time = first_word(rest);
            uint64_t value = 0;
            if (!pd_parse_usize(time, &value)) {
                if (error) {
                    snprintf(error, capacity, "bad pump line: %.*s", (int)line.len, line.ptr);
                }
                pd_trace_script_free(script);
                return NULL;
            }
            entry.kind = PD_TRACE_INPUT_PUMP;
            entry.time = value;
            pd_str after = time.len < rest.len ? pd_str_make(rest.ptr + time.len + 1, rest.len - time.len - 1)
                                               : pd_str_make(rest.ptr, 0);
            bool has_second = time.len < rest.len;
            entry.events_only = has_second && pd_str_eq_c(first_word(after), "events");
        } else if (pd_str_eq_c(name, "event")) {
            entry.kind = PD_TRACE_INPUT_EVENT;
            entry.text = pd_xstrndup(rest.ptr, rest.len);
        } else if (pd_str_eq_c(name, "inbox")) {
            entry.kind = PD_TRACE_INPUT_INBOX;
            size_t cap = 0;
            pd_str next;
            while (next_line(&it, &next)) {
                if (starts_with(next, "< ")) {
                    pd_str item = pd_str_make(next.ptr + 2, next.len - 2);
                    pd_str word = first_word(item);
                    if (!pd_str_eq_c(word, "pump") && !pd_str_eq_c(word, "event") && !pd_str_eq_c(word, "inbox") &&
                        !pd_str_eq_c(word, "capture")) {
                        char *copy = pd_xstrndup(item.ptr, item.len);
                        PD_VEC_PUSH(entry.items, entry.item_count, cap, copy);
                        continue;
                    }
                }
                peek = next;
                have_peek = true;
                break;
            }
        } else if (pd_str_eq_c(name, "capture")) {
            entry.kind = PD_TRACE_INPUT_CAPTURE;
        } else {
            if (error) {
                snprintf(error, capacity, "unknown input %.*s: %.*s", (int)name.len, name.ptr, (int)line.len, line.ptr);
            }
            pd_trace_script_free(script);
            return NULL;
        }
        PD_VEC_PUSH(script->inputs, script->input_count, script->input_cap, entry);
    }
    return script;
}

/* ---- header ---------------------------------------------------------------------------------- */

void pd_trace_header_init(pd_trace_header *header) {
    memset(header, 0, sizeof *header);
    /* `WindowConfig::default()` */
    header->window.title = pd_str_dup("PAM Desktop", 11);
    header->window.size.width = 960.0f;
    header->window.size.height = 640.0f;
    header->window.resizable = true;
    header->window.decorated = true;
    pd_string_push(&header->platform, "linux", 5);
    pd_string_push(&header->app_version, "", 0);
    pd_string_push(&header->build_number, "", 0);
    pd_string_push(&header->launch_url, "", 0);
    pd_string_push(&header->assets, "", 0);
}

void pd_trace_header_free(pd_trace_header *header) {
    pd_window_config_free(&header->window);
    pd_string_free(&header->platform);
    pd_string_free(&header->app_version);
    pd_string_free(&header->build_number);
    pd_string_free(&header->launch_url);
    pd_string_free(&header->assets);
}

static bool read_string_into(pdt_reader *r, pd_string *out) {
    pd_str value;
    if (!pdt_r_string(r, &value)) {
        return false;
    }
    out->len = 0;
    pd_string_push(out, value.ptr, value.len);
    return true;
}

bool pd_trace_header_parse(pd_trace_header *header, const char *text, size_t len, char *error, size_t capacity) {
    line_iter it = {text, len, 0};
    pd_str line;
    while (next_line(&it, &line)) {
        if (!starts_with(line, "@")) {
            continue;
        }
        pd_str name = first_word(line);
        pd_str rest = name.len < line.len ? pd_str_make(line.ptr + name.len + 1, line.len - name.len - 1)
                                          : pd_str_make(line.ptr + line.len, 0);
        pdt_reader r;
        if (!pdt_reader_init(&r, rest.ptr, rest.len)) {
            if (error) {
                snprintf(error, capacity, "%s", r.error);
            }
            pdt_reader_free(&r);
            return false;
        }
        bool ok = true;
        if (pd_str_eq_c(name, "@window")) {
            pam_desktop_window_config window;
            ok = pdt_get_window_config(&r, &window);
            if (ok) {
                pd_window_config_free(&header->window);
                header->window = window;
            } else {
                pd_window_config_free(&window);
            }
        } else if (pd_str_eq_c(name, "@platform")) {
            ok = read_string_into(&r, &header->platform);
        } else if (pd_str_eq_c(name, "@development")) {
            ok = pdt_r_bool(&r, &header->development);
        } else if (pd_str_eq_c(name, "@app-version")) {
            ok = read_string_into(&r, &header->app_version);
        } else if (pd_str_eq_c(name, "@build")) {
            ok = read_string_into(&r, &header->build_number);
        } else if (pd_str_eq_c(name, "@launch-url")) {
            bool some = false;
            ok = pdt_r_none(&r, &some) && (!some || read_string_into(&r, &header->launch_url));
            header->has_launch_url = some;
        } else if (pd_str_eq_c(name, "@assets")) {
            ok = read_string_into(&r, &header->assets);
        }
        if (!ok && error) {
            snprintf(error, capacity, "%s", r.error);
        }
        pdt_reader_free(&r);
        if (!ok) {
            return false;
        }
    }
    return true;
}

static void header_lines(const pd_trace_header *header, FILE *out) {
    pdt_writer w;
    pdt_writer_init(&w, "@window");
    pdt_put_window_config(&w, &header->window);
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
    pdt_writer_init(&w, "@platform");
    pdt_string(&w, header->platform.ptr, header->platform.len);
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
    pdt_writer_init(&w, "@development");
    pdt_bool(&w, header->development);
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
    pdt_writer_init(&w, "@app-version");
    pdt_string(&w, header->app_version.ptr, header->app_version.len);
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
    pdt_writer_init(&w, "@build");
    pdt_string(&w, header->build_number.ptr, header->build_number.len);
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
    pdt_writer_init(&w, "@launch-url");
    if (header->has_launch_url) {
        pdt_string(&w, header->launch_url.ptr, header->launch_url.len);
    } else {
        pdt_none(&w);
    }
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
    pdt_writer_init(&w, "@assets");
    pdt_string(&w, header->assets.ptr, header->assets.len);
    fprintf(out, "%s\n", w.text.ptr);
    pdt_writer_free(&w);
}

/* ---- state ------------------------------------------------------------------------------------ */

static atomic_bool ACTIVE = false;

typedef struct pd_trace_state {
    FILE *out;
    bool owns;
    uint64_t outputs; /* `>` lines written so far */
    pd_trace_script *script;
} pd_trace_state;

static _Thread_local pd_trace_state *STATE = NULL;
static _Thread_local bool HAS_CLOCK = false;
static _Thread_local uint64_t CLOCK = 0;

static pd_trace_state *state(void) {
    if (!atomic_load_explicit(&ACTIVE, memory_order_relaxed)) {
        return NULL;
    }
    return STATE;
}

bool pd_trace_active(void) { return atomic_load_explicit(&ACTIVE, memory_order_relaxed) && STATE != NULL; }

bool pd_trace_driving(void) {
    pd_trace_state *s = state();
    return s && s->script;
}

static void begin(FILE *out, bool owns, const pd_trace_header *header, pd_trace_script *script) {
    pd_trace_state *s = pd_xcalloc(1, sizeof *s);
    s->out = out;
    s->owns = owns;
    s->script = script;
    fputs("PDT1\n", out);
    header_lines(header, out);
    if (STATE) {
        pd_trace_finish();
    }
    STATE = s;
    HAS_CLOCK = true;
    CLOCK = 0;
    atomic_store_explicit(&ACTIVE, true, memory_order_relaxed);
}

void pd_trace_start_recording(FILE *out, bool owns, const pd_trace_header *header) {
    begin(out, owns, header, NULL);
}

void pd_trace_start_driving(FILE *out, bool owns, const pd_trace_header *header, pd_trace_script *script) {
    begin(out, owns, header, script);
}

void pd_trace_finish(void) {
    pd_trace_state *s = STATE;
    if (s) {
        STATE = NULL;
        fflush(s->out);
        if (s->owns) {
            fclose(s->out);
        }
        pd_trace_script_free(s->script);
        free(s);
    }
    HAS_CLOCK = false;
}

static void write_line(pd_trace_state *s, const char *line, size_t len) {
    fwrite(line, 1, len, s->out);
    fputc('\n', s->out);
}

void pd_trace_write_line(const char *line) {
    pd_trace_state *s = state();
    if (s) {
        write_line(s, line, strlen(line));
    }
}

void pd_trace_output(const char *line, size_t len) {
    pd_trace_state *s = state();
    if (s) {
        s->outputs++;
        fputs("> ", s->out);
        write_line(s, line, len);
    }
}

void pd_trace_comment(const char *text) {
    pd_trace_state *s = state();
    if (s) {
        fputs("# ", s->out);
        write_line(s, text, strlen(text));
    }
}

void pd_trace_capture_marker(void) { pd_trace_write_line("< capture"); }

void pd_trace_set_clock(uint64_t now) {
    HAS_CLOCK = true;
    CLOCK = now;
}

uint64_t pd_trace_now_ms(uint64_t started_us) {
    if (atomic_load_explicit(&ACTIVE, memory_order_relaxed) && HAS_CLOCK) {
        return CLOCK;
    }
    return (pd_monotonic_us() - started_us) / 1000u;
}

void pd_trace_drain_started(uint64_t started_us, bool events_only) {
    pd_trace_state *s = state();
    if (!s || s->script) {
        return;
    }
    uint64_t now = (pd_monotonic_us() - started_us) / 1000u;
    pd_trace_set_clock(now);
    char line[64];
    int n = snprintf(line, sizeof line, events_only ? "< pump %" PRIu64 " events" : "< pump %" PRIu64, now);
    write_line(s, line, (size_t)n);
}

bool pd_trace_next_input(pd_trace_input_kind *kind, uint64_t *time, bool *events_only) {
    pd_trace_state *s = state();
    if (!s || !s->script || s->script->next >= s->script->input_count) {
        return false;
    }
    pd_trace_input *input = &s->script->inputs[s->script->next++];
    *kind = input->kind;
    *time = input->time;
    *events_only = input->events_only;
    return true;
}

/* The next scripted input of the current drain, if it is available. */
static pd_trace_input *next_due(pd_trace_state *s, pd_trace_input_kind wanted) {
    if (!s->script || s->script->next >= s->script->input_count) {
        return NULL;
    }
    pd_trace_input *front = &s->script->inputs[s->script->next];
    if (front->after > s->outputs || front->kind != wanted) {
        return NULL;
    }
    s->script->next++;
    return front;
}

bool pd_trace_recorded_answer(const char *method, pdt_reader *out) {
    pd_trace_state *s = state();
    if (!s || !s->script) {
        return false;
    }
    pd_answer_queue *queue = answer_queue(s->script, pd_str_c(method), false);
    if (!queue || queue->next >= queue->count) {
        return false;
    }
    const char *text = queue->answers[queue->next++];
    if (!pdt_reader_init(out, text, strlen(text))) {
        pdt_reader_free(out);
        return false;
    }
    return true;
}

void pd_trace_worker_message(const uint8_t *message, size_t len) {
    if (!atomic_load_explicit(&ACTIVE, memory_order_relaxed) || len < 5) {
        return;
    }
    pdt_writer w;
    pdt_writer_init(&w, "worker");
    pdt_u64(&w, message[4]);
    pdt_hex(&w, message + 5, len - 5);
    pd_trace_output(w.text.ptr, w.text.len);
    pdt_writer_free(&w);
}

/* ---- events ----------------------------------------------------------------------------------- */

static void event_line(const pam_desktop_backend_event *event, pdt_writer *w) {
    pdt_writer_init(w, "< event");
    pdt_put_event(w, event);
}

void pd_trace_record_event(const pam_desktop_backend_event *event) {
    pd_trace_state *s = state();
    if (!s) {
        return;
    }
    pdt_writer w;
    event_line(event, &w);
    write_line(s, w.text.ptr, w.text.len);
    pdt_writer_free(&w);
}

bool pd_trace_script_event(pam_desktop_backend_event *out) {
    pd_trace_state *s = state();
    if (!s) {
        return false;
    }
    pd_trace_input *input = next_due(s, PD_TRACE_INPUT_EVENT);
    if (!input) {
        return false;
    }
    pdt_reader r;
    bool ok = pdt_reader_init(&r, input->text, strlen(input->text)) && pdt_get_event(&r, out);
    if (!ok) {
        pd_string comment = {0};
        char head[256];
        snprintf(head, sizeof head, "unreadable event (%s): ", r.error);
        pd_string_push(&comment, head, strlen(head));
        pd_string_push(&comment, input->text, strlen(input->text));
        pd_trace_comment(comment.ptr);
        pd_string_free(&comment);
        pdt_reader_free(&r);
        return false;
    }
    pdt_reader_free(&r);
    pdt_writer w;
    event_line(out, &w);
    write_line(s, w.text.ptr, w.text.len);
    pdt_writer_free(&w);
    return true;
}

bool pd_trace_events_pending(bool real) {
    pd_trace_state *s = state();
    if (!s) {
        return real;
    }
    if (!s->script) {
        return real;
    }
    if (s->script->next >= s->script->input_count) {
        return false;
    }
    pd_trace_input *front = &s->script->inputs[s->script->next];
    return front->after <= s->outputs && front->kind == PD_TRACE_INPUT_EVENT;
}

/* ---- inbox ----------------------------------------------------------------------------------- */

static void put_worker_message(pdt_writer *w, const pd_worker_message *m) {
    switch (m->kind) {
    case PD_MESSAGE_COMMIT:
        pdt_atom(w, "commit");
        pdt_hex(w, m->payload, m->payload_len);
        break;
    case PD_MESSAGE_CALL:
        pdt_atom(w, "call");
        pdt_u64(w, m->request);
        pdt_string(w, m->module, m->module_len);
        pdt_string(w, m->method, m->method_len);
        pdt_hex(w, m->payload, m->payload_len);
        break;
    case PD_MESSAGE_CALL_TYPED:
        pdt_atom(w, "call-typed");
        pdt_u64(w, m->request);
        pdt_u64(w, m->operation);
        pdt_hex(w, m->payload, m->payload_len);
        break;
    case PD_MESSAGE_ERROR:
        pdt_atom(w, "error");
        pdt_string(w, (const char *)m->payload, m->payload_len);
        break;
    case PD_MESSAGE_READY:
        pdt_atom(w, "ready");
        break;
    case PD_MESSAGE_IDLE:
        pdt_atom(w, "idle");
        break;
    case PD_MESSAGE_EXITED:
        pdt_atom(w, "exited");
        if (m->has_code) {
            pdt_i64(w, m->code);
        } else {
            pdt_none(w);
        }
        break;
    }
}

void pd_trace_inbound_line(const pd_inbound *item, pd_string *out) {
    pdt_writer w;
    pdt_writer_init(&w, "<");
    switch (item->kind) {
    case PD_INBOUND_WORKER:
        pdt_atom(&w, "worker");
        pdt_u64(&w, item->generation);
        put_worker_message(&w, &item->message);
        break;
    case PD_INBOUND_MODULE_RESULT:
        pdt_atom(&w, "result");
        pdt_u64(&w, item->generation);
        pdt_u64(&w, item->request);
        pdt_u64(&w, item->status);
        pdt_hex(&w, item->payload, item->payload_len);
        break;
    case PD_INBOUND_RELOAD:
        pdt_atom(&w, "reload");
        break;
    case PD_INBOUND_CONTEXT_MENU:
        pdt_atom(&w, "context-menu");
        pdt_u64(&w, item->node);
        pdt_string(&w, item->text, item->text_len);
        break;
    case PD_INBOUND_OPEN_URL:
        pdt_atom(&w, "open-url");
        pdt_string(&w, item->text, item->text_len);
        break;
    case PD_INBOUND_IMAGE_PROGRESS:
        pdt_atom(&w, "image-progress");
        pdt_u64(&w, item->key);
        pdt_u64(&w, item->loaded);
        pdt_u64(&w, item->total);
        break;
    case PD_INBOUND_IMAGE_FETCHED:
        pdt_atom(&w, "image-fetched");
        pdt_u64(&w, item->key);
        if (item->ok) {
            pdt_atom(&w, "ok");
            pam_desktop_image_source source;
            memset(&source, 0, sizeof source);
            source.kind = item->source_kind;
            source.bytes.data = item->payload;
            source.bytes.len = item->payload_len;
            source.path.ptr = item->text ? item->text : "";
            source.path.len = item->text_len;
            pdt_put_image_source(&w, &source);
        } else {
            pdt_atom(&w, "err");
            pdt_string(&w, item->text, item->text_len);
        }
        break;
    case PD_INBOUND_MEDIA_PROGRESS:
        pdt_atom(&w, "media-progress");
        pdt_u64(&w, item->node);
        pdt_u64(&w, item->ticket);
        pdt_u64(&w, item->loaded);
        pdt_u64(&w, item->total);
        break;
    case PD_INBOUND_MEDIA_STORED:
        pdt_atom(&w, "media-stored");
        pdt_u64(&w, item->node);
        pdt_u64(&w, item->ticket);
        if (item->ok) {
            pdt_atom(&w, "ok");
            pdt_string(&w, item->text, item->text_len);
            pdt_u64(&w, item->size);
        } else {
            pdt_atom(&w, "err");
            pdt_string(&w, item->text, item->text_len);
        }
        break;
    case PD_INBOUND_TERMINAL:
        pdt_atom(&w, "terminal");
        pdt_u64(&w, item->node);
        break;
    }
    pd_string_push(out, w.text.ptr, w.text.len);
    pdt_writer_free(&w);
}

static bool take_string(pdt_reader *r, char **text, size_t *len) {
    pd_str s;
    if (!pdt_r_string(r, &s)) {
        return false;
    }
    free(*text);
    *text = pd_xstrndup(s.ptr, s.len);
    *len = s.len;
    return true;
}

static bool utf8_string(pdt_reader *r, char **text, size_t *len) {
    if (!take_string(r, text, len)) {
        return false;
    }
    if (!pd_utf8_valid(*text, *len)) {
        snprintf(r->error, sizeof r->error, "string is not UTF-8");
        return false;
    }
    return true;
}

static bool ok_or_err(pdt_reader *r, bool *ok) {
    pd_str atom;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (pd_str_eq_c(atom, "ok")) {
        *ok = true;
    } else if (pd_str_eq_c(atom, "err")) {
        *ok = false;
    } else {
        snprintf(r->error, sizeof r->error, "bad result %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    return true;
}

static bool parse_worker_message(pdt_reader *r, pd_worker_message *m) {
    pd_str kind;
    if (!pdt_r_atom(r, &kind)) {
        return false;
    }
    if (pd_str_eq_c(kind, "commit")) {
        m->kind = PD_MESSAGE_COMMIT;
        return pdt_r_hex(r, &m->payload, &m->payload_len);
    }
    if (pd_str_eq_c(kind, "call")) {
        m->kind = PD_MESSAGE_CALL;
        return pdt_r_u64(r, &m->request) && utf8_string(r, &m->module, &m->module_len) &&
               utf8_string(r, &m->method, &m->method_len) && pdt_r_hex(r, &m->payload, &m->payload_len);
    }
    if (pd_str_eq_c(kind, "call-typed")) {
        m->kind = PD_MESSAGE_CALL_TYPED;
        return pdt_r_u64(r, &m->request) && pdt_r_u16(r, &m->operation) && pdt_r_hex(r, &m->payload, &m->payload_len);
    }
    if (pd_str_eq_c(kind, "error")) {
        m->kind = PD_MESSAGE_ERROR;
        char *text = NULL;
        size_t len = 0;
        if (!utf8_string(r, &text, &len)) {
            free(text);
            return false;
        }
        m->payload = (uint8_t *)text;
        m->payload_len = len;
        return true;
    }
    if (pd_str_eq_c(kind, "ready")) {
        m->kind = PD_MESSAGE_READY;
        return true;
    }
    if (pd_str_eq_c(kind, "idle")) {
        m->kind = PD_MESSAGE_IDLE;
        return true;
    }
    if (pd_str_eq_c(kind, "exited")) {
        m->kind = PD_MESSAGE_EXITED;
        bool some = false;
        if (!pdt_r_none(r, &some)) {
            return false;
        }
        m->has_code = some;
        return !some || pdt_r_i32(r, &m->code);
    }
    snprintf(r->error, sizeof r->error, "bad worker message %.*s", (int)kind.len, kind.ptr);
    return false;
}

static bool parse_image_source(pdt_reader *r, pd_inbound *item) {
    pd_str kind;
    if (!pdt_r_open(r, '{') || !pdt_r_atom(r, &kind)) {
        return false;
    }
    if (pd_str_eq_c(kind, "bytes")) {
        item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_BYTES;
        if (!pdt_r_hex(r, &item->payload, &item->payload_len)) {
            return false;
        }
    } else if (pd_str_eq_c(kind, "file")) {
        item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_FILE;
        if (!take_string(r, &item->text, &item->text_len)) {
            return false;
        }
    } else {
        snprintf(r->error, sizeof r->error, "bad image source %.*s", (int)kind.len, kind.ptr);
        return false;
    }
    return pdt_r_close(r, '}');
}

pd_inbound *pd_trace_parse_inbound(const char *text, size_t len, char *error, size_t capacity) {
    pdt_reader r;
    pd_inbound *item = NULL;
    bool ok = pdt_reader_init(&r, text, len);
    pd_str name = {0};
    ok = ok && pdt_r_atom(&r, &name);
    if (ok) {
        if (pd_str_eq_c(name, "worker")) {
            item = pd_inbound_new(PD_INBOUND_WORKER);
            ok = pdt_r_u64(&r, &item->generation) && parse_worker_message(&r, &item->message);
        } else if (pd_str_eq_c(name, "result")) {
            item = pd_inbound_new(PD_INBOUND_MODULE_RESULT);
            ok = pdt_r_u64(&r, &item->generation) && pdt_r_u64(&r, &item->request) && pdt_r_u8(&r, &item->status) &&
                 pdt_r_hex(&r, &item->payload, &item->payload_len);
        } else if (pd_str_eq_c(name, "reload")) {
            item = pd_inbound_new(PD_INBOUND_RELOAD);
        } else if (pd_str_eq_c(name, "context-menu")) {
            item = pd_inbound_new(PD_INBOUND_CONTEXT_MENU);
            ok = pdt_r_u64(&r, &item->node) && utf8_string(&r, &item->text, &item->text_len);
        } else if (pd_str_eq_c(name, "open-url")) {
            item = pd_inbound_new(PD_INBOUND_OPEN_URL);
            ok = utf8_string(&r, &item->text, &item->text_len);
        } else if (pd_str_eq_c(name, "image-progress")) {
            item = pd_inbound_new(PD_INBOUND_IMAGE_PROGRESS);
            ok = pdt_r_u64(&r, &item->key) && pdt_r_u64(&r, &item->loaded) && pdt_r_u64(&r, &item->total);
        } else if (pd_str_eq_c(name, "image-fetched")) {
            item = pd_inbound_new(PD_INBOUND_IMAGE_FETCHED);
            ok = pdt_r_u64(&r, &item->key) && ok_or_err(&r, &item->ok);
            if (ok) {
                ok = item->ok ? parse_image_source(&r, item) : utf8_string(&r, &item->text, &item->text_len);
            }
        } else if (pd_str_eq_c(name, "media-progress")) {
            item = pd_inbound_new(PD_INBOUND_MEDIA_PROGRESS);
            ok = pdt_r_u64(&r, &item->node) && pdt_r_u64(&r, &item->ticket) && pdt_r_u64(&r, &item->loaded) &&
                 pdt_r_u64(&r, &item->total);
        } else if (pd_str_eq_c(name, "media-stored")) {
            item = pd_inbound_new(PD_INBOUND_MEDIA_STORED);
            ok = pdt_r_u64(&r, &item->node) && pdt_r_u64(&r, &item->ticket) && ok_or_err(&r, &item->ok);
            if (ok) {
                ok = item->ok ? take_string(&r, &item->text, &item->text_len) && pdt_r_u64(&r, &item->size)
                              : utf8_string(&r, &item->text, &item->text_len);
            }
        } else if (pd_str_eq_c(name, "terminal")) {
            item = pd_inbound_new(PD_INBOUND_TERMINAL);
            ok = pdt_r_u64(&r, &item->node);
        } else {
            snprintf(r.error, sizeof r.error, "unknown inbox item %.*s", (int)name.len, name.ptr);
            ok = false;
        }
    }
    if (!ok) {
        if (error) {
            snprintf(error, capacity, "%s", r.error);
        }
        pd_inbound_free(item);
        item = NULL;
    }
    pdt_reader_free(&r);
    return item;
}

pd_inbound *pd_trace_take_inbox(pd_inbound *real) {
    pd_trace_state *s = state();
    if (!s) {
        return real;
    }
    if (!s->script) {
        if (real) {
            write_line(s, "< inbox", 7);
            for (pd_inbound *item = real; item; item = item->next) {
                pd_string line = {0};
                pd_trace_inbound_line(item, &line);
                write_line(s, line.ptr, line.len);
                pd_string_free(&line);
            }
        }
        return real;
    }
    /* A driven runtime drops what its own threads post: the script has it. */
    pd_inbound_list_free(real);
    pd_trace_input *input = next_due(s, PD_TRACE_INPUT_INBOX);
    if (!input) {
        return NULL;
    }
    pd_inbound *head = NULL, **tail = &head;
    pd_string lines = {0};
    pd_string_push(&lines, "< inbox\n", 8);
    for (size_t i = 0; i < input->item_count; i++) {
        char error[256] = "";
        pd_inbound *item = pd_trace_parse_inbound(input->items[i], strlen(input->items[i]), error, sizeof error);
        if (item) {
            pd_trace_inbound_line(item, &lines);
            *tail = item;
            tail = &item->next;
        } else {
            char head_text[300];
            snprintf(head_text, sizeof head_text, "# unreadable inbox item (%s): ", error);
            pd_string_push(&lines, head_text, strlen(head_text));
            pd_string_push(&lines, input->items[i], strlen(input->items[i]));
        }
        pd_string_push(&lines, "\n", 1);
    }
    fwrite(lines.ptr, 1, lines.len, s->out);
    pd_string_free(&lines);
    return head;
}

bool pd_trace_record_to(const char *path, const struct pam_desktop_runtime_config *config) {
    FILE *out = fopen(path, "wb");
    if (!out) {
        fprintf(stderr, "pam-desktop: cannot write the trace %s\n", path);
        return false;
    }
    setvbuf(out, NULL, _IOFBF, 1 << 20); /* BufWriter::with_capacity(1 << 20) */
    pd_trace_header header;
    pd_trace_header_init(&header);
    pd_window_config_free(&header.window);
    header.window = config->window;
    header.window.title = pd_str_dup(config->window.title.ptr ? config->window.title.ptr : "",
                                     config->window.title.len);
    header.platform.len = 0;
    pd_string_push(&header.platform, config->platform, strlen(config->platform));
    header.development = config->development;
#define COPY(field, value)                                                                                         \
    do {                                                                                                           \
        header.field.len = 0;                                                                                      \
        const char *v = (value);                                                                                   \
        if (v) pd_string_push(&header.field, v, strlen(v));                                                        \
    } while (0)
    COPY(app_version, config->app_version);
    COPY(build_number, config->build_number);
    header.has_launch_url = config->launch_url != NULL;
    COPY(launch_url, config->launch_url);
    COPY(assets, config->directories.assets);
#undef COPY
    pd_trace_start_recording(out, true, &header);
    pd_trace_header_free(&header);
    return true;
}

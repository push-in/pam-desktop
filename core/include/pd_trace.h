/* `.pdt` traces of the render core (docs/trace-format.md), the C side of
 * crates/pam-desktop-ui/src/trace/: the value codec (codec.rs), the forms
 * of every backend value and event (types.rs), the tracing and scripted
 * backends (backend.rs), the recording/driving state and the runtime hooks
 * (mod.rs). The runtime calls the hooks; each costs one relaxed atomic load
 * when no trace is active.
 *
 * Values cross this module as the ABI types of pam_desktop_backend.h. An
 * "owned" event or value is one whose strings and lists were allocated by
 * this module (pd_event_free releases them). */
#ifndef PD_TRACE_H
#define PD_TRACE_H

#include <stdio.h>

#include "pam_desktop_backend.h"
#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- writer (codec.rs `Writer`) ---------------------------------------------- */

typedef struct pdt_writer {
    pd_string text;
} pdt_writer;

void pdt_writer_init(pdt_writer *w, const char *head);
void pdt_writer_free(pdt_writer *w);
void pdt_atom(pdt_writer *w, const char *atom);
void pdt_open(pdt_writer *w, char bracket);
void pdt_close(pdt_writer *w, char bracket);
/* Escapes like Rust: invalid UTF-8 and control bytes as \xHH. */
void pdt_string(pdt_writer *w, const char *bytes, size_t len);
static inline void pdt_str(pdt_writer *w, pam_desktop_str s) { pdt_string(w, s.ptr, s.len); }
void pdt_hex(pdt_writer *w, const uint8_t *bytes, size_t len);
void pdt_u64(pdt_writer *w, uint64_t value);
void pdt_i64(pdt_writer *w, int64_t value);
void pdt_bool(pdt_writer *w, bool value);
void pdt_f32(pdt_writer *w, float value);
void pdt_f64(pdt_writer *w, double value);
void pdt_color(pdt_writer *w, pam_desktop_color color);
static inline void pdt_none(pdt_writer *w) { pdt_atom(w, "-"); }

/* ---- reader (codec.rs `Reader`) ---------------------------------------------- */

typedef struct pdt_token {
    uint8_t kind; /* 0 open, 1 close, 2 atom, 3 string */
    char bracket;
    char *text; /* atom or decoded string, NUL terminated (owned) */
    size_t len;
} pdt_token;

typedef struct pdt_reader {
    pdt_token *tokens;
    size_t count, cap, at;
    char error[200];
} pdt_reader;

/* False on an unterminated string or a bad escape (message in `error`). */
bool pdt_reader_init(pdt_reader *r, const char *text, size_t len);
void pdt_reader_free(pdt_reader *r);
bool pdt_r_at_end(const pdt_reader *r);
bool pdt_r_at_close(const pdt_reader *r);
bool pdt_r_peek_none(const pdt_reader *r);
/* The next atom without consuming it, or NULL. */
const char *pdt_r_peek_atom(const pdt_reader *r);
/* Borrowed from the reader. */
bool pdt_r_atom(pdt_reader *r, pd_str *out);
bool pdt_r_string(pdt_reader *r, pd_str *out);
bool pdt_r_open(pdt_reader *r, char bracket);
bool pdt_r_close(pdt_reader *r, char bracket);
/* malloc'd (free()); NULL with *len 0 for `x`. */
bool pdt_r_hex(pdt_reader *r, uint8_t **out, size_t *len);
bool pdt_r_u64(pdt_reader *r, uint64_t *out);
bool pdt_r_u32(pdt_reader *r, uint32_t *out);
bool pdt_r_u16(pdt_reader *r, uint16_t *out);
bool pdt_r_u8(pdt_reader *r, uint8_t *out);
bool pdt_r_i32(pdt_reader *r, int32_t *out);
bool pdt_r_bool(pdt_reader *r, bool *out);
bool pdt_r_f32(pdt_reader *r, float *out);
bool pdt_r_f64(pdt_reader *r, double *out);
bool pdt_r_color(pdt_reader *r, pam_desktop_color *out);
/* `Option<T>`: true and *some = false on `-`. */
bool pdt_r_none(pdt_reader *r, bool *some);

/* ---- owned strings and events ------------------------------------------------ */

pam_desktop_str pd_str_dup(const char *ptr, size_t len);
void pd_str_release(pam_desktop_str *s);
/* Deep copy into an owned event. */
void pd_event_clone(const pam_desktop_backend_event *src, pam_desktop_backend_event *dst);
void pd_event_free(pam_desktop_backend_event *event);

/* ---- values (types.rs) ---------------------------------------------------------- */

void pdt_put_window_config(pdt_writer *w, const pam_desktop_window_config *config);
void pdt_put_window_metrics(pdt_writer *w, const pam_desktop_window_metrics *metrics);
void pdt_put_text_block(pdt_writer *w, const pam_desktop_text_block *block);
void pdt_put_text_metrics(pdt_writer *w, const pam_desktop_text_metrics *metrics);
void pdt_put_image_source(pdt_writer *w, const pam_desktop_image_source *source);
/* The rest of an `< event` line (no braces). */
void pdt_put_event(pdt_writer *w, const pam_desktop_backend_event *event);

/* An owned event (pd_event_free). */
bool pdt_get_event(pdt_reader *r, pam_desktop_backend_event *out);
/* An owned config (pd_window_config_free). */
bool pdt_get_window_config(pdt_reader *r, pam_desktop_window_config *out);
void pd_window_config_free(pam_desktop_window_config *config);
bool pdt_get_window_metrics(pdt_reader *r, pam_desktop_window_metrics *out);
bool pdt_get_text_metrics(pdt_reader *r, pam_desktop_text_metrics *out);
bool pdt_get_window_state(pdt_reader *r, pam_desktop_window_state *out);
bool pdt_get_backdrop_boxes(pdt_reader *r, pam_desktop_backdrop_boxes *out);

/* ---- backends (backend.rs) ------------------------------------------------------ */

/* Forwards every call to `inner` and writes its `>` line (after the call,
 * or before it for the calls that move their arguments, as in Rust). */
typedef struct pd_tracing_backend {
    pam_desktop_backend inner;
} pd_tracing_backend;

pam_desktop_backend pd_tracing_backend_make(pd_tracing_backend *tracing);

/* The backend of a driven runtime: the recorded answers, or a deterministic
 * fake (8 px characters, nothing focused). Never calls completions. */
typedef struct pd_scripted_backend {
    pam_desktop_window_metrics metrics;
    float character_width;
} pd_scripted_backend;

void pd_scripted_backend_init(pd_scripted_backend *scripted);
pam_desktop_backend pd_scripted_backend_make(pd_scripted_backend *scripted);

/* ---- recording and driving (mod.rs) ---------------------------------------------- */

/* What a trace records about the runtime's configuration (`Header`). */
typedef struct pd_trace_header {
    pam_desktop_window_config window; /* owned */
    pd_string platform;
    bool development;
    pd_string app_version;
    pd_string build_number;
    bool has_launch_url;
    pd_string launch_url;
    pd_string assets;
} pd_trace_header;

void pd_trace_header_init(pd_trace_header *header);
void pd_trace_header_free(pd_trace_header *header);
/* Reads the `@` lines (absent ones keep their defaults). */
bool pd_trace_header_parse(pd_trace_header *header, const char *text, size_t len, char *error, size_t capacity);

typedef struct pd_trace_script pd_trace_script;
pd_trace_script *pd_trace_script_parse(const char *text, size_t len, char *error, size_t capacity);
void pd_trace_script_free(pd_trace_script *script);

typedef enum pd_trace_input_kind {
    PD_TRACE_INPUT_PUMP = 0,
    PD_TRACE_INPUT_EVENT,
    PD_TRACE_INPUT_INBOX,
    PD_TRACE_INPUT_CAPTURE
} pd_trace_input_kind;

/* Starts recording on this (UI) thread; `out` is flushed and closed by
 * pd_trace_finish when `owns` is set. */
void pd_trace_start_recording(FILE *out, bool owns, const pd_trace_header *header);
/* Starts driving `script` (taken). */
void pd_trace_start_driving(FILE *out, bool owns, const pd_trace_header *header, pd_trace_script *script);
void pd_trace_finish(void);
struct pam_desktop_runtime_config;
/* `Header::of(config)` and start_recording into a new file at `path`
 * (buffered, closed by pd_trace_finish): what PAM_DESKTOP_TRACE does in a
 * backend's run. False, with a message on stderr, when the file cannot be
 * created. */
bool pd_trace_record_to(const char *path, const struct pam_desktop_runtime_config *config);

bool pd_trace_active(void);
bool pd_trace_driving(void);
/* Driving: pops the next top-level input. False when the script is done. */
bool pd_trace_next_input(pd_trace_input_kind *kind, uint64_t *time, bool *events_only);
void pd_trace_set_clock(uint64_t now);
void pd_trace_write_line(const char *line);
void pd_trace_comment(const char *text);
void pd_trace_capture_marker(void);
/* Writes an output line (`> …`). */
void pd_trace_output(const char *line, size_t len);

/* Runtime hooks. `started_us` is the runtime's start on the monotonic
 * clock, in microseconds (pd_monotonic_us). */
uint64_t pd_trace_now_ms(uint64_t started_us);
void pd_trace_drain_started(uint64_t started_us, bool events_only);
/* A framed host→worker message (`u32 length · u8 type · payload`). */
void pd_trace_worker_message(const uint8_t *message, size_t len);
/* The answer recorded for `method`, as a reader over it, or false. */
bool pd_trace_recorded_answer(const char *method, pdt_reader *out);

/* The monotonic clock. */
uint64_t pd_monotonic_ms(void);
uint64_t pd_monotonic_us(void);

#ifdef __cplusplus
}
#endif

#endif

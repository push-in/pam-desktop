/* A backend that records every call the scene makes as one text line, in
 * the format the Rust recorder (tests/parity/recorder) writes for the same
 * calls: floats as the hex of their bits, strings as `s` + hex bytes. */
#ifndef PD_TEST_TRACE_H
#define PD_TEST_TRACE_H

#include "pam_desktop_backend.h"
#include "pd_base.h"

typedef struct pd_trace {
    pd_string lines;
    /* Plain text of the last `set_text` per node, for the unit tests. */
    uint64_t *text_ids;
    pd_string *texts;
    int *text_aligns;
    size_t text_count, text_cap;
} pd_trace;

void pd_trace_init(pd_trace *trace);
void pd_trace_free(pd_trace *trace);
pam_desktop_backend pd_trace_backend(pd_trace *trace);

/* Number of lines starting with `prefix`. */
size_t pd_trace_count(const pd_trace *trace, const char *prefix);
/* The last line starting with `prefix` (without the newline), or NULL. Static buffer. */
const char *pd_trace_last(const pd_trace *trace, const char *prefix);
/* Index of the first line equal to `line`, or -1. */
long pd_trace_position(const pd_trace *trace, const char *line);
/* Plain text last pushed for `id`; NULL when none. */
const char *pd_trace_text(const pd_trace *trace, uint64_t id);
/* Alignment of the last text pushed for `id`; -1 when none. */
int pd_trace_text_align(const pd_trace *trace, uint64_t id);
void pd_trace_clear(pd_trace *trace);

/* Serialization helpers shared with the parity driver. */
void pd_trace_f32(pd_string *out, float value);
void pd_trace_str(pd_string *out, const char *bytes, size_t len);
void pd_trace_u64(pd_string *out, uint64_t value);
void pd_trace_color(pd_string *out, pam_desktop_color color);
void pd_trace_shadow(pd_string *out, const pam_desktop_shadow *shadow);
void pd_trace_gradient(pd_string *out, const pam_desktop_gradient *gradient);
void pd_trace_text_block(pd_string *out, const pam_desktop_text_block *block);
void pd_trace_decoration(pd_string *out, const pam_desktop_decoration *decoration);
void pd_trace_accessibility(pd_string *out, const pam_desktop_accessibility *accessibility);

#endif

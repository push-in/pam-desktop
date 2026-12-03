/* The trace hooks of the runtime's queues (trace/mod.rs `pop_event`,
 * `events_pending`, `take_inbox`), and the `.pdt` lines of inbox items. */
#ifndef PD_TRACE_HOOKS_H
#define PD_TRACE_HOOKS_H

#include "pd_runtime.h"
#include "pd_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Recording: writes `< event …` for an event the queue returned. */
void pd_trace_record_event(const pam_desktop_backend_event *event);
/* Driving: the next scripted event of this drain, if available (owned;
 * the line is written). False when none is due. */
bool pd_trace_script_event(pam_desktop_backend_event *out);
/* `EventQueue::is_empty` of a traced runtime (`real`: events queued). */
bool pd_trace_events_pending(bool real);
/* `Inbox::take`: records the batch, or (driving) frees `real` and returns
 * the scripted batch. */
pd_inbound *pd_trace_take_inbox(pd_inbound *real);

/* One inbox item as a line (`< …`), appended to `out`. */
void pd_trace_inbound_line(const pd_inbound *item, pd_string *out);
/* Parses an inbox item line (without `< `). NULL with `error` set. */
pd_inbound *pd_trace_parse_inbound(const char *text, size_t len, char *error, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif

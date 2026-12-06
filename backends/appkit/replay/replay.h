/* AppKit copy: from pam-desktop-s9-win32 backends/win32/replay/replay.h (stage 9, commit 5907ac0),
   unchanged. The lead keeps one copy at merge time. */
/* The Win32 C replay of `.pdt` traces (docs/trace-format.md). */
#ifndef PW32_REPLAY_H
#define PW32_REPLAY_H

#include "pdt.h"

typedef enum { STEP_APPLIED, STEP_SKIPPED, STEP_CAPTURE, STEP_ERROR } Step;

/* One trace line into the backend; `*error` malloc'ed on STEP_ERROR. */
Step apply(const pam_desktop_backend_vtable *v, void *b, const char *line, char **error);

/* replay/core_events.c: the event queue keeps the decoded image keys and
   writes every event as an `< event` line to `log` (NULL: nowhere). */
struct pam_desktop_event_queue {
    uint64_t *decoded;
    size_t decoded_len, decoded_cap;
    FILE *log;
    size_t count;
};
bool replay_decoded(const pam_desktop_event_queue *queue, uint64_t key);

#endif

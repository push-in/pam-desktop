/*
 * pam_desktop_win32.h: entry points of the Win32 backend of PAM Desktop
 * (Windows 10 1809+ and 11), the C port of crates/pam-desktop-win32.
 */
#ifndef PAM_DESKTOP_WIN32_H
#define PAM_DESKTOP_WIN32_H

#include "pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `run(application_id, config)`: runs a PAM Desktop application until its
 * window closes. Consumes `config`. Returns the process exit code. */
int pam_desktop_win32_run(const char *application_id, pam_desktop_runtime_config *config);

/* Replays the backend calls (`>` lines) of a `.pdt` trace into a fresh
 * backend up to its `< capture` marker (docs/trace-format.md), waits
 * `settle_ms` on the message loop and writes the main window's content to
 * `capture_png` (NULL: no capture). With `input_script` (NULL: none), then
 * plays its synthetic input lines into the window and appends every event
 * the backend reports, as `< event …` lines, to `events_out` (NULL: stdout).
 * Returns a process exit code. */
int pam_desktop_win32_replay(const char *application_id, const char *trace, const char *capture_png,
                             unsigned settle_ms, const char *input_script, const char *events_out);

#ifdef __cplusplus
}
#endif

#endif

/* pam_desktop_appkit.h: entry points of the AppKit backend of PAM Desktop
 * (stage 8 of docs/rustless-plan.md), a C/Objective-C port of
 * crates/pam-desktop-appkit. */
#ifndef PAM_DESKTOP_APPKIT_H
#define PAM_DESKTOP_APPKIT_H

#include "../../../include/pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `run(application_id, config)`: runs a PAM Desktop application on AppKit
 * until the core quits; the process exit code. The identity of a macOS
 * application is its bundle's: `application_id` is not used. */
int pam_desktop_appkit_run(const char *application_id, pam_desktop_runtime_config *config);

/* The backend's vtable; `pam_desktop_appkit_new` makes the `self` it takes
 * (main thread, after NSApplication exists) and `pam_desktop_appkit_free`
 * releases it. */
extern const pam_desktop_backend_vtable PAM_DESKTOP_APPKIT_VTABLE;
void *pam_desktop_appkit_new(void);
void pam_desktop_appkit_free(void *backend);

/* Replays the backend calls (`>` lines) of a `.pdt` trace into a fresh
 * backend, captures the main window to `capture_png`, plays an optional
 * input script (PAM_DESKTOP_CAPTURE_INPUT syntax) and writes every event to
 * `events_out` (NULL: nowhere). 0 on success. */
int pam_desktop_appkit_replay(const char *trace, const char *capture_png, unsigned settle_ms,
                              const char *input_script, const char *events_out);

#ifdef __cplusplus
}
#endif

#endif

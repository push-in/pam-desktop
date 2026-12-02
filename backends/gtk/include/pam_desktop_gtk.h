/* GTK 4 backend of PAM Desktop (Linux): the C port of crates/pam-desktop-gtk. */
#ifndef PAM_DESKTOP_GTK_H
#define PAM_DESKTOP_GTK_H

#include "pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _GtkApplication GtkApplication;
typedef struct PgtkBackend PgtkBackend;

/* `GtkBackend::new(application, events)`. */
PgtkBackend *pam_desktop_gtk_backend_new(GtkApplication *application, pam_desktop_event_queue *events);
void pam_desktop_gtk_backend_free(PgtkBackend *backend);
/* The vtable view of a backend (`&mut dyn Backend`). */
pam_desktop_backend pam_desktop_gtk_backend(PgtkBackend *backend);
extern const pam_desktop_backend_vtable PAM_DESKTOP_GTK_VTABLE;

/* Trace harness (docs/trace-format.md): renders a window's content to a PNG
   file (`GtkBackend::capture_window`); false with a message (g_free). */
bool pam_desktop_gtk_capture_window(PgtkBackend *backend, pam_desktop_window_id window, const char *path,
                                    char **error);

/* `pam_desktop_gtk::run`: runs an application on GTK until its window
   closes; the process exit status (0 success, 1 failure). Takes `config`. */
int pam_desktop_gtk_run(const char *application_id, pam_desktop_runtime_config *config);

#ifdef __cplusplus
}
#endif

#endif

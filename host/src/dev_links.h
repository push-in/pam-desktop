/* Development URL handlers on Linux (port of dev_links.rs): while
 * `pam-desktop dev` runs, the app's URL schemes open this project, and the
 * previous handlers come back when it ends. */
#ifndef PAM_HOST_DEV_LINKS_H
#define PAM_HOST_DEV_LINKS_H

#include <stddef.h>

typedef struct pam_registration pam_registration;

char *pam_registration_install(const char *application_id, const char *project, char *const *schemes, size_t count,
                               pam_registration **registration);
/* Restores the previous handlers and removes the desktop file (Drop). */
void pam_registration_drop(pam_registration *registration);

/* For tests. */
char *pam_dev_set_default(const char *contents, const char *mime, const char *handler);
char *pam_dev_desktop_exec_arg(const char *value);

#endif

/* Where an application keeps its files (port of paths.rs). */
#ifndef PAM_HOST_PATHS_H
#define PAM_HOST_PATHS_H

#include <stdbool.h>

typedef struct pam_app_paths {
    char *data, *cache, *state;
} pam_app_paths;

pam_app_paths pam_app_paths_for_application(const char *id);
pam_app_paths pam_app_paths_for_development(const char *project);
/* PAM_DESKTOP_DATA_DIR / _CACHE_DIR / _STATE_DIR when absolute. */
void pam_app_paths_with_overrides(pam_app_paths *paths);
/* 0 or the errno of the first directory that cannot be created. */
int pam_app_paths_create(const pam_app_paths *paths);
void pam_app_paths_free(pam_app_paths *paths);
bool pam_valid_application_id(const char *id);

#endif

/* The host's commands: what `main` of pam-desktop dispatches (port of
 * main.rs without the tooling commands that stage 4 moves to PHP). */
#ifndef PAM_HOST_HOST_H
#define PAM_HOST_HOST_H

#include <stdbool.h>
#include <stddef.h>

#include "backend_assumed.h"
#include "manifest.h"

#define PAM_DESKTOP_VERSION "2.4.0"

/* `pam-desktop [command] ...`: the process exit code. */
int pam_host_main(int argc, char **argv);
/* php_command(): the program and its leading arguments (NULL-terminated). */
char *pam_php_command(char ***arguments);
char *pam_worker_bootstrap(const char *project);
/* opcache_file_cache: NULL or the three settings. */
char **pam_opcache_file_cache(const char *directory);
/* modules::host_modules. */
pam_named_module *pam_host_modules(const char *data, const char *cache, const char *application_id,
                                   pam_http_client *client, bool development, const pam_manifest *manifest,
                                   size_t *count);

#endif

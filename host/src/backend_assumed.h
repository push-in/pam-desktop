/* What the host hands the render core and the platform backend.
 *
 * ASSUMED INTERFACE. Stage 3 owns `pam_desktop_backend.h` and the core owns
 * `RuntimeConfig` (crates/pam-desktop-ui/src/runtime.rs) and `WindowConfig`
 * (crates/pam-desktop-ui/src/backend.rs). The shapes below follow the Rust
 * ones field for field; `main.c` fills them and calls `pam_backend_run`,
 * which the lead binds to the backend entry points at merge time. */
#ifndef PAM_HOST_BACKEND_ASSUMED_H
#define PAM_HOST_BACKEND_ASSUMED_H

#include <stdbool.h>
#include <stddef.h>

#include "module_assumed.h"
#include "pam_http.h"

typedef struct pam_window_config {
    char *title;
    float width, height;
    bool has_min_size;
    float min_width, min_height;
    bool resizable, decorated, remember;
} pam_window_config;

typedef struct pam_env_pair {
    char *name, *value;
} pam_env_pair;

typedef struct pam_named_module {
    char *name;
    pam_module *module;
} pam_named_module;

typedef struct pam_runtime_config {
    /* WorkerCommand */
    char *program;
    char **arguments;
    size_t argument_count;
    char *entry;
    char *working_directory;
    pam_env_pair *environment;
    size_t environment_count;
    pam_window_config window;
    const char *platform; /* "linux", "macos", "windows" */
    bool development;
    char **watch;
    size_t watch_count;
    /* Directories */
    char *data_directory, *cache_directory, *state_directory, *assets_directory;
    char *app_version, *build_number;
    char *launch_url; /* NULL when none */
    bool single_instance;
    pam_named_module *modules;
    size_t module_count;
    pam_http_client *http_client;
    char *script; /* PAM_DESKTOP_SCRIPT, NULL when unset */
} pam_runtime_config;

/* Runs the application; returns the process exit code. Provided by the
 * backend (stage 3); `main.c` links against it. */
int pam_backend_run(const char *application_id, pam_runtime_config *config);
/* `pam_desktop_ui::driver::failed()`: a test script failed. */
bool pam_driver_failed(void);

#endif

/* The real `pam_backend_run` of the pam-desktop executable: hands the
 * host's RuntimeConfig (src/backend_assumed.h, filled by host.c as
 * crates/pam-desktop-host/src/main.rs does) to the C render core and runs the
 * platform backend, as main.rs calls pam_desktop_{gtk,appkit,win32}::run.
 *
 * The host modules (websocket, secure-storage, sqlite, updates) go to the
 * core through core_adapter.c, then the ssh module (adapters/ssh), in the
 * order of crates/pam-desktop-host/src/modules/mod.rs. Built with
 * -DPAM_HOST_WITH_CORE. */
#include <stdlib.h>
#include <string.h>

#include "pd_driver.h"
#include "pd_runtime.h"
#include "pd_trace.h"

#include "core_adapter.h"
#include "host.h"
#ifdef PAM_DESKTOP_WITH_SSH
#include "ssh_core_adapter.h"
#endif

#if defined(__APPLE__)
#include "pam_desktop_appkit.h"
#define BACKEND_RUN pam_desktop_appkit_run
#elif defined(_WIN32)
#include "pam_desktop_win32.h"
#define BACKEND_RUN pam_desktop_win32_run
#else
#include "pam_desktop_gtk.h"
#define BACKEND_RUN pam_desktop_gtk_run
#endif

/* Moves *slot into the result and clears it (the host does not free its
 * config after the run; nothing is freed twice). */
static char *take(char **slot) {
    char *value = *slot;
    *slot = NULL;
    return value;
}

static void move_worker(pam_runtime_config *from, pd_worker_command *to) {
    pd_worker_command_init(to, from->program ? from->program : "", from->entry ? from->entry : "");
    for (size_t i = 0; i < from->argument_count; i++) {
        pd_worker_command_add_argument(to, from->arguments[i]);
    }
    for (size_t i = 0; i < from->environment_count; i++) {
        pd_worker_command_set_env(to, from->environment[i].name, from->environment[i].value);
    }
    free(to->working_directory);
    to->working_directory = take(&from->working_directory);
}

static void move_window(const pam_window_config *from, pam_desktop_window_config *to) {
    if (from->title) {
        pd_str_release(&to->title);
        to->title = pd_str_dup(from->title, strlen(from->title));
    }
    to->size.width = from->width;
    to->size.height = from->height;
    to->has_min_size = from->has_min_size;
    to->min_size.width = from->min_width;
    to->min_size.height = from->min_height;
    to->resizable = from->resizable;
    to->decorated = from->decorated;
    to->has_parent = false;
    to->modal = false;
    to->remember = from->remember;
}

static void move_modules(pam_runtime_config *from, pam_desktop_runtime_config *to) {
    char **names = NULL;
    pd_host_module **modules = NULL;
    size_t count = from->module_count;
    pam_core_modules(from->modules, count, &names, &modules);
    from->modules = NULL;
    from->module_count = 0;
#ifdef PAM_DESKTOP_WITH_SSH
    pd_host_module *ssh = pam_ssh_core_module(NULL); /* the core's process-wide terminal hub */
    if (ssh) {
        names = realloc(names, (count + 1) * sizeof *names);
        modules = realloc(modules, (count + 1) * sizeof *modules);
        if (!names || !modules) abort();
        names[count] = strdup("ssh");
        modules[count] = ssh;
        count++;
    }
#endif
    to->module_names = names;
    to->modules = modules;
    to->module_count = count;
}

/* PHP starts before the toolkit (pd_worker_prestart) on Linux, where the
   window and PHP come up side by side and the first content is earlier.
   On macOS the two contend at launch: on the arm64 runner the host and
   PHP spent about 25% more CPU with it on the counter example and the
   content came no sooner; on the Intel runner the window came about 80 ms
   sooner but PHP spent 20-30 ms more CPU on the small examples (40 ABBA
   pairs), in the background band too. There it is opt-in
   (PAM_DESKTOP_PRESTART=1). */
static bool prestart_wanted(void)
{
#ifdef __APPLE__
    const char *wanted = getenv("PAM_DESKTOP_PRESTART");
    return wanted && !strcmp(wanted, "1");
#else
    return true;
#endif
}

int pam_backend_run(const char *application_id, pam_runtime_config *from) {
    pam_desktop_runtime_config *config = pd_runtime_config_new();
    pd_worker_command_free(&config->worker);
    move_worker(from, &config->worker);
    move_window(&from->window, &config->window);
    config->platform = from->platform;
    config->development = from->development;
    config->watch = from->watch;
    config->watch_count = from->watch_count;
    from->watch = NULL;
    from->watch_count = 0;
    free(config->directories.data);
    free(config->directories.cache);
    free(config->directories.state);
    free(config->directories.assets);
    config->directories.data = take(&from->data_directory);
    config->directories.cache = take(&from->cache_directory);
    config->directories.state = take(&from->state_directory);
    config->directories.assets = take(&from->assets_directory);
    free(config->app_version);
    free(config->build_number);
    free(config->launch_url);
    free(config->script);
    config->app_version = take(&from->app_version);
    config->build_number = take(&from->build_number);
    config->launch_url = take(&from->launch_url);
    config->single_instance = from->single_instance;
    config->script = take(&from->script);
    move_modules(from, config);
    config->http.client = from->http_client;
    config->http.body_read = pam_http_body_read;
    config->http.response_free = pam_http_response_free;
    if (prestart_wanted())
        pd_worker_prestart(config);
    int status = BACKEND_RUN(application_id, config);
    pd_worker_prestart_discard();
    /* The window closed because PHP never ran the application: an error,
     * as when the worker cannot be spawned at all. */
    if (status == 0 && pd_runtime_worker_failed())
        status = 1;
    return status;
}

bool pam_driver_failed(void) { return pd_driver_failed(); }

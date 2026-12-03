/* pam-desktop: the native host. Until the render core and the platform
 * backends are C (stages 3 and 5), `pam_backend_run` is a weak stand-in so
 * every other command works and links. */
#include <signal.h>
#include <stdio.h>

#include "console.h"
#include "host.h"

__attribute__((weak)) int pam_backend_run(const char *application_id, pam_runtime_config *config) {
    (void)config;
    fprintf(stderr, "pam-desktop: %s: no platform backend is linked into this host yet\n", application_id);
    return 70;
}

__attribute__((weak)) bool pam_driver_failed(void) { return false; }

int main(int argc, char **argv) {
    pam_console_attach();
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN); /* as the Rust runtime does before main */
#endif
    return pam_host_main(argc, argv);
}

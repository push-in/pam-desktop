/* The platform backend's entry points while none is linked in. This file is
 * its own archive member: an object that defines them (the GTK, AppKit or
 * Win32 backend) comes before the library on the link line and this one is
 * then never pulled in. (A weak symbol would do on ELF; PE/COFF linkers do
 * not resolve weak definitions across objects reliably.) */
#include <stdio.h>

#include "backend_assumed.h"

int pam_backend_run(const char *application_id, pam_runtime_config *config) {
    (void)config;
    fprintf(stderr, "pam-desktop: %s: no platform backend is linked into this host yet\n", application_id);
    return 70;
}

bool pam_driver_failed(void) { return false; }

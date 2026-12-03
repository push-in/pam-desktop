/* The ssh module (stage 7b, host/modules/ssh) as the C render core takes it:
 * a `pd_host_module` to register under the name "ssh" (host_modules() in
 * crates/pam-desktop-host/src/modules/mod.rs, feature "ssh"). */
#ifndef PAM_SSH_CORE_ADAPTER_H
#define PAM_SSH_CORE_ADAPTER_H

#include <stddef.h>

#include "core_assumed.h"

typedef struct pam_terminal_hub pam_terminal_hub;

/* Ssh::new() (hub NULL: the process hub) / Ssh::with_hub(hub). NULL when
 * out of memory. Freeing the result drops the module. */
pd_host_module *pam_ssh_core_module(pam_terminal_hub *hub);

/* Tests: the module's own counters (pam_ssh_module_stats). */
typedef struct pam_ssh_core_stats {
    size_t threads, active, sessions, shells, transfers, forwards;
} pam_ssh_core_stats;
void pam_ssh_core_module_stats(pd_host_module *module, pam_ssh_core_stats *stats);

#endif

/* The `ssh` module of the pam-desktop host: SSH sessions, remote commands,
 * SFTP, local port forwarding and interactive shells, on libssh2 with mbedTLS
 * (and Monocypher for Ed25519/X25519). See docs/ssh.md for the protocol.
 *
 * Registered under the name "ssh" by the host's module list (Rust:
 * host_modules in crates/pam-desktop-host/src/modules/mod.rs). */
#ifndef PAM_SSH_H
#define PAM_SSH_H

#include <stddef.h>

#include "pam_module_assumed.h"
#include "pam_terminal_hub_assumed.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ssh::new() (hub NULL: the process hub) / Ssh::with_hub(hub). The hub must
 * outlive the module and its sessions. */
pam_module pam_ssh_module_new(pam_terminal_hub *hub);

/* Introspection for tests (Rust tests read these fields directly). */
typedef struct pam_ssh_stats {
    size_t threads;   /* session threads alive (Rust: runtime.is_running()) */
    size_t active;    /* sessions connecting or open */
    size_t sessions;  /* slots in the session map */
    size_t shells, transfers, forwards;
} pam_ssh_stats;
void pam_ssh_module_stats(void *self, pam_ssh_stats *stats);

#ifdef __cplusplus
}
#endif
#endif

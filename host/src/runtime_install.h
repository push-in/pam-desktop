/* Installing the PAM runtime when no PHP is found (port of
 * runtime_install.rs): a signed release manifest, pinned signing identity,
 * explicit consent, a verified archive and an atomic symlink. */
#ifndef PAM_HOST_RUNTIME_INSTALL_H
#define PAM_HOST_RUNTIME_INSTALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pam_http.h"
#include "util.h"

typedef struct pam_target {
    const char *name;
    uint64_t platform_code, architecture_code;
} pam_target;

typedef struct pam_authorization {
    char sha256[65];
    uint64_t bytes;
} pam_authorization;

extern const char *const pam_signing_identities[];
extern const size_t pam_signing_identity_count;

/* Removes --yes/-y (recording them); returns the new count. */
size_t pam_take_assume_yes(char **arguments, size_t count);
/* 0 given, 1 ask, 2 refused. */
int pam_agreement(bool assume_yes, const char *environment, bool interactive);
bool pam_affirmative(const char *answer, size_t length);
char *pam_consent(const char *description);
bool pam_valid_release(const char *value);
bool pam_target_current(pam_target *target);
/* `now` < 0: no freshness check. */
char *pam_authorize_manifest(const uint8_t *source, size_t length, const char *const *pinned, size_t pinned_count,
                             const char *release, pam_target target, int64_t now, pam_authorization *authorization);
/* check_identity: `bin/pam-run --version` of an unpacked release says
 * "pam <release without v>" (exposed for the fixture recorder). */
char *pam_check_identity(const char *directory, const char *release);
char *pam_verify_pam_archive(const char *archive, const pam_authorization *authorization);
/* NULL and the path of the `pam` link, or the message. */
char *pam_install_pam(const char *link, char **installed);
/* windows_php::get: GET over HTTPS (3 redirects) into memory or a file. */
char *pam_download(pam_http_client *client, const char *url, uint64_t limit, const char *file, pam_buf *memory);
/* The same with the agent's https rule and timeouts given (fixtures). */
typedef struct pam_download_options {
    bool https_only;
    uint64_t connect_timeout_ms, stall_timeout_ms;
} pam_download_options;
char *pam_download_with(pam_http_client *client, const char *url, uint64_t limit, const char *file, pam_buf *memory,
                        const pam_download_options *options);

#endif

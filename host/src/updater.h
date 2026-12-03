/* Signed updates: the release feed, the running updater and the private
 * `apply-update` helper (port of updater.rs; `update-key` and
 * `publish-update` move with the tooling to PHP in stage 4). */
#ifndef PAM_HOST_UPDATER_H
#define PAM_HOST_UPDATER_H

#include <stdbool.h>
#include <stdint.h>

#include "bundle.h"
#include "json_struct.h"
#include "manifest.h"
#include "pam_http.h"

#define PAM_FEED_VERSION 1

typedef struct pam_artifact {
    uint8_t platform; /* 1 linux, 2 windows, 3 macos */
    char *architecture;
    uint8_t kind; /* 1 portable archive, 2 native installer */
    char *url;
    uint64_t bytes;
    char *sha256;
} pam_artifact;

typedef struct pam_release {
    uint16_t schema_version;
    char *application_id, *channel, *version, *published_at;
    char *notes_url; /* NULL when absent */
    pam_artifact *artifacts;
    size_t artifact_count;
    bool has_expiry;
    uint64_t expires_at_unix;
} pam_release;

typedef struct pam_signed_release {
    pam_release release;
    char *signature;
} pam_signed_release;

extern const pjs_struct pam_release_shape, pam_signed_release_shape, pam_transaction_shape;

/* serde_json::from_slice::<SignedRelease>: NULL, or serde_json's message. */
char *pam_signed_release_parse(const uint8_t *bytes, size_t length, pam_signed_release *feed);
char *pam_release_parse(const uint8_t *bytes, size_t length, pam_release *release);
void pam_signed_release_free(pam_signed_release *feed);
void pam_release_free(pam_release *release);
/* serde_json::to_vec: the signed payload, fields in declaration order. */
void pam_release_serialize(const pam_release *release, pam_buf *output);
void pam_signed_release_serialize(const pam_signed_release *feed, pam_buf *output);
char *pam_release_validate(const pam_release *release);
char *pam_verify_signed_feed(const pam_signed_release *feed, const char *public_key);
/* compare_versions: -1, 0 or 1. */
int pam_compare_versions(const char *left, const char *right);

typedef enum pam_update_status {
    PAM_UPDATE_DISABLED,
    PAM_UPDATE_IDLE,
    PAM_UPDATE_CHECKING,
    PAM_UPDATE_AVAILABLE,
    PAM_UPDATE_DOWNLOADING,
    PAM_UPDATE_READY,
    PAM_UPDATE_APPLYING,
    PAM_UPDATE_UP_TO_DATE,
    PAM_UPDATE_FAILED,
} pam_update_status;

const char *pam_update_status_keyword(pam_update_status status);

typedef struct pam_snapshot {
    pam_update_status status;
    char *current_version;
    char *available_version; /* NULL when none */
    uint64_t downloaded_bytes, total_bytes;
    char *notes_url, *error; /* NULL when none */
} pam_snapshot;

void pam_snapshot_free(pam_snapshot *snapshot);

typedef struct pam_updater pam_updater;
typedef void (*pam_snapshot_listener)(void *context, const pam_snapshot *snapshot);

/* Takes ownership of `config` and `installed` (either may be NULL). */
pam_updater *pam_updater_new(const char *application_id, const char *current_version, pam_update_config *config,
                             pam_installed *installed, pam_http_client *client, pam_snapshot_listener listener,
                             void *listener_context);
void pam_updater_free(pam_updater *updater);
/* -1 when updates are disabled. */
int pam_updater_policy(pam_updater *updater);
pam_snapshot pam_updater_snapshot(pam_updater *updater);
/* NULL and `*snapshot`, or the message (the snapshot then failed). */
char *pam_updater_check(pam_updater *updater, pam_snapshot *snapshot);
char *pam_updater_download(pam_updater *updater, pam_snapshot *snapshot);
char *pam_updater_install(pam_updater *updater, pam_snapshot *snapshot);
bool pam_updater_run_policy(pam_updater *updater);

/* The private `apply-update` command: NULL, or the message. */
typedef struct pam_apply_options {
    uint32_t parent_pid;
    char *bundle, *archive, *sha256, *launcher;
} pam_apply_options;
char *pam_apply_options_parse(char *const *arguments, size_t count, pam_apply_options *options);
char *pam_apply(pam_apply_options *options);
void pam_apply_options_free(pam_apply_options *options);

/* For tests: the freshness check with an explicit clock and watermark. */
char *pam_check_feed_freshness(const pam_release *release, uint64_t now, const char *watermark);

#endif

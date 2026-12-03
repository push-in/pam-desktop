/* `pam-desktop.json`, the application manifest (port of manifest.rs: what
 * the host reads to run an application, and the validators the updater and
 * bundles share; `Manifest::application`, used only by the packager, moves
 * with the packager to PHP in stage 4). */
#ifndef PAM_HOST_MANIFEST_H
#define PAM_HOST_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>

#include "backend_assumed.h"
#include "json.h"
#include "util.h"

#define PAM_MANIFEST_FILE "pam-desktop.json"
#define PAM_DEFAULT_ENTRY "index.php"
#define PAM_DEFAULT_VERSION "0.0.0"

typedef enum pam_update_policy { PAM_POLICY_MANUAL, PAM_POLICY_NOTIFY, PAM_POLICY_AUTOMATIC } pam_update_policy;

typedef struct pam_update_config {
    char *endpoint;
    char *public_key;
    char *channel;
    pam_update_policy policy;
} pam_update_config;

typedef struct pam_manifest {
    pj_document document; /* root NULL or an object */
    char *folder;
} pam_manifest;

/* Manifest::load: anything unreadable is an empty manifest. */
void pam_manifest_load(pam_manifest *manifest, const char *project);
/* Manifest::read: NULL, or the error message. `manifest` is set either way
 * (empty on error) and is released with pam_manifest_free. */
char *pam_manifest_read(pam_manifest *manifest, const char *project);
void pam_manifest_free(pam_manifest *manifest);

/* The last member named `key` (serde_json::Map keeps the last). */
const pj_value *pam_manifest_get(const pam_manifest *manifest, const char *key);
/* A string or number field; NULL when absent (malloc'd). */
char *pam_manifest_text(const pam_manifest *manifest, const char *key);
char *pam_manifest_application_id(const pam_manifest *manifest);
char *pam_manifest_entry(const pam_manifest *manifest);
/* urlSchemes: NULL and the list (NULL-terminated, possibly empty), or the error. */
char *pam_manifest_url_schemes(const pam_manifest *manifest, char ***schemes);
bool pam_manifest_single_instance(const pam_manifest *manifest, bool development);
pam_window_config pam_manifest_window(const pam_manifest *manifest);
/* updates: NULL with `*config` NULL (none) or set, or the error. */
char *pam_manifest_updates(const pam_manifest *manifest, pam_update_config **config);
void pam_update_config_free(pam_update_config *config);
/* pam_string_list_free is in util.h. */

/* The shared validators: NULL when valid, else the message. */
char *pam_validate_identifier(const char *identifier);
char *pam_validate_version(const char *version);
char *pam_validate_text(const char *value, const char *label, size_t maximum_bytes, bool allow_empty);
char *pam_validate_project_path(const char *value, size_t length, const char *label);
char *pam_validate_lower_hex(const char *value, size_t length, const char *label);
char *pam_validate_channel(const char *value, const char *label);
char *pam_validate_update_url(const char *value, const char *label);
/* Debug builds of the Rust host also take http:// on loopback (tests). */
extern bool pam_update_allow_loopback_http;

/* pam_desktop_ui::modules::http::parse_url. */
typedef struct pam_url {
    char *scheme, *host;
    bool has_port;
    unsigned port;
    bool credentials, ipv6;
} pam_url;
bool pam_parse_url(const char *url, pam_url *parsed);
bool pam_url_is_loopback(const pam_url *url);
void pam_url_free(pam_url *url);

/* Rust's char::is_control and char::is_whitespace on one code point. */
bool pam_char_is_control(uint32_t c);
bool pam_char_is_whitespace(uint32_t c);
/* Decodes the code point at `*at` of valid UTF-8 and advances. */
uint32_t pam_utf8_next(const char *text, size_t *at);

#endif

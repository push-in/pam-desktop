/* PAM Desktop host: PHP on Windows, where PAM has no release (port of
 * windows_php.rs). The official build of windows.php.net (PHP 8.5, non
 * thread safe, x64) is downloaded once into
 * %LOCALAPPDATA%\PAM Desktop\php\<version>, checked against the SHA-256
 * windows.php.net publishes and the one PAM Desktop pins, given a php.ini
 * of its own, and trusted roots for its curl and OpenSSL. The parsing and
 * the checks build and are tested everywhere; installing, starting PHP to
 * check it and reading the system store are Windows only. */
#ifndef PAM_HOST_WINDOWS_PHP_H
#define PAM_HOST_WINDOWS_PHP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAM_PHP_BRANCH "8.5"
#define PAM_PHP_DEFAULT_EXTENSION_COUNT 11
extern const char *const pam_php_default_extensions[PAM_PHP_DEFAULT_EXTENSION_COUNT];

typedef struct pam_php_pinned {
    const char *version, *file, *sha256;
} pam_php_pinned;
/* Archives this host knows, newest first. */
extern const pam_php_pinned pam_php_pinned_archives[];
extern const size_t pam_php_pinned_count;

typedef struct pam_php_release {
    char *version, *file, *sha256;
} pam_php_release;

typedef struct pam_php_source {
    pam_php_release release;
    char *url;
    bool pinned;
} pam_php_source;

void pam_php_release_free(pam_php_release *release);
void pam_php_source_free(pam_php_source *source);

/* parse_releases: the newest non thread safe x64 build of `branch` in
 * releases.json; NULL or the error. */
char *pam_php_parse_releases(const uint8_t *json, size_t length, const char *branch, pam_php_release *release);
/* choose_source: takes `listed`; NULL or the error. */
char *pam_php_choose_source(pam_php_release *listed, bool allow_unpinned, pam_php_source *source);
bool pam_php_valid_version(const char *version, const char *branch);

/* Whether `version` orders before `than`, part by part ("8.5.12-1" < "8.5.13"),
 * as installed runtimes are ordered. */
bool pam_php_version_older(const char *version, const char *than);
/* The version of the runtime whose php.exe is `php` (its folder's name) when
 * it is older than the newest pinned build, else NULL. */
char *pam_php_outdated(const char *php);

/* %LOCALAPPDATA%\PAM Desktop\php, NULL when LOCALAPPDATA is unset or empty. */
char *pam_php_runtimes_root(void);
/* The newest verified runtime of the branch in `root` (its php.exe). */
char *pam_php_installed_in(const char *root);
char *pam_php_installed(void);
/* Whether `php` lies under the runtimes root (Path::starts_with). */
bool pam_php_is_managed(const char *php);
/* `-d extension=NAME` pairs (NULL-terminated) for the listed extensions the
 * runtime's php.ini does not turn on and that exist in its ext folder. */
char **pam_php_extension_arguments(const char *php, const char *const *listed, size_t count);
/* The php.ini of a runtime that is installed in `directory`: its
 * extension_dir is `directory`'s ext folder, and it turns on the default
 * extensions whose DLL is in `staged`'s ext folder, where the files are
 * before they move into `directory` (the same folder once installed). */
char *pam_php_runtime_ini(const char *directory, const char *staged);
/* NULL when `archive`'s SHA-256 is `expected` (any case), else the error. */
char *pam_php_verify(const char *archive, const char *expected);
/* `-d curl.cainfo=… -d openssl.cafile=…` (NULL-terminated). */
char **pam_php_ca_arguments(const char *bundle);

typedef struct pam_der {
    const uint8_t *bytes;
    size_t length;
} pam_der;
/* DER certificates as one PEM text, each once, in order. */
char *pam_php_ca_pem(const pam_der *certificates, size_t count);
/* Mozilla's roots (webpki-root-certs). */
size_t pam_php_mozilla_roots(const pam_der **roots);
/* The system's and Mozilla's roots written to `directory` as
 * php-ca-bundle.pem when changed; its path, or NULL (always NULL off
 * Windows, as in Rust). */
char *pam_php_ca_bundle(const char *directory);

/* Why `php` cannot start (a Visual C++ runtime it needs is missing or too
 * old), NULL when nothing is missing. */
char *pam_php_missing_runtime(const char *php);
/* Extracts the verified archive with the tar of Windows (bsdtar, which
 * refuses paths outside the destination), or PowerShell before 1803. */
char *pam_php_extract(const char *archive, const char *destination);
/* Downloads, verifies and installs the newest PHP of the branch: NULL and
 * *php, or the error. Windows only. */
char *pam_php_install(char **php);
/* Takes `current`, the php.exe of the newest installed runtime. When it is
 * older than the newest pinned build, asks (pam_consent) before any download
 * and installs that build; returns the php.exe to run: the new one, or
 * `current` when it is up to date, declined or the install failed (said on
 * stderr). Windows only. */
char *pam_php_update(char *current);

#endif

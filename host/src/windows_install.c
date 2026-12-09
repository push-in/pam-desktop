/* Installing PHP on Windows (windows_php.rs `install`): download, verify,
 * extract, configure, then move into place. Built with the HTTP client. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#define _GNU_SOURCE
#include <unistd.h>
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime_install.h"
#include "util.h"
#include "windows_php.h"

#define RELEASES "https://windows.php.net/downloads/releases/releases.json"
#define MAX_ARCHIVE_BYTES ((uint64_t)256 << 20)
#define MAX_RELEASES_BYTES ((uint64_t)4 << 20)
#define VERIFIED_MARKER "pam-desktop-verified"
#define ALLOW_UNPINNED_ENV "PAM_DESKTOP_PHP_ALLOW_UNPINNED"

static unsigned long process_id(void) {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}


/* The steps inside the staging directory: the installed php.exe or the error. */
static char *install_staged(pam_http_client *client, const pam_php_source *source, const char *stage,
                            const char *target, char **php) {
    const pam_php_release *release = &source->release;
    char *archive = pam_path_join(stage, release->file);
    char *error = pam_download(client, source->url, MAX_ARCHIVE_BYTES, archive, NULL);
    if (!error) error = pam_php_verify(archive, release->sha256);
    char *extracted = pam_path_join(stage, "php");
    if (!error) {
        int code = pam_mkdir_all(extracted, 0777);
        if (code) error = pam_os_error(code);
    }
    if (!error) error = pam_php_extract(archive, extracted);
    if (!error) pam_remove_file(archive);
    char *candidate = pam_path_join(extracted, "php.exe");
    if (!error && !pam_is_file(candidate)) error = pam_strdup("the PHP archive has no php.exe");
    free(candidate);
    if (!error) {
        /* The DLLs are still in `extracted`: `target` may not exist yet. */
        char *ini = pam_php_runtime_ini(target, extracted);
        char *path = pam_path_join(extracted, "php.ini");
        int code = pam_write_file(path, ini, strlen(ini));
        free(path);
        free(ini);
        if (code) {
            char *reason = pam_os_error(code);
            error = pam_format("cannot write the PHP configuration: %s", reason);
            free(reason);
        }
    }
    if (!error) {
        char *marker = pam_format("%s\nsha256 %s\n", release->file, release->sha256);
        char *path = pam_path_join(extracted, VERIFIED_MARKER);
        int code = pam_write_file(path, marker, strlen(marker));
        free(path);
        free(marker);
        if (code) error = pam_os_error(code);
    }
    if (!error) {
        pam_remove_dir_all(target);
        int code = pam_rename(extracted, target);
        if (code) {
            char *reason = pam_os_error(code);
            error = pam_format("cannot install PHP into %s: %s", target, reason);
            free(reason);
        }
    }
    if (!error) *php = pam_path_join(target, "php.exe");
    free(extracted);
    free(archive);
    return error;
}

/* releases.json's newest build of the branch, or the newest pinned one
 * (pam_php_choose_source). */
static char *resolve_source(pam_http_client *client, pam_php_source *source) {
    pam_buf releases = {0};
    char *error = pam_download(client, RELEASES, MAX_RELEASES_BYTES, NULL, &releases);
    pam_php_release listed = {0};
    if (!error) error = pam_php_parse_releases(releases.data, releases.length, PAM_PHP_BRANCH, &listed);
    pam_buf_free(&releases);
    if (!error) {
        const char *allow = getenv(ALLOW_UNPINNED_ENV);
        error = pam_php_choose_source(&listed, allow && !strcmp(allow, "1"), source);
    }
    pam_php_release_free(&listed);
    return error;
}

static char *source_description(const char *intro, const pam_php_source *source, const char *target) {
    const char *check = source->pinned ? "its SHA-256 is pinned in PAM Desktop and published by windows.php.net"
                                       : "WARNING: this build is not pinned in PAM Desktop; only the SHA-256 "
                                         "windows.php.net publishes is checked";
    return pam_format("%s PAM Desktop can install the official PHP %s (NTS x64):\n  "
                      "from      %s\n  "
                      "verified  %s\n  "
                      "into      %s",
                      intro, source->release.version, source->url, check, target);
}

/* Downloads, verifies and installs `source` into `target` (under `root`). */
static char *install_source(pam_http_client *client, const char *root, const pam_php_source *source,
                            const char *target, char **php) {
    int code = pam_mkdir_all(root, 0777);
    if (code) {
        char *reason = pam_os_error(code);
        char *error = pam_format("cannot create %s: %s", root, reason);
        free(reason);
        return error;
    }
    fprintf(stderr, "pam-desktop: downloading PHP %s from %s\n", source->release.version, source->url);
    char *name = pam_format(".%s.partial-%lu", source->release.version, process_id());
    char *stage = pam_path_join(root, name);
    free(name);
    pam_remove_dir_all(stage);
    char *error = NULL;
    code = pam_mkdir_all(stage, 0777);
    if (code) {
        char *reason = pam_os_error(code);
        error = pam_format("cannot create %s: %s", stage, reason);
        free(reason);
    } else {
        error = install_staged(client, source, stage, target, php);
    }
    pam_remove_dir_all(stage);
    free(stage);
    if (!error) fprintf(stderr, "pam-desktop: installed PHP %s at %s\n", source->release.version, *php);
    return error;
}

/* The php.exe of `target` when an earlier install finished there. */
static char *ready_in(const char *target) {
    char *marker = pam_path_join(target, VERIFIED_MARKER);
    char *existing = pam_path_join(target, "php.exe");
    bool ready = pam_is_file(marker) && pam_is_file(existing);
    free(marker);
    if (ready) return existing;
    free(existing);
    return NULL;
}

char *pam_php_install(char **php) {
    *php = NULL;
    char *root = pam_php_runtimes_root();
    if (!root) return pam_strdup("LOCALAPPDATA is not set");
    pam_http_client *client = pam_http_client_new();
    pam_php_source source = {0};
    char *error = resolve_source(client, &source);
    char *target = NULL;
    if (!error) {
        target = pam_path_join(root, source.release.version);
        *php = ready_in(target);
        if (*php) goto done;
        char *description = source_description("No PHP was found.", &source, target);
        error = pam_consent(description);
        free(description);
    }
    if (!error) error = install_source(client, root, &source, target, php);
done:
    pam_php_source_free(&source);
    free(target);
    free(root);
    if (client) client->destroy(client);
    return error;
}

char *pam_php_update(char *current) {
    char *version = pam_php_outdated(current);
    if (!version) return current;
    char *root = pam_php_runtimes_root();
    if (!root) {
        free(version);
        return current;
    }
    const pam_php_pinned *newest = &pam_php_pinned_archives[0];
    char *target = pam_path_join(root, newest->version);
    /* Asked before any download: an outdated runtime keeps working offline
     * or without a terminal, with no network wait at every start. */
    const char *allow = getenv(ALLOW_UNPINNED_ENV);
    bool unpinned = allow && !strcmp(allow, "1");
    char *description = pam_format("PHP %s (%s) is older than PHP %s, the newest build this PAM Desktop pins; PHP "
                                   "releases carry security fixes. PAM Desktop can install the official PHP %s (NTS "
                                   "x64) from windows.php.net, after checking the SHA-256 it pins and the one "
                                   "windows.php.net publishes, into %s, and use it from now on%s.",
                                   version, current, newest->version, newest->version, target,
                                   unpinned ? " (with " ALLOW_UNPINNED_ENV "=1, a newer build windows.php.net lists "
                                              "instead, checked only against its published SHA-256)"
                                            : "");
    char *error = pam_consent(description);
    free(description);
    char *installed = NULL;
    pam_http_client *client = NULL;
    pam_php_source source = {0};
    if (!error) {
        client = pam_http_client_new();
        error = resolve_source(client, &source);
    }
    if (!error && pam_php_version_older(source.release.version, newest->version)) {
        error = pam_format("windows.php.net offers PHP %s, older than the pinned %s", source.release.version,
                           newest->version);
    }
    if (!error) {
        free(target);
        target = pam_path_join(root, source.release.version);
        installed = ready_in(target);
        if (!installed) error = install_source(client, root, &source, target, &installed);
    }
    if (error) {
        fprintf(stderr, "pam-desktop: keeping PHP %s, which is older than the pinned %s: %s\n", version,
                newest->version, error);
        free(error);
        free(installed);
        installed = NULL;
    }
    pam_php_source_free(&source);
    if (client) client->destroy(client);
    free(target);
    free(root);
    free(version);
    if (!installed) return current;
    free(current);
    return installed;
}

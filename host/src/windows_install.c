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

static bool move_directory(const char *from, const char *to) {
#ifdef _WIN32
    return MoveFileExA(from, to, 0) != 0;
#else
    return rename(from, to) == 0;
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
    if (!error) remove(archive);
    char *candidate = pam_path_join(extracted, "php.exe");
    if (!error && !pam_is_file(candidate)) error = pam_strdup("the PHP archive has no php.exe");
    free(candidate);
    if (!error) {
        char *ini = pam_php_runtime_ini(target);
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
        if (!move_directory(extracted, target)) {
            char *reason = pam_os_error(errno);
            error = pam_format("cannot install PHP into %s: %s", target, reason);
            free(reason);
        }
    }
    if (!error) *php = pam_path_join(target, "php.exe");
    free(extracted);
    free(archive);
    return error;
}

char *pam_php_install(char **php) {
    *php = NULL;
    char *root = pam_php_runtimes_root();
    if (!root) return pam_strdup("LOCALAPPDATA is not set");
    pam_http_client *client = pam_http_client_new();
    pam_buf releases = {0};
    char *error = pam_download(client, RELEASES, MAX_RELEASES_BYTES, NULL, &releases);
    pam_php_release listed = {0};
    if (!error) error = pam_php_parse_releases(releases.data, releases.length, PAM_PHP_BRANCH, &listed);
    pam_buf_free(&releases);
    pam_php_source source = {0};
    if (!error) {
        const char *allow = getenv(ALLOW_UNPINNED_ENV);
        error = pam_php_choose_source(&listed, allow && !strcmp(allow, "1"), &source);
    }
    char *target = NULL;
    if (!error) {
        target = pam_path_join(root, source.release.version);
        char *marker = pam_path_join(target, VERIFIED_MARKER);
        char *existing = pam_path_join(target, "php.exe");
        bool ready = pam_is_file(marker) && pam_is_file(existing);
        free(marker);
        if (ready) {
            *php = existing;
            goto done;
        }
        free(existing);
        const char *check = source.pinned ? "its SHA-256 is pinned in PAM Desktop and published by windows.php.net"
                                          : "WARNING: this build is not pinned in PAM Desktop; only the SHA-256 "
                                            "windows.php.net publishes is checked";
        char *description = pam_format("No PHP was found. PAM Desktop can install the official PHP %s (NTS x64):\n  "
                                       "from      %s\n  "
                                       "verified  %s\n  "
                                       "into      %s",
                                       source.release.version, source.url, check, target);
        error = pam_consent(description);
        free(description);
    }
    if (!error) {
        int code = pam_mkdir_all(root, 0777);
        if (code) {
            char *reason = pam_os_error(code);
            error = pam_format("cannot create %s: %s", root, reason);
            free(reason);
        }
    }
    if (!error) {
        fprintf(stderr, "pam-desktop: downloading PHP %s from %s\n", source.release.version, source.url);
        char *name = pam_format(".%s.partial-%lu", source.release.version, process_id());
        char *stage = pam_path_join(root, name);
        free(name);
        pam_remove_dir_all(stage);
        int code = pam_mkdir_all(stage, 0777);
        if (code) {
            char *reason = pam_os_error(code);
            error = pam_format("cannot create %s: %s", stage, reason);
            free(reason);
        } else {
            error = install_staged(client, &source, stage, target, php);
        }
        pam_remove_dir_all(stage);
        free(stage);
        if (!error) fprintf(stderr, "pam-desktop: installed PHP %s at %s\n", source.release.version, *php);
    }
done:
    pam_php_release_free(&listed);
    pam_php_source_free(&source);
    free(target);
    free(root);
    if (client) client->destroy(client);
    return error;
}

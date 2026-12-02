/* The layout of a packaged application and its integrity manifest (port of
 * bundle.rs; `write_manifest` moves with the packager to stage 4). */
#ifndef PAM_HOST_BUNDLE_H
#define PAM_HOST_BUNDLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json_struct.h"

#define PAM_BUNDLE_SCHEMA_VERSION 2
#define PAM_BUNDLE_MANIFEST "manifest.json"
#define PAM_PHP_BIN "runtime/php/bin"
#define PAM_PHP_LIB "runtime/php/lib"
#define PAM_PHP_EXTENSIONS "runtime/php/ext"
#define PAM_PHP_INI "etc/php.ini"
#define PAM_PHP_WRAPPER "pam-desktop-php"
#define PAM_PHP_EXTENSION_DIR_VARIABLE "PAM_DESKTOP_PHP_EXTENSION_DIR"

typedef struct pam_bundle_file {
    char *path;
    uint64_t bytes;
    char *sha256;
} pam_bundle_file;

typedef struct pam_bundle_manifest {
    uint8_t schema_version;
    char *identifier, *name, *version;
    char *project, *entry, *launcher;
    char *php_binary;
    pam_bundle_file *files;
    size_t file_count;
} pam_bundle_manifest;

extern const pjs_struct pam_bundle_manifest_shape;

void pam_bundle_manifest_free(pam_bundle_manifest *manifest);
/* hash_file: 0, the length and the hex digest; else the message. */
char *pam_hash_file(const char *path, uint64_t *bytes, char digest[65]);
char *pam_verify_file_hash(const char *path, const char *expected);
char *pam_validate_relative_path(const char *path, const char *label);
/* read_manifest / verify: NULL and `*manifest` filled, or the message. */
char *pam_bundle_read_manifest(const char *root, pam_bundle_manifest *manifest);
char *pam_bundle_verify(const char *root, pam_bundle_manifest *manifest);
/* Installed::runtime_directory. */
char *pam_bundle_runtime_directory(const char *root);

typedef struct pam_installed {
    char *root;
    char *launcher; /* relative to root, NULL when unknown */
} pam_installed;
/* Installed::discover; false when not running from this application's bundle. */
bool pam_installed_discover(const char *application_id, pam_installed *installed);
void pam_installed_free(pam_installed *installed);

/* Launch::for_executable: whether `executable` is the launcher of a bundle,
 * and then the command that starts the application. */
typedef struct pam_launch {
    char *program;
    char **arguments; /* NULL-terminated */
    char *directory;
    char **environment; /* "NAME=value", NULL-terminated */
} pam_launch;
bool pam_launch_for_executable(const char *executable, char *const *arguments, size_t count, pam_launch *launch);
int pam_launch_run(pam_launch *launch);
void pam_launch_free(pam_launch *launch);

#endif

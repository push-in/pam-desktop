/* Port of windows_php.rs (and console.rs's `hidden`): see windows_php.h. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#else
#define _GNU_SOURCE
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "windows_php.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "pe.h"
#include "util.h"

#define DOWNLOADS "https://windows.php.net/downloads/releases/"
#define BUILD_PREFIX "nts-vs"
#define BUILD_SUFFIX "-x64"
#define VERIFIED_MARKER "pam-desktop-verified"
#define VC_REDIST "https://aka.ms/vs/17/release/vc_redist.x64.exe"

const char *const pam_php_default_extensions[PAM_PHP_DEFAULT_EXTENSION_COUNT] = {
    "curl", "exif", "fileinfo", "gd", "intl", "mbstring", "openssl", "pdo_sqlite", "sodium", "sqlite3", "zip",
};

/* The pins only decide what may be downloaded. A runtime installed from an
 * older pin stays usable (it is found by its folder and its verified
 * marker), and pam_php_update() offers the newest pin in its place. PHP
 * 8.5.13 left the list with 8.5.14, the release of 2026-12-17 that carries
 * PHP's JIT and OPcache fixes. */
const pam_php_pinned pam_php_pinned_archives[] = {
    {"8.5.14", "php-8.5.14-nts-Win32-vs17-x64.zip",
     "4cebe0d74f4945e2713062466d5d7cd32c50868ea38bc5606fe95360d582d8ae"},
};
const size_t pam_php_pinned_count = sizeof pam_php_pinned_archives / sizeof *pam_php_pinned_archives;

void pam_php_release_free(pam_php_release *release) {
    free(release->version);
    free(release->file);
    free(release->sha256);
    memset(release, 0, sizeof *release);
}

void pam_php_source_free(pam_php_source *source) {
    pam_php_release_free(&source->release);
    free(source->url);
    memset(source, 0, sizeof *source);
}

static bool is_default_extension(const char *name) {
    for (int index = 0; index < PAM_PHP_DEFAULT_EXTENSION_COUNT; index++) {
        if (!strcmp(name, pam_php_default_extensions[index])) return true;
    }
    return false;
}

/* ---- releases.json ---------------------------------------------------------------------------- */

static bool valid_version_bytes(const char *version, size_t length, const char *branch) {
    size_t prefix = strlen(branch);
    if (length < prefix + 1 || memcmp(version, branch, prefix) != 0 || version[prefix] != '.') return false;
    const char *rest = version + prefix + 1;
    size_t rest_length = length - prefix - 1;
    if (rest_length == 0 || rest_length > 16) return false;
    for (size_t index = 0; index < rest_length; index++) {
        char c = rest[index];
        if (!((c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    }
    return true;
}

bool pam_php_valid_version(const char *version, const char *branch) {
    return valid_version_bytes(version, strlen(version), branch);
}

static bool bytes_start(const char *text, size_t length, const char *prefix) {
    size_t size = strlen(prefix);
    return length >= size && !memcmp(text, prefix, size);
}

static bool bytes_end(const char *text, size_t length, const char *suffix) {
    size_t size = strlen(suffix);
    return length >= size && !memcmp(text + length - size, suffix, size);
}

typedef struct build_entry {
    const pj_member *member;
} build_entry;

/* String's Ord, descending. */
static int newest_first(const void *a, const void *b) {
    const pj_member *left = ((const build_entry *)a)->member, *right = ((const build_entry *)b)->member;
    size_t common = left->key_length < right->key_length ? left->key_length : right->key_length;
    int order = memcmp(left->key, right->key, common);
    if (order == 0) order = left->key_length < right->key_length ? -1 : left->key_length > right->key_length;
    return -order;
}

/* Value::get on an object (the last of repeated keys), length-aware. */
static const pj_value *member_value(const pj_value *object, const char *key, size_t length) {
    if (!object || object->kind != PJ_OBJECT) return NULL;
    const pj_value *found = NULL;
    for (size_t index = 0; index < object->object.count; index++) {
        const pj_member *member = &object->object.members[index];
        if (member->key_length == length && !memcmp(member->key, key, length)) found = member->value;
    }
    return found;
}

static const pj_value *get(const pj_value *object, const char *key) {
    return member_value(object, key, strlen(key));
}

char *pam_php_parse_releases(const uint8_t *json, size_t length, const char *branch, pam_php_release *release) {
    memset(release, 0, sizeof *release);
    pj_document document;
    pj_parse(json, length, &document);
    if (document.code != PJ_OK) {
        char *reason = pj_error_message(&document);
        char *message = pam_format("windows.php.net sent an unreadable release list: %s", reason);
        free(reason);
        pj_document_free(&document);
        return message;
    }
    char *error = NULL;
    const pj_value *entry = get(document.root, branch);
    if (!entry) {
        error = pam_format("windows.php.net lists no PHP %s release", branch);
        goto done;
    }
    const pj_value *version = get(entry, "version");
    if (!version || version->kind != PJ_STRING ||
        !valid_version_bytes(version->string.text, version->string.length, branch)) {
        error = pam_strdup("the PHP release list has no valid version");
        goto done;
    }
    /* The newest compiler first (vs17 before vs16); of repeated keys, the
     * last (a serde_json map). */
    size_t count = entry->kind == PJ_OBJECT ? entry->object.count : 0;
    build_entry *builds = pam_xcalloc(count ? count : 1, sizeof *builds);
    size_t used = 0;
    for (size_t index = 0; index < count; index++) {
        const pj_member *member = &entry->object.members[index];
        if (!bytes_start(member->key, member->key_length, BUILD_PREFIX) ||
            !bytes_end(member->key, member->key_length, BUILD_SUFFIX))
            continue;
        if (member_value(entry, member->key, member->key_length) != member->value) continue;
        builds[used++].member = member;
    }
    qsort(builds, used, sizeof *builds, newest_first);
    const pj_member *build = NULL;
    const pj_value *archive = NULL;
    for (size_t index = 0; index < used && !archive; index++) {
        archive = get(builds[index].member->value, "zip");
        if (archive) build = builds[index].member;
    }
    free(builds);
    if (!archive) {
        error = pam_format("windows.php.net lists no non thread safe x64 build of PHP %s", version->string.text);
        goto done;
    }
    const pj_value *path = get(archive, "path");
    if (!path || path->kind != PJ_STRING) {
        error = pam_strdup("the PHP release list names no archive");
        goto done;
    }
    /* build.strip_prefix("nts-").strip_suffix("-x64") */
    size_t middle_length = build->key_length >= 8 ? build->key_length - 8 : 0;
    char *expected = pam_format("php-%s-nts-Win32-%.*s-x64.zip", version->string.text, (int)middle_length,
                                build->key + 4);
    bool same = strlen(expected) == path->string.length && !memcmp(expected, path->string.text, path->string.length);
    free(expected);
    if (!same) {
        pam_buf shown = {0};
        pam_buf_debug_str(&shown, path->string.text, path->string.length);
        pam_buf_push(&shown, 0);
        error = pam_format("the PHP release list names an unexpected archive %s", (const char *)shown.data);
        pam_buf_free(&shown);
        goto done;
    }
    const pj_value *digest = get(archive, "sha256");
    bool valid = digest && digest->kind == PJ_STRING && digest->string.length == 64;
    for (size_t index = 0; valid && index < 64; index++) {
        char c = digest->string.text[index];
        valid = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }
    if (!valid) {
        error = pam_strdup("the PHP release list has no SHA-256 for the archive");
        goto done;
    }
    release->version = pam_strndup(version->string.text, version->string.length);
    release->file = pam_strndup(path->string.text, path->string.length);
    release->sha256 = pam_strndup(digest->string.text, 64);
    for (char *at = release->sha256; *at; at++) {
        if (*at >= 'A' && *at <= 'F') *at = (char)(*at + 32);
    }
done:
    pj_document_free(&document);
    return error;
}

char *pam_php_choose_source(pam_php_release *listed, bool allow_unpinned, pam_php_source *source) {
    memset(source, 0, sizeof *source);
    for (size_t index = 0; index < pam_php_pinned_count; index++) {
        const pam_php_pinned *pinned = &pam_php_pinned_archives[index];
        if (strcmp(pinned->file, listed->file) != 0) continue;
        if (strcmp(pinned->sha256, listed->sha256) != 0) {
            char *message = pam_format("windows.php.net lists SHA-256 %s for %s, but PAM Desktop knows it as %s; "
                                       "nothing was installed",
                                       listed->sha256, listed->file, pinned->sha256);
            pam_php_release_free(listed);
            return message;
        }
        source->url = pam_format(DOWNLOADS "%s", listed->file);
        source->release = *listed;
        source->pinned = true;
        memset(listed, 0, sizeof *listed);
        return NULL;
    }
    if (allow_unpinned) {
        source->url = pam_format(DOWNLOADS "%s", listed->file);
        source->release = *listed;
        source->pinned = false;
        memset(listed, 0, sizeof *listed);
        return NULL;
    }
    pam_php_release_free(listed);
    if (pam_php_pinned_count == 0) return pam_strdup("this PAM Desktop knows no PHP archive");
    const pam_php_pinned *newest = &pam_php_pinned_archives[0];
    source->release.version = pam_strdup(newest->version);
    source->release.file = pam_strdup(newest->file);
    source->release.sha256 = pam_strdup(newest->sha256);
    /* windows.php.net keeps every earlier build under archives/. */
    source->url = pam_format(DOWNLOADS "archives/%s", newest->file);
    source->pinned = true;
    return NULL;
}

/* ---- installed runtimes ----------------------------------------------------------------------- */

char *pam_php_runtimes_root(void) {
    const char *base = getenv("LOCALAPPDATA");
    if (!base || !*base) return NULL;
    return pam_path_join3(base, "PAM Desktop", "php");
}

typedef struct runtime_candidate {
    uint32_t *order;
    size_t parts;
    char *php;
} runtime_candidate;

/* name.split(['.', '-']).map(|part| part.parse().unwrap_or(0)) */
static size_t version_order(const char *name, uint32_t **order) {
    size_t parts = 1;
    for (const char *at = name; *at; at++) parts += *at == '.' || *at == '-';
    *order = pam_xcalloc(parts, sizeof **order);
    size_t index = 0;
    for (const char *at = name;; index++) {
        size_t length = strcspn(at, ".-");
        uint64_t value = 0;
        bool valid = length > 0 && length <= 10;
        for (size_t digit = 0; valid && digit < length; digit++) {
            if (at[digit] < '0' || at[digit] > '9') valid = false;
            else value = value * 10 + (uint64_t)(at[digit] - '0');
        }
        (*order)[index] = valid && value <= UINT32_MAX ? (uint32_t)value : 0;
        if (!at[length]) break;
        at += length + 1;
    }
    return parts;
}

/* Vec<u32>'s Ord */
static int version_compare(const uint32_t *left, size_t left_parts, const uint32_t *right, size_t right_parts) {
    size_t common = left_parts < right_parts ? left_parts : right_parts;
    for (size_t index = 0; index < common; index++) {
        if (left[index] != right[index]) return left[index] < right[index] ? -1 : 1;
    }
    if (left_parts != right_parts) return left_parts < right_parts ? -1 : 1;
    return 0;
}

/* (Vec<u32>, PathBuf)'s Ord */
static int candidate_order(const runtime_candidate *a, const runtime_candidate *b) {
    int order = version_compare(a->order, a->parts, b->order, b->parts);
    return order ? order : strcmp(a->php, b->php);
}

bool pam_php_version_older(const char *version, const char *than) {
    uint32_t *left = NULL, *right = NULL;
    size_t left_parts = version_order(version, &left), right_parts = version_order(than, &right);
    bool older = version_compare(left, left_parts, right, right_parts) < 0;
    free(left);
    free(right);
    return older;
}

char *pam_php_outdated(const char *php) {
    if (pam_php_pinned_count == 0) return NULL;
    char *directory = pam_path_parent(php);
    size_t length = 0;
    const char *name = directory ? pam_path_file_name(directory, &length) : NULL;
    char *version = name ? pam_strndup(name, length) : NULL;
    free(directory);
    if (!version || !pam_php_valid_version(version, PAM_PHP_BRANCH) ||
        !pam_php_version_older(version, pam_php_pinned_archives[0].version)) {
        free(version);
        return NULL;
    }
    return version;
}

char *pam_php_installed_in(const char *root) {
    char **names = pam_list_dir(root);
    if (!names) return NULL;
    runtime_candidate best = {0};
    for (char **each = names; *each; each++) {
        const char *name = *each;
        if (!pam_utf8_valid((const uint8_t *)name, strlen(name)) || !pam_php_valid_version(name, PAM_PHP_BRANCH))
            continue;
        char *directory = pam_path_join(root, name);
        char *php = pam_path_join(directory, "php.exe");
        char *marker = pam_path_join(directory, VERIFIED_MARKER);
        bool ready = pam_is_file(marker) && pam_is_file(php);
        free(marker);
        free(directory);
        if (!ready) {
            free(php);
            continue;
        }
        runtime_candidate found = {NULL, 0, php};
        found.parts = version_order(name, &found.order);
        if (!best.php || candidate_order(&found, &best) > 0) {
            free(best.order);
            free(best.php);
            best = found;
        } else {
            free(found.order);
            free(found.php);
        }
    }
    pam_string_list_free(names);
    free(best.order);
    return best.php;
}

char *pam_php_installed(void) {
    char *root = pam_php_runtimes_root();
    if (!root) return NULL;
    char *php = pam_php_installed_in(root);
    free(root);
    return php;
}

static bool separator(char c) {
#ifdef _WIN32
    return c == '\\' || c == '/';
#else
    return c == '/';
#endif
}

/* The next normal component of a path: skips separators and ".". */
static const char *next_component(const char *at, size_t *length) {
    for (;;) {
        while (*at && separator(*at)) at++;
        if (!*at) return NULL;
        size_t size = 0;
        while (at[size] && !separator(at[size])) size++;
        if (size == 1 && at[0] == '.') {
            at += size;
            continue;
        }
        *length = size;
        return at;
    }
}

/* Path::starts_with: `base`'s components begin `path`'s, the root too. */
static bool path_starts_with(const char *path, const char *base) {
    if (separator(*path) != separator(*base)) return false;
    size_t path_length = 0, base_length = 0;
    const char *in_path = next_component(path, &path_length);
    const char *in_base = next_component(base, &base_length);
    while (in_base) {
        if (!in_path || path_length != base_length || memcmp(in_path, in_base, base_length) != 0) return false;
        in_path = next_component(in_path + path_length, &path_length);
        in_base = next_component(in_base + base_length, &base_length);
    }
    return true;
}

bool pam_php_is_managed(const char *php) {
    char *root = pam_php_runtimes_root();
    bool managed = root && path_starts_with(php, root);
    free(root);
    return managed;
}

char **pam_php_extension_arguments(const char *php, const char *const *listed, size_t count) {
    char **arguments = pam_xcalloc(2 * count + 1, sizeof *arguments);
    char *parent = pam_path_parent(php);
    if (!parent) return arguments;
    char *ext = pam_path_join(parent, "ext");
    free(parent);
    size_t used = 0;
    for (size_t index = 0; index < count; index++) {
        const char *name = listed[index];
        if (!strcmp(name, "auto") || !strcmp(name, "all") || is_default_extension(name)) continue;
        char *file = pam_format("php_%s.dll", name);
        char *path = pam_path_join(ext, file);
        free(file);
        if (pam_is_file(path)) {
            arguments[used++] = pam_strdup("-d");
            arguments[used++] = pam_format("extension=%s", name);
        }
        free(path);
    }
    free(ext);
    return arguments;
}

char *pam_php_runtime_ini(const char *directory, const char *staged) {
    char *ext = pam_path_join(directory, "ext");
    char *staged_ext = pam_path_join(staged, "ext");
    pam_buf ini = {0};
    pam_buf_printf(&ini,
                   "; Written by PAM Desktop. Applications in a bundle use the bundle's php.ini.\n"
                   "extension_dir=\"%s\"\n"
                   "memory_limit=512M\n"
                   "display_errors=stderr\n"
                   "log_errors=On\n"
                   "default_charset=\"UTF-8\"\n",
                   ext);
    for (int index = 0; index < PAM_PHP_DEFAULT_EXTENSION_COUNT; index++) {
        char *file = pam_format("php_%s.dll", pam_php_default_extensions[index]);
        char *path = pam_path_join(staged_ext, file);
        if (pam_is_file(path)) pam_buf_printf(&ini, "extension=%s\n", pam_php_default_extensions[index]);
        free(path);
        free(file);
    }
    free(staged_ext);
    free(ext);
    return pam_buf_take_string(&ini);
}

char *pam_php_verify(const char *archive, const char *expected) {
    FILE *file = pam_fopen(archive, "rb");
    if (!file) {
        char *reason = pam_os_error(errno);
        char *message = pam_format("cannot read %s: %s", archive, reason);
        free(reason);
        return message;
    }
    pam_sha256_ctx context;
    pam_sha256_init(&context);
    uint8_t *buffer = pam_xmalloc(128 * 1024);
    size_t read;
    while ((read = fread(buffer, 1, 128 * 1024, file)) > 0) pam_sha256_update(&context, buffer, read);
    bool failed = ferror(file) != 0;
    int error = errno;
    fclose(file);
    free(buffer);
    if (failed) return pam_os_error(error);
    uint8_t digest[32];
    pam_sha256_final(&context, digest);
    char actual[65];
    pam_hex_lower(digest, 32, actual);
    char *lower = pam_strdup(expected);
    for (char *at = lower; *at; at++) {
        if (*at >= 'A' && *at <= 'Z') *at = (char)(*at + 32);
    }
    char *message = NULL;
    if (strcmp(actual, lower) != 0)
        message = pam_format("the PHP archive does not match the SHA-256 windows.php.net published "
                             "(expected %s, got %s); nothing was installed",
                             expected, actual);
    free(lower);
    return message;
}

/* ---- certificate authorities ------------------------------------------------------------------ */

char **pam_php_ca_arguments(const char *bundle) {
    char **arguments = pam_xcalloc(5, sizeof *arguments);
    arguments[0] = pam_strdup("-d");
    arguments[1] = pam_format("curl.cainfo=%s", bundle);
    arguments[2] = pam_strdup("-d");
    arguments[3] = pam_format("openssl.cafile=%s", bundle);
    return arguments;
}

char *pam_php_ca_pem(const pam_der *certificates, size_t count) {
    uint8_t (*seen)[32] = pam_xcalloc(count ? count : 1, sizeof *seen);
    size_t seen_count = 0;
    pam_buf pem = {0};
    for (size_t index = 0; index < count; index++) {
        if (certificates[index].length == 0) continue;
        uint8_t digest[32];
        pam_sha256(certificates[index].bytes, certificates[index].length, digest);
        bool repeated = false;
        for (size_t at = 0; at < seen_count && !repeated; at++) repeated = !memcmp(seen[at], digest, 32);
        if (repeated) continue;
        memcpy(seen[seen_count++], digest, 32);
        char *encoded = pam_base64_encode(certificates[index].bytes, certificates[index].length);
        pam_buf_append_str(&pem, "-----BEGIN CERTIFICATE-----\n");
        size_t length = strlen(encoded);
        for (size_t at = 0; at < length; at += 64) {
            pam_buf_append(&pem, encoded + at, length - at < 64 ? length - at : 64);
            pam_buf_push(&pem, '\n');
        }
        pam_buf_append_str(&pem, "-----END CERTIFICATE-----\n");
        free(encoded);
    }
    free(seen);
    pam_buf_push(&pem, 0);
    return (char *)pem.data;
}

static const struct {
    size_t length;
    const char *bytes;
} mozilla[] = {
#include "../vendor/webpki-root-certs/roots.inc"
};

size_t pam_php_mozilla_roots(const pam_der **roots) {
    static pam_der table[sizeof mozilla / sizeof *mozilla];
    static bool ready;
    if (!ready) {
        for (size_t index = 0; index < sizeof mozilla / sizeof *mozilla; index++)
            table[index] = (pam_der){(const uint8_t *)mozilla[index].bytes, mozilla[index].length};
        ready = true;
    }
    *roots = table;
    return sizeof mozilla / sizeof *mozilla;
}

#ifdef _WIN32
/* The certificates of the ROOT system store (machine and user roots,
 * third-party and enterprise ones included). */
static size_t system_roots(pam_der **roots) {
    size_t count = 0, capacity = 64;
    *roots = pam_xcalloc(capacity, sizeof **roots);
    HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
    if (!store) return 0;
    const CERT_CONTEXT *context = CertEnumCertificatesInStore(store, NULL);
    while (context) {
        if (context->pbCertEncoded && context->cbCertEncoded > 0) {
            if (count == capacity) {
                capacity *= 2;
                *roots = pam_xrealloc(*roots, capacity * sizeof **roots);
            }
            uint8_t *copy = pam_xmalloc(context->cbCertEncoded);
            memcpy(copy, context->pbCertEncoded, context->cbCertEncoded);
            (*roots)[count++] = (pam_der){copy, context->cbCertEncoded};
        }
        context = CertEnumCertificatesInStore(store, context);
    }
    CertCloseStore(store, 0);
    return count;
}
#endif

char *pam_php_ca_bundle(const char *directory) {
#ifdef _WIN32
    pam_der *system = NULL;
    size_t system_count = system_roots(&system);
    const pam_der *roots;
    size_t root_count = pam_php_mozilla_roots(&roots);
    pam_der *all = pam_xcalloc(system_count + root_count + 1, sizeof *all);
    memcpy(all, system, system_count * sizeof *all);
    memcpy(all + system_count, roots, root_count * sizeof *all);
    char *pem = pam_php_ca_pem(all, system_count + root_count);
    for (size_t index = 0; index < system_count; index++) free((void *)system[index].bytes);
    free(system);
    free(all);
#else
    char *pem = pam_php_ca_pem(NULL, 0);
#endif
    if (!*pem) {
        free(pem);
        return NULL;
    }
    char *path = pam_path_join(directory, "php-ca-bundle.pem");
    pam_buf current = {0};
    bool same = pam_read_file(path, SIZE_MAX, &current) == 0 && current.length == strlen(pem) &&
                !memcmp(current.data, pem, current.length);
    pam_buf_free(&current);
    if (!same) {
        char *partial = NULL;
        bool written = pam_mkdir_all(directory, 0777) == 0;
        if (written) {
#ifdef _WIN32
            partial = pam_format("%s%cphp-ca-bundle.pem.%lu", directory, PAM_PATH_SEPARATOR, GetCurrentProcessId());
#else
            partial = pam_format("%s%cphp-ca-bundle.pem.%ld", directory, PAM_PATH_SEPARATOR, (long)getpid());
#endif
            written = pam_write_file(partial, pem, strlen(pem)) == 0;
        }
        bool renamed = written && pam_rename(partial, path) == 0;
        if (!written || !renamed) {
            if (partial) pam_remove_file(partial);
            free(partial);
            free(pem);
            /* Another instance wrote it first. */
            if (written && pam_is_file(path)) return path;
            free(path);
            return NULL;
        }
        free(partial);
    }
    free(pem);
    return path;
}

/* ---- running a console tool ------------------------------------------------------------------- */

typedef struct run_result {
    bool started;
    bool success;
    unsigned long code;
    pam_buf out, err;
} run_result;

#ifdef _WIN32
static wchar_t *wide(const char *text) {
    int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *result = pam_xcalloc(size > 0 ? (size_t)size : 1, sizeof *result);
    if (size > 0) MultiByteToWideChar(CP_UTF8, 0, text, -1, result, size);
    return result;
}

/* An argument quoted as Rust's Command quotes it for the MSVC parser. */
static void append_argument(pam_buf *line, const char *argument) {
    if (line->length) pam_buf_push(line, ' ');
    bool quote = !*argument || strpbrk(argument, " \t\"") != NULL;
    if (!quote) {
        pam_buf_append_str(line, argument);
        return;
    }
    pam_buf_push(line, '"');
    size_t backslashes = 0;
    for (const char *at = argument; *at; at++) {
        if (*at == '\\') {
            backslashes++;
        } else {
            if (*at == '"') {
                for (size_t index = 0; index < backslashes + 1; index++) pam_buf_push(line, '\\');
            }
            backslashes = 0;
        }
        pam_buf_push(line, (uint8_t)*at);
    }
    for (size_t index = 0; index < backslashes; index++) pam_buf_push(line, '\\');
    pam_buf_push(line, '"');
}

/* Starts `program` with `arguments` hidden (CREATE_NO_WINDOW), extra
 * environment `NAME=value` entries added, and waits; captures the output
 * when asked. */
static void run_hidden(const char *program, const char *const *arguments, const char *const *environment,
                       bool capture, run_result *result) {
    memset(result, 0, sizeof *result);
    pam_buf line = {0};
    append_argument(&line, program);
    for (size_t index = 0; arguments[index]; index++) append_argument(&line, arguments[index]);
    pam_buf_push(&line, 0);
    wchar_t *command = wide((const char *)line.data);
    pam_buf_free(&line);
    wchar_t *application = wide(program);
    /* The parent's environment, then the extra entries (UTF-16 block). */
    wchar_t *block = NULL;
    if (environment && environment[0]) {
        wchar_t *parent = GetEnvironmentStringsW();
        size_t parent_length = 0;
        while (parent[parent_length] || parent[parent_length + 1]) parent_length++;
        parent_length += 1;
        size_t extra = 0;
        for (size_t index = 0; environment[index]; index++) {
            wchar_t *entry = wide(environment[index]);
            extra += wcslen(entry) + 1;
            free(entry);
        }
        block = pam_xcalloc(parent_length + extra + 2, sizeof *block);
        memcpy(block, parent, parent_length * sizeof *block);
        size_t at = parent_length;
        for (size_t index = 0; environment[index]; index++) {
            wchar_t *entry = wide(environment[index]);
            size_t length = wcslen(entry);
            memcpy(block + at, entry, length * sizeof *block);
            at += length + 1;
            free(entry);
        }
        FreeEnvironmentStringsW(parent);
    }
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE out_read = NULL, out_write = NULL, err_read = NULL, err_write = NULL;
    STARTUPINFOW startup;
    memset(&startup, 0, sizeof startup);
    startup.cb = sizeof startup;
    if (capture && CreatePipe(&out_read, &out_write, &inherit, 0) && CreatePipe(&err_read, &err_write, &inherit, 0)) {
        SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = out_write;
        startup.hStdError = err_write;
    }
    PROCESS_INFORMATION process;
    BOOL started = CreateProcessW(application, command, NULL, NULL, capture, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                  block, NULL, &startup, &process);
    free(command);
    free(application);
    free(block);
    if (out_write) CloseHandle(out_write);
    if (err_write) CloseHandle(err_write);
    if (started) {
        result->started = true;
        HANDLE pipes[2] = {out_read, err_read};
        pam_buf *sinks[2] = {&result->out, &result->err};
        bool open[2] = {out_read != NULL, err_read != NULL};
        while (open[0] || open[1]) {
            bool moved = false;
            for (int index = 0; index < 2; index++) {
                if (!open[index]) continue;
                DWORD available = 0;
                if (!PeekNamedPipe(pipes[index], NULL, 0, NULL, &available, NULL)) {
                    open[index] = false;
                    continue;
                }
                if (available) {
                    char buffer[4096];
                    DWORD read = 0;
                    if (ReadFile(pipes[index], buffer, sizeof buffer, &read, NULL) && read) {
                        pam_buf_append(sinks[index], buffer, read);
                        moved = true;
                    }
                }
            }
            if (!moved) Sleep(5);
        }
        WaitForSingleObject(process.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(process.hProcess, &code);
        result->code = code;
        result->success = code == 0;
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
    }
    if (out_read) CloseHandle(out_read);
    if (err_read) CloseHandle(err_read);
}
#else
static void run_hidden(const char *program, const char *const *arguments, const char *const *environment,
                       bool capture, run_result *result) {
    memset(result, 0, sizeof *result);
    (void)environment;
    size_t count = 0;
    while (arguments[count]) count++;
    char **argv = pam_xcalloc(count + 2, sizeof *argv);
    argv[0] = (char *)program;
    for (size_t index = 0; index < count; index++) argv[index + 1] = (char *)arguments[index];
    int out[2] = {-1, -1}, err[2] = {-1, -1};
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (capture && pipe(out) == 0 && pipe(err) == 0) {
        posix_spawn_file_actions_adddup2(&actions, out[1], 1);
        posix_spawn_file_actions_adddup2(&actions, err[1], 2);
        posix_spawn_file_actions_addclose(&actions, out[0]);
        posix_spawn_file_actions_addclose(&actions, err[0]);
    }
    extern char **environ;
    pid_t pid;
    int failed = posix_spawn(&pid, program, &actions, pam_spawn_attributes(), argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    free(argv);
    if (out[1] >= 0) close(out[1]);
    if (err[1] >= 0) close(err[1]);
    if (!failed) {
        result->started = true;
        struct pollfd pipes[2] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
        pam_buf *sinks[2] = {&result->out, &result->err};
        int open = (out[0] >= 0) + (err[0] >= 0);
        while (open > 0) {
            if (poll(pipes, 2, -1) < 0 && errno != EINTR) break;
            for (int index = 0; index < 2; index++) {
                if (pipes[index].fd < 0 || !(pipes[index].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                char buffer[4096];
                ssize_t read_count = read(pipes[index].fd, buffer, sizeof buffer);
                if (read_count > 0) {
                    pam_buf_append(sinks[index], buffer, (size_t)read_count);
                } else if (read_count == 0 || errno != EINTR) {
                    pipes[index].fd = -1;
                    open--;
                }
            }
        }
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        result->success = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        result->code = WIFEXITED(status) ? (unsigned long)WEXITSTATUS(status) : 1;
    }
    if (out[0] >= 0) close(out[0]);
    if (err[0] >= 0) close(err[0]);
}
#endif

static void run_result_free(run_result *result) {
    pam_buf_free(&result->out);
    pam_buf_free(&result->err);
}

static char *system_directory(void) {
    const char *root = getenv("SystemRoot");
    return pam_path_join(root ? root : "C:\\Windows", "System32");
}

/* The first line of `text` (lossy) that is not blank, trimmed; NULL when none. */
static char *first_line(const pam_buf *text) {
    pam_buf lossy = {0};
    pam_buf_utf8_lossy(&lossy, text->data, text->length);
    char *result = NULL;
    size_t at = 0;
    while (at < lossy.length && !result) {
        const uint8_t *newline = memchr(lossy.data + at, '\n', lossy.length - at);
        size_t end = newline ? (size_t)(newline - lossy.data) : lossy.length;
        size_t line_end = end;
        if (newline && line_end > at && lossy.data[line_end - 1] == '\r') line_end--;
        size_t start, stop;
        pam_trim((const char *)lossy.data + at, line_end - at, &start, &stop);
        if (stop > start) result = pam_strndup((const char *)lossy.data + at + start, stop - start);
        at = newline ? end + 1 : lossy.length;
    }
    pam_buf_free(&lossy);
    return result;
}

char *pam_php_missing_runtime(const char *php) {
    char *directory = pam_path_parent(php);
    if (!directory) return NULL;
    char *system = system_directory();
    pam_names vc;
    const char *roots[1] = {php};
    pam_pe_missing_vc_runtime(directory, roots, 1, &vc);
    free(directory);
    pam_buf missing = {0};
    for (size_t index = 0; index < vc.count; index++) {
        char *path = pam_path_join(system, vc.items[index]);
        if (!pam_is_file(path)) {
            if (missing.length) pam_buf_append_str(&missing, ", ");
            pam_buf_append_str(&missing, vc.items[index]);
        }
        free(path);
    }
    pam_names_free(&vc);
    free(system);
    if (missing.length) {
        pam_buf_push(&missing, 0);
        char *message = pam_format("%s needs %s, from the Visual C++ Redistributable 2015-2022 (x64): install it "
                                   "from " VC_REDIST,
                                   php, (const char *)missing.data);
        pam_buf_free(&missing);
        return message;
    }
    /* PHP also refuses a Visual C++ runtime older than the one it was built
     * with ("… is not compatible with this PHP build"): ask it. */
    const char *arguments[] = {"-n", "-r", "echo PHP_VERSION;", NULL};
    run_result run;
    run_hidden(php, arguments, NULL, true, &run);
    char *message = NULL;
    if (run.started && !run.success) {
        char *said = first_line(&run.err);
        if (!said) said = first_line(&run.out);
        message = pam_format("%s does not start (%s); install or update the Visual C++ Redistributable 2015-2022 "
                             "(x64) from " VC_REDIST,
                             php, said ? said : "");
        free(said);
    }
    run_result_free(&run);
    return message;
}

/* ---- installing ------------------------------------------------------------------------------- */

/* Extracts the verified archive with the tar of Windows (bsdtar, which
 * refuses paths outside the destination), or PowerShell before 1803. */
char *pam_php_extract(const char *archive, const char *destination) {
    char *system = system_directory();
    char *tar = pam_path_join(system, "tar.exe");
    if (pam_is_file(tar)) {
        const char *arguments[] = {"-xf", archive, "-C", destination, NULL};
        run_result run;
        run_hidden(tar, arguments, NULL, false, &run);
        bool done = run.started && run.success;
        bool started = run.started;
        run_result_free(&run);
        if (!started) {
            free(tar);
            free(system);
            return pam_strdup("cannot start tar");
        }
        if (done) {
            free(tar);
            free(system);
            return NULL;
        }
    }
    free(tar);
    char *powershell = pam_path_join(system, "WindowsPowerShell\\v1.0\\powershell.exe");
    free(system);
    const char *arguments[] = {"-NoProfile", "-NonInteractive", "-Command",
                               "Expand-Archive -LiteralPath $env:PAM_PHP_ARCHIVE -DestinationPath "
                               "$env:PAM_PHP_DESTINATION -Force",
                               NULL};
    char *archive_entry = pam_format("PAM_PHP_ARCHIVE=%s", archive);
    char *destination_entry = pam_format("PAM_PHP_DESTINATION=%s", destination);
    const char *environment[] = {archive_entry, destination_entry, NULL};
    run_result run;
    run_hidden(powershell, arguments, environment, false, &run);
    free(powershell);
    free(archive_entry);
    free(destination_entry);
    char *message = NULL;
    if (!run.started) message = pam_strdup("cannot start PowerShell to extract PHP");
    else if (!run.success) message = pam_format("extracting the PHP archive failed with status exit code: %lu", run.code);
    run_result_free(&run);
    return message;
}

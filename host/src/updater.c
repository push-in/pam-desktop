#define _GNU_SOURCE
#include "updater.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ed25519.h"
#include "process.h"
#include "tar_gz.h"
#include "util.h"

#define MAX_FEED_BYTES (1024u * 1024u)
#define NETWORK_TIMEOUT_MS 30000
#define MAX_REDIRECTS 3
#define PARENT_EXIT_TIMEOUT_MS 120000
#define MAX_RETAINED_UPDATE_STAGES 1
#define MAX_TRANSACTION_BYTES 4096

#if defined(__x86_64__) || defined(_M_X64)
#define ARCH "x86_64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define ARCH "aarch64"
#else
#define ARCH "unknown"
#endif
#if defined(__APPLE__)
#define OS "macos"
#define PLATFORM 3
#define ARCHIVE_NAME "update.zip"
#elif defined(_WIN32)
#define OS "windows"
#define PLATFORM 2
#define ARCHIVE_NAME "update.zip"
#else
#define OS "linux"
#define PLATFORM 1
#define ARCHIVE_NAME "update.tar.gz"
#endif

/* ---- the feed's shape --------------------------------------------------------------- */

static const uint8_t platform_values[] = {1, 2, 3};
static const uint8_t kind_values[] = {1, 2};
static const pjs_field artifact_fields[] = {
    {.name = "platform", .type = PJS_ENUM_U8, .enum_name = "Platform", .enum_values = platform_values, .enum_count = 3},
    {.name = "architecture", .type = PJS_STRING},
    {.name = "kind", .type = PJS_ENUM_U8, .enum_name = "ArtifactKind", .enum_values = kind_values, .enum_count = 2},
    {.name = "url", .type = PJS_STRING},
    {.name = "bytes", .type = PJS_U64},
    {.name = "sha256", .type = PJS_STRING},
};
static const pjs_struct artifact_shape = {"Artifact", artifact_fields, 6, true};
static const pjs_field release_fields[] = {
    {.name = "schemaVersion", .type = PJS_U16},
    {.name = "applicationId", .type = PJS_STRING},
    {.name = "channel", .type = PJS_STRING},
    {.name = "version", .type = PJS_STRING},
    {.name = "publishedAt", .type = PJS_STRING},
    {.name = "notesUrl", .type = PJS_STRING, .optional = true, .has_default = true},
    {.name = "artifacts", .type = PJS_VEC_STRUCT, .nested = &artifact_shape},
    {.name = "expiresAtUnix", .type = PJS_U64, .optional = true, .has_default = true},
};
const pjs_struct pam_release_shape = {"Release", release_fields, 8, true};
static const pjs_field signed_fields[] = {
    {.name = "release", .type = PJS_STRUCT, .nested = &pam_release_shape},
    {.name = "signature", .type = PJS_STRING},
};
const pjs_struct pam_signed_release_shape = {"SignedRelease", signed_fields, 2, true};
static const pjs_field transaction_fields[] = {
    {.name = "schemaVersion", .type = PJS_U8},
    {.name = "archiveSha256", .type = PJS_STRING},
};
const pjs_struct pam_transaction_shape = {"UpdateTransaction", transaction_fields, 2, true};

static const pj_value *member(const pj_value *object, const pjs_struct *shape, const char *name) {
    if (object->kind == PJ_ARRAY) {
        for (size_t index = 0; index < shape->count; index++) {
            if (!strcmp(shape->fields[index].name, name))
                return index < object->array.count ? object->array.items[index] : NULL;
        }
        return NULL;
    }
    return pj_get(object, name);
}

static char *string_of(const pj_value *value) {
    return value && value->kind == PJ_STRING ? pam_strndup(value->string.text, value->string.length) : NULL;
}

static void extract_release(const pj_value *object, pam_release *release) {
    const pjs_struct *shape = &pam_release_shape;
    memset(release, 0, sizeof *release);
    release->schema_version = (uint16_t)member(object, shape, "schemaVersion")->u;
    release->application_id = string_of(member(object, shape, "applicationId"));
    release->channel = string_of(member(object, shape, "channel"));
    release->version = string_of(member(object, shape, "version"));
    release->published_at = string_of(member(object, shape, "publishedAt"));
    release->notes_url = string_of(member(object, shape, "notesUrl"));
    const pj_value *expiry = member(object, shape, "expiresAtUnix");
    if (expiry && expiry->kind == PJ_UINT) {
        release->has_expiry = true;
        release->expires_at_unix = expiry->u;
    }
    const pj_value *artifacts = member(object, shape, "artifacts");
    release->artifact_count = artifacts->array.count;
    release->artifacts = pam_xcalloc(artifacts->array.count ? artifacts->array.count : 1, sizeof *release->artifacts);
    for (size_t index = 0; index < artifacts->array.count; index++) {
        const pj_value *item = artifacts->array.items[index];
        pam_artifact *artifact = &release->artifacts[index];
        artifact->platform = (uint8_t)member(item, &artifact_shape, "platform")->u;
        artifact->architecture = string_of(member(item, &artifact_shape, "architecture"));
        artifact->kind = (uint8_t)member(item, &artifact_shape, "kind")->u;
        artifact->url = string_of(member(item, &artifact_shape, "url"));
        artifact->bytes = member(item, &artifact_shape, "bytes")->u;
        artifact->sha256 = string_of(member(item, &artifact_shape, "sha256"));
    }
}

char *pam_release_parse(const uint8_t *bytes, size_t length, pam_release *release) {
    pj_document document;
    char *error = pjs_parse(bytes, length, &pam_release_shape, &document);
    if (!error) extract_release(document.root, release);
    pj_document_free(&document);
    return error;
}

char *pam_signed_release_parse(const uint8_t *bytes, size_t length, pam_signed_release *feed) {
    pj_document document;
    char *error = pjs_parse(bytes, length, &pam_signed_release_shape, &document);
    if (!error) {
        extract_release(member(document.root, &pam_signed_release_shape, "release"), &feed->release);
        feed->signature = string_of(member(document.root, &pam_signed_release_shape, "signature"));
    }
    pj_document_free(&document);
    return error;
}

void pam_release_free(pam_release *release) {
    free(release->application_id);
    free(release->channel);
    free(release->version);
    free(release->published_at);
    free(release->notes_url);
    for (size_t index = 0; index < release->artifact_count; index++) {
        free(release->artifacts[index].architecture);
        free(release->artifacts[index].url);
        free(release->artifacts[index].sha256);
    }
    free(release->artifacts);
    memset(release, 0, sizeof *release);
}

void pam_signed_release_free(pam_signed_release *feed) {
    pam_release_free(&feed->release);
    free(feed->signature);
    feed->signature = NULL;
}

static void put_string(pam_buf *output, const char *key, const char *value, bool comma) {
    if (comma) pam_buf_push(output, ',');
    pj_write_string(output, key, strlen(key));
    pam_buf_push(output, ':');
    pj_write_string(output, value, strlen(value));
}

static void put_number(pam_buf *output, const char *key, uint64_t value, bool comma) {
    if (comma) pam_buf_push(output, ',');
    pj_write_string(output, key, strlen(key));
    pam_buf_push(output, ':');
    pj_write_u64(output, value);
}

void pam_release_serialize(const pam_release *release, pam_buf *output) {
    pam_buf_push(output, '{');
    put_number(output, "schemaVersion", release->schema_version, false);
    put_string(output, "applicationId", release->application_id, true);
    put_string(output, "channel", release->channel, true);
    put_string(output, "version", release->version, true);
    put_string(output, "publishedAt", release->published_at, true);
    if (release->notes_url) put_string(output, "notesUrl", release->notes_url, true);
    pam_buf_append_str(output, ",\"artifacts\":[");
    for (size_t index = 0; index < release->artifact_count; index++) {
        const pam_artifact *artifact = &release->artifacts[index];
        if (index) pam_buf_push(output, ',');
        pam_buf_push(output, '{');
        put_number(output, "platform", artifact->platform, false);
        put_string(output, "architecture", artifact->architecture, true);
        put_number(output, "kind", artifact->kind, true);
        put_string(output, "url", artifact->url, true);
        put_number(output, "bytes", artifact->bytes, true);
        put_string(output, "sha256", artifact->sha256, true);
        pam_buf_push(output, '}');
    }
    pam_buf_push(output, ']');
    if (release->has_expiry) put_number(output, "expiresAtUnix", release->expires_at_unix, true);
    pam_buf_push(output, '}');
}

void pam_signed_release_serialize(const pam_signed_release *feed, pam_buf *output) {
    pam_buf_append_str(output, "{\"release\":");
    pam_release_serialize(&feed->release, output);
    put_string(output, "signature", feed->signature, true);
    pam_buf_push(output, '}');
}

/* ---- validation and signatures --------------------------------------------------------- */

static const char *platform_keyword(uint8_t platform) {
    return platform == 1 ? "linux" : platform == 2 ? "windows" : "macos";
}

static const char *kind_keyword(uint8_t kind) { return kind == 1 ? "portable" : "installer"; }

static char *validate_artifact(const pam_artifact *artifact) {
    char *error = pam_validate_channel(artifact->architecture, "update architecture");
    if (!error) error = pam_validate_update_url(artifact->url, "update artifact URL");
    if (!error && artifact->bytes == 0) error = pam_strdup("update artifact size must be greater than zero");
    if (!error) error = pam_validate_lower_hex(artifact->sha256, 64, "update artifact SHA-256");
    return error;
}

char *pam_release_validate(const pam_release *release) {
    if (release->schema_version != PAM_FEED_VERSION)
        return pam_format("update feed schema %u is unsupported; expected %d", release->schema_version, PAM_FEED_VERSION);
    char *error = pam_validate_identifier(release->application_id);
    if (!error) error = pam_validate_channel(release->channel, "update channel");
    if (!error) error = pam_validate_version(release->version);
    if (!error) error = pam_validate_text(release->published_at, "update publication timestamp", 64, false);
    if (!error && release->notes_url) error = pam_validate_update_url(release->notes_url, "update notes URL");
    if (!error && release->artifact_count == 0) error = pam_strdup("update release must contain at least one artifact");
    if (!error && release->has_expiry && release->expires_at_unix == 0)
        error = pam_strdup("update feed expiry must be a positive Unix time");
    for (size_t index = 0; !error && index < release->artifact_count; index++) {
        const pam_artifact *artifact = &release->artifacts[index];
        error = validate_artifact(artifact);
        for (size_t at = 0; !error && at < index; at++) {
            const pam_artifact *other = &release->artifacts[at];
            if (other->platform == artifact->platform && other->kind == artifact->kind &&
                !strcmp(other->architecture, artifact->architecture)) {
                error = pam_format("update artifact target %s/%s (%s) is duplicated", platform_keyword(artifact->platform),
                                   artifact->architecture, kind_keyword(artifact->kind));
            }
        }
    }
    return error;
}

static char *decode_hex(const char *value, size_t bytes, const char *label, uint8_t *output) {
    if (strlen(value) != bytes * 2) return pam_format("The %s has an invalid length.", label);
    if (!pam_unhex_lower(value, bytes * 2, output, bytes)) return pam_format("The %s is not lowercase hexadecimal.", label);
    return NULL;
}

char *pam_verify_signed_feed(const pam_signed_release *feed, const char *public_key) {
    char *error = pam_release_validate(&feed->release);
    if (error) {
        char *message = pam_format("The update feed is invalid: %s", error);
        free(error);
        return message;
    }
    uint8_t key[32], signature[64];
    if ((error = decode_hex(public_key, 32, "update public key", key))) return error;
    if ((error = decode_hex(feed->signature, 64, "update signature", signature))) return error;
    if (!pam_ed25519_key_valid(key)) return pam_strdup("The configured Ed25519 update public key is invalid.");
    pam_buf payload = {0};
    pam_release_serialize(&feed->release, &payload);
    bool valid = pam_ed25519_verify_strict(key, signature, payload.data, payload.length);
    pam_buf_free(&payload);
    return valid ? NULL : pam_strdup("The update feed signature did not verify.");
}

/* ---- versions ------------------------------------------------------------------------------ */

/* Rust's `str::parse::<u64>`: digits with an optional leading '+'. */
static bool parse_u64(const char *text, size_t length, uint64_t *value) {
    size_t at = 0;
    if (length && text[0] == '+') at = 1;
    if (at == length) return false;
    uint64_t result = 0;
    for (; at < length; at++) {
        if (text[at] < '0' || text[at] > '9') return false;
        uint64_t digit = (uint64_t)(text[at] - '0');
        if (result > (UINT64_MAX - digit) / 10) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}

static int compare_bytes(const char *left, size_t left_length, const char *right, size_t right_length) {
    size_t shorter = left_length < right_length ? left_length : right_length;
    int order = memcmp(left, right, shorter);
    if (order) return order < 0 ? -1 : 1;
    return left_length < right_length ? -1 : left_length > right_length;
}

/* The `index`-th piece of `text` split at `separator` (Rust's split). */
static bool piece(const char *text, size_t length, char separator, size_t index, const char **start, size_t *size) {
    size_t at = 0, current = 0;
    for (;;) {
        size_t end = at;
        while (end < length && text[end] != separator) end++;
        if (current == index) {
            *start = text + at;
            *size = end - at;
            return true;
        }
        if (end == length) return false;
        at = end + 1;
        current++;
    }
}

static int compare_prerelease(const char *left, size_t left_length, const char *right, size_t right_length) {
    for (size_t index = 0;; index++) {
        const char *l = NULL, *r = NULL;
        size_t ls = 0, rs = 0;
        bool has_left = piece(left, left_length, '.', index, &l, &ls);
        bool has_right = piece(right, right_length, '.', index, &r, &rs);
        if (has_left && has_right) {
            uint64_t a, b;
            bool la = parse_u64(l, ls, &a), lb = parse_u64(r, rs, &b);
            int order;
            if (la && lb) order = a < b ? -1 : a > b;
            else if (la) order = -1;
            else if (lb) order = 1;
            else order = compare_bytes(l, ls, r, rs);
            if (order) return order;
        } else if (has_left) {
            return 1;
        } else if (has_right) {
            return -1;
        } else {
            return 0;
        }
    }
}

int pam_compare_versions(const char *left, const char *right) {
    const char *sides[2] = {left, right};
    size_t core_length[2];
    const char *pre[2] = {NULL, NULL};
    size_t pre_length[2] = {0, 0};
    for (int side = 0; side < 2; side++) {
        const char *version = sides[side];
        size_t length = strcspn(version, "+");
        const char *dash = memchr(version, '-', length);
        if (dash) {
            core_length[side] = (size_t)(dash - version);
            pre[side] = dash + 1;
            pre_length[side] = length - core_length[side] - 1;
        } else {
            core_length[side] = length;
        }
    }
    size_t parts[2];
    for (int side = 0; side < 2; side++) {
        parts[side] = 1;
        for (size_t at = 0; at < core_length[side]; at++) parts[side] += sides[side][at] == '.';
    }
    size_t count = parts[0] > parts[1] ? parts[0] : parts[1];
    for (size_t index = 0; index < count; index++) {
        const char *l = "0", *r = "0";
        size_t ls = 1, rs = 1;
        if (index < parts[0]) piece(left, core_length[0], '.', index, &l, &ls);
        if (index < parts[1]) piece(right, core_length[1], '.', index, &r, &rs);
        uint64_t a, b;
        int order;
        if (parse_u64(l, ls, &a) && parse_u64(r, rs, &b)) order = a < b ? -1 : a > b;
        else order = compare_bytes(l, ls, r, rs);
        if (order) return order;
    }
    if (!pre[0] && pre[1]) return 1;
    if (pre[0] && !pre[1]) return -1;
    if (pre[0] && pre[1]) return compare_prerelease(pre[0], pre_length[0], pre[1], pre_length[1]);
    return 0;
}

/* ---- helpers --------------------------------------------------------------------------------- */

static char *display(const char *path) {
    pam_buf text = {0};
    pam_buf_utf8_lossy(&text, (const uint8_t *)path, strlen(path));
    return pam_buf_take_string(&text);
}

static char *io_error(const char *prefix, int code) {
    char *reason = pam_os_error(code);
    char *message = pam_format("%s: %s", prefix, reason);
    free(reason);
    return message;
}

static uint64_t unix_now(void) { return (uint64_t)time(NULL); }

/* `.{name}{suffix}` beside the bundle. */
static char *beside(const char *bundle, const char *suffix, char **error) {
    char *parent = pam_path_parent(bundle);
    if (!parent) {
        *error = pam_strdup("the installed bundle has no parent");
        return NULL;
    }
    size_t length;
    const char *name = pam_path_file_name(bundle, &length);
    if (!name) {
        free(parent);
        *error = pam_strdup("the installed bundle has no file name");
        return NULL;
    }
    pam_buf file = {0};
    pam_buf_push(&file, '.');
    pam_buf_utf8_lossy(&file, (const uint8_t *)name, length);
    pam_buf_append_str(&file, suffix);
    char *file_name = pam_buf_take_string(&file);
    char *path = pam_path_join(parent, file_name);
    free(file_name);
    free(parent);
    return path;
}

static bool write_whole(const char *path, int flags, const void *bytes, size_t length, bool sync, int *code) {
    int fd = pam_open(path, flags | O_WRONLY | O_CLOEXEC, 0666);
    if (fd < 0) {
        *code = errno;
        return false;
    }
    size_t written = 0;
    while (written < length) {
        ssize_t count = write(fd, (const uint8_t *)bytes + written, length - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            *code = count < 0 ? errno : EIO;
            close(fd);
            return false;
        }
        written += (size_t)count;
    }
    if (sync && fsync(fd) != 0) {
        *code = errno;
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

/* atomic_write(path, contents, force = true) */
static char *atomic_write(const char *path, const void *contents, size_t length) {
    char *parent = pam_path_parent(path);
    if (!parent || !*parent) {
        free(parent);
        parent = pam_strdup(".");
    }
    if (!pam_is_dir(parent)) {
        char *shown = display(parent);
        char *message = pam_format("update feed directory does not exist: %s", shown);
        free(shown);
        free(parent);
        return message;
    }
    uint8_t entropy[8];
    if (!pam_random(entropy, sizeof entropy)) {
        free(parent);
        return pam_strdup("cannot create the feed staging path: getrandom failed");
    }
    char name[32] = ".pam-feed-";
    pam_hex_lower(entropy, 8, name + strlen(name));
    char *temporary = pam_path_join(parent, name);
    free(parent);
    int code = 0;
    char *message = NULL;
    if (!write_whole(temporary, O_CREAT | O_TRUNC, contents, length, false, &code)) {
        message = io_error("cannot write the update feed staging file", code);
    } else if (pam_rename(temporary, path) != 0) {
        message = io_error("cannot publish the update feed atomically", errno);
    }
    free(temporary);
    return message;
}

/* ---- freshness -------------------------------------------------------------------------------- */

char *pam_check_feed_freshness(const pam_release *release, uint64_t now, const char *watermark) {
    if (release->has_expiry && release->expires_at_unix <= now) {
        return pam_format("The update feed expired (expiresAtUnix %llu); the server is serving an outdated feed.",
                          (unsigned long long)release->expires_at_unix);
    }
    if (!watermark) return NULL;
    pam_buf recorded = {0};
    char *seen = NULL;
    if (pam_read_file(watermark, SIZE_MAX, &recorded) == 0 && pam_utf8_valid(recorded.data, recorded.length) &&
        !memchr(recorded.data, 0, recorded.length)) {
        pam_buf_push(&recorded, 0);
        char *text = (char *)recorded.data;
        /* trim_end: Unicode whitespace */
        size_t end = recorded.length - 1;
        while (end > 0) {
            size_t start = end - 1;
            while (start > 0 && ((uint8_t)text[start] & 0xc0) == 0x80) start--;
            size_t at = start;
            uint32_t c = pam_utf8_next(text, &at);
            if (!pam_char_is_whitespace(c)) break;
            end = start;
        }
        text[end] = 0;
        char *newline = strchr(text, '\n');
        if (newline) {
            *newline = 0;
            const char *version = newline + 1;
            char *invalid = pam_validate_version(version);
            if (!strcmp(text, release->channel) && !invalid) seen = pam_strdup(version);
            free(invalid);
        }
    }
    pam_buf_free(&recorded);
    if (seen) {
        int order = pam_compare_versions(release->version, seen);
        if (order < 0) {
            char *message = pam_format(
                "The update feed offers %s, older than %s offered before; refusing a replayed feed.", release->version, seen);
            free(seen);
            return message;
        }
        free(seen);
        if (order == 0) return NULL;
    }
    char *contents = pam_format("%s\n%s\n", release->channel, release->version);
    free(atomic_write(watermark, contents, strlen(contents)));
    free(contents);
    return NULL;
}

/* ---- the running updater ------------------------------------------------------------------------ */

const char *pam_update_status_keyword(pam_update_status status) {
    static const char *const words[] = {"disabled", "idle",  "checking",   "available", "downloading",
                                        "ready",    "applying", "up-to-date", "failed"};
    return words[status];
}

static bool busy(pam_update_status status) {
    return status == PAM_UPDATE_CHECKING || status == PAM_UPDATE_DOWNLOADING || status == PAM_UPDATE_APPLYING;
}

void pam_snapshot_free(pam_snapshot *snapshot) {
    free(snapshot->current_version);
    free(snapshot->available_version);
    free(snapshot->notes_url);
    free(snapshot->error);
    memset(snapshot, 0, sizeof *snapshot);
}

static char *copy_or_null(const char *text) { return text ? pam_strdup(text) : NULL; }

static pam_snapshot snapshot_copy(const pam_snapshot *source) {
    pam_snapshot copy = *source;
    copy.current_version = copy_or_null(source->current_version);
    copy.available_version = copy_or_null(source->available_version);
    copy.notes_url = copy_or_null(source->notes_url);
    copy.error = copy_or_null(source->error);
    return copy;
}

static bool same_text(const char *left, const char *right) {
    return (!left && !right) || (left && right && !strcmp(left, right));
}

static bool snapshot_equal(const pam_snapshot *left, const pam_snapshot *right) {
    return left->status == right->status && same_text(left->current_version, right->current_version) &&
           same_text(left->available_version, right->available_version) &&
           left->downloaded_bytes == right->downloaded_bytes && left->total_bytes == right->total_bytes &&
           same_text(left->notes_url, right->notes_url) && same_text(left->error, right->error);
}

typedef struct candidate {
    pam_artifact artifact;
    char *version;
    char *notes_url;
} candidate;

struct pam_updater {
    char *application_id;
    pam_update_config *config;
    pam_installed *installed;
    pam_http_client *client;
    pthread_mutex_t lock;
    pam_snapshot snapshot;
    candidate *candidate;
    char *archive;
    pam_snapshot_listener listener;
    void *listener_context;
    atomic_bool never_cancelled;
};

static void candidate_free(candidate *c) {
    if (!c) return;
    free(c->artifact.architecture);
    free(c->artifact.url);
    free(c->artifact.sha256);
    free(c->version);
    free(c->notes_url);
    free(c);
}

static candidate *candidate_copy(const candidate *c) {
    if (!c) return NULL;
    candidate *copy = pam_xcalloc(1, sizeof *copy);
    copy->artifact = c->artifact;
    copy->artifact.architecture = pam_strdup(c->artifact.architecture);
    copy->artifact.url = pam_strdup(c->artifact.url);
    copy->artifact.sha256 = pam_strdup(c->artifact.sha256);
    copy->version = pam_strdup(c->version);
    copy->notes_url = copy_or_null(c->notes_url);
    return copy;
}

pam_updater *pam_updater_new(const char *application_id, const char *current_version, pam_update_config *config,
                             pam_installed *installed, pam_http_client *client, pam_snapshot_listener listener,
                             void *listener_context) {
    pam_updater *updater = pam_xcalloc(1, sizeof *updater);
    updater->application_id = pam_strdup(application_id);
    updater->config = config;
    updater->installed = installed;
    updater->client = client;
    pthread_mutex_init(&updater->lock, NULL);
    updater->snapshot.status = config ? PAM_UPDATE_IDLE : PAM_UPDATE_DISABLED;
    updater->snapshot.current_version = pam_strdup(current_version);
    updater->listener = listener;
    updater->listener_context = listener_context;
    atomic_init(&updater->never_cancelled, false);
    return updater;
}

void pam_updater_free(pam_updater *updater) {
    if (!updater) return;
    free(updater->application_id);
    pam_update_config_free(updater->config);
    if (updater->installed) {
        pam_installed_free(updater->installed);
        free(updater->installed);
    }
    pthread_mutex_destroy(&updater->lock);
    pam_snapshot_free(&updater->snapshot);
    candidate_free(updater->candidate);
    free(updater->archive);
    free(updater);
}

int pam_updater_policy(pam_updater *updater) { return updater->config ? (int)updater->config->policy : -1; }

pam_snapshot pam_updater_snapshot(pam_updater *updater) {
    pthread_mutex_lock(&updater->lock);
    pam_snapshot copy = snapshot_copy(&updater->snapshot);
    pthread_mutex_unlock(&updater->lock);
    return copy;
}

typedef void (*change_fn)(pam_updater *updater, void *data);

/* Applies `change` and tells the listener when the snapshot differs. */
static pam_snapshot change(pam_updater *updater, change_fn apply, void *data) {
    pthread_mutex_lock(&updater->lock);
    pam_snapshot before = snapshot_copy(&updater->snapshot);
    apply(updater, data);
    pam_snapshot after = snapshot_copy(&updater->snapshot);
    pthread_mutex_unlock(&updater->lock);
    if (!snapshot_equal(&before, &after) && updater->listener) updater->listener(updater->listener_context, &after);
    pam_snapshot_free(&before);
    return after;
}

static void set_text(char **slot, const char *value) {
    free(*slot);
    *slot = copy_or_null(value);
}

typedef struct begin_data {
    pam_update_status next;
    bool was_busy;
} begin_data;

static void begin_change(pam_updater *updater, void *data) {
    begin_data *begin = data;
    begin->was_busy = busy(updater->snapshot.status);
    if (begin->was_busy) return;
    updater->snapshot.status = begin->next;
    set_text(&updater->snapshot.error, NULL);
    if (begin->next == PAM_UPDATE_DOWNLOADING) updater->snapshot.downloaded_bytes = 0;
}

static char *begin(pam_updater *updater, pam_update_status next) {
    begin_data data = {next, false};
    pam_snapshot after = change(updater, begin_change, &data);
    pam_snapshot_free(&after);
    return data.was_busy ? pam_strdup("Another update operation is already running.") : NULL;
}

static void fail_change(pam_updater *updater, void *data) {
    updater->snapshot.status = PAM_UPDATE_FAILED;
    set_text(&updater->snapshot.error, data);
}

static char *fail(pam_updater *updater, char *error) {
    pam_snapshot after = change(updater, fail_change, error);
    pam_snapshot_free(&after);
    return error;
}

/* redirect_target */
static char *redirect_target(const char *current, const char *location) {
    if (strstr(location, "://")) return pam_strdup(location);
    if (location[0] != '/' || location[1] == '/') return NULL;
    const char *separator = strstr(current, "://");
    if (!separator) return NULL;
    const char *rest = separator + 3;
    size_t authority = strcspn(rest, "/?#");
    return pam_format("%.*s://%.*s%s", (int)(separator - current), current, (int)authority, rest, location);
}

/* Updater::get: 0 and the response, or the message. */
static char *get(pam_updater *updater, const char *start, const char *label, uint64_t total_timeout_ms,
                 pam_http_response *response) {
    char *url = pam_strdup(start);
    for (int attempt = 0; attempt <= MAX_REDIRECTS; attempt++) {
        char *invalid = pam_validate_update_url(url, label);
        if (invalid) {
            char *message = pam_format("Cannot fetch the %s: %s", label, invalid);
            free(invalid);
            free(url);
            return message;
        }
        pam_http_request request = pam_http_get(url);
        request.connect_timeout_ms = NETWORK_TIMEOUT_MS;
        request.read_timeout_ms = NETWORK_TIMEOUT_MS;
        request.total_timeout_ms = total_timeout_ms;
        char *error = NULL;
        if (!updater->client ||
            updater->client->send(updater->client, &request, NULL, NULL, &updater->never_cancelled, response, &error) != 0) {
            char *message = pam_format("Cannot fetch the %s: %s", label, error ? error : "no HTTP client");
            free(error);
            free(url);
            return message;
        }
        uint16_t status = response->status;
        if (status == 200) {
            free(url);
            return NULL;
        }
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            const char *location = pam_http_response_header(response, "location");
            char *next = location ? redirect_target(url, location) : NULL;
            char *message = NULL;
            if (!location) message = pam_format("Cannot fetch the %s: redirect without a location", label);
            else if (!next) message = pam_format("Cannot fetch the %s: unsupported redirect", label);
            pam_http_response_free(response);
            free(url);
            if (message) return message;
            url = next;
            continue;
        }
        pam_http_response_free(response);
        free(url);
        return pam_format("Cannot fetch the %s: the server answered %u", label, status);
    }
    free(url);
    return pam_format("Cannot fetch the %s: too many redirects", label);
}

static char *check_inner(pam_updater *updater, candidate **found) {
    *found = NULL;
    const pam_update_config *config = updater->config;
    pam_http_response response;
    char *error = get(updater, config->endpoint, "update feed", NETWORK_TIMEOUT_MS, &response);
    if (error) return error;
    pam_buf bytes = {0};
    uint8_t buffer[16 * 1024];
    while (bytes.length <= MAX_FEED_BYTES) {
        size_t wanted = MAX_FEED_BYTES + 1 - bytes.length;
        char *reason = NULL;
        long count = pam_http_body_read(response.body, buffer, wanted < sizeof buffer ? wanted : sizeof buffer, &reason);
        if (count < 0) {
            error = pam_format("Cannot read the update feed: %s", reason);
            free(reason);
            break;
        }
        if (count == 0) break;
        pam_buf_append(&bytes, buffer, (size_t)count);
    }
    pam_http_response_free(&response);
    if (!error && bytes.length > MAX_FEED_BYTES) error = pam_strdup("The update feed is larger than one MiB.");
    pam_signed_release feed = {0};
    if (!error) {
        char *reason = pam_signed_release_parse(bytes.data, bytes.length, &feed);
        if (reason) {
            error = pam_format("The update feed is not valid: %s", reason);
            free(reason);
        }
    }
    pam_buf_free(&bytes);
    if (error) return error;
    error = pam_verify_signed_feed(&feed, config->public_key);
    if (!error && strcmp(feed.release.application_id, updater->application_id) != 0)
        error = pam_strdup("The signed release belongs to a different application.");
    if (!error && strcmp(feed.release.channel, config->channel) != 0)
        error = pam_strdup("The signed release belongs to a different update channel.");
    if (!error) {
        char *watermark = NULL;
        if (updater->installed) {
            char *ignored = NULL;
            watermark = beside(updater->installed->root, ".update-feed-seen", &ignored);
            free(ignored);
        }
        error = pam_check_feed_freshness(&feed.release, unix_now(), watermark);
        free(watermark);
    }
    if (!error) {
        pthread_mutex_lock(&updater->lock);
        char *current = pam_strdup(updater->snapshot.current_version);
        pthread_mutex_unlock(&updater->lock);
        bool newer = pam_compare_versions(feed.release.version, current) > 0;
        free(current);
        if (newer) {
            const pam_artifact *match = NULL;
            for (size_t index = 0; index < feed.release.artifact_count; index++) {
                const pam_artifact *artifact = &feed.release.artifacts[index];
                if (artifact->platform == PLATFORM && !strcmp(artifact->architecture, ARCH) && artifact->kind == 1) {
                    match = artifact;
                    break;
                }
            }
            if (!match) {
                error = pam_format("Release %s has no portable artifact for %s/%s.", feed.release.version, OS, ARCH);
            } else {
                candidate *c = pam_xcalloc(1, sizeof *c);
                c->artifact = *match;
                c->artifact.architecture = pam_strdup(match->architecture);
                c->artifact.url = pam_strdup(match->url);
                c->artifact.sha256 = pam_strdup(match->sha256);
                c->version = pam_strdup(feed.release.version);
                c->notes_url = copy_or_null(feed.release.notes_url);
                *found = c;
            }
        }
    }
    pam_signed_release_free(&feed);
    return error;
}

static void checked_change(pam_updater *updater, void *data) {
    candidate *c = data;
    free(updater->archive);
    updater->archive = NULL;
    set_text(&updater->snapshot.error, NULL);
    updater->snapshot.downloaded_bytes = 0;
    candidate_free(updater->candidate);
    if (c) {
        updater->snapshot.status = PAM_UPDATE_AVAILABLE;
        set_text(&updater->snapshot.available_version, c->version);
        updater->snapshot.total_bytes = c->artifact.bytes;
        set_text(&updater->snapshot.notes_url, c->notes_url);
        updater->candidate = candidate_copy(c);
    } else {
        updater->snapshot.status = PAM_UPDATE_UP_TO_DATE;
        set_text(&updater->snapshot.available_version, NULL);
        updater->snapshot.total_bytes = 0;
        set_text(&updater->snapshot.notes_url, NULL);
        updater->candidate = NULL;
    }
}

char *pam_updater_check(pam_updater *updater, pam_snapshot *snapshot) {
    if (!updater->config) return pam_strdup("Updates are not configured for this application.");
    char *error = begin(updater, PAM_UPDATE_CHECKING);
    if (error) return error;
    candidate *found = NULL;
    error = check_inner(updater, &found);
    if (error) return fail(updater, error);
    *snapshot = change(updater, checked_change, found);
    candidate_free(found);
    return NULL;
}

static char *safe_path_segment(const char *value) {
    pam_buf out = {0};
    for (size_t at = 0; value[at];) {
        uint32_t c = pam_utf8_next(value, &at);
        bool keep = c < 0x80 && (((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                                 c == '-' || c == '_');
        pam_buf_push(&out, keep ? (uint8_t)c : '_');
    }
    return pam_buf_take_string(&out);
}

typedef struct stage_entry {
    struct timespec modified;
    bool has_modified;
    char *name, *path;
} stage_entry;

static int compare_stages(const void *left_pointer, const void *right_pointer) {
    const stage_entry *left = left_pointer, *right = right_pointer;
    /* right.modified.cmp(left.modified), then right.name.cmp(left.name) */
    if (left->has_modified != right->has_modified) return left->has_modified ? -1 : 1;
    if (left->has_modified) {
        if (left->modified.tv_sec != right->modified.tv_sec) return left->modified.tv_sec > right->modified.tv_sec ? -1 : 1;
        if (left->modified.tv_nsec != right->modified.tv_nsec)
            return left->modified.tv_nsec > right->modified.tv_nsec ? -1 : 1;
    }
    return -strcmp(left->name, right->name);
}

static char *prune_update_stages(const char *parent, const char *application_id) {
    char *safe = safe_path_segment(application_id);
    char *prefix = pam_format(".pam-update-%s-", safe);
    free(safe);
    errno = 0;
    char **names = pam_list_dir(parent);
    if (!names) {
        free(prefix);
        return io_error("Cannot inspect the update staging parent", errno ? errno : EIO);
    }
    stage_entry *stages = NULL;
    size_t count = 0;
    for (char **name = names; *name; name++) {
        if (!pam_utf8_valid((const uint8_t *)*name, strlen(*name)) || !pam_starts_with(*name, prefix)) continue;
        char *path = pam_path_join(parent, *name);
        struct stat status;
        if (pam_lstat(path, &status) != 0 || !S_ISDIR(status.st_mode)) {
            free(path);
            continue;
        }
        stages = pam_xrealloc(stages, (count + 1) * sizeof *stages);
        stages[count].has_modified = pam_modified(path, &stages[count].modified);
        stages[count].name = pam_strdup(*name);
        stages[count].path = path;
        count++;
    }
    pam_string_list_free(names);
    free(prefix);
    qsort(stages, count, sizeof *stages, compare_stages);
    char *error = NULL;
    for (size_t index = MAX_RETAINED_UPDATE_STAGES; index < count && !error; index++) {
        int code = pam_remove_dir_all(stages[index].path);
        if (code) {
            char *reason = pam_os_error(code);
            char *shown = display(stages[index].path);
            error = pam_format("Cannot remove the stale update stage %s: %s", shown, reason);
            free(shown);
            free(reason);
        }
    }
    for (size_t index = 0; index < count; index++) {
        free(stages[index].name);
        free(stages[index].path);
    }
    free(stages);
    return error;
}

static char *update_stage(const char *parent, const char *application_id, const char *version, char **stage_path) {
    char *error = prune_update_stages(parent, application_id);
    if (error) return error;
    uint8_t entropy[8];
    if (!pam_random(entropy, sizeof entropy)) return pam_strdup("Cannot create the update staging name: getrandom failed");
    char hex[17];
    pam_hex_lower(entropy, 8, hex);
    char *safe_id = safe_path_segment(application_id), *safe_version = safe_path_segment(version);
    char *name = pam_format(".pam-update-%s-%s-%s", safe_id, safe_version, hex);
    free(safe_id);
    free(safe_version);
    char *path = pam_path_join(parent, name);
    free(name);
    if (pam_make_dir(path, 0777) != 0) {
        free(path);
        return io_error("Cannot create the update staging directory", errno);
    }
    *stage_path = path;
    return NULL;
}

static void progress_change(pam_updater *updater, void *data) { updater->snapshot.downloaded_bytes = *(uint64_t *)data; }

static char *download_inner(pam_updater *updater, const candidate *c, char **archive_path) {
    char *parent = updater->installed ? pam_path_parent(updater->installed->root) : NULL;
    if (!parent) {
        const char *temporary = pam_env("TMPDIR");
        parent = pam_strdup(temporary ? temporary : "/tmp");
    }
    char *stage = NULL;
    char *error = update_stage(parent, updater->application_id, c->version, &stage);
    free(parent);
    if (error) return error;
    char *archive = pam_path_join(stage, ARCHIVE_NAME);
    free(stage);
    uint64_t expected = c->artifact.bytes;
    pam_http_response response;
    if ((error = get(updater, c->artifact.url, "update artifact", 0, &response))) {
        free(archive);
        return error;
    }
    if (response.has_content_length && response.content_length != expected) {
        pam_http_response_free(&response);
        free(archive);
        return pam_strdup("The update server returned an unexpected artifact size.");
    }
    int fd = pam_open(archive, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) {
        pam_http_response_free(&response);
        free(archive);
        return io_error("Cannot create the update staging file", errno);
    }
    pam_sha256_ctx digest;
    pam_sha256_init(&digest);
    uint64_t total = 0, reported = 0;
    uint8_t *buffer = pam_xmalloc(128 * 1024);
    for (;;) {
        char *reason = NULL;
        long count = pam_http_body_read(response.body, buffer, 128 * 1024, &reason);
        if (count == 0) break;
        if (count < 0) {
            error = pam_format("The update download was interrupted: %s", reason);
            free(reason);
            break;
        }
        total += (uint64_t)count;
        if (total > expected) {
            error = pam_strdup("The downloaded update is larger than its signed size.");
            break;
        }
        size_t written = 0;
        while (written < (size_t)count) {
            ssize_t n = write(fd, buffer + written, (size_t)count - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                error = io_error("Cannot write the update staging file", n < 0 ? errno : EIO);
                break;
            }
            written += (size_t)n;
        }
        if (error) break;
        pam_sha256_update(&digest, buffer, (size_t)count);
        uint64_t percent = (total > UINT64_MAX / 100 ? UINT64_MAX : total * 100) / expected;
        if (percent != reported) {
            reported = percent;
            pam_snapshot after = change(updater, progress_change, &total);
            pam_snapshot_free(&after);
        }
    }
    free(buffer);
    pam_http_response_free(&response);
    if (!error && fsync(fd) != 0) error = io_error("Cannot flush the update staging file", errno);
    close(fd);
    if (!error) {
        uint8_t raw[32];
        char hex[65];
        pam_sha256_final(&digest, raw);
        pam_hex_lower(raw, 32, hex);
        if (total != expected || strcmp(hex, c->artifact.sha256) != 0)
            error = pam_strdup("The downloaded update does not match its signed size and SHA-256 digest.");
    }
    if (error) {
        free(archive);
        return error;
    }
    *archive_path = archive;
    return NULL;
}

typedef struct ready_data {
    const char *archive;
    uint64_t bytes;
} ready_data;

static void ready_change(pam_updater *updater, void *data) {
    ready_data *ready = data;
    set_text(&updater->archive, ready->archive);
    updater->snapshot.status = PAM_UPDATE_READY;
    updater->snapshot.downloaded_bytes = ready->bytes;
    set_text(&updater->snapshot.error, NULL);
}

char *pam_updater_download(pam_updater *updater, pam_snapshot *snapshot) {
    pthread_mutex_lock(&updater->lock);
    candidate *c = candidate_copy(updater->candidate);
    pthread_mutex_unlock(&updater->lock);
    if (!c) return pam_strdup("No update is available. Check for updates first.");
    char *error = begin(updater, PAM_UPDATE_DOWNLOADING);
    if (error) {
        candidate_free(c);
        return error;
    }
    char *archive = NULL;
    error = download_inner(updater, c, &archive);
    if (error) {
        candidate_free(c);
        return fail(updater, error);
    }
    ready_data ready = {archive, c->artifact.bytes};
    *snapshot = change(updater, ready_change, &ready);
    free(archive);
    candidate_free(c);
    return NULL;
}

/* Starts `program` detached with `arguments`, in `directory`, with no
 * stdio when `quiet`: 0, or an error for pam_os_error. */
static int spawn(const char *program, const char *const arguments[], const char *directory, bool quiet) {
    pam_command command = {.program = program, .arguments = arguments, .directory = directory};
    if (quiet) command.in = command.out = command.err = PAM_STDIO_NULL;
    pam_process *child = NULL;
    int code = pam_process_spawn(&command, &child);
    pam_process_free(child);
    return code;
}

static char *launch_apply_helper(const pam_installed *installed, const char *archive, const char *sha256,
                                 uint32_t parent_pid) {
    char *current = pam_current_exe();
    if (!current) return io_error("Cannot locate the PAM Desktop host", errno);
    char *stage = pam_path_parent(archive);
    if (!stage) {
        free(current);
        return pam_strdup("The update staging path has no parent.");
    }
#ifdef _WIN32
    char *helper = pam_path_join(stage, "pam-desktop-update.exe");
#else
    char *helper = pam_path_join(stage, "pam-desktop-update");
#endif
    free(stage);
    int code = pam_copy_file(current, helper);
    free(current);
    if (code) {
        free(helper);
        return io_error("Cannot prepare the update helper", code);
    }
    char pid[16];
    snprintf(pid, sizeof pid, "%u", parent_pid);
    const char *arguments[13] = {"apply-update", "--parent", pid, "--bundle", installed->root,
                                 "--archive", archive, "--sha256", sha256, NULL};
    if (installed->launcher) {
        arguments[9] = "--launcher";
        arguments[10] = installed->launcher;
        arguments[11] = NULL;
    }
    char *directory = pam_path_parent(installed->root);
    code = spawn(helper, arguments, directory ? directory : installed->root, true);
    free(directory);
    free(helper);
    if (code) return io_error("Cannot start the update helper", code);
    return NULL;
}

char *pam_updater_install(pam_updater *updater, pam_snapshot *snapshot) {
    pthread_mutex_lock(&updater->lock);
    char *archive = copy_or_null(updater->archive);
    candidate *c = candidate_copy(updater->candidate);
    pthread_mutex_unlock(&updater->lock);
    char *error = NULL;
    if (!archive) error = pam_strdup("No verified update has been downloaded.");
    else if (!c) error = pam_strdup("The staged update has no matching release.");
    else if (!updater->installed)
        error = pam_strdup("Updates can only be installed from a packaged PAM Desktop application.");
    if (!error) error = begin(updater, PAM_UPDATE_APPLYING);
    if (!error) {
        error = launch_apply_helper(updater->installed, archive, c->artifact.sha256, pam_current_pid());
        if (error) error = fail(updater, error);
        else *snapshot = pam_updater_snapshot(updater);
    }
    free(archive);
    candidate_free(c);
    return error;
}

static bool rejected_release(const char *bundle, const char *sha256) {
    char *ignored = NULL;
    char *path = beside(bundle, ".rejected-update", &ignored);
    free(ignored);
    if (!path) return false;
    pam_buf recorded = {0};
    bool same = pam_read_file(path, SIZE_MAX, &recorded) == 0 && recorded.length == strlen(sha256) &&
                !memcmp(recorded.data, sha256, recorded.length);
    pam_buf_free(&recorded);
    free(path);
    return same;
}

bool pam_updater_run_policy(pam_updater *updater) {
    int policy = pam_updater_policy(updater);
    if (policy < 0 || policy == PAM_POLICY_MANUAL) return false;
    pam_snapshot snapshot;
    char *error = pam_updater_check(updater, &snapshot);
    bool available = !error && snapshot.status == PAM_UPDATE_AVAILABLE;
    if (!error) pam_snapshot_free(&snapshot);
    free(error);
    if (policy != PAM_POLICY_AUTOMATIC || !available) return false;
    pthread_mutex_lock(&updater->lock);
    candidate *c = candidate_copy(updater->candidate);
    pthread_mutex_unlock(&updater->lock);
    bool rejected = updater->installed && c && rejected_release(updater->installed->root, c->artifact.sha256);
    candidate_free(c);
    if (rejected) return false;
    error = pam_updater_download(updater, &snapshot);
    if (error) {
        free(error);
        return false;
    }
    pam_snapshot_free(&snapshot);
    error = pam_updater_install(updater, &snapshot);
    if (error) {
        free(error);
        return false;
    }
    pam_snapshot_free(&snapshot);
    return true;
}

/* ---- apply-update ---------------------------------------------------------------------------------- */

void pam_apply_options_free(pam_apply_options *options) {
    free(options->bundle);
    free(options->archive);
    free(options->sha256);
    free(options->launcher);
    memset(options, 0, sizeof *options);
}

char *pam_apply_options_parse(char *const *arguments, size_t count, pam_apply_options *options) {
    memset(options, 0, sizeof *options);
    const char *keys[64], *values[64];
    size_t pairs = 0;
    for (size_t index = 0; index < count; index++) {
        const char *key = arguments[index];
        if (!pam_utf8_valid((const uint8_t *)key, strlen(key)) || !pam_starts_with(key, "--"))
            return pam_strdup("invalid apply-update option");
        if (index + 1 >= count) return pam_format("%s requires a value", key);
        for (size_t at = 0; at < pairs; at++) {
            if (!strcmp(keys[at], key)) return pam_format("%s may only be specified once", key);
        }
        if (pairs == 64) return pam_strdup("invalid apply-update option");
        keys[pairs] = key;
        values[pairs] = arguments[++index];
        pairs++;
    }
    bool used[64] = {0};
#define TAKE(name, out)                                                    \
    do {                                                                   \
        out = NULL;                                                        \
        for (size_t slot = 0; slot < pairs; slot++) {                      \
            if (!used[slot] && !strcmp(keys[slot], name)) {                \
                used[slot] = true;                                         \
                out = values[slot];                                        \
            }                                                              \
        }                                                                  \
    } while (0)
    const char *parent, *bundle, *archive, *sha256, *launcher;
    TAKE("--parent", parent);
    if (!parent) return pam_strdup("--parent is required");
    uint64_t pid = 0;
    bool valid = pam_utf8_valid((const uint8_t *)parent, strlen(parent));
    size_t at = parent[0] == '+' ? 1 : 0;
    valid = valid && parent[at];
    for (; valid && parent[at]; at++) {
        if (parent[at] < '0' || parent[at] > '9') valid = false;
        else if ((pid = pid * 10 + (uint64_t)(parent[at] - '0')) > UINT32_MAX) valid = false;
    }
    if (!valid || pid == 0) return pam_strdup("--parent must be a positive process identifier");
    TAKE("--bundle", bundle);
    if (!bundle) return pam_strdup("--bundle is required");
    TAKE("--archive", archive);
    if (!archive) return pam_strdup("--archive is required");
    TAKE("--sha256", sha256);
    if (!sha256) return pam_strdup("--sha256 is required");
    char *invalid = pam_utf8_valid((const uint8_t *)sha256, strlen(sha256)) ? pam_validate_lower_hex(sha256, 64, "--sha256")
                                                                             : pam_strdup("invalid");
    if (invalid) {
        free(invalid);
        return pam_strdup("--sha256 must be a lowercase SHA-256 digest");
    }
    TAKE("--launcher", launcher);
#undef TAKE
    /* Rust names `values.keys().next()` of a HashMap with RandomState: with
     * two or more unknown options the one it names changes from run to run
     * (updater.rs, ApplyOptions::parse). The first one given is named here;
     * with a single unknown option both agree. */
    for (size_t index = 0; index < pairs; index++) {
        if (!used[index]) return pam_format("unknown apply-update option %s", keys[index]);
    }
    options->parent_pid = (uint32_t)pid;
    options->bundle = pam_strdup(bundle);
    options->archive = pam_strdup(archive);
    options->sha256 = pam_strdup(sha256);
    options->launcher = launcher ? pam_strdup(launcher) : NULL;
    return NULL;
}

static char *resolve_bundle_target(const char *configured, char **bundle) {
    if (!pam_path_is_absolute(configured)) return pam_strdup("the installed bundle path must be absolute");
    char *parent = pam_path_parent(configured);
    if (!parent) return pam_strdup("the installed bundle has no parent");
    char *canonical = pam_canonicalize(parent);
    free(parent);
    if (!canonical) return io_error("cannot resolve the parent of the installed bundle", errno);
    size_t length;
    const char *name = pam_path_file_name(configured, &length);
    if (!name || length == 0) {
        free(canonical);
        return pam_strdup("the installed bundle has no file name");
    }
    char *file_name = pam_strndup(name, length);
    char *path = pam_path_join(canonical, file_name);
    free(file_name);
    free(canonical);
    struct stat status;
    if (pam_lstat(path, &status) == 0 && (S_ISLNK(status.st_mode) || !S_ISDIR(status.st_mode))) {
        free(path);
        return pam_strdup("the installed bundle must be a regular directory, never a symlink");
    }
    *bundle = path;
    return NULL;
}

static char *verify_replacement(const char *root, pam_bundle_manifest *manifest) {
    if (pam_path_has_extension(root, "app")) {
#ifdef __APPLE__
        const char *arguments[] = {"--verify", "--deep", "--strict", root, NULL};
        pam_command command = {.program = "/usr/bin/codesign", .arguments = arguments};
        pam_process *child = NULL;
        int code = pam_process_spawn(&command, &child);
        if (code) return io_error("cannot start the macOS signature verification", code);
        pam_exit status;
        pam_process_wait(child, UINT64_MAX, &status);
        pam_process_free(child);
        if (!status.exited || status.code != 0) {
            char *shown = pam_exit_display(&status);
            char *message = pam_format("macOS application signature verification failed with status %s", shown);
            free(shown);
            return message;
        }
#else
        return pam_strdup("macOS application updates cannot be installed on this platform");
#endif
    }
    char *runtime = pam_bundle_runtime_directory(root);
    pam_bundle_manifest local;
    char *error = pam_bundle_verify(runtime, manifest ? manifest : &local);
    free(runtime);
    if (!error && !manifest) pam_bundle_manifest_free(&local);
    return error;
}

#ifdef _WIN32
/* `%SystemRoot%\\System32\\<name>`. */
static char *system32(const char *name) {
    const char *root = getenv("SystemRoot");
    return pam_path_join3(root && *root ? root : "C:\\Windows", "System32", name);
}
#endif

static char *process_exists(uint32_t pid, bool *exists) {
    char text[16];
    snprintf(text, sizeof text, "%u", pid);
#ifdef _WIN32
    char *filter = pam_format("PID eq %u", pid);
    const char *arguments[] = {"/FI", filter, "/NH", NULL};
    char *program = system32("tasklist.exe");
    pam_command command = {.program = program, .arguments = arguments, .in = PAM_STDIO_NULL,
                           .out = PAM_STDIO_PIPE, .err = PAM_STDIO_NULL, .hidden = true};
    pam_process *child = NULL;
    int code = pam_process_spawn(&command, &child);
    free(program);
    free(filter);
    if (code) return io_error("cannot inspect the parent process with tasklist", code);
    pam_buf output = {0};
    char chunk[4096];
    long count;
    while ((count = pam_process_read(child, chunk, sizeof chunk)) > 0) pam_buf_append(&output, chunk, (size_t)count);
    pam_process_wait(child, UINT64_MAX, NULL);
    pam_process_free(child);
    /* String::from_utf8_lossy(&stdout).contains(&pid.to_string()) */
    pam_buf lossy = {0};
    pam_buf_utf8_lossy(&lossy, output.data, output.length);
    pam_buf_push(&lossy, 0);
    *exists = strstr((const char *)lossy.data, text) != NULL;
    pam_buf_free(&lossy);
    pam_buf_free(&output);
    return NULL;
#else
    const char *arguments[] = {"-p", text, NULL};
    pam_command command = {.program = "/bin/ps", .arguments = arguments, .out = PAM_STDIO_NULL,
                           .err = PAM_STDIO_NULL};
    pam_process *child = NULL;
    int code = pam_process_spawn(&command, &child);
    if (code) return io_error("cannot inspect the parent process with ps", code);
    pam_exit status;
    pam_process_wait(child, UINT64_MAX, &status);
    pam_process_free(child);
    *exists = status.exited && status.code == 0;
    return NULL;
#endif
}

static char *wait_for_parent(uint32_t pid) {
    uint64_t started = pam_monotonic_ms();
    for (;;) {
        bool exists = false;
        char *error = process_exists(pid, &exists);
        if (error) return error;
        if (!exists) return NULL;
        if (pam_monotonic_ms() - started > PARENT_EXIT_TIMEOUT_MS)
            return pam_strdup("timed out waiting for the application to exit");
        pam_sleep_ms(250);
    }
}

static char *relaunch(const char *bundle, const char *launcher) {
    if (!launcher) return NULL;
    char *error = pam_validate_relative_path(launcher, "update relaunch path");
    if (error) return error;
    char *program = pam_path_join(bundle, launcher);
    int code = spawn(program, NULL, bundle, false);
    free(program);
    if (code) return io_error("update installed but the application could not be started again", code);
    return NULL;
}

/* Moves the installed bundle aside. The PHP worker of the old host may
 * still be exiting, and Windows refuses to move a directory with running
 * executables, so a refusal is retried for a few seconds. */
#define SWAP_ATTEMPTS 20
static int rename_when_released(const char *from, const char *to) {
    for (int attempt = 0;; attempt++) {
        int code = pam_rename(from, to);
#ifdef _WIN32
        if (code == EACCES && attempt + 1 < SWAP_ATTEMPTS) {
            pam_sleep_ms(250);
            continue;
        }
#endif
        return code;
    }
}

static char *transaction_paths(const char *bundle, char **backup, char **failed, char **transaction) {
    char *error = NULL;
    *backup = beside(bundle, ".previous", &error);
    if (error) return error;
    *failed = beside(bundle, ".failed", &error);
    *transaction = beside(bundle, ".update-transaction.json", &error);
    return error;
}

static char *write_update_transaction(const char *path, const char *sha256) {
    char *bytes = pam_format("{\"schemaVersion\":1,\"archiveSha256\":");
    pam_buf encoded = {0};
    pam_buf_append_str(&encoded, bytes);
    free(bytes);
    pj_write_string(&encoded, sha256, strlen(sha256));
    pam_buf_push(&encoded, '}');
    char *temporary = pam_format("%s.tmp.%d", path, (int)pam_current_pid());
    char *error = NULL;
    if (pam_exists(temporary) && pam_remove_file(temporary) != 0)
        error = io_error("cannot reset the update transaction staging file", errno);
    if (!error) {
        int fd = pam_open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (fd < 0) {
            error = io_error("cannot create the update transaction", errno);
        } else {
            size_t written = 0;
            int code = 0;
            while (written < encoded.length) {
                ssize_t count = write(fd, encoded.data + written, encoded.length - written);
                if (count < 0 && errno == EINTR) continue;
                if (count <= 0) {
                    code = count < 0 ? errno : EIO;
                    break;
                }
                written += (size_t)count;
            }
            if (!code && fsync(fd) != 0) code = errno;
            close(fd);
            if (code) error = io_error("cannot persist the update transaction", code);
            else if (pam_rename(temporary, path) != 0) error = io_error("cannot publish the update transaction", errno);
        }
        pam_remove_file(temporary);
    }
    free(temporary);
    pam_buf_free(&encoded);
    return error;
}

static char *read_update_transaction(const char *path, const char *expected, bool *exists) {
    *exists = false;
    struct stat status;
    if (pam_lstat(path, &status) != 0) {
        if (errno == ENOENT) return NULL;
        return io_error("cannot inspect the update transaction", errno);
    }
    if (!S_ISREG(status.st_mode) || status.st_size > MAX_TRANSACTION_BYTES)
        return pam_strdup("the update transaction is not a bounded regular file");
    pam_buf bytes = {0};
    int code = pam_read_file(path, SIZE_MAX, &bytes);
    if (code) {
        pam_buf_free(&bytes);
        return io_error("cannot read the update transaction", code);
    }
    pj_document document;
    char *reason = pjs_parse(bytes.data, bytes.length, &pam_transaction_shape, &document);
    char *error = NULL;
    if (reason) {
        error = pam_format("cannot decode the update transaction: %s", reason);
        free(reason);
    } else {
        const pj_value *version = member(document.root, &pam_transaction_shape, "schemaVersion");
        const pj_value *digest = member(document.root, &pam_transaction_shape, "archiveSha256");
        if (version->u != 1 || digest->string.length != strlen(expected) || strcmp(digest->string.text, expected))
            error = pam_strdup("the update transaction does not match the staged archive");
    }
    pj_document_free(&document);
    pam_buf_free(&bytes);
    if (!error) *exists = true;
    return error;
}

static char *scoped_directory_exists(const char *path, const char *label, bool *exists) {
    struct stat status;
    if (pam_lstat(path, &status) == 0) {
        if (S_ISDIR(status.st_mode)) {
            *exists = true;
            return NULL;
        }
        return pam_format("the %s must be a regular directory", label);
    }
    if (errno == ENOENT) {
        *exists = false;
        return NULL;
    }
    char *prefix = pam_format("cannot inspect the %s", label);
    char *error = io_error(prefix, errno);
    free(prefix);
    return error;
}

static char *remove_scoped_directory(const char *path, const char *label) {
    struct stat status;
    if (pam_lstat(path, &status) != 0) {
        char *prefix = pam_format("cannot inspect the %s", label);
        char *error = io_error(prefix, errno);
        free(prefix);
        return error;
    }
    if (!S_ISDIR(status.st_mode)) return pam_format("the %s must be a regular directory", label);
    int code = pam_remove_dir_all(path);
    if (code) {
        char *prefix = pam_format("cannot remove the %s", label);
        char *error = io_error(prefix, code);
        free(prefix);
        return error;
    }
    return NULL;
}

static char *finish(const char *transaction, const char *label) {
    if (pam_remove_file(transaction) == 0) return NULL;
    char *prefix = pam_format("cannot finish the %s transaction", label);
    char *error = io_error(prefix, errno);
    free(prefix);
    return error;
}

static char *prefixed(const char *prefix, char *error) {
    if (!error) return NULL;
    char *message = pam_format("%s: %s", prefix, error);
    free(error);
    return message;
}

/* 0 ready, 1 already installed; or the message. */
static char *reconcile_interrupted_update(const char *bundle, const char *expected, int *outcome) {
    char *backup = NULL, *failed = NULL, *transaction = NULL;
    char *error = transaction_paths(bundle, &backup, &failed, &transaction);
    bool journaled = false;
    if (!error) error = read_update_transaction(transaction, expected, &journaled);
    if (!error && !journaled) {
        if (!pam_is_dir(bundle)) error = pam_strdup("the installed bundle is missing and no recovery transaction exists");
        else *outcome = 0;
    } else if (!error) {
        bool bundle_exists = false, backup_exists = false;
        error = scoped_directory_exists(bundle, "installed bundle", &bundle_exists);
        if (!error) error = scoped_directory_exists(backup, "update recovery backup", &backup_exists);
        if (!error) {
            if (bundle_exists && backup_exists) {
                char *invalid = verify_replacement(bundle, NULL);
                if (!invalid) {
                    error = finish(transaction, "recovered update");
                    *outcome = 1;
                } else {
                    free(invalid);
                    error = prefixed("the update backup cannot be recovered", verify_replacement(backup, NULL));
                    if (!error && pam_exists(failed)) error = remove_scoped_directory(failed, "failed update bundle");
                    if (!error && pam_rename(bundle, failed) != 0)
                        error = io_error("cannot quarantine the interrupted replacement", errno);
                    if (!error && pam_rename(backup, bundle) != 0)
                        error = io_error("cannot restore the interrupted update backup", errno);
                    if (!error) error = finish(transaction, "update rollback");
                    *outcome = 0;
                }
            } else if (backup_exists) {
                error = prefixed("the update backup cannot be recovered", verify_replacement(backup, NULL));
                if (!error && pam_rename(backup, bundle) != 0)
                    error = io_error("cannot restore the interrupted update backup", errno);
                if (!error) error = finish(transaction, "update recovery");
                *outcome = 0;
            } else if (bundle_exists) {
                error = prefixed("the installed bundle cannot resume the update", verify_replacement(bundle, NULL));
                if (!error) error = finish(transaction, "unstarted update");
                *outcome = 0;
            } else {
                error = pam_strdup("the installed bundle and its recovery backup are both missing; refusing destructive "
                                   "recovery");
            }
        }
    }
    free(backup);
    free(failed);
    free(transaction);
    return error;
}

static char *cleanup_update_stage(const char *archive) {
    char *stage = pam_path_parent(archive);
    if (!stage) return pam_strdup("the staged update archive has no parent");
    char *expanded = pam_path_join(stage, "expanded");
    free(stage);
    char *error = NULL;
    if (pam_exists(expanded)) error = remove_scoped_directory(expanded, "update extraction directory");
    free(expanded);
    if (!error && pam_exists(archive) && pam_remove_file(archive) != 0)
        error = io_error("cannot remove the installed update archive", errno);
    return error;
}

/* A portable archive: a .tar.gz in C on Linux, `ditto` on macOS and
 * PowerShell's Expand-Archive on Windows, as the Rust host does. */
static char *extract_archive(const char *archive, const char *destination) {
#if defined(__APPLE__) || defined(_WIN32)
#ifdef __APPLE__
    const char *arguments[] = {"-x", "-k", archive, destination, NULL};
    pam_command command = {.program = "/usr/bin/ditto", .arguments = arguments};
    char *program = NULL;
    char *variables[3] = {NULL, NULL, NULL};
#else
    const char *arguments[] = {"-NoProfile", "-NonInteractive", "-Command",
                               "Expand-Archive -LiteralPath $env:PAM_UPDATE_ARCHIVE -DestinationPath "
                               "$env:PAM_UPDATE_DESTINATION -Force",
                               NULL};
    char *program = system32("WindowsPowerShell\\v1.0\\powershell.exe");
    char *variables[3] = {pam_format("PAM_UPDATE_ARCHIVE=%s", archive),
                          pam_format("PAM_UPDATE_DESTINATION=%s", destination), NULL};
    pam_command command = {.program = program, .arguments = arguments,
                           .environment = (const char *const *)variables, .hidden = true};
#endif
    pam_process *child = NULL;
    int code = pam_process_spawn(&command, &child);
    free(program);
    free(variables[0]);
    free(variables[1]);
    if (code) return io_error("cannot start the portable archive extraction", code);
    pam_exit status;
    pam_process_wait(child, UINT64_MAX, &status);
    pam_process_free(child);
    if (!status.exited || status.code != 0) {
        char *shown = pam_exit_display(&status);
        char *message = pam_format("portable archive extraction failed with status %s", shown);
        free(shown);
        return message;
    }
    return NULL;
#else
    return pam_extract_tar_gz(archive, destination);
#endif
}

static char *single_extracted_root(const char *directory, char **root) {
    errno = 0;
    char **names = pam_list_dir(directory);
    if (!names) return io_error("cannot inspect the extracted update", errno ? errno : EIO);
    size_t count = 0;
    while (names[count]) count++;
    if (count != 1) {
        pam_string_list_free(names);
        return pam_strdup("a portable update must contain exactly one bundle directory");
    }
    char *only = pam_path_join(directory, names[0]);
    pam_string_list_free(names);
    struct stat status;
    if (pam_lstat(only, &status) != 0) {
        free(only);
        return io_error("cannot inspect the extracted update root", errno);
    }
    if (!S_ISDIR(status.st_mode)) {
        free(only);
        return pam_strdup("the root of a portable update must be a directory");
    }
    *root = only;
    return NULL;
}

static char *apply_release(pam_apply_options *options) {
    char *bundle = NULL, *archive = NULL, *expanded = NULL, *replacement = NULL;
    char *backup = NULL, *failed = NULL, *transaction = NULL;
    pam_bundle_manifest replacing = {0};
    char *error = resolve_bundle_target(options->bundle, &bundle);
    if (!error) {
        archive = pam_canonicalize(options->archive);
        if (!archive) error = io_error("cannot resolve the staged update archive", errno);
    }
    if (!error) error = pam_verify_file_hash(archive, options->sha256);
    if (!error) error = wait_for_parent(options->parent_pid);
    int outcome = 0;
    if (!error) error = reconcile_interrupted_update(bundle, options->sha256, &outcome);
    if (!error && outcome == 1) {
        error = cleanup_update_stage(archive);
        if (!error) error = relaunch(bundle, options->launcher);
        goto done;
    }
    if (!error) {
        char *stage = pam_path_parent(archive);
        if (!stage) {
            error = pam_strdup("the staged update archive has no parent");
        } else {
            expanded = pam_path_join(stage, "expanded");
            free(stage);
        }
    }
    if (!error && pam_exists(expanded)) {
        int code = pam_remove_dir_all(expanded);
        if (code) error = io_error("cannot reset the update extraction directory", code);
    }
    if (!error && pam_make_dir(expanded, 0777) != 0) error = io_error("cannot create the update extraction directory", errno);
    if (!error) error = extract_archive(archive, expanded);
    if (!error) error = single_extracted_root(expanded, &replacement);
    if (!error) error = verify_replacement(replacement, &replacing);
    if (!error) {
        char *runtime = pam_bundle_runtime_directory(bundle);
        pam_bundle_manifest current;
        char *unreadable = pam_bundle_read_manifest(runtime, &current);
        free(runtime);
        if (!unreadable) {
            if (strcmp(current.identifier, replacing.identifier) != 0)
                error = pam_strdup("the update archive holds a different application");
            pam_bundle_manifest_free(&current);
        }
        free(unreadable);
    }
    if (!error) error = transaction_paths(bundle, &backup, &failed, &transaction);
    if (!error && pam_exists(backup)) error = remove_scoped_directory(backup, "previous update backup");
    if (!error && pam_exists(failed)) error = remove_scoped_directory(failed, "failed update bundle");
    if (!error) error = write_update_transaction(transaction, options->sha256);
    if (!error && rename_when_released(bundle, backup) != 0) {
        error = io_error("cannot move the installed bundle to backup", errno);
        pam_remove_file(transaction);
    }
    if (!error && pam_rename(replacement, bundle) != 0) {
        char *reason = pam_os_error(errno);
        if (pam_rename(backup, bundle) == 0) {
            pam_remove_file(transaction);
            error = pam_format("cannot install the replacement bundle; rollback succeeded: %s", reason);
        } else {
            char *rollback = pam_os_error(errno);
            error = pam_format("cannot install the replacement bundle (%s) and rollback failed (%s)", reason, rollback);
            free(rollback);
        }
        free(reason);
    }
    if (!error) {
        char *invalid = verify_replacement(bundle, NULL);
        if (invalid) {
            pam_rename(bundle, failed);
            if (pam_rename(backup, bundle) == 0) {
                pam_remove_file(transaction);
                error = pam_format("installed bundle verification failed; rollback succeeded: %s", invalid);
            } else {
                char *rollback = pam_os_error(errno);
                error = pam_format("installed bundle verification failed (%s) and rollback failed (%s)", invalid, rollback);
                free(rollback);
            }
            free(invalid);
        }
    }
    if (!error && pam_remove_file(transaction) != 0)
        error = io_error("update installed but the transaction could not be removed", errno);
    if (!error) {
        char *ignored = NULL;
        char *marker = beside(bundle, ".rejected-update", &ignored);
        free(ignored);
        if (marker) pam_remove_file(marker);
        free(marker);
        error = cleanup_update_stage(archive);
    }
    if (!error) error = relaunch(bundle, options->launcher);
done:
    pam_bundle_manifest_free(&replacing);
    free(bundle);
    free(archive);
    free(expanded);
    free(replacement);
    free(backup);
    free(failed);
    free(transaction);
    return error;
}

static void recover_from_failed_apply(const pam_apply_options *options) {
    char *bundle = NULL;
    char *error = resolve_bundle_target(options->bundle, &bundle);
    if (error) {
        free(error);
        return;
    }
    char *ignored = NULL;
    char *marker = beside(bundle, ".rejected-update", &ignored);
    free(ignored);
    if (marker) {
        int code;
        write_whole(marker, O_CREAT | O_TRUNC, options->sha256, strlen(options->sha256), false, &code);
        free(marker);
    }
    free(cleanup_update_stage(options->archive));
    if (pam_is_dir(bundle)) {
        char *waited = wait_for_parent(options->parent_pid);
        if (!waited) free(relaunch(bundle, options->launcher));
        free(waited);
    }
    free(bundle);
}

char *pam_apply(pam_apply_options *options) {
    char *error = apply_release(options);
    if (error) recover_from_failed_apply(options);
    return error;
}

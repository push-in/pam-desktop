/* Test stand-ins for the interfaces stage 5f assumes (see stubs.h). */
#include "stubs.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "media_util.h"
#include "pd_unicode.h"

/* ---- inbox ------------------------------------------------------------------------------- */

struct pd_inbox {
    pthread_mutex_t lock;
    int refs;
    pd_inbound *head, *tail;
};

pd_inbound *pd_inbound_new(pd_inbound_kind kind) {
    pd_inbound *item = pd_xcalloc(1, sizeof *item);
    item->kind = kind;
    return item;
}

void pd_inbound_free(pd_inbound *item) {
    if (item) {
        free(item->payload);
        free(item->text);
        free(item);
    }
}

pd_inbox *pd_test_inbox_new(void) {
    pd_inbox *inbox = pd_xcalloc(1, sizeof *inbox);
    pthread_mutex_init(&inbox->lock, NULL);
    inbox->refs = 1;
    return inbox;
}

pd_inbox *pd_inbox_retain(pd_inbox *inbox) {
    pthread_mutex_lock(&inbox->lock);
    inbox->refs++;
    pthread_mutex_unlock(&inbox->lock);
    return inbox;
}

void pd_inbox_release(pd_inbox *inbox) {
    if (!inbox) {
        return;
    }
    pthread_mutex_lock(&inbox->lock);
    int left = --inbox->refs;
    pthread_mutex_unlock(&inbox->lock);
    if (left == 0) {
        for (pd_inbound *item = inbox->head; item;) {
            pd_inbound *next = item->next;
            pd_inbound_free(item);
            item = next;
        }
        pthread_mutex_destroy(&inbox->lock);
        free(inbox);
    }
}

void pd_inbox_post(pd_inbox *inbox, pd_inbound *item) {
    item->next = NULL;
    pthread_mutex_lock(&inbox->lock);
    if (inbox->tail) {
        inbox->tail->next = item;
    } else {
        inbox->head = item;
    }
    inbox->tail = item;
    pthread_mutex_unlock(&inbox->lock);
}

pd_inbound *pd_test_inbox_take(pd_inbox *inbox) {
    pthread_mutex_lock(&inbox->lock);
    pd_inbound *head = inbox->head;
    inbox->head = inbox->tail = NULL;
    pthread_mutex_unlock(&inbox->lock);
    return head;
}

/* ---- animator ------------------------------------------------------------------------------ */

typedef struct tween {
    pd_owner owner;
    float from, to;
    uint64_t start_ms;
    pd_curve curve;
} tween;

struct pd_animator {
    tween *items;
    size_t len, cap;
};

struct pd_animator *pd_test_animator_new(void) { return pd_xcalloc(1, sizeof(struct pd_animator)); }

void pd_test_animator_free(struct pd_animator *animator) {
    if (animator) {
        free(animator->items);
        free(animator);
    }
}

static bool owner_eq(pd_owner a, pd_owner b) { return a.kind == b.kind && a.node == b.node && a.detail == b.detail; }

static float ease(pd_easing easing, float progress) {
    float p = pd_clampf(progress, 0.0f, 1.0f);
    switch (easing.kind) {
    case PD_EASING_OUT_CUBIC: {
        float q = p - 1.0f;
        return q * q * q + 1.0f;
    }
    default: return p; /* only Linear and OutCubic reach this stand-in */
    }
}

static void sample(const tween *t, uint64_t now_ms, float *value, bool *finished) {
    if (now_ms <= t->start_ms) {
        *value = t->from;
        *finished = false;
        return;
    }
    float elapsed = (float)(now_ms - t->start_ms);
    float duration = (float)t->curve.duration_ms;
    *finished = elapsed >= duration;
    *value = elapsed >= duration ? t->to : t->from + (t->to - t->from) * ease(t->curve.easing, elapsed / duration);
}

void pd_animator_start(struct pd_animator *animator, pd_owner owner, float from, float to, pd_curve curve,
                       uint32_t delay_ms, uint64_t now_ms) {
    size_t kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        if (!owner_eq(animator->items[i].owner, owner)) {
            animator->items[kept++] = animator->items[i];
        }
    }
    animator->len = kept;
    tween t = {owner, from, to, now_ms + delay_ms, curve};
    PD_VEC_PUSH(animator->items, animator->len, animator->cap, t);
}

bool pd_animator_cancel(struct pd_animator *animator, pd_owner owner, uint64_t now_ms, float *value) {
    for (size_t i = 0; i < animator->len; i++) {
        if (owner_eq(animator->items[i].owner, owner)) {
            tween removed = animator->items[i];
            animator->items[i] = animator->items[--animator->len]; /* swap_remove */
            bool finished;
            sample(&removed, now_ms, value, &finished);
            return true;
        }
    }
    return false;
}

pd_test_sample *pd_test_animator_tick(struct pd_animator *animator, uint64_t now_ms, size_t *count) {
    pd_test_sample *samples = pd_xmalloc(sizeof(pd_test_sample) * (animator->len + 1));
    size_t n = 0, kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        pd_test_sample s = {animator->items[i].owner, 0.0f, false};
        sample(&animator->items[i], now_ms, &s.value, &s.finished);
        samples[n++] = s;
        if (!s.finished) {
            animator->items[kept++] = animator->items[i];
        }
    }
    animator->len = kept;
    *count = n;
    return samples;
}

/* ---- support.rs ---------------------------------------------------------------------------- */

void pd_uuid(char out[37]) {
    uint8_t bytes[16];
    FILE *random = fopen("/dev/urandom", "rb");
    if (!random || fread(bytes, 1, 16, random) != 16) {
        for (int i = 0; i < 16; i++) {
            bytes[i] = (uint8_t)rand();
        }
    }
    if (random) {
        fclose(random);
    }
    bytes[6] = (uint8_t)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (uint8_t)((bytes[8] & 0x3f) | 0x80);
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", bytes[0], bytes[1],
             bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8], bytes[9], bytes[10], bytes[11],
             bytes[12], bytes[13], bytes[14], bytes[15]);
}

/* Synchronous: the job runs before `run` returns. */
struct pd_worker_pool {
    int unused;
};

pd_worker_pool *pd_worker_pool_new(const char *name, size_t limit) {
    (void)name;
    (void)limit;
    return pd_xcalloc(1, sizeof(pd_worker_pool));
}

void pd_worker_pool_run(pd_worker_pool *pool, void (*job)(void *data), void *data) {
    (void)pool;
    job(data);
}

void pd_worker_pool_free(pd_worker_pool *pool) { free(pool); }

/* ---- files.rs ------------------------------------------------------------------------------ */

#define MAX_PATH_BYTES 4096
static const char ESCAPES_SANDBOX[] = "File path escapes sandbox";

static char *dup_error(char **error, const char *message) {
    if (error) {
        *error = pd_xstrndup(message, strlen(message));
    }
    return NULL;
}

static bool has_control(pd_str path) {
    for (size_t offset = 0; offset < path.len;) {
        uint32_t c = pd_utf8_next(path.ptr, path.len, &offset);
        if (c < 0x20 || (c >= 0x7f && c <= 0x9f)) {
            return true;
        }
    }
    return false;
}

static char *join(const char *base, const char *name, size_t name_len) {
    size_t base_len = strlen(base);
    bool separator = base_len == 0 || base[base_len - 1] != '/';
    char *out = pd_xmalloc(base_len + 1 + name_len + 1);
    memcpy(out, base, base_len);
    if (separator) {
        out[base_len++] = '/';
    }
    memcpy(out + base_len, name, name_len);
    out[base_len + name_len] = '\0';
    return out;
}

static bool create_dir_all(const char *root) {
    char *path = pd_xstrndup(root, strlen(root));
    for (char *p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(path, 0777);
            *p = '/';
        }
    }
    mkdir(path, 0777);
    struct stat st;
    bool ok = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    free(path);
    return ok;
}

/* `Path::starts_with`, component-wise. */
static bool path_within(const char *path, const char *root) {
    size_t len = strlen(root);
    if (len > 0 && root[len - 1] == '/') {
        len--;
    }
    return strncmp(path, root, len) == 0 && (path[len] == '\0' || path[len] == '/');
}

char *pd_files_resolve(const char *root_dir, pd_str path, char **error) {
    if (pd_mu_trim(path).len == 0) {
        return dup_error(error, "File path is empty");
    }
    if (path.len > MAX_PATH_BYTES || has_control(path)) {
        return dup_error(error, "File path is invalid");
    }
    if ((path.len > 0 && path.ptr[0] == '/') || memchr(path.ptr, '\\', path.len)) {
        return dup_error(error, ESCAPES_SANDBOX);
    }
    for (size_t start = 0;;) {
        const char *slash = memchr(path.ptr + start, '/', path.len - start);
        size_t end = slash ? (size_t)(slash - path.ptr) : path.len;
        pd_str segment = pd_str_make(path.ptr + start, end - start);
        if (segment.len == 0 || pd_str_eq_c(segment, ".") || pd_str_eq_c(segment, "..")) {
            return dup_error(error, ESCAPES_SANDBOX);
        }
        if (!slash) {
            break;
        }
        start = end + 1;
    }
    char real[PATH_MAX];
    if (!create_dir_all(root_dir) || !realpath(root_dir, real)) {
        return dup_error(error, "Private files directory is unavailable");
    }
    char *resolved = pd_xstrndup(real, strlen(real));
    size_t start = 0;
    bool walking = true;
    while (start <= path.len) {
        const char *slash = memchr(path.ptr + start, '/', path.len - start);
        size_t end = slash ? (size_t)(slash - path.ptr) : path.len;
        char *candidate = join(resolved, path.ptr + start, end - start);
        free(resolved);
        resolved = candidate;
        if (walking) {
            struct stat st;
            if (lstat(candidate, &st) != 0) {
                walking = false; /* nothing exists from here on */
            } else {
                if (S_ISLNK(st.st_mode)) {
                    char target[PATH_MAX];
                    if (!realpath(candidate, target)) {
                        free(resolved);
                        return dup_error(error, ESCAPES_SANDBOX);
                    }
                    free(resolved);
                    resolved = pd_xstrndup(target, strlen(target));
                }
                if (!path_within(resolved, real)) {
                    free(resolved);
                    return dup_error(error, ESCAPES_SANDBOX);
                }
            }
        }
        if (!slash) {
            break;
        }
        start = end + 1;
    }
    if (strcmp(resolved, real) == 0) {
        free(resolved);
        return dup_error(error, ESCAPES_SANDBOX);
    }
    return resolved;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

char *pd_files_resolve_uri(const char *root, pd_str uri) {
    static const char scheme[] = "pam-file://";
    if (uri.len < 11) {
        return NULL;
    }
    for (size_t i = 0; i < 11; i++) {
        char c = uri.ptr[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != scheme[i]) {
            return NULL;
        }
    }
    if (uri.len < 12 || uri.ptr[11] != '/') {
        return NULL;
    }
    pd_str path = pd_str_make(uri.ptr + 12, uri.len - 12);
    if (memchr(path.ptr, '?', path.len) || memchr(path.ptr, '#', path.len)) {
        return NULL;
    }
    pd_string decoded = {NULL, 0, 0};
    for (size_t start = 0;;) {
        const char *slash = memchr(path.ptr + start, '/', path.len - start);
        size_t end = slash ? (size_t)(slash - path.ptr) : path.len;
        pd_string segment = {NULL, 0, 0};
        for (size_t i = start; i < end;) {
            if (path.ptr[i] == '%') {
                /* `u8::from_str_radix` of the next two bytes of the segment. */
                int a = i + 3 <= end ? hex_digit(path.ptr[i + 1]) : -1;
                int b = i + 3 <= end ? hex_digit(path.ptr[i + 2]) : -1;
                if (i + 3 <= end && path.ptr[i + 1] == '+' && b >= 0) {
                    a = 0;
                }
                if (a < 0 || b < 0) {
                    pd_string_free(&segment);
                    pd_string_free(&decoded);
                    return NULL;
                }
                char byte = (char)(a * 16 + b);
                pd_string_push(&segment, &byte, 1);
                i += 3;
            } else {
                pd_string_push(&segment, &path.ptr[i], 1);
                i++;
            }
        }
        pd_str view = pd_string_view(&segment);
        bool bad = !pd_utf8_valid(view.ptr, view.len) || memchr(view.ptr, '/', view.len) ||
                   memchr(view.ptr, '\\', view.len);
        if (bad) {
            pd_string_free(&segment);
            pd_string_free(&decoded);
            return NULL;
        }
        if (start > 0) {
            pd_string_push(&decoded, "/", 1);
        }
        pd_string_push_str(&decoded, view);
        pd_string_free(&segment);
        if (!slash) {
            break;
        }
        start = end + 1;
    }
    char *resolved = pd_files_resolve(root, pd_string_view(&decoded), NULL);
    pd_string_free(&decoded);
    return resolved;
}

/* ---- no network ------------------------------------------------------------------------------ */

void pd_http_headers_free(pd_http_headers *headers) {
    for (size_t i = 0; i < headers->len; i++) {
        free(headers->items[i].name);
        free(headers->items[i].value);
    }
    free(headers->items);
    memset(headers, 0, sizeof *headers);
}

bool pd_http_send(struct pd_http_client *client, const pd_http_request *request, const atomic_bool *cancel,
                  pd_http_response *out) {
    (void)client;
    (void)request;
    (void)cancel;
    (void)out;
    return false;
}

char *pd_image_cache_path(const char *cache_root, pd_str key) {
    (void)key;
    return pd_xstrndup(cache_root, strlen(cache_root));
}

pd_http_headers pd_image_parse_request_headers(pd_str packed) {
    (void)packed;
    pd_http_headers headers = {NULL, 0};
    return headers;
}

bool pd_image_fetch_to_cache_reporting(struct pd_http_client *client, const char *cache_root, pd_str url,
                                       pd_str key, const pd_http_headers *headers, const atomic_bool *cancel,
                                       void (*report)(void *context, uint64_t loaded, uint64_t total),
                                       void *context, char **path, char **error) {
    (void)client;
    (void)cache_root;
    (void)url;
    (void)key;
    (void)headers;
    (void)cancel;
    (void)report;
    (void)context;
    *path = NULL;
    *error = pd_xstrndup("Network images are unavailable.", 31);
    return false;
}

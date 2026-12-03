/* modules/image.rs: the on-disk image cache and its `prefetch` method.
 *
 * `<cache dir>/pam-images-v1/` holds one file per image, named by the
 * lower-case hex SHA-256 of its key (the application's cache key, or the
 * URL), with the bytes as the server sent them. Downloads go to
 * `<name>.tmp-<uuid>` and are renamed over `<name>` once complete. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net_internal.h"
#include "pd_core_modules.h"
#include "pd_thread.h"

#define MAX_URL_BYTES 8192
#define MAX_URLS 100
#define MAX_REQUEST_HEADERS 32
#define MAX_HEADER_VALUE_BYTES 4096
#define DEFAULT_ACCEPT "image/*,*/*;q=0.8"
#define PREFETCH_THREADS 2

static char *dup_c(const char *text) { return pd_xstrndup(text, strlen(text)); }

char *pd_image_cache_root(const char *cache_directory) { return pd_path_join(cache_directory, PD_IMAGE_CACHE_DIRECTORY); }

char *pd_image_cache_path(const char *cache_root, pd_str key) {
    char digest[65];
    pd_sha256_hex((const uint8_t *)key.ptr, key.len, digest);
    return pd_path_join(cache_root, digest);
}

static bool valid_header(pd_str name, pd_str value) {
    if (!pd_header_token(name)) {
        return false;
    }
    char *lower = pd_ascii_lower(name);
    bool transport = strcmp(lower, "host") == 0 || strcmp(lower, "content-length") == 0 ||
                     strcmp(lower, "transfer-encoding") == 0 || strcmp(lower, "connection") == 0;
    free(lower);
    return !transport && value.len <= MAX_HEADER_VALUE_BYTES && !pd_has_control(value, true);
}

void pd_header_pairs_free(pd_header_pair *pairs, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(pairs[i].name);
        free(pairs[i].value);
    }
    free(pairs);
}

pd_header_pair *pd_parse_image_request_headers(pd_str packed, size_t *count) {
    pd_header_pair *pairs = pd_xcalloc(MAX_REQUEST_HEADERS, sizeof *pairs);
    size_t n = 0, start = 0;
    for (size_t i = 0; i <= packed.len && n < MAX_REQUEST_HEADERS; i++) {
        if (i < packed.len && packed.ptr[i] != '\n') {
            continue;
        }
        pd_str line = pd_str_make(packed.ptr + start, i - start);
        start = i + 1;
        const char *colon = memchr(line.ptr, ':', line.len);
        if (!colon) {
            continue;
        }
        pd_str name = pd_str_make(line.ptr, (size_t)(colon - line.ptr));
        pd_str value = pd_str_make(colon + 1, line.len - name.len - 1);
        while (value.len && value.ptr[0] == ' ') {
            value.ptr++;
            value.len--;
        }
        while (value.len && value.ptr[value.len - 1] == ' ') {
            value.len--;
        }
        if (valid_header(name, value)) {
            pairs[n].name = pd_xstrndup(name.ptr, name.len);
            pairs[n++].value = pd_xstrndup(value.ptr, value.len);
        }
    }
    *count = n;
    return pairs;
}

typedef struct relay {
    void (*progress)(void *context, uint64_t received, uint64_t total);
    void *context;
    uint64_t declared;
} relay;

static void relay_progress(void *context, uint64_t received) {
    relay *r = context;
    if (r->progress) {
        r->progress(r->context, received, r->declared);
    }
}

/* `fetch_reporting`: the cached path and the bytes downloaded now. */
static char *fetch(const pd_http *http, const char *cache_root, pd_str url, pd_str key, const pd_header_pair *headers,
                   size_t header_count, const atomic_bool *cancel,
                   void (*progress)(void *context, uint64_t received, uint64_t total), void *progress_context,
                   uint64_t *downloaded, char **error) {
#define CANCELLED() atomic_load_explicit(cancel, memory_order_relaxed)
    *downloaded = 0;
    char *path = pd_image_cache_path(cache_root, key.len == 0 ? url : key);
    if (pd_is_file(path)) {
        return path;
    }
    pd_url parsed;
    bool remote = url.len <= MAX_URL_BYTES && pd_parse_url(url, &parsed);
    if (remote) {
        remote = (strcmp(parsed.scheme, "https") == 0 || strcmp(parsed.scheme, "http") == 0) && !parsed.credentials;
        pd_url_free(&parsed);
    }
    if (!remote) {
        free(path);
        *error = dup_c("Image URL is invalid");
        return NULL;
    }
    bool valid = header_count <= MAX_REQUEST_HEADERS;
    for (size_t i = 0; i < header_count && valid; i++) {
        valid = valid_header(pd_str_c(headers[i].name), pd_str_c(headers[i].value));
    }
    if (!valid) {
        free(path);
        *error = dup_c("Image request headers are invalid");
        return NULL;
    }
    char *target = pd_xstrndup(url.ptr, url.len);
    pam_http_request outgoing = pd_http_get(target);
    outgoing.connect_timeout_ms = 15000;
    outgoing.read_timeout_ms = 30000;
    /* Image hosts commonly answer through a CDN redirect. */
    outgoing.follow_redirects = true;
    pd_http_headers sent = {0};
    bool accept = false;
    for (size_t i = 0; i < header_count; i++) {
        accept = accept || pd_str_eq_ignore_ascii_case(pd_str_c(headers[i].name), pd_str_c("accept"));
    }
    if (!accept) {
        pd_http_headers_push(&sent, pd_str_c("Accept"), pd_str_c(DEFAULT_ACCEPT));
    }
    for (size_t i = 0; i < header_count; i++) {
        pd_http_headers_push(&sent, pd_str_c(headers[i].name), pd_str_c(headers[i].value));
    }
    outgoing.headers = sent.items;
    outgoing.header_count = sent.len;
    pam_http_response response;
    memset(&response, 0, sizeof response);
    bool have_response = false, ok = false;
    char *partial = NULL;
    int output = -1;
    if (CANCELLED()) {
        *error = dup_c("Image request cancelled");
        goto done;
    }
    char *message = NULL;
    if (http->client->send(http->client, &outgoing, NULL, NULL, cancel, &response, &message) != 0) {
        if (!message || !*message) {
            free(message);
            message = dup_c("Image request failed");
        }
        *error = message;
        goto done;
    }
    have_response = true;
    if (response.status < 200 || response.status >= 300) {
        char text[64];
        snprintf(text, sizeof text, "Image request failed with HTTP %u", (unsigned)response.status);
        *error = dup_c(text);
        goto done;
    }
    if (response.has_content_length && response.content_length > PD_MAX_IMAGE_BYTES) {
        *error = dup_c("Image exceeds the 64 MiB cache limit");
        goto done;
    }
    if (!pd_create_dir_all(cache_root)) {
        *error = pd_errno_text();
        goto done;
    }
    partial = pd_staging_path(cache_root, path);
    output = pd_create_new(partial);
    if (output < 0) {
        *error = pd_errno_text();
        goto done;
    }
    pd_http_body_reader reader = {http, response.body};
    relay r = {progress, progress_context, response.has_content_length ? response.content_length : 0};
    uint64_t written = 0;
    char *io = NULL;
    switch (pd_copy_bounded(pd_http_body_reader_read, &reader, pd_fd_write, &output, PD_MAX_IMAGE_BYTES, cancel,
                            relay_progress, &r, &written, &io)) {
    case PD_COPY_OK: break;
    case PD_COPY_CANCELLED: *error = dup_c("Image request cancelled"); goto done;
    case PD_COPY_TOO_LARGE: *error = dup_c("Image exceeds the 64 MiB cache limit"); goto done;
    case PD_COPY_IO: *error = io ? io : dup_c(""); goto done;
    }
    pd_close(output);
    output = -1;
    if (written == 0 || (response.has_content_length && response.content_length != written)) {
        *error = dup_c("Image download was interrupted");
        goto done;
    }
    if (CANCELLED()) {
        *error = dup_c("Image request cancelled");
        goto done;
    }
    if (rename(partial, path) != 0) {
        *error = pd_errno_text();
        goto done;
    }
    *downloaded = written;
    ok = true;
done:
    pd_close(output);
    if (partial) {
        remove(partial);
        free(partial);
    }
    if (have_response) {
        http->response_free(&response);
    }
    pd_http_headers_free(&sent);
    free(target);
    if (!ok) {
        free(path);
        path = NULL;
    }
    return path;
#undef CANCELLED
}

char *pd_fetch_to_cache_reporting(const pd_http *http, const char *cache_root, pd_str url, pd_str key,
                                  const pd_header_pair *headers, size_t header_count, const atomic_bool *cancel,
                                  void (*progress)(void *context, uint64_t received, uint64_t total),
                                  void *progress_context, char **error) {
    uint64_t downloaded;
    return fetch(http, cache_root, url, key, headers, header_count, cancel, progress, progress_context, &downloaded,
                 error);
}

char *pd_fetch_to_cache(const pd_http *http, const char *cache_root, pd_str url, pd_str key,
                        const pd_header_pair *headers, size_t header_count, const atomic_bool *cancel, char **error) {
    return pd_fetch_to_cache_reporting(http, cache_root, url, key, headers, header_count, cancel, NULL, NULL, error);
}

/* ---- prefetch --------------------------------------------------------------------------- */

typedef struct batch {
    pd_mutex lock;
    int64_t succeeded, failed, bytes;
    size_t remaining; /* images still to finish: the reply goes when none is left */
    size_t owners;    /* jobs holding the batch (`Arc` count) */
    bool replied;
    pd_reply reply;
    pd_header_pair *headers;
    size_t header_count;
} batch;

static void batch_release(batch *b) {
    pd_mutex_lock(&b->lock);
    bool last = --b->owners == 0;
    pd_mutex_unlock(&b->lock);
    if (last) {
        if (!b->replied) {
            pd_reply_drop(b->reply); /* jobs dropped unrun: the reply is dropped with the batch */
        }
        pd_header_pairs_free(b->headers, b->header_count);
        pd_mutex_destroy(&b->lock);
        free(b);
    }
}

static void batch_finish_one(batch *b, bool ok, uint64_t bytes) {
    pd_mutex_lock(&b->lock);
    if (ok) {
        b->succeeded++;
        int64_t add = bytes > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)bytes;
        b->bytes = (int64_t)((uint64_t)b->bytes + (uint64_t)add); /* `fetch_add` wraps */
    } else {
        b->failed++;
    }
    bool last = --b->remaining == 0;
    if (last) {
        b->replied = true;
    }
    pd_mutex_unlock(&b->lock);
    if (last) {
        pd_wiremap map = {0};
        pd_wiremap_insert_integer(&map, "succeeded", b->succeeded);
        pd_wiremap_insert_integer(&map, "failed", b->failed);
        pd_wiremap_insert_integer(&map, "bytes", b->bytes);
        pd_reply_map(b->reply, &map);
        pd_wiremap_free(&map);
    }
}

typedef struct prefetch_job {
    batch *batch;
    pd_http http;
    char *root;
    char *url;
    size_t url_len;
    char *key;
    size_t key_len;
    pd_flag *stale;
} prefetch_job;

static void run_prefetch(void *data, bool cancelled) {
    prefetch_job *job = data;
    if (!cancelled) {
        pd_str url = pd_str_make(job->url, job->url_len);
        /* Packaged assets are already on disk: nothing to download. */
        bool packaged = url.len >= 8 && (url.len == 8 || ((unsigned char)url.ptr[8] & 0xC0) != 0x80) &&
                        pd_str_eq_ignore_ascii_case(pd_str_make(url.ptr, 8), pd_str_c("asset://")) &&
                        url.len <= MAX_URL_BYTES;
        uint64_t bytes = 0;
        bool ok = true;
        if (!packaged) {
            char *error = NULL;
            char *path = fetch(&job->http, job->root, url, pd_str_make(job->key, job->key_len), job->batch->headers,
                               job->batch->header_count, &job->stale->value, NULL, NULL, &bytes, &error);
            ok = path != NULL;
            free(path);
            free(error);
        }
        batch_finish_one(job->batch, ok, bytes);
    }
    batch_release(job->batch);
    free(job->root);
    free(job->url);
    free(job->key);
    pd_flag_release(job->stale);
    free(job);
}

/* `text_array`: false when not a JSON array; other entries become empty. */
static bool text_array(pd_str json, pd_json *out) {
    if (!pd_json_parse(json, out)) {
        return false;
    }
    if (out->kind != PD_JSON_ARRAY) {
        pd_json_free(out);
        return false;
    }
    return true;
}

static pd_str array_text(const pd_json *array, size_t index) {
    pd_str text = {"", 0};
    if (index < array->u.array.len && array->u.array.items[index].kind == PD_JSON_STRING) {
        pd_json_as_str(&array->u.array.items[index], &text);
    }
    return text;
}

typedef struct image_module {
    pd_host_module base;
    char *root;
    pd_http http;
    pd_worker_pool *pool;
    pd_flag *stale;
} image_module;

static void prefetch(image_module *module, const pd_wiremap *request, pd_reply reply) {
    pd_str text;
    pd_json urls, keys;
    if (!pd_wiremap_text(request, "urls", &text) || !text_array(text, &urls)) {
        pd_reply_failure(reply, "Image URLs are required");
        return;
    }
    size_t count = urls.u.array.len;
    if (count == 0 || count > MAX_URLS) {
        pd_json_free(&urls);
        pd_reply_failure(reply, "Prefetch between 1 and 100 images");
        return;
    }
    int64_t priority = 2;
    pd_wiremap_integer(request, "priority", &priority);
    priority = priority < 1 ? 1 : priority > 5 ? 5 : priority;
    pd_str packed = {"", 0};
    pd_wiremap_text(request, "headers", &packed);
    bool has_keys = pd_wiremap_text(request, "cacheKeys", &text) && text_array(text, &keys);
    batch *b = pd_xcalloc(1, sizeof *b);
    pd_mutex_init(&b->lock);
    b->remaining = b->owners = count;
    b->reply = reply;
    b->headers = pd_parse_image_request_headers(packed, &b->header_count);
    for (size_t i = 0; i < count; i++) {
        pd_str url = array_text(&urls, i);
        pd_str key = has_keys ? array_text(&keys, i) : pd_str_c("");
        if (pd_str_trim(key).len == 0) {
            key = pd_str_c("");
        }
        prefetch_job *job = pd_xcalloc(1, sizeof *job);
        job->batch = b;
        job->http = module->http;
        job->root = dup_c(module->root);
        job->url = pd_xstrndup(url.ptr, url.len);
        job->url_len = url.len;
        job->key = pd_xstrndup(key.ptr, key.len);
        job->key_len = key.len;
        job->stale = pd_flag_retain(module->stale);
        pd_worker_pool_run_with_priority(module->pool, (uint8_t)priority, run_prefetch, job);
    }
    pd_json_free(&urls);
    if (has_keys) {
        pd_json_free(&keys);
    }
}

static void image_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    image_module *module = (image_module *)self;
    pd_wiremap request;
    const char *decode_error = NULL;
    if (!pd_request_map(payload, len, &request, &decode_error)) {
        pd_reply_failure(reply, decode_error);
        return;
    }
    if (pd_str_eq_c(method, "prefetch")) {
        prefetch(module, &request, reply);
    } else {
        pd_reply_failuref(reply, "Unknown image method %.*s", (int)method.len, method.ptr);
    }
    pd_wiremap_free(&request);
}

static void image_reset(pd_host_module *self) {
    image_module *module = (image_module *)self;
    atomic_store_explicit(&module->stale->value, true, memory_order_relaxed);
    pd_flag_release(module->stale);
    module->stale = pd_flag_new();
}

static void image_free(pd_host_module *self) {
    image_module *module = (image_module *)self;
    atomic_store_explicit(&module->stale->value, true, memory_order_relaxed);
    pd_flag_release(module->stale);
    pd_worker_pool_free(module->pool);
    free(module->root);
    free(module);
}

pd_host_module *pd_image_prefetch_new(const char *cache_directory, pd_http http) {
    image_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = image_call;
    module->base.reset = image_reset;
    module->base.free = image_free;
    module->root = pd_image_cache_root(cache_directory);
    module->http = http;
    module->pool = pd_worker_pool_new("pam-image-prefetch", PREFETCH_THREADS);
    module->stale = pd_flag_new();
    return &module->base;
}

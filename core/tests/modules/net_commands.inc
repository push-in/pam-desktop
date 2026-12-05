/* The files, http and image modules in the stage 5h parity driver (included
 * by driver.c): a scripted HTTP client and the helper calls. recorder/src/
 * net.rs is the Rust twin; both print the same lines. */
#include <fcntl.h>
#include <stdatomic.h>

#include "pd_net_modules.h"

static void drain(bool wait, uint64_t id, uint64_t ms);

/* UUIDs are random: both sides print them as `uuuuuuuu-uuuu-…`. */
static bool is_hex_lower(uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

static void norm_uuids(uint8_t *bytes, size_t len) {
    static const int DASHES[] = {8, 13, 18, 23};
    for (size_t i = 0; i + 36 <= len; i++) {
        bool match = true;
        for (int k = 0; k < 36 && match; k++) {
            bool dash = k == DASHES[0] || k == DASHES[1] || k == DASHES[2] || k == DASHES[3];
            match = dash ? bytes[i + k] == '-' : is_hex_lower(bytes[i + k]);
        }
        if (match) {
            for (int k = 0; k < 36; k++) {
                if (bytes[i + k] != '-') {
                    bytes[i + k] = 'u';
                }
            }
            i += 35;
        }
    }
}

static void put_norm_hex(const uint8_t *bytes, size_t len) {
    uint8_t *copy = pd_xmalloc(len + 1);
    if (len) {
        memcpy(copy, bytes, len);
    }
    norm_uuids(copy, len);
    put_hex(copy, len);
    free(copy);
}

/* ---- the scripted client ---------------------------------------------------------------- */

typedef enum route_mode { ROUTE_OK, ROUTE_FAIL, ROUTE_HANG, ROUTE_BODYERR, ROUTE_SENDHANG } route_mode;

typedef struct route {
    char *url;
    route_mode mode;
    uint16_t status;
    bool declared;
    uint64_t length;
    size_t chunk;
    pam_http_header *headers;
    size_t header_count;
    uint8_t *body;
    size_t body_len;
} route;

static pd_mutex FAKE_LOCK;
static route *ROUTES;
static size_t ROUTE_LEN, ROUTE_CAP;
static char **FAKE_LOG;
static size_t LOG_LEN, LOG_CAP;
static atomic_size_t FAKE_ACTIVE;

struct pam_http_body {
    uint8_t *bytes;
    size_t len, at, chunk;
    route_mode mode;
    const atomic_bool *cancel;
};

static void route_free(route *r) {
    free(r->url);
    for (size_t i = 0; i < r->header_count; i++) {
        free((char *)r->headers[i].name);
        free((char *)r->headers[i].value);
    }
    free(r->headers);
    free(r->body);
}

static void fake_clear(void) {
    pd_mutex_lock(&FAKE_LOCK);
    for (size_t i = 0; i < ROUTE_LEN; i++) {
        route_free(&ROUTES[i]);
    }
    ROUTE_LEN = 0;
    for (size_t i = 0; i < LOG_LEN; i++) {
        free(FAKE_LOG[i]);
    }
    LOG_LEN = 0;
    pd_mutex_unlock(&FAKE_LOCK);
}

static bool wait_cancel(const atomic_bool *cancel) {
    for (int i = 0; i < 5000; i++) {
        if (cancel && atomic_load(cancel)) {
            return true;
        }
        pd_sleep_ms(1);
    }
    return false;
}

static long fake_body_read(pam_http_body *body, void *buffer, size_t capacity, char **error) {
    if (body->mode == ROUTE_HANG) {
        bool cancelled = wait_cancel(body->cancel);
        *error = cancelled ? pd_xstrndup("cancelled", 9) : pd_xstrndup("hang timeout", 12);
        return -1;
    }
    size_t left = body->len - body->at;
    if (left == 0) {
        if (body->mode == ROUTE_BODYERR) {
            *error = pd_xstrndup("connection reset", 16);
            return -1;
        }
        return 0;
    }
    size_t n = left < capacity ? left : capacity;
    n = n < body->chunk ? n : body->chunk;
    memcpy(buffer, body->bytes + body->at, n);
    body->at += n;
    return (long)n;
}

static void fake_response_free(pam_http_response *response) {
    if (response->body) {
        free(response->body->bytes);
        free(response->body);
        atomic_fetch_sub(&FAKE_ACTIVE, 1);
    }
    for (size_t i = 0; i < response->header_count; i++) {
        free((char *)response->headers[i].name);
        free((char *)response->headers[i].value);
    }
    free(response->headers);
    memset(response, 0, sizeof *response);
}

static void hex_into(pd_string *out, const uint8_t *bytes, size_t len) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        char pair[2] = {digits[bytes[i] >> 4], digits[bytes[i] & 15]};
        pd_string_push(out, pair, 2);
    }
}

static void log_number(pd_string *out, uint64_t value) {
    char text[32];
    snprintf(text, sizeof text, " %llu", (unsigned long long)value);
    pd_string_push(out, text, strlen(text));
}

/* Reads the request body as the Rust test client does: 16 KiB at a time,
 * checking the cancellation flag and reporting progress after each chunk. */
static bool read_request_body(const pam_http_request *request, pam_http_progress progress, void *context,
                              const atomic_bool *cancel, pd_string *body, char **error) {
    int fd = -1;
    if (request->body_kind == PAM_HTTP_BODY_FILE) {
        fd = open(request->path, O_RDONLY);
        if (fd < 0) {
            *error = pd_io_error_text(errno);
            return false;
        }
    }
    uint64_t length = request->body_kind == PAM_HTTP_BODY_NONE ? 0 : request->length;
    uint64_t sent = 0;
    uint8_t *buffer = pd_xmalloc(16 * 1024);
    bool ok = true;
    while (sent < length) {
        if (cancel && atomic_load(cancel)) {
            *error = pd_xstrndup("cancelled", 9);
            ok = false;
            break;
        }
        size_t wanted = length - sent < 16 * 1024 ? (size_t)(length - sent) : 16 * 1024;
        long count;
        if (request->body_kind == PAM_HTTP_BODY_BYTES) {
            count = (long)wanted;
            memcpy(buffer, (const uint8_t *)request->bytes + sent, wanted);
        } else if (request->body_kind == PAM_HTTP_BODY_FILE) {
            count = (long)read(fd, buffer, wanted);
            if (count < 0) {
                *error = pd_io_error_text(errno);
                ok = false;
                break;
            }
        } else {
            count = request->read(request->context, buffer, wanted, error);
            if (count < 0) {
                ok = false;
                break;
            }
        }
        if (count == 0) {
            *error = pd_xstrndup("request body ended early", 24);
            ok = false;
            break;
        }
        pd_string_push(body, (const char *)buffer, (size_t)count);
        sent += (uint64_t)count;
        if (progress) {
            progress(context, sent, length);
        }
    }
    free(buffer);
    if (fd >= 0) {
        close(fd);
    }
    return ok;
}

static int fake_send(pam_http_client *self, const pam_http_request *request, pam_http_progress progress,
                     void *progress_context, const atomic_bool *cancel, pam_http_response *response, char **error) {
    (void)self;
    atomic_fetch_add(&FAKE_ACTIVE, 1);
    memset(response, 0, sizeof *response);
    pd_string entry = {0};
    pd_string_push(&entry, "h ", 2);
    pd_string_push(&entry, request->method, strlen(request->method));
    pd_string_push(&entry, " ", 1);
    hex_into(&entry, (const uint8_t *)request->url, strlen(request->url));
    pd_string_push(&entry, " ", 1);
    pd_string headers = {0};
    for (size_t i = 0; i < request->header_count; i++) {
        pd_string_push(&headers, request->headers[i].name, strlen(request->headers[i].name));
        pd_string_push(&headers, ": ", 2);
        pd_string_push(&headers, request->headers[i].value, strlen(request->headers[i].value));
        pd_string_push(&headers, "\n", 1);
    }
    if (headers.len) {
        norm_uuids((uint8_t *)headers.ptr, headers.len); /* the multipart boundary */
    }
    hex_into(&entry, (const uint8_t *)(headers.ptr ? headers.ptr : ""), headers.len);
    pd_string_free(&headers);
    static const char *const KINDS[] = {"none", "bytes", "file", "stream"};
    pd_string_push(&entry, " ", 1);
    pd_string_push(&entry, KINDS[request->body_kind], strlen(KINDS[request->body_kind]));
    log_number(&entry, request->connect_timeout_ms);
    log_number(&entry, request->read_timeout_ms);
    log_number(&entry, request->total_timeout_ms);
    pd_string_push(&entry, request->follow_redirects ? " 1" : " 0", 2);
    pd_string body = {0};
    char *failure = NULL;
    bool ok = read_request_body(request, progress, progress_context, cancel, &body, &failure);
    log_number(&entry, body.len);
    pd_string_push(&entry, " ", 1);
    if (body.len) {
        norm_uuids((uint8_t *)body.ptr, body.len);
    }
    if (body.len <= 4096) {
        hex_into(&entry, (const uint8_t *)(body.ptr ? body.ptr : ""), body.len);
    } else {
        char digest[65];
        pd_sha256_hex((const uint8_t *)body.ptr, body.len, digest);
        pd_string_push(&entry, "sha:", 4);
        pd_string_push(&entry, digest, 64);
    }
    pd_string_free(&body);
    route found;
    bool known = false;
    pd_mutex_lock(&FAKE_LOCK);
    for (size_t i = 0; i < ROUTE_LEN; i++) {
        if (strcmp(ROUTES[i].url, request->url) == 0) {
            found = ROUTES[i];
            known = true;
        }
    }
    if (known) {
        /* Copy what the response needs while the table is locked. */
        uint8_t *copy = pd_xmalloc(found.body_len + 1);
        if (found.body_len) {
            memcpy(copy, found.body, found.body_len);
        }
        found.body = copy;
        pam_http_header *list = pd_xcalloc(found.header_count + 1, sizeof *list);
        for (size_t i = 0; i < found.header_count; i++) {
            list[i].name = pd_xstrndup(found.headers[i].name, strlen(found.headers[i].name));
            list[i].value = pd_xstrndup(found.headers[i].value, strlen(found.headers[i].value));
        }
        found.headers = list;
    }
    char *text = pd_string_finish(&entry);
    PD_VEC_PUSH(FAKE_LOG, LOG_LEN, LOG_CAP, text);
    pd_mutex_unlock(&FAKE_LOCK);
    int result = -1;
    if (!ok) {
        *error = failure;
    } else if (!known) {
        *error = pd_xstrndup("no route", 8);
    } else if (found.mode == ROUTE_FAIL) {
        *error = pd_xstrndup((const char *)found.body, found.body_len);
    } else if (found.mode == ROUTE_SENDHANG) {
        *error = wait_cancel(cancel) ? pd_xstrndup("cancelled", 9) : pd_xstrndup("hang timeout", 12);
    } else {
        response->status = found.status;
        response->headers = found.headers;
        response->header_count = found.header_count;
        found.headers = NULL;
        found.header_count = 0;
        response->has_content_length = found.declared;
        response->content_length = found.length;
        pam_http_body *reader = pd_xcalloc(1, sizeof *reader);
        reader->bytes = found.body;
        reader->len = found.body_len;
        reader->chunk = found.chunk ? found.chunk : 1;
        reader->mode = found.mode;
        reader->cancel = cancel;
        found.body = NULL;
        response->body = reader;
        result = 0;
    }
    if (known) {
        free(found.body);
        for (size_t i = 0; i < found.header_count; i++) {
            free((char *)found.headers[i].name);
            free((char *)found.headers[i].value);
        }
        free(found.headers);
    }
    if (result != 0) {
        atomic_fetch_sub(&FAKE_ACTIVE, 1);
    }
    return result;
}

static pam_http_client FAKE_CLIENT = {fake_send, NULL};

static pd_http fake_http(void) {
    pd_http http = {&FAKE_CLIENT, fake_body_read, fake_response_free};
    return http;
}

static void settle(void) {
    for (int i = 0; i < 20000 && atomic_load(&FAKE_ACTIVE) > 0; i++) {
        pd_sleep_ms(1);
    }
    pd_sleep_ms(40);
}

static int compare_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void print_log(void) {
    settle();
    pd_mutex_lock(&FAKE_LOCK);
    if (LOG_LEN > 1) {
        qsort(FAKE_LOG, LOG_LEN, sizeof *FAKE_LOG, compare_text);
    }
    for (size_t i = 0; i < LOG_LEN; i++) {
        line_start(FAKE_LOG[i]);
        line_end();
        free(FAKE_LOG[i]);
    }
    LOG_LEN = 0;
    pd_mutex_unlock(&FAKE_LOCK);
}

static void add_route(char **words) {
    route r;
    memset(&r, 0, sizeof r);
    r.url = text_of(words[1]);
    const char *mode = words[2];
    r.mode = !strcmp(mode, "fail")       ? ROUTE_FAIL
             : !strcmp(mode, "hang")     ? ROUTE_HANG
             : !strcmp(mode, "bodyerr")  ? ROUTE_BODYERR
             : !strcmp(mode, "sendhang") ? ROUTE_SENDHANG
                                         : ROUTE_OK;
    r.status = (uint16_t)strtoul(words[3], NULL, 10);
    r.declared = strcmp(words[4], "-") != 0;
    r.length = r.declared ? strtoull(words[4], NULL, 10) : 0;
    r.chunk = (size_t)strtoull(words[5], NULL, 10);
    char *headers = text_of(words[6]);
    for (char *line = headers; *line;) {
        char *end = strchr(line, '\n');
        if (end) {
            *end = 0;
        }
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            pam_http_header header = {pd_xstrndup(line, strlen(line)), pd_xstrndup(colon + 1, strlen(colon + 1))};
            size_t cap = r.header_count;
            PD_VEC_PUSH(r.headers, r.header_count, cap, header);
        }
        if (!end) {
            break;
        }
        line = end + 1;
    }
    free(headers);
    r.body = unhex(words[7], &r.body_len);
    pd_mutex_lock(&FAKE_LOCK);
    PD_VEC_PUSH(ROUTES, ROUTE_LEN, ROUTE_CAP, r);
    pd_mutex_unlock(&FAKE_LOCK);
}

/* ---- helpers ---------------------------------------------------------------------------- */

static char *case_path(const char *relative) { return pd_path_join(CASE_DIR, relative); }

static char *sandbox(void) {
    char *data = case_path("data");
    char *root = pd_sandbox_root(data);
    free(data);
    return root;
}

/* An absolute path printed relative to the canonical case directory. */
static void put_case_relative(const char *path) {
    char *base = realpath(CASE_DIR, NULL);
    size_t n = base ? strlen(base) : 0;
    if (base && strncmp(path, base, n) == 0 && path[n] == '/') {
        put_norm_hex((const uint8_t *)path + n + 1, strlen(path + n + 1));
    } else {
        put_norm_hex((const uint8_t *)path, strlen(path));
    }
    free(base);
}

static void put_reference(const pd_file_reference *reference) {
    line_start(" ");
    put_norm_hex((const uint8_t *)reference->path, strlen(reference->path));
    line_start(" ");
    put_norm_hex((const uint8_t *)reference->name, strlen(reference->name));
    line_start(" ");
    put_text_hex(reference->mime_type);
    char size[32];
    snprintf(size, sizeof size, " %llu", (unsigned long long)reference->size);
    line_start(size);
}

typedef struct fetch_progress {
    uint64_t calls, received, total;
} fetch_progress;

static void count_progress(void *context, uint64_t received, uint64_t total) {
    fetch_progress *p = context;
    p->calls++;
    p->received = received;
    p->total = total;
}

static pd_host_module *net_create(const char *name, const char *argument) {
    char *data = case_path("data");
    char *assets = case_path("assets");
    char *cache = case_path("cache");
    pd_host_module *module = NULL;
    if (!strcmp(name, "files")) {
        module = pd_files_module_new(data, assets, fake_http());
    } else if (!strcmp(name, "http")) {
        char *root = pd_sandbox_root(data);
        module = pd_http_module_new(root, fake_http(), argument && !strcmp(argument, "1"));
        free(root);
    } else {
        module = pd_image_prefetch_new(cache, fake_http());
    }
    free(data);
    free(assets);
    free(cache);
    return module;
}

static bool net_command(char **words, size_t count) {
    const char *name = words[0];
    if (!strcmp(name, "route")) {
        add_route(words);
    } else if (!strcmp(name, "settle")) {
        settle();
        drain(false, 0, 0);
    } else if (!strcmp(name, "awaitactive")) {
        for (int i = 0; i < 2000 && atomic_load(&FAKE_ACTIVE) == 0; i++) {
            pd_sleep_ms(1);
        }
        pd_sleep_ms(5);
    } else if (!strcmp(name, "log")) {
        print_log();
        drain(false, 0, 0);
    } else if (!strcmp(name, "url")) {
        char *text = text_of(words[1]);
        pd_url url;
        if (!pd_parse_url(pd_str_c(text), &url)) {
            line_start("u -");
        } else {
            line_start("u ");
            put_text_hex(url.scheme);
            line_start(" ");
            put_text_hex(url.host);
            char port[16] = " -";
            if (url.has_port) {
                snprintf(port, sizeof port, " %u", (unsigned)url.port);
            }
            line_start(port);
            line_start(url.credentials ? " 1" : " 0");
            line_start(pd_url_is_loopback(&url) ? " 1 " : " 0 ");
            char *origin = pd_url_origin(&url);
            put_text_hex(origin);
            free(origin);
            pd_url_free(&url);
        }
        line_end();
        free(text);
    } else if (!strcmp(name, "mime")) {
        char *text = text_of(words[1]);
        line_start("m ");
        put_text_hex(pd_mime_for_name(pd_str_c(text)));
        line_end();
        free(text);
    } else if (!strcmp(name, "exts")) {
        char *text = text_of(words[1]);
        size_t n;
        const char **list = pd_extensions_for_mime(pd_str_c(text), &n);
        line_start("x");
        for (size_t i = 0; i < n; i++) {
            line_start(" ");
            line_start(list[i]);
        }
        line_end();
        free(list);
        free(text);
    } else if (!strcmp(name, "resolve") || !strcmp(name, "uri")) {
        char *text = text_of(words[1]);
        char *root = sandbox();
        const char *error = NULL;
        char *path = !strcmp(name, "uri") ? pd_files_resolve_uri(root, pd_str_c(text))
                                          : pd_files_resolve(root, pd_str_c(text), &error);
        if (path) {
            line_start("r ");
            put_case_relative(path);
        } else if (error) {
            line_start("r! ");
            put_text_hex(error);
        } else {
            line_start("r -");
        }
        line_end();
        free(path);
        free(root);
        free(text);
    } else if (!strcmp(name, "pick") || !strcmp(name, "importsel")) {
        size_t len;
        uint8_t *bytes = unhex(words[1], &len);
        pd_wiremap request;
        const char *error = NULL;
        pd_pick_request pick;
        if (!pd_request_map(bytes, len, &request, &error)) {
            line_start("p! ");
            put_text_hex(error);
        } else if (!pd_pick_request_parse(&request, &pick, &error)) {
            line_start("p! ");
            put_text_hex(error);
            pd_wiremap_free(&request);
        } else if (!strcmp(name, "pick")) {
            static const char *const KINDS[] = {"image", "video", "audio", "any", "media"};
            char head[160];
            snprintf(head, sizeof head, "p %s ", KINDS[pick.kind]);
            line_start(head);
            if (pick.mime_type) {
                put_text_hex(pick.mime_type);
            } else {
                line_start("-");
            }
            snprintf(head, sizeof head, " %llu %zu %llu", (unsigned long long)pick.maximum_bytes, pick.limit,
                     (unsigned long long)pd_pick_request_selection_bytes(&pick));
            line_start(head);
            size_t n;
            const char **list = pd_pick_request_extensions(&pick, &n);
            for (size_t i = 0; i < n; i++) {
                line_start(" ");
                line_start(list[i]);
            }
            free(list);
            pd_pick_request_free(&pick);
            pd_wiremap_free(&request);
        } else {
            char **sources = pd_xcalloc(count, sizeof *sources);
            for (size_t i = 2; i < count; i++) {
                char *relative = text_of(words[i]);
                sources[i - 2] = case_path(relative);
                free(relative);
            }
            char *root = sandbox();
            pd_file_reference *items;
            size_t n;
            char *failure = NULL;
            if (pd_import_selection(root, (const char *const *)sources, count - 2, &pick, &items, &n, &failure)) {
                char head[32];
                snprintf(head, sizeof head, "s %zu", n);
                line_start(head);
                for (size_t i = 0; i < n; i++) {
                    put_reference(&items[i]);
                    pd_file_reference_free(&items[i]);
                }
                free(items);
            } else {
                line_start("s! ");
                put_text_hex(failure);
                free(failure);
            }
            for (size_t i = 0; i + 2 < count; i++) {
                free(sources[i]);
            }
            free(sources);
            free(root);
            pd_pick_request_free(&pick);
            pd_wiremap_free(&request);
        }
        line_end();
        free(bytes);
    } else if (!strcmp(name, "import")) {
        uint64_t maximum = strtoull(words[1], NULL, 10);
        char *relative = text_of(words[2]);
        char *source = case_path(relative);
        char *root = sandbox();
        pd_file_reference reference;
        char *failure = NULL;
        if (pd_import_picked(root, source, maximum, &reference, &failure)) {
            line_start("i");
            put_reference(&reference);
            pd_file_reference_free(&reference);
        } else {
            line_start("i! ");
            put_text_hex(failure);
            free(failure);
        }
        line_end();
        free(root);
        free(source);
        free(relative);
    } else if (!strcmp(name, "imghdr")) {
        char *text = text_of(words[1]);
        size_t n;
        pd_header_pair *pairs = pd_parse_image_request_headers(pd_str_c(text), &n);
        line_start("g");
        for (size_t i = 0; i < n; i++) {
            line_start(" ");
            put_text_hex(pairs[i].name);
            line_start(":");
            put_text_hex(pairs[i].value);
        }
        line_end();
        pd_header_pairs_free(pairs, n);
        free(text);
    } else if (!strcmp(name, "fetch")) {
        char *url = text_of(words[1]);
        char *key = text_of(words[2]);
        char *packed = text_of(words[3]);
        size_t n;
        pd_header_pair *pairs = pd_parse_image_request_headers(pd_str_c(packed), &n);
        char *cache = case_path("cache");
        char *root = pd_image_cache_root(cache);
        pd_http http = fake_http();
        atomic_bool never;
        atomic_init(&never, false);
        fetch_progress progress = {0, 0, 0};
        char *failure = NULL;
        char *path = pd_fetch_to_cache_reporting(&http, root, pd_str_c(url), pd_str_c(key), pairs, n, &never,
                                                 count_progress, &progress, &failure);
        if (path) {
            char tail[96];
            line_start("c ");
            put_case_relative(path);
            snprintf(tail, sizeof tail, " %llu %llu %llu", (unsigned long long)progress.calls,
                     (unsigned long long)progress.received, (unsigned long long)progress.total);
            line_start(tail);
            free(path);
        } else {
            line_start("c! ");
            put_text_hex(failure);
            free(failure);
        }
        line_end();
        free(root);
        free(cache);
        pd_header_pairs_free(pairs, n);
        free(url);
        free(key);
        free(packed);
    } else if (!strcmp(name, "symlink")) {
        char *target = text_of(words[1]);
        char *relative = text_of(words[2]);
        char *link = case_path(relative);
        char *parent = pd_xstrndup(link, (size_t)(strrchr(link, '/') - link));
        pd_create_dir_all(parent);
        if (symlink(target, link) != 0) {
            /* already there: as the recorder, carry on */
        }
        free(parent);
        free(link);
        free(relative);
        free(target);
    } else if (!strcmp(name, "mkdir")) {
        char *relative = text_of(words[1]);
        char *path = case_path(relative);
        pd_create_dir_all(path);
        free(path);
        free(relative);
    } else {
        return false;
    }
    return true;
}

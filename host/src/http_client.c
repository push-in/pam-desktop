/* The HTTP client over libcurl, loaded at run time (dlopen) so the host
 * links against nothing beyond libc, zlib and libdl. Port of
 * http_client.rs (`UreqClient`): HTTP/1.1, every status is a response,
 * redirects only when asked (at most 10), no automatic Accept or
 * Accept-Encoding, the caller's framing headers replaced by a fixed
 * Content-Length, a per-read timeout and a cancellation flag. */
#define _GNU_SOURCE
#include "pam_http.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "stream.h"
#include "util.h"

#define USER_AGENT "pam-desktop/2.3.1"
#define MAX_REDIRECTS 10L
#define CANCELLED "Request cancelled"
#define BUFFER_LIMIT (1024u * 1024u)

/* ---- the slice of libcurl's stable ABI in use -------------------------------------------- */

typedef void CURL;
typedef void CURLM;
struct curl_slist;
typedef int CURLcode;
typedef int CURLMcode;
typedef struct {
    int msg;
    CURL *easy_handle;
    union {
        void *whatever;
        CURLcode result;
    } data;
} CURLMsg;

enum {
    OPT_WRITEDATA = 10001,
    OPT_URL = 10002,
    OPT_SOCKOPTFUNCTION = 20148,
    OPT_OPENSOCKETFUNCTION = 20163,
    OPT_OPENSOCKETDATA = 10164,
    OPT_RESOLVE = 10203,
    OPT_CLOSESOCKETFUNCTION = 20208,
    OPT_READDATA = 10009,
    OPT_USERAGENT = 10018,
    OPT_HTTPHEADER = 10023,
    OPT_HEADERDATA = 10029,
    OPT_CUSTOMREQUEST = 10036,
    OPT_XFERINFODATA = 10057,
    OPT_WRITEFUNCTION = 20011,
    OPT_READFUNCTION = 20012,
    OPT_HEADERFUNCTION = 20079,
    OPT_XFERINFOFUNCTION = 20219,
    OPT_NOPROGRESS = 43,
    OPT_NOBODY = 44,
    OPT_UPLOAD = 46,
    OPT_FOLLOWLOCATION = 52,
    OPT_MAXREDIRS = 68,
    OPT_HTTP_VERSION = 84,
    OPT_NOSIGNAL = 99,
    OPT_TIMEOUT_MS = 155,
    OPT_CONNECTTIMEOUT_MS = 156,
    OPT_PROTOCOLS = 181,
    OPT_REDIR_PROTOCOLS = 182,
    OPT_INFILESIZE_LARGE = 30115,
};
#define INFO_RESPONSE_CODE 0x200002
#define INFO_CONNECT_TIME 0x300005
#define HTTP_VERSION_1_1 2L
#define PROTO_HTTP_HTTPS 3L
#define MSG_DONE 1
#define READFUNC_ABORT 0x10000000
#define WRITEFUNC_PAUSE 0x10000001
#define PAUSE_CONT 0
#define E_OK 0
#define E_UNSUPPORTED_PROTOCOL 1
#define E_URL_MALFORMAT 3
#define E_COULDNT_RESOLVE_PROXY 5
#define E_COULDNT_RESOLVE_HOST 6
#define E_COULDNT_CONNECT 7
#define E_READ_ERROR 26
#define E_OPERATION_TIMEDOUT 28
#define E_ABORTED_BY_CALLBACK 42
#define E_AGAIN 81
#define OPT_CONNECT_ONLY 141
#define INFO_ACTIVESOCKET 0x50002c

typedef struct curl_api {
    CURLcode (*global_init)(long);
    CURL *(*easy_init)(void);
    CURLcode (*easy_setopt)(CURL *, int, ...);
    CURLcode (*easy_getinfo)(CURL *, int, ...);
    CURLcode (*easy_pause)(CURL *, int);
    void (*easy_cleanup)(CURL *);
    const char *(*easy_strerror)(CURLcode);
    struct curl_slist *(*slist_append)(struct curl_slist *, const char *);
    void (*slist_free_all)(struct curl_slist *);
    CURLM *(*multi_init)(void);
    CURLMcode (*multi_add_handle)(CURLM *, CURL *);
    CURLMcode (*multi_remove_handle)(CURLM *, CURL *);
    CURLMcode (*multi_perform)(CURLM *, int *);
    CURLMcode (*multi_wait)(CURLM *, void *, unsigned, int, int *);
    CURLMsg *(*multi_info_read)(CURLM *, int *);
    CURLMcode (*multi_cleanup)(CURLM *);
    CURLcode (*easy_perform)(CURL *);
    CURLcode (*easy_send)(CURL *, const void *, size_t, size_t *);
    CURLcode (*easy_recv)(CURL *, void *, size_t, size_t *);
} curl_api;

static curl_api api;
static bool api_ready;
static pthread_once_t api_once = PTHREAD_ONCE_INIT;

static void load_api(void) {
    static const char *const names[] = {
#ifdef __APPLE__
        "/usr/lib/libcurl.4.dylib", "libcurl.4.dylib",
#else
        "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so",
#endif
    };
    void *library = NULL;
    for (size_t index = 0; !library && index < sizeof names / sizeof *names; index++)
        library = dlopen(names[index], RTLD_NOW | RTLD_LOCAL);
    if (!library) return;
#define LOAD(field, symbol)                                         \
    do {                                                            \
        *(void **)&api.field = dlsym(library, symbol);              \
        if (!api.field) return;                                     \
    } while (0)
    LOAD(global_init, "curl_global_init");
    LOAD(easy_init, "curl_easy_init");
    LOAD(easy_setopt, "curl_easy_setopt");
    LOAD(easy_getinfo, "curl_easy_getinfo");
    LOAD(easy_pause, "curl_easy_pause");
    LOAD(easy_cleanup, "curl_easy_cleanup");
    LOAD(easy_strerror, "curl_easy_strerror");
    LOAD(slist_append, "curl_slist_append");
    LOAD(slist_free_all, "curl_slist_free_all");
    LOAD(multi_init, "curl_multi_init");
    LOAD(multi_add_handle, "curl_multi_add_handle");
    LOAD(multi_remove_handle, "curl_multi_remove_handle");
    LOAD(multi_perform, "curl_multi_perform");
    LOAD(multi_wait, "curl_multi_wait");
    LOAD(multi_info_read, "curl_multi_info_read");
    LOAD(multi_cleanup, "curl_multi_cleanup");
    LOAD(easy_perform, "curl_easy_perform");
    LOAD(easy_send, "curl_easy_send");
    LOAD(easy_recv, "curl_easy_recv");
#undef LOAD
    /* CURL_GLOBAL_ALL (SSL | WIN32) */
    api_ready = api.global_init(3) == E_OK;
}

/* ---- requests ------------------------------------------------------------------------------- */

pam_http_request pam_http_get(const char *url) {
    pam_http_request request;
    memset(&request, 0, sizeof request);
    request.method = "GET";
    request.url = url;
    request.connect_timeout_ms = 10000;
    request.read_timeout_ms = 30000;
    return request;
}

static bool token_char(unsigned char c) {
    if (c >= '0' && c <= '9') return true;
    if ((c | 32) >= 'a' && (c | 32) <= 'z') return true;
    return c && strchr("!#$%&'*+-.^_`|~", c) != NULL;
}

static bool valid_token(const char *text) {
    if (!*text) return false;
    for (const unsigned char *at = (const unsigned char *)text; *at; at++) {
        if (!token_char(*at)) return false;
    }
    return true;
}

/* http::HeaderValue: visible ASCII, tab, space and obs-text. */
static bool valid_value(const char *text) {
    for (const unsigned char *at = (const unsigned char *)text; *at; at++) {
        if ((*at < 32 && *at != '\t') || *at == 127) return false;
    }
    return true;
}

static bool frames_body(const char *name) {
    return !strcasecmp(name, "content-length") || !strcasecmp(name, "transfer-encoding");
}

/* http::Uri: no whitespace or controls, a scheme and an authority. */
static bool valid_url(const char *url) {
    for (const unsigned char *at = (const unsigned char *)url; *at; at++) {
        if (*at <= 32 || *at == 127 || *at == '"' || *at == '<' || *at == '>' || *at == '\\' || *at == '^' ||
            *at == '`' || *at == '{' || *at == '|' || *at == '}')
            return false;
    }
    const char *separator = strstr(url, "://");
    return separator && separator != url && separator[3] && separator[3] != '/';
}

/* ---- the exchange ----------------------------------------------------------------------------- */

typedef struct exchange {
    CURL *easy;
    CURLM *multi;
    struct curl_slist *headers;
    const pam_http_request *request;
    pam_http_progress progress;
    void *progress_context;
    const atomic_bool *cancel;
    /* the upload */
    int fd;
    const uint8_t *bytes;
    uint64_t sent, total;
    char *upload_error;
    /* the response */
    pam_buf received_headers; /* "name\0value\0" pairs of the current response */
    size_t received_count;
    bool headers_done;
    long status;
    pam_buf body;
    size_t body_at;
    bool paused, finished;
    CURLcode result;
    uint64_t last_activity, deadline_unused;
    uint64_t seen_down, seen_up;
    bool read_timed_out;
} exchange;

struct pam_http_body {
    exchange *x;
};

static bool cancelled(const exchange *x) { return x->cancel && atomic_load_explicit(x->cancel, memory_order_relaxed); }

static size_t on_read(char *buffer, size_t size, size_t count, void *data) {
    exchange *x = data;
    size_t capacity = size * count;
    if (cancelled(x)) {
        free(x->upload_error);
        x->upload_error = pam_strdup(CANCELLED);
        return READFUNC_ABORT;
    }
    uint64_t remaining = x->total - x->sent;
    if (remaining == 0 || capacity == 0) return 0;
    size_t wanted = remaining < capacity ? (size_t)remaining : capacity;
    long got;
    const pam_http_request *request = x->request;
    if (request->body_kind == PAM_HTTP_BODY_BYTES) {
        /* `length` is the declared size; the bytes are exactly that long. */
        memcpy(buffer, x->bytes + x->sent, wanted);
        got = (long)wanted;
    } else if (request->body_kind == PAM_HTTP_BODY_FILE) {
        ssize_t n;
        do n = read(x->fd, buffer, wanted);
        while (n < 0 && errno == EINTR);
        if (n < 0) {
            free(x->upload_error);
            x->upload_error = pam_os_error(errno);
            return READFUNC_ABORT;
        }
        got = (long)n;
    } else {
        char *error = NULL;
        got = request->read(request->context, buffer, wanted, &error);
        if (got < 0) {
            free(x->upload_error);
            x->upload_error = error ? error : pam_strdup("Request body could not be read");
            return READFUNC_ABORT;
        }
    }
    if (got == 0) {
        free(x->upload_error);
        x->upload_error = pam_strdup("Request body ended before its declared length");
        return READFUNC_ABORT;
    }
    x->sent += (uint64_t)got;
    x->last_activity = pam_monotonic_ms();
    if (x->progress) x->progress(x->progress_context, x->sent, x->total);
    return (size_t)got;
}

static size_t on_header(char *line, size_t size, size_t count, void *data) {
    exchange *x = data;
    size_t length = size * count;
    x->last_activity = pam_monotonic_ms();
    size_t end = length;
    while (end && (line[end - 1] == '\n' || line[end - 1] == '\r')) end--;
    if (end >= 5 && !memcmp(line, "HTTP/", 5)) {
        x->received_headers.length = 0;
        x->received_count = 0;
        x->headers_done = false;
        return length;
    }
    if (end == 0) {
        long status = 0;
        api.easy_getinfo(x->easy, INFO_RESPONSE_CODE, &status);
        if (status >= 100 && status < 200) return length;
        bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        if (redirect && x->request->follow_redirects) {
            for (size_t at = 0, index = 0; index < x->received_count; index++) {
                const char *name = (const char *)x->received_headers.data + at;
                at += strlen(name) + 1;
                at += strlen((const char *)x->received_headers.data + at) + 1;
                if (!strcmp(name, "location")) return length; /* curl follows it */
            }
        }
        x->status = status;
        x->headers_done = true;
        return length;
    }
    if (line[0] == ' ' || line[0] == '\t') return length; /* obsolete folding */
    const char *colon = memchr(line, ':', end);
    if (!colon) return length;
    size_t name_length = (size_t)(colon - line);
    for (size_t index = 0; index < name_length; index++) {
        char c = line[index];
        pam_buf_push(&x->received_headers, (uint8_t)(c >= 'A' && c <= 'Z' ? c + 32 : c));
    }
    pam_buf_push(&x->received_headers, 0);
    size_t start = name_length + 1;
    while (start < end && (line[start] == ' ' || line[start] == '\t')) start++;
    size_t stop = end;
    while (stop > start && (line[stop - 1] == ' ' || line[stop - 1] == '\t')) stop--;
    pam_buf_utf8_lossy(&x->received_headers, (const uint8_t *)line + start, stop - start);
    pam_buf_push(&x->received_headers, 0);
    x->received_count++;
    return length;
}

static size_t on_write(char *data, size_t size, size_t count, void *context) {
    exchange *x = context;
    size_t length = size * count;
    if (cancelled(x)) return 0;
    if (x->body.length - x->body_at >= BUFFER_LIMIT) {
        x->paused = true;
        return WRITEFUNC_PAUSE;
    }
    if (x->body_at && x->body_at == x->body.length) {
        x->body.length = 0;
        x->body_at = 0;
    }
    pam_buf_append(&x->body, data, length);
    x->last_activity = pam_monotonic_ms();
    return length;
}

static int on_progress(void *data, int64_t down_total, int64_t down_now, int64_t up_total, int64_t up_now) {
    (void)down_total;
    (void)up_total;
    exchange *x = data;
    if (cancelled(x)) return 1;
    if ((uint64_t)down_now != x->seen_down || (uint64_t)up_now != x->seen_up) {
        x->seen_down = (uint64_t)down_now;
        x->seen_up = (uint64_t)up_now;
        x->last_activity = pam_monotonic_ms();
    }
    if (x->request->read_timeout_ms && !x->paused &&
        pam_monotonic_ms() - x->last_activity > x->request->read_timeout_ms) {
        x->read_timed_out = true;
        return 1;
    }
    return 0;
}

static char *transport_message(exchange *x, CURLcode code) {
    if (cancelled(x)) return pam_strdup(CANCELLED);
    if (x->upload_error) return pam_strdup(x->upload_error);
    if (x->read_timed_out) return pam_strdup("Request timed out");
    switch (code) {
    case E_COULDNT_RESOLVE_HOST:
    case E_COULDNT_RESOLVE_PROXY: return pam_strdup("Host not found");
    case E_COULDNT_CONNECT: return pam_strdup("Connection failed");
    case E_OPERATION_TIMEDOUT: {
        double connected = 0;
        api.easy_getinfo(x->easy, INFO_CONNECT_TIME, &connected);
        return pam_strdup(connected > 0 ? "Request timed out" : "Connection timed out");
    }
    case E_ABORTED_BY_CALLBACK: return pam_strdup(CANCELLED);
    case E_URL_MALFORMAT:
    case E_UNSUPPORTED_PROTOCOL: return pam_strdup("Invalid HTTP request");
    default: return pam_strdup(api.easy_strerror(code));
    }
}

/* One round of the transfer: false once it finished. */
static bool pump(exchange *x) {
    int running = 0;
    api.multi_perform(x->multi, &running);
    int queued;
    CURLMsg *message;
    while ((message = api.multi_info_read(x->multi, &queued))) {
        if (message->msg == MSG_DONE && message->easy_handle == x->easy) {
            x->finished = true;
            x->result = message->data.result;
        }
    }
    if (x->finished) return false;
    if (!running) {
        x->finished = true;
        return false;
    }
    int ready = 0;
    api.multi_wait(x->multi, NULL, 0, 50, &ready);
    /* The progress callback runs at least once a second; the read timeout
     * is checked here too so a short one fires on time. */
    if (x->request->read_timeout_ms && !x->paused && !x->read_timed_out &&
        pam_monotonic_ms() - x->last_activity > x->request->read_timeout_ms) {
        x->read_timed_out = true;
        x->finished = true;
        x->result = E_OPERATION_TIMEDOUT;
        return false;
    }
    if (cancelled(x)) {
        x->finished = true;
        x->result = E_ABORTED_BY_CALLBACK;
        return false;
    }
    return true;
}

static void exchange_free(exchange *x) {
    if (!x) return;
    if (x->multi) {
        if (x->easy) api.multi_remove_handle(x->multi, x->easy);
        api.multi_cleanup(x->multi);
    }
    if (x->easy) api.easy_cleanup(x->easy);
    if (x->headers) api.slist_free_all(x->headers);
    if (x->fd >= 0) close(x->fd);
    free(x->upload_error);
    pam_buf_free(&x->received_headers);
    pam_buf_free(&x->body);
    free(x);
}

long pam_http_body_read(pam_http_body *body, void *buffer, size_t capacity, char **error) {
    exchange *x = body->x;
    if (capacity == 0) return 0;
    while (x->body_at == x->body.length) {
        if (x->paused) {
            x->paused = false;
            x->body.length = x->body_at = 0;
            api.easy_pause(x->easy, PAUSE_CONT);
            continue;
        }
        if (x->finished) {
            if (x->result != E_OK) {
                *error = transport_message(x, x->result);
                return -1;
            }
            return 0;
        }
        pump(x);
    }
    size_t available = x->body.length - x->body_at;
    size_t count = available < capacity ? available : capacity;
    memcpy(buffer, x->body.data + x->body_at, count);
    x->body_at += count;
    return (long)count;
}

const char *pam_http_response_header(const pam_http_response *response, const char *name) {
    for (size_t index = 0; index < response->header_count; index++) {
        if (!strcmp(response->headers[index].name, name)) return response->headers[index].value;
    }
    return NULL;
}

void pam_http_response_free(pam_http_response *response) {
    if (response->body) {
        exchange_free(response->body->x);
        free(response->body);
    }
    for (size_t index = 0; index < response->header_count; index++) {
        free((char *)response->headers[index].name);
        free((char *)response->headers[index].value);
    }
    free(response->headers);
    memset(response, 0, sizeof *response);
}

static int curl_send(pam_http_client *self, const pam_http_request *request, pam_http_progress progress,
                     void *progress_context, const atomic_bool *cancel, pam_http_response *response, char **error) {
    (void)self;
    memset(response, 0, sizeof *response);
    if (cancel && atomic_load(cancel)) {
        *error = pam_strdup(CANCELLED);
        return -1;
    }
    if (!valid_token(request->method)) {
        *error = pam_strdup("Unsupported HTTP method");
        return -1;
    }
    if (!valid_url(request->url)) {
        *error = pam_strdup("Invalid HTTP request");
        return -1;
    }
    for (size_t index = 0; index < request->header_count; index++) {
        if (!valid_token(request->headers[index].name) || !valid_value(request->headers[index].value)) {
            *error = pam_strdup("Invalid HTTP request");
            return -1;
        }
    }
    exchange *x = pam_xcalloc(1, sizeof *x);
    x->fd = -1;
    x->request = request;
    x->progress = progress;
    x->progress_context = progress_context;
    x->cancel = cancel;
    if (request->body_kind == PAM_HTTP_BODY_FILE) {
        x->fd = open(request->path, O_RDONLY | O_CLOEXEC);
        if (x->fd < 0) {
            *error = pam_os_error(errno);
            exchange_free(x);
            return -1;
        }
    }
    x->bytes = request->bytes;
    x->total = request->length;
    x->easy = api.easy_init();
    x->multi = api.multi_init();
    if (!x->easy || !x->multi) {
        *error = pam_strdup("Connection failed");
        exchange_free(x);
        return -1;
    }
    CURL *easy = x->easy;
    api.easy_setopt(easy, OPT_URL, request->url);
    api.easy_setopt(easy, OPT_NOSIGNAL, 1L);
    api.easy_setopt(easy, OPT_HTTP_VERSION, HTTP_VERSION_1_1);
    api.easy_setopt(easy, OPT_PROTOCOLS, PROTO_HTTP_HTTPS);
    api.easy_setopt(easy, OPT_REDIR_PROTOCOLS, PROTO_HTTP_HTTPS);
    api.easy_setopt(easy, OPT_USERAGENT, USER_AGENT);
    api.easy_setopt(easy, OPT_CONNECTTIMEOUT_MS, (long)request->connect_timeout_ms);
    if (request->total_timeout_ms) api.easy_setopt(easy, OPT_TIMEOUT_MS, (long)request->total_timeout_ms);
    if (request->follow_redirects) {
        api.easy_setopt(easy, OPT_FOLLOWLOCATION, 1L);
        api.easy_setopt(easy, OPT_MAXREDIRS, MAX_REDIRECTS);
    }
    api.easy_setopt(easy, OPT_HEADERFUNCTION, on_header);
    api.easy_setopt(easy, OPT_HEADERDATA, x);
    api.easy_setopt(easy, OPT_WRITEFUNCTION, on_write);
    api.easy_setopt(easy, OPT_WRITEDATA, x);
    api.easy_setopt(easy, OPT_XFERINFOFUNCTION, on_progress);
    api.easy_setopt(easy, OPT_XFERINFODATA, x);
    api.easy_setopt(easy, OPT_NOPROGRESS, 0L);
    bool has_accept = false, has_expect = false;
    for (size_t index = 0; index < request->header_count; index++) {
        const pam_http_header *header = &request->headers[index];
        if (frames_body(header->name)) continue;
        if (!strcasecmp(header->name, "accept")) has_accept = true;
        if (!strcasecmp(header->name, "expect")) has_expect = true;
        char *line = *header->value ? pam_format("%s: %s", header->name, header->value) : pam_format("%s;", header->name);
        x->headers = api.slist_append(x->headers, line);
        free(line);
    }
    if (!has_accept) x->headers = api.slist_append(x->headers, "Accept:");
    if (!has_expect) x->headers = api.slist_append(x->headers, "Expect:");
    api.easy_setopt(easy, OPT_HTTPHEADER, x->headers);
    bool has_body = request->body_kind != PAM_HTTP_BODY_NONE;
    if (has_body) {
        api.easy_setopt(easy, OPT_UPLOAD, 1L);
        api.easy_setopt(easy, OPT_INFILESIZE_LARGE, (int64_t)request->length);
        api.easy_setopt(easy, OPT_READFUNCTION, on_read);
        api.easy_setopt(easy, OPT_READDATA, x);
        api.easy_setopt(easy, OPT_CUSTOMREQUEST, request->method);
    } else if (!strcmp(request->method, "HEAD")) {
        api.easy_setopt(easy, OPT_NOBODY, 1L);
    } else if (strcmp(request->method, "GET") != 0) {
        api.easy_setopt(easy, OPT_CUSTOMREQUEST, request->method);
    }
    api.multi_add_handle(x->multi, easy);
    x->last_activity = pam_monotonic_ms();
    while (!x->headers_done && pump(x)) {
    }
    if (!x->headers_done || (x->finished && x->result != E_OK && x->body.length == 0 && !x->headers_done)) {
        *error = transport_message(x, x->finished ? x->result : E_COULDNT_CONNECT);
        exchange_free(x);
        return -1;
    }
    if (cancelled(x)) {
        *error = pam_strdup(CANCELLED);
        exchange_free(x);
        return -1;
    }
    response->status = (uint16_t)x->status;
    response->header_count = x->received_count;
    response->headers = pam_xcalloc(x->received_count ? x->received_count : 1, sizeof *response->headers);
    for (size_t at = 0, index = 0; index < x->received_count; index++) {
        const char *name = (const char *)x->received_headers.data + at;
        at += strlen(name) + 1;
        const char *value = (const char *)x->received_headers.data + at;
        at += strlen(value) + 1;
        response->headers[index].name = pam_strdup(name);
        response->headers[index].value = pam_strdup(value);
    }
    const char *length = pam_http_response_header(response, "content-length");
    if (length && *length) {
        uint64_t value = 0;
        bool valid = true;
        const char *at = length;
        if (*at == '+') at++;
        if (!*at) valid = false;
        for (; valid && *at; at++) {
            if (*at < '0' || *at > '9' || value > (UINT64_MAX - (uint64_t)(*at - '0')) / 10) valid = false;
            else value = value * 10 + (uint64_t)(*at - '0');
        }
        response->has_content_length = valid;
        response->content_length = valid ? value : 0;
    }
    response->body = pam_xcalloc(1, sizeof *response->body);
    response->body->x = x;
    return 0;
}

static void curl_destroy(pam_http_client *self) { free(self); }

pam_http_client *pam_http_client_new(void) {
    pthread_once(&api_once, load_api);
    if (!api_ready) return NULL;
    pam_http_client *client = pam_xcalloc(1, sizeof *client);
    client->send = curl_send;
    client->destroy = curl_destroy;
    return client;
}

/* ---- raw streams (WebSocket) ------------------------------------------------------------------ */

struct pam_stream {
    CURL *easy; /* NULL: plain */
    struct curl_slist *resolve;
    int fd;
};

static int stream_open_socket(void *data, int purpose, void *address) {
    (void)purpose, (void)address;
    return *(int *)data;
}

/* The socket stays the caller's: pam_stream_close closes it. */
static int stream_keep_socket(void *data, int socket) {
    (void)data, (void)socket;
    return 0;
}

static int stream_socket_options(void *data, int socket, int purpose) {
    (void)data, (void)socket, (void)purpose;
    return 2; /* CURL_SOCKOPT_ALREADY_CONNECTED */
}

pam_stream *pam_stream_plain(int socket) {
    pam_stream *stream = pam_xcalloc(1, sizeof *stream);
    stream->fd = socket;
    return stream;
}

pam_stream *pam_stream_tls(int socket, const char *host, unsigned port, uint64_t timeout_ms) {
    pthread_once(&api_once, load_api);
    CURL *easy = api_ready ? api.easy_init() : NULL;
    if (!easy) return NULL;
    bool ipv6 = strchr(host, ':') != NULL;
    char *url = pam_format("https://%s%s%s:%u/", ipv6 ? "[" : "", host, ipv6 ? "]" : "", port);
    /* The name was resolved and connected by the caller: pin it to the
     * peer's address so curl does not resolve it again (the socket
     * callbacks then hand curl the connected socket). An IP host is not
     * resolved anyway. */
    struct curl_slist *resolve = NULL;
    struct sockaddr_storage peer;
    socklen_t peer_size = sizeof peer;
    char address[INET6_ADDRSTRLEN] = {0};
    if (!ipv6 && getpeername(socket, (struct sockaddr *)&peer, &peer_size) == 0) {
        const void *raw = peer.ss_family == AF_INET6 ? (const void *)&((struct sockaddr_in6 *)&peer)->sin6_addr
                                                     : (const void *)&((struct sockaddr_in *)&peer)->sin_addr;
        if (inet_ntop(peer.ss_family, raw, address, sizeof address)) {
            char *entry = peer.ss_family == AF_INET6 ? pam_format("%s:%u:[%s]", host, port, address)
                                                     : pam_format("%s:%u:%s", host, port, address);
            resolve = api.slist_append(NULL, entry);
            free(entry);
        }
    }
    int handed = socket;
    api.easy_setopt(easy, OPT_URL, url);
    api.easy_setopt(easy, OPT_NOSIGNAL, 1L);
    api.easy_setopt(easy, OPT_PROTOCOLS, PROTO_HTTP_HTTPS);
    api.easy_setopt(easy, OPT_CONNECT_ONLY, 1L);
    api.easy_setopt(easy, OPT_CONNECTTIMEOUT_MS, (long)timeout_ms);
    if (resolve) api.easy_setopt(easy, OPT_RESOLVE, resolve);
    api.easy_setopt(easy, OPT_OPENSOCKETFUNCTION, stream_open_socket);
    api.easy_setopt(easy, OPT_OPENSOCKETDATA, &handed);
    api.easy_setopt(easy, OPT_SOCKOPTFUNCTION, stream_socket_options);
    api.easy_setopt(easy, OPT_CLOSESOCKETFUNCTION, stream_keep_socket);
    CURLcode code = api.easy_perform(easy);
    free(url);
    if (code != E_OK) {
        api.easy_cleanup(easy);
        if (resolve) api.slist_free_all(resolve);
        return NULL;
    }
    pam_stream *stream = pam_xcalloc(1, sizeof *stream);
    stream->easy = easy;
    stream->resolve = resolve;
    stream->fd = socket;
    return stream;
}

long pam_stream_send(pam_stream *stream, const void *bytes, size_t length) {
    if (!stream->easy) {
        ssize_t count = send(stream->fd, bytes, length, MSG_NOSIGNAL);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return PAM_STREAM_AGAIN;
        return count < 0 ? -1 : (long)count;
    }
    size_t sent = 0;
    CURLcode code = api.easy_send(stream->easy, bytes, length, &sent);
    if (code == E_AGAIN) return PAM_STREAM_AGAIN;
    return code == E_OK ? (long)sent : -1;
}

long pam_stream_recv(pam_stream *stream, void *buffer, size_t capacity) {
    if (!stream->easy) {
        ssize_t count = recv(stream->fd, buffer, capacity, 0);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return PAM_STREAM_AGAIN;
        return count < 0 ? -1 : (long)count;
    }
    size_t received = 0;
    CURLcode code = api.easy_recv(stream->easy, buffer, capacity, &received);
    if (code == E_AGAIN) return PAM_STREAM_AGAIN;
    return code == E_OK ? (long)received : -1;
}

void pam_stream_close(pam_stream *stream) {
    if (!stream) return;
    if (stream->easy) {
        api.easy_cleanup(stream->easy);
        if (stream->resolve) api.slist_free_all(stream->resolve);
    }
    close(stream->fd);
    free(stream);
}

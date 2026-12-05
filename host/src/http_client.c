/* The HTTP client over libcurl, loaded at run time (dlopen) so the host
 * links against nothing beyond libc, zlib and libdl. Port of
 * http_client.rs (`UreqClient`) with ureq 3's behaviour around libcurl:
 * URLs parsed as the `http` crate parses them, names resolved and sockets
 * connected here as ureq does (libcurl then speaks HTTP/1.1 and TLS over
 * the connected socket), redirects followed here by ureq-proto's rules,
 * ureq's timeouts, and every failure in the words ureq::Error gives it.
 * Every status is a response; no automatic Accept or Accept-Encoding; the
 * caller's framing headers replaced by a fixed Content-Length; a
 * cancellation flag. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "pam_http.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "net.h"
#ifdef _WIN32
/* Windows: no system libcurl; curl_windows.c provides the slice in use
 * over Winsock and SChannel. Socket errors are Winsock codes, shown as
 * Rust shows them ("... (os error 10061)"). */
#include "curl_windows.h"
#define strncasecmp _strnicmp
#define strcasecmp _stricmp
#define SOCKET_ERROR_CODE() WSAGetLastError()
#define CONNECT_PENDING(code) ((code) == WSAEWOULDBLOCK)
#define CONNECT_TIMED_OUT WSAETIMEDOUT
#define OS_ERROR(code) pam_os_error(PAM_WIN32_ERROR(code))
#define poll WSAPoll
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <locale.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <strings.h>
#define SOCKET_ERROR_CODE() errno
#define CONNECT_PENDING(code) ((code) == EINPROGRESS)
#define CONNECT_TIMED_OUT ETIMEDOUT
#define OS_ERROR(code) pam_os_error(code)
#endif

#include "stream.h"
#include "uri.h"
#include "util.h"

#define USER_AGENT "pam-desktop/2.3.1"
#define MAX_REDIRECTS 10L
#define CANCELLED "Request cancelled"
#define BUFFER_LIMIT (1024u * 1024u)
#define CURL_ERROR_SIZE 256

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
#define INFO_OS_ERRNO 0x200019
#define INFO_APPCONNECT_TIME_T 0x600038
#define OPT_ERRORBUFFER 10010
#define OPT_PROXY 10004
#define E_WEIRD_SERVER_REPLY 8
#define E_PARTIAL_FILE 18
#define E_OUT_OF_MEMORY 27
#define E_GOT_NOTHING 52
#define E_SEND_ERROR 55
#define E_RECV_ERROR 56
#define E_TOO_LARGE 100
#define E_SSL_CONNECT_ERROR 35
#define E_PEER_FAILED_VERIFICATION 60
#define E_SSL_CERTPROBLEM 58
#define E_SSL_CIPHER 59
#define E_SSL_CACERT_BADFILE 77
#define E_SSL_ISSUER_ERROR 83
#define INFO_SSL_VERIFYRESULT 0x20000D

static int stream_open_socket(void *data, int purpose, void *address);
static int stream_keep_socket(void *data, int socket);
static int stream_socket_options(void *data, int socket, int purpose);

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

#ifdef _WIN32
static void load_api(void) {
    api.global_init = pam_curl_global_init;
    api.easy_init = pam_curl_easy_init;
    api.easy_setopt = pam_curl_easy_setopt;
    api.easy_getinfo = pam_curl_easy_getinfo;
    api.easy_pause = pam_curl_easy_pause;
    api.easy_cleanup = pam_curl_easy_cleanup;
    api.easy_strerror = pam_curl_easy_strerror;
    api.slist_append = pam_curl_slist_append;
    api.slist_free_all = pam_curl_slist_free_all;
    api.multi_init = pam_curl_multi_init;
    api.multi_add_handle = pam_curl_multi_add_handle;
    api.multi_remove_handle = pam_curl_multi_remove_handle;
    api.multi_perform = pam_curl_multi_perform;
    api.multi_wait = pam_curl_multi_wait;
    api.multi_info_read = (CURLMsg * (*)(CURLM *, int *)) pam_curl_multi_info_read;
    api.multi_cleanup = pam_curl_multi_cleanup;
    api_ready = api.global_init(3) == E_OK;
}
#else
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
#endif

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

/* ---- failures, in ureq's words ----------------------------------------------------------------- */

/* The ureq::Error variants a transfer can end with. */
typedef enum fail_kind {
    FAIL_NONE,
    FAIL_IO,             /* Error::Io: text is the io::Error's */
    FAIL_TIMEOUT,        /* Error::Timeout: text is the reason ("connect", "per read", ...) */
    FAIL_HOST_NOT_FOUND, /* Error::HostNotFound */
    FAIL_OTHER,          /* any other: text is its Display */
    FAIL_CANCELLED,
} fail_kind;

typedef struct failure {
    fail_kind kind;
    char *text;
} failure;

/* Keeps the first failure. */
static void fail(failure *f, fail_kind kind, char *text) {
    if (f->kind != FAIL_NONE) {
        free(text);
        return;
    }
    f->kind = kind;
    f->text = text;
}

/* Display for ureq::Error. */
static char *ureq_display(const failure *f) {
    switch (f->kind) {
    case FAIL_IO: return pam_format("io: %s", f->text);
    case FAIL_TIMEOUT: return pam_format("timeout: %s", f->text);
    case FAIL_HOST_NOT_FOUND: return pam_strdup("host not found");
    case FAIL_CANCELLED: return pam_strdup(CANCELLED);
    default: return pam_strdup(f->text ? f->text : "");
    }
}

/* http_client.rs `message`: the words the fetch module shows. */
static char *module_message(const failure *f) {
    switch (f->kind) {
    case FAIL_TIMEOUT:
        return pam_strdup(!strcmp(f->text, "resolve") || !strcmp(f->text, "connect") ? "Connection timed out"
                                                                                       : "Request timed out");
    case FAIL_HOST_NOT_FOUND: return pam_strdup("Host not found");
    case FAIL_IO: return pam_strdup(f->text);
    default: return ureq_display(f);
    }
}

/* Error::into_io, displayed: what a body read fails with. */
static char *read_message(const failure *f) {
    return f->kind == FAIL_IO ? pam_strdup(f->text) : ureq_display(f);
}

/* ---- resolving and connecting as ureq does (resolver.rs, transport/tcp.rs) ---------------------- */

#define MAX_ADDRS 16

typedef struct lookup {
    pthread_mutex_t lock;
    pthread_cond_t done_signal;
    int references;
    bool done;
    char *host;
    int status, system_error;
    struct addrinfo *result;
} lookup;

static void lookup_release(lookup *l) {
    pthread_mutex_lock(&l->lock);
    bool last = --l->references == 0;
    pthread_mutex_unlock(&l->lock);
    if (!last) return;
    if (l->result) freeaddrinfo(l->result);
    pthread_mutex_destroy(&l->lock);
    pthread_cond_destroy(&l->done_signal);
    free(l->host);
    free(l);
}

static void *lookup_run(void *data) {
    lookup *l = data;
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *result = NULL;
    int status = getaddrinfo(l->host, NULL, &hints, &result);
    int system_error = SOCKET_ERROR_CODE();
    pthread_mutex_lock(&l->lock);
    l->status = status;
    l->system_error = system_error;
    l->result = result;
    l->done = true;
    pthread_cond_signal(&l->done_signal);
    pthread_mutex_unlock(&l->lock);
    lookup_release(l);
    return NULL;
}

typedef struct peer_address {
    struct sockaddr_storage storage;
    socklen_t length;
} peer_address;

/* `host:port`.to_socket_addrs() on a thread, waited for at most
 * `timeout_ms`: the addresses (up to 16), or the failure. */
static size_t resolve_host(const char *host, unsigned port, uint64_t timeout_ms, const char *reason, peer_address *out,
                      failure *f) {
    /* A literal address is no lookup. */
    size_t host_length = strlen(host);
    if (host_length > 2 && host[0] == '[' && host[host_length - 1] == ']') {
        char *inner = pam_strndup(host + 1, host_length - 2);
        struct sockaddr_in6 *six = (struct sockaddr_in6 *)&out[0].storage;
        memset(&out[0], 0, sizeof out[0]);
        bool literal = inet_pton(AF_INET6, inner, &six->sin6_addr) == 1;
        free(inner);
        if (literal) {
            six->sin6_family = AF_INET6;
            six->sin6_port = htons((uint16_t)port);
            out[0].length = sizeof *six;
            return 1;
        }
    } else {
        struct sockaddr_in *four = (struct sockaddr_in *)&out[0].storage;
        memset(&out[0], 0, sizeof out[0]);
        if (inet_pton(AF_INET, host, &four->sin_addr) == 1) {
            four->sin_family = AF_INET;
            four->sin_port = htons((uint16_t)port);
            out[0].length = sizeof *four;
            return 1;
        }
    }
    lookup *l = pam_xcalloc(1, sizeof *l);
    pthread_mutex_init(&l->lock, NULL);
    pthread_cond_init(&l->done_signal, NULL);
    l->references = 2;
    l->host = pam_strdup(host);
    pthread_t thread;
    if (!pam_net_start() || pthread_create(&thread, NULL, lookup_run, l) != 0) {
        l->references = 1;
        lookup_release(l);
        fail(f, FAIL_IO, pam_os_error(EAGAIN));
        return 0;
    }
    pthread_detach(thread);
    uint64_t deadline = pam_monotonic_ms() + timeout_ms;
    pthread_mutex_lock(&l->lock);
    while (!l->done) {
        uint64_t now = pam_monotonic_ms();
        if (now >= deadline) break;
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        uint64_t wait = deadline - now;
        until.tv_sec += (time_t)(wait / 1000);
        until.tv_nsec += (long)(wait % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_sec++;
            until.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&l->done_signal, &l->lock, &until);
    }
    bool done = l->done;
    pthread_mutex_unlock(&l->lock);
    size_t count = 0;
    if (!done) {
        fail(f, FAIL_TIMEOUT, pam_strdup(reason));
    } else if (l->status != 0) {
#ifdef _WIN32
        /* std on Windows: the Winsock error getaddrinfo returned. */
        fail(f, FAIL_IO, OS_ERROR(l->status));
#else
        /* std's lookup error: the OS error for EAI_SYSTEM, else gai_strerror. */
        if (l->status == EAI_SYSTEM) fail(f, FAIL_IO, pam_os_error(l->system_error));
        else fail(f, FAIL_IO, pam_format("failed to lookup address information: %s", gai_strerror(l->status)));
#endif
    } else {
        for (struct addrinfo *at = l->result; at && count < MAX_ADDRS; at = at->ai_next) {
            if (at->ai_family != AF_INET && at->ai_family != AF_INET6) continue;
            memset(&out[count], 0, sizeof out[count]);
            memcpy(&out[count].storage, at->ai_addr, at->ai_addrlen);
            out[count].length = (socklen_t)at->ai_addrlen;
            if (at->ai_family == AF_INET) ((struct sockaddr_in *)&out[count].storage)->sin_port = htons((uint16_t)port);
            else ((struct sockaddr_in6 *)&out[count].storage)->sin6_port = htons((uint16_t)port);
            count++;
        }
        if (count == 0) fail(f, FAIL_HOST_NOT_FOUND, NULL);
    }
    lookup_release(l);
    return count;
}

/* TcpStream::connect_timeout: the socket, or PAM_NO_SOCKET with *error (an
 * OS error code, or CONNECT_TIMED_OUT for the time running out). */
static pam_socket connect_within(const peer_address *to, uint64_t timeout_ms, int *error) {
    pam_socket fd = pam_net_socket(to->storage.ss_family);
    if (fd == PAM_NO_SOCKET) {
        *error = SOCKET_ERROR_CODE();
        return PAM_NO_SOCKET;
    }
    if (connect(fd, (const struct sockaddr *)&to->storage, to->length) == 0) return fd;
    int code = SOCKET_ERROR_CODE();
    if (!CONNECT_PENDING(code)) {
        *error = code;
        pam_net_close(fd);
        return PAM_NO_SOCKET;
    }
    uint64_t start = pam_monotonic_ms();
    for (;;) {
        uint64_t elapsed = pam_monotonic_ms() - start;
        if (elapsed >= timeout_ms) {
            pam_net_close(fd);
            *error = CONNECT_TIMED_OUT;
            return PAM_NO_SOCKET;
        }
        struct pollfd poller = {fd, POLLOUT, 0};
        int ready = poll(&poller, 1, (int)(timeout_ms - elapsed < 1 ? 1 : timeout_ms - elapsed));
        if (ready < 0 && SOCKET_ERROR_CODE() == EINTR) continue;
        if (ready < 0) {
            *error = SOCKET_ERROR_CODE();
            pam_net_close(fd);
            return PAM_NO_SOCKET;
        }
        if (ready == 0) continue;
        int pending = 0;
        socklen_t size = sizeof pending;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&pending, &size);
        if (pending) {
            *error = pending;
            pam_net_close(fd);
            return PAM_NO_SOCKET;
        }
        if (poller.revents & (POLLHUP | POLLERR)) {
            *error = -1; /* "no error set after POLLHUP" */
            pam_net_close(fd);
            return PAM_NO_SOCKET;
        }
        return fd;
    }
}

static bool address_specific(int error) {
#ifdef _WIN32
    return error == WSAECONNREFUSED || error == WSAEHOSTUNREACH || error == WSAENETUNREACH || error == WSAEADDRNOTAVAIL;
#else
    return error == ECONNREFUSED || error == EHOSTUNREACH || error == ENETUNREACH || error == EADDRNOTAVAIL;
#endif
}

/* try_connect: each address in turn, the first getting half the time, the
 * next a quarter, ..., none less than 10 ms. */
static pam_socket connect_any(const peer_address *addresses, size_t count, uint64_t after_ms, const char *reason,
                              failure *f) {
    double half_power = 1.0;
    for (size_t index = 0; index < count; index++) half_power *= 0.5;
    double total_weight = 2.0 * (1.0 - half_power);
    double weight = 1.0;
    uint64_t start = pam_monotonic_ms();
    failure last = {0};
    for (size_t index = 0; index < count; index++) {
        uint64_t per = (uint64_t)((double)after_ms / 1000.0 * weight / total_weight * 1000.0);
        if (per < 10) per = 10;
        int error = 0;
        pam_socket fd = connect_within(&addresses[index], per, &error);
        if (fd != PAM_NO_SOCKET) {
            free(last.text);
            int on = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
            return fd;
        }
        if (error == CONNECT_TIMED_OUT) {
            if (pam_monotonic_ms() - start > after_ms) {
                free(last.text);
                fail(f, FAIL_TIMEOUT, pam_strdup(reason));
                return PAM_NO_SOCKET;
            }
            free(last.text);
            last = (failure){FAIL_TIMEOUT, pam_strdup("connect")};
        } else if (error > 0 && address_specific(error)) {
            free(last.text);
            last = (failure){FAIL_IO, OS_ERROR(error)};
        } else {
            free(last.text);
            fail(f, FAIL_IO, error > 0 ? OS_ERROR(error) : pam_strdup("no error set after POLLHUP"));
            return PAM_NO_SOCKET;
        }
        weight /= 2.0;
    }
    if (last.kind != FAIL_NONE) fail(f, last.kind, last.text);
    else fail(f, FAIL_IO, pam_strdup("Connection refused"));
    return PAM_NO_SOCKET;
}

/* A proxy from the environment, as ureq's Proxy::try_from_env looks: then
 * libcurl connects (through it) instead. */
static bool proxy_in_environment(void) {
#ifdef _WIN32
    return false; /* curl_windows.c speaks to no proxy: the client always connects itself */
#endif
    static const char *const names[] = {"ALL_PROXY", "all_proxy", "HTTPS_PROXY", "https_proxy", "HTTP_PROXY",
                                        "http_proxy"};
    for (size_t index = 0; index < sizeof names / sizeof *names; index++) {
        const char *value = getenv(names[index]);
        if (value && *value) return true;
    }
    return false;
}

/* ---- the exchange ----------------------------------------------------------------------------- */

enum { PHASE_HANDSHAKE, PHASE_SEND, PHASE_RESPONSE, PHASE_BODY };

typedef struct exchange {
    CURL *easy;
    CURLM *multi;
    struct curl_slist *headers, *resolve;
    const pam_http_request *request;
    pam_http_progress progress;
    void *progress_context;
    const atomic_bool *cancel;
    pam_socket socket; /* connected here; PAM_NO_SOCKET when libcurl connects */
    /* the upload (first hop only) */
    bool with_body;
    int fd;
    bool owns_fd;
    const uint8_t *bytes;
    uint64_t sent, total;
    char *upload_error;
    /* the response */
    pam_buf received_headers; /* "name\0value\0" pairs of the current response */
    size_t received_count, head_bytes;
    bool headers_done, no_body, location_opaque;
    long status;
    pam_buf body;
    size_t body_at;
    bool paused, finished;
    CURLcode result;
    failure failure;
    char detail[CURL_ERROR_SIZE];
    /* the clock */
    int phase;
    uint64_t last_activity, seen_down, seen_up;
    uint64_t handshake_limit;
    const char *handshake_reason;
    uint64_t global_deadline, response_deadline;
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

#define MAX_RESPONSE_HEADER_SIZE 65536
#define INPUT_BUFFER_SIZE 131072

static size_t on_header(char *line, size_t size, size_t count, void *data) {
    exchange *x = data;
    size_t length = size * count;
    x->last_activity = pam_monotonic_ms();
    x->head_bytes += length;
    if (x->head_bytes > MAX_RESPONSE_HEADER_SIZE) {
        size_t seen = x->head_bytes < INPUT_BUFFER_SIZE ? x->head_bytes : INPUT_BUFFER_SIZE;
        fail(&x->failure, FAIL_OTHER,
             pam_format("response header is too big: %zu > %d", seen, MAX_RESPONSE_HEADER_SIZE));
        return 0;
    }
    size_t end = length;
    while (end && (line[end - 1] == '\n' || line[end - 1] == '\r')) end--;
    if (end >= 5 && !memcmp(line, "HTTP/", 5)) {
        x->received_headers.length = 0;
        x->received_count = 0;
        x->headers_done = false;
        x->location_opaque = false;
        return length;
    }
    if (end == 0) {
        long status = 0;
        api.easy_getinfo(x->easy, INFO_RESPONSE_CODE, &status);
        /* An interim response; 101 ends the exchange without a body. */
        if (status >= 100 && status < 200 && status != 101) {
            x->head_bytes = 0;
            return length;
        }
        x->status = status;
        x->headers_done = true;
        x->no_body = status == 101;
        x->phase = PHASE_BODY;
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
    if (name_length == 8 && !strncasecmp(line, "location", 8)) {
        /* HeaderValue::to_str: visible ASCII and tabs only. */
        for (size_t index = start; index < stop; index++) {
            unsigned char c = (unsigned char)line[index];
            if ((c < 32 && c != '\t') || c >= 127) x->location_opaque = true;
        }
    }
    pam_buf_utf8_lossy(&x->received_headers, (const uint8_t *)line + start, stop - start);
    pam_buf_push(&x->received_headers, 0);
    x->received_count++;
    return length;
}

static size_t on_write(char *data, size_t size, size_t count, void *context) {
    exchange *x = context;
    size_t length = size * count;
    if (cancelled(x)) return 0;
    if (x->no_body) return length;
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
    return 0;
}

/* The errno whose text a libcurl message carries ("Recv failure:
 * Connection reset by peer"), 0 when none. */
#ifdef _WIN32
/* Windows: the socket error the transfer stopped on, as Rust shows it. */
static char *os_error_of(exchange *x, const char *detail) {
    (void)detail;
    long error = 0;
    api.easy_getinfo(x->easy, INFO_OS_ERRNO, &error);
    return error ? pam_os_error((int)error) : NULL;
}
#else
static int errno_in(const char *detail) {
    static locale_t c_locale;
#ifndef __APPLE__
    if (!c_locale) c_locale = newlocale(LC_ALL_MASK, "C", (locale_t)0);
#endif
    int found = 0;
    size_t longest = 0;
    for (int code = 1; code < 200; code++) {
#ifdef __APPLE__
        const char *name = strerror(code); /* never localized there */
        (void)c_locale;
#else
        const char *name = c_locale ? strerror_l(code, c_locale) : strerror(code);
#endif
        if (!name || !strncmp(name, "Unknown error", 13)) continue;
        size_t length = strlen(name);
        if (length > longest && strstr(detail, name)) {
            found = code;
            longest = length;
        }
    }
    return found;
}

static char *os_error_of(exchange *x, const char *detail) {
    (void)x;
    int error = errno_in(detail);
    return error ? pam_os_error(error) : NULL;
}
#endif

/* A TLS failure in rustls' words (ureq's Error::Rustls), NULL when `code`
 * is no TLS failure. */
static bool tls_code(CURLcode code) {
    switch (code) {
    case E_SSL_CONNECT_ERROR:
    case E_PEER_FAILED_VERIFICATION:
    case E_SSL_CERTPROBLEM:
    case E_SSL_CIPHER:
    case E_SSL_CACERT_BADFILE:
    case E_SSL_ISSUER_ERROR: return true;
    default: return false;
    }
}

/* A TLS failure as ureq reports rustls' (an io::Error carrying the rustls
 * error), into *f; false when `code` is no TLS failure. A certificate no
 * root vouches for is webpki's UnknownIssuer; a reset or closed
 * connection is that I/O error. */
static bool tls_failure(exchange *x, CURLcode code, failure *f) {
    if (!tls_code(code)) return false;
    const char *detail = x->detail;
    long verdict = 0;
    api.easy_getinfo(x->easy, INFO_SSL_VERIFYRESULT, &verdict);
    /* X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT(2), _DEPTH_ZERO_SELF_SIGNED_CERT
     * (18), _SELF_SIGNED_CERT_IN_CHAIN (19), _UNABLE_TO_GET_ISSUER_CERT_LOCALLY
     * (20), _UNABLE_TO_VERIFY_LEAF_SIGNATURE (21) */
    if (code == E_PEER_FAILED_VERIFICATION &&
        (verdict == 2 || verdict == 18 || verdict == 19 || verdict == 20 || verdict == 21 ||
         strstr(detail, "self-signed") || strstr(detail, "self signed") || strstr(detail, "issuer"))) {
        fail(f, FAIL_IO, pam_strdup("invalid peer certificate: UnknownIssuer"));
        return true;
    }
#ifdef _WIN32
    /* X509_V_ERR_HOSTNAME_MISMATCH, _CERT_HAS_EXPIRED as SChannel reports them */
    if (code == E_PEER_FAILED_VERIFICATION && (verdict == 62 || verdict == 10)) {
        fail(f, FAIL_IO, pam_strdup(verdict == 62 ? "invalid peer certificate: NotValidForName"
                                                  : "invalid peer certificate: Expired"));
        return true;
    }
#endif
    char *os = os_error_of(x, detail);
    if (os) {
        fail(f, FAIL_IO, os);
        return true;
    }
    return false;
}

/* What libcurl ended the transfer with, as the ureq::Error the same
 * failure gives in Rust. */
static void transfer_failure(exchange *x, CURLcode code) {
    failure *f = &x->failure;
    if (f->kind != FAIL_NONE) return;
    if (cancelled(x)) {
        fail(f, FAIL_CANCELLED, NULL);
        return;
    }
    if (x->upload_error) {
        fail(f, FAIL_IO, pam_strdup(x->upload_error));
        return;
    }
    const char *detail = x->detail;
    switch (code) {
    case E_GOT_NOTHING:
    case E_PARTIAL_FILE: fail(f, FAIL_IO, pam_strdup("Peer disconnected")); return;
    case E_SEND_ERROR:
    case E_RECV_ERROR: {
        if (strstr(detail, "hunk")) {
            /* ureq-proto's chunk decoder: a size that is no hex number, or
             * no CRLF where one belongs. */
            bool size = strstr(detail, "hex") != NULL || strstr(detail, "size") != NULL;
            fail(f, FAIL_OTHER,
                 pam_strdup(size ? "protocol: chunk length cannot be read as a number"
                                 : "protocol: chunk expected crlf as next character"));
            return;
        }
        char *os = os_error_of(x, detail);
        fail(f, FAIL_IO, os ? os : pam_strdup("Peer disconnected"));
        return;
    }
    case E_WEIRD_SERVER_REPLY:
    case E_UNSUPPORTED_PROTOCOL: {
        /* httparse's verdict on the status line. */
        const char *verdict = strstr(detail, "0.9") || strstr(detail, "ersion") ? "invalid HTTP version"
                              : strstr(detail, "status")                       ? "invalid response status"
                                                                               : "invalid token";
        fail(f, FAIL_OTHER, pam_format("protocol: http parse fail: %s", verdict));
        return;
    }
    case E_OUT_OF_MEMORY:
    case E_TOO_LARGE:
        if (!x->headers_done) {
            fail(f, FAIL_OTHER,
                 pam_format("response header is too big: %d > %d", INPUT_BUFFER_SIZE, MAX_RESPONSE_HEADER_SIZE));
            return;
        }
        break;
    case E_COULDNT_RESOLVE_HOST:
    case E_COULDNT_RESOLVE_PROXY: fail(f, FAIL_HOST_NOT_FOUND, NULL); return;
    case E_COULDNT_CONNECT: {
        long error = 0;
        api.easy_getinfo(x->easy, INFO_OS_ERRNO, &error);
        fail(f, FAIL_IO, error ? pam_os_error((int)error) : pam_strdup("Connection refused"));
        return;
    }
    case E_OPERATION_TIMEDOUT: fail(f, FAIL_TIMEOUT, pam_strdup(x->headers_done ? "per read" : "connect")); return;
    case E_ABORTED_BY_CALLBACK: fail(f, FAIL_CANCELLED, NULL); return;
    default: break;
    }
    if (tls_failure(x, code, f)) return;
    fail(f, FAIL_OTHER, pam_strdup(*detail ? detail : api.easy_strerror(code)));
}

/* The timeout ureq would have fired by now, if any (timings.rs: the
 * phase's own deadline or the call's, each read capped by the per-read
 * timeout when that is shorter). */
static const char *timed_out(exchange *x) {
    const pam_http_request *request = x->request;
    uint64_t now = pam_monotonic_ms();
    uint64_t since = x->last_activity;
    if (x->phase == PHASE_HANDSHAKE) return now - since > x->handshake_limit ? x->handshake_reason : NULL;
    uint64_t deadline = 0;
    const char *reason = NULL;
    if (x->phase == PHASE_RESPONSE && x->response_deadline) {
        deadline = x->response_deadline;
        reason = "receive response";
    }
    if (x->global_deadline && (!deadline || x->global_deadline < deadline)) {
        deadline = x->global_deadline;
        reason = "global";
    }
    uint64_t per = request->read_timeout_ms; /* the client's per-write timeout is the same */
    const char *per_reason = x->phase == PHASE_SEND ? "per write" : "per read";
    if (per && !x->paused && (!deadline || per < (deadline > since ? deadline - since : 0))) {
        if (now - since > per) return per_reason;
        return NULL;
    }
    if (deadline && now >= deadline) return reason;
    return NULL;
}

static void advance_phase(exchange *x) {
    if (x->phase == PHASE_HANDSHAKE) {
        int64_t handshake = 0;
        if (api.easy_getinfo(x->easy, INFO_APPCONNECT_TIME_T, &handshake) != E_OK || handshake <= 0) return;
        x->phase = PHASE_SEND;
        x->last_activity = pam_monotonic_ms();
    }
    if (x->phase == PHASE_SEND && (!x->with_body || x->sent >= x->total)) {
        x->phase = PHASE_RESPONSE;
        uint64_t now = pam_monotonic_ms();
        x->last_activity = now;
        if (x->request->response_timeout_ms) x->response_deadline = now + x->request->response_timeout_ms;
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
    if (x->finished || !running) {
        x->finished = true;
        if (x->result != E_OK) transfer_failure(x, x->result);
        return false;
    }
    advance_phase(x);
    int ready = 0;
    api.multi_wait(x->multi, NULL, 0, 50, &ready);
    advance_phase(x);
    const char *reason = timed_out(x);
    if (reason) {
        fail(&x->failure, FAIL_TIMEOUT, pam_strdup(reason));
        x->finished = true;
        x->result = E_OPERATION_TIMEDOUT;
        return false;
    }
    if (cancelled(x)) {
        fail(&x->failure, FAIL_CANCELLED, NULL);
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
    if (x->resolve) api.slist_free_all(x->resolve);
    pam_net_close(x->socket);
    if (x->owns_fd && x->fd >= 0) close(x->fd);
    free(x->upload_error);
    free(x->failure.text);
    pam_buf_free(&x->received_headers);
    pam_buf_free(&x->body);
    free(x);
}

/* The next body bytes: the count, 0 at the end, -1 once x->failure is set. */
static long exchange_read(exchange *x, void *buffer, size_t capacity) {
    if (capacity == 0 || x->no_body) return 0;
    while (x->body_at == x->body.length) {
        if (x->paused) {
            x->paused = false;
            x->body.length = x->body_at = 0;
            x->last_activity = pam_monotonic_ms();
            api.easy_pause(x->easy, PAUSE_CONT);
            continue;
        }
        if (x->finished) return x->failure.kind != FAIL_NONE ? -1 : 0;
        pump(x);
    }
    size_t available = x->body.length - x->body_at;
    size_t count = available < capacity ? available : capacity;
    memcpy(buffer, x->body.data + x->body_at, count);
    x->body_at += count;
    return (long)count;
}

long pam_http_body_read(pam_http_body *body, void *buffer, size_t capacity, char **error) {
    exchange *x = body->x;
    long count = exchange_read(x, buffer, capacity);
    if (count < 0) *error = x->failure.kind == FAIL_CANCELLED ? pam_strdup(CANCELLED) : read_message(&x->failure);
    return count;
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

static const char *exchange_header(const exchange *x, const char *wanted) {
    for (size_t at = 0, index = 0; index < x->received_count; index++) {
        const char *name = (const char *)x->received_headers.data + at;
        at += strlen(name) + 1;
        const char *value = (const char *)x->received_headers.data + at;
        at += strlen(value) + 1;
        if (!strcmp(name, wanted)) return value;
    }
    return NULL;
}

static bool standard_method(const char *method) {
    static const char *const known[] = {"GET", "HEAD", "POST", "PUT", "DELETE", "CONNECT", "OPTIONS", "TRACE", "PATCH"};
    for (size_t index = 0; index < sizeof known / sizeof *known; index++) {
        if (!strcmp(method, known[index])) return true;
    }
    return false;
}

/* The state of one call across its redirects. */
typedef struct call {
    const pam_http_request *request;
    pam_http_progress progress;
    void *progress_context;
    const atomic_bool *cancel;
    char *method;
    bool with_body;      /* still to be sent (the first hop only) */
    bool drop_authorization, drop_cookie;
    int fd;              /* PAM_HTTP_BODY_FILE */
    uint64_t global_deadline;
} call;

/* One request to `uri` (ureq's call_run up to the response head): the
 * exchange with the head received, or NULL and *f. */
static exchange *hop(call *c, const pam_uri *uri, failure *f) {
    const pam_http_request *request = c->request;
    if (request->https_only && (!uri->scheme || strcmp(uri->scheme, "https") != 0)) {
        char *shown = pam_uri_string(uri);
        fail(f, FAIL_OTHER, pam_format("configured for https only: %s", shown));
        free(shown);
        return NULL;
    }
    /* ensure_valid_url */
    if (!uri->scheme || !uri->authority) {
        char *shown = pam_uri_string(uri);
        fail(f, FAIL_OTHER, pam_format("bad uri: %s is missing %s", shown, uri->scheme ? "host" : "scheme"));
        free(shown);
        return NULL;
    }
    bool https = !strcmp(uri->scheme, "https");
    if (!https && strcmp(uri->scheme, "http") != 0) {
        fail(f, FAIL_OTHER, pam_format("bad uri: unknown scheme: %s", uri->scheme));
        return NULL;
    }
    char *host = pam_uri_host(uri);
    int port = pam_uri_port(uri);
    if (port < 0) port = https ? 443 : 80;
    pam_socket socket = PAM_NO_SOCKET;
    struct curl_slist *resolve = NULL;
    uint64_t now = pam_monotonic_ms();
    /* next_timeout(Resolve / Connect): the step's own limit, or the call's
     * when that comes first. */
    uint64_t step = request->connect_timeout_ms;
    const char *step_reason = NULL;
    if (!proxy_in_environment()) {
        step_reason = "resolve";
        uint64_t remaining = c->global_deadline > now ? c->global_deadline - now : 0;
        if (c->global_deadline && remaining < step) {
            step = remaining;
            step_reason = "global";
        }
        peer_address addresses[MAX_ADDRS];
        size_t count = resolve_host(host, (unsigned)port, step, step_reason, addresses, f);
        if (count == 0) {
            free(host);
            return NULL;
        }
        now = pam_monotonic_ms();
        step = request->connect_timeout_ms;
        step_reason = "connect";
        remaining = c->global_deadline > now ? c->global_deadline - now : 0;
        if (c->global_deadline && remaining < step) {
            step = remaining;
            step_reason = "global";
        }
        socket = connect_any(addresses, count, step ? step : 1000, step_reason, f);
        if (socket == PAM_NO_SOCKET) {
            free(host);
            return NULL;
        }
        /* Pin the name to the connected peer so libcurl takes this socket. */
        struct sockaddr_storage peer;
        socklen_t peer_size = sizeof peer;
        char text[INET6_ADDRSTRLEN] = {0};
        if (host[0] != '[' && getpeername(socket, (struct sockaddr *)&peer, &peer_size) == 0) {
            const void *raw = peer.ss_family == AF_INET6 ? (const void *)&((struct sockaddr_in6 *)&peer)->sin6_addr
                                                         : (const void *)&((struct sockaddr_in *)&peer)->sin_addr;
            if (inet_ntop(peer.ss_family, raw, text, sizeof text)) {
                char *entry = peer.ss_family == AF_INET6 ? pam_format("%s:%d:[%s]", host, port, text)
                                                         : pam_format("%s:%d:%s", host, port, text);
                resolve = api.slist_append(NULL, entry);
                free(entry);
            }
        }
    }
    if (!standard_method(c->method)) {
        fail(f, FAIL_OTHER, pam_format("protocol: %s not valid for HTTP version HTTP/1.1", c->method));
        pam_net_close(socket);
        if (resolve) api.slist_free_all(resolve);
        free(host);
        return NULL;
    }
    exchange *x = pam_xcalloc(1, sizeof *x);
    x->socket = socket;
    x->resolve = resolve;
    x->fd = c->fd;
    x->request = request;
    x->cancel = c->cancel;
    x->with_body = c->with_body;
    if (x->with_body) {
        x->progress = c->progress;
        x->progress_context = c->progress_context;
        x->bytes = request->bytes;
        x->total = request->length;
    }
    x->global_deadline = c->global_deadline;
    /* A TLS handshake reads within the connect step's limit, each read
     * capped by the per-read timeout when that is shorter. */
    x->handshake_limit = step;
    x->handshake_reason = step_reason ? step_reason : "connect";
    if (request->read_timeout_ms && request->read_timeout_ms < x->handshake_limit) {
        x->handshake_limit = request->read_timeout_ms;
        x->handshake_reason = "per read";
    }
    x->phase = https && socket != PAM_NO_SOCKET ? PHASE_HANDSHAKE : PHASE_SEND;
    x->easy = api.easy_init();
    x->multi = api.multi_init();
    if (!x->easy || !x->multi) {
        fail(f, FAIL_OTHER, pam_strdup("connection failed"));
        free(host);
        exchange_free(x);
        return NULL;
    }
    CURL *easy = x->easy;
    char *url = pam_format("%s://%s:%d%s", uri->scheme, host, port, *uri->path_and_query ? uri->path_and_query : "/");
    free(host);
    api.easy_setopt(easy, OPT_URL, url);
    free(url);
    api.easy_setopt(easy, OPT_ERRORBUFFER, x->detail);
    api.easy_setopt(easy, OPT_NOSIGNAL, 1L);
    api.easy_setopt(easy, OPT_HTTP_VERSION, HTTP_VERSION_1_1);
    api.easy_setopt(easy, OPT_PROTOCOLS, PROTO_HTTP_HTTPS);
    api.easy_setopt(easy, OPT_USERAGENT, USER_AGENT);
    if (socket != PAM_NO_SOCKET) {
        api.easy_setopt(easy, OPT_PROXY, "");
        if (resolve) api.easy_setopt(easy, OPT_RESOLVE, resolve);
        api.easy_setopt(easy, OPT_OPENSOCKETFUNCTION, stream_open_socket);
        api.easy_setopt(easy, OPT_OPENSOCKETDATA, &x->socket);
        api.easy_setopt(easy, OPT_SOCKOPTFUNCTION, stream_socket_options);
        api.easy_setopt(easy, OPT_CLOSESOCKETFUNCTION, stream_keep_socket);
    } else {
        api.easy_setopt(easy, OPT_CONNECTTIMEOUT_MS, (long)request->connect_timeout_ms);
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
        if (c->drop_authorization && !strcasecmp(header->name, "authorization")) continue;
        if (c->drop_cookie && !strcasecmp(header->name, "cookie")) continue;
        if (!strcasecmp(header->name, "accept")) has_accept = true;
        if (!strcasecmp(header->name, "expect")) has_expect = true;
        char *line = *header->value ? pam_format("%s: %s", header->name, header->value) : pam_format("%s;", header->name);
        x->headers = api.slist_append(x->headers, line);
        free(line);
    }
    if (!has_accept) x->headers = api.slist_append(x->headers, request->accept_any ? "Accept: */*" : "Accept:");
    if (!has_expect) x->headers = api.slist_append(x->headers, "Expect:");
    api.easy_setopt(easy, OPT_HTTPHEADER, x->headers);
    if (x->with_body) {
        api.easy_setopt(easy, OPT_UPLOAD, 1L);
        api.easy_setopt(easy, OPT_INFILESIZE_LARGE, (int64_t)request->length);
        api.easy_setopt(easy, OPT_READFUNCTION, on_read);
        api.easy_setopt(easy, OPT_READDATA, x);
        api.easy_setopt(easy, OPT_CUSTOMREQUEST, c->method);
    } else if (!strcmp(c->method, "HEAD")) {
        api.easy_setopt(easy, OPT_NOBODY, 1L);
    } else if (strcmp(c->method, "GET") != 0) {
        api.easy_setopt(easy, OPT_CUSTOMREQUEST, c->method);
    }
    api.multi_add_handle(x->multi, easy);
    x->last_activity = pam_monotonic_ms();
    while (!x->headers_done && pump(x)) {
    }
    /* A failure after the head belongs to the body (read later). */
    if (!x->headers_done) {
        if (x->failure.kind == FAIL_NONE) fail(&x->failure, FAIL_IO, pam_strdup("Peer disconnected"));
        fail(f, x->failure.kind, x->failure.text);
        x->failure.text = NULL;
        exchange_free(x);
        return NULL;
    }
    return x;
}

static int curl_send(pam_http_client *self, const pam_http_request *request, pam_http_progress progress,
                     void *progress_context, const atomic_bool *cancel, pam_http_response *response, char **error) {
    (void)self;
    memset(response, 0, sizeof *response);
    if (cancel && atomic_load(cancel)) {
        *error = pam_strdup(CANCELLED);
        return -1;
    }
    /* libcurl (and its TLS stack, ~6 MB resident) loads with the first
     * request, not at startup: most runs never make one. */
    pthread_once(&api_once, load_api);
    if (!api_ready) {
        *error = pam_strdup("HTTP is unavailable: libcurl could not be loaded");
        return -1;
    }
    if (!valid_token(request->method)) {
        *error = pam_strdup("Unsupported HTTP method");
        return -1;
    }
    pam_uri uri;
    const char *invalid = pam_uri_parse(request->url, strlen(request->url), &uri);
    if (invalid) {
        *error = request->ureq_errors ? pam_format("http: %s", invalid) : pam_strdup("Invalid HTTP request");
        return -1;
    }
    for (size_t index = 0; index < request->header_count; index++) {
        if (!valid_token(request->headers[index].name) || !valid_value(request->headers[index].value)) {
            pam_uri_free(&uri);
            *error = pam_strdup("Invalid HTTP request");
            return -1;
        }
    }
    call c = {request, progress, progress_context, cancel, pam_strdup(request->method),
              request->body_kind != PAM_HTTP_BODY_NONE, false, false, -1, 0};
    if (request->total_timeout_ms) c.global_deadline = pam_monotonic_ms() + request->total_timeout_ms;
    if (request->body_kind == PAM_HTTP_BODY_FILE) {
        c.fd = pam_open(request->path, O_RDONLY | O_CLOEXEC, 0);
        if (c.fd < 0) {
            *error = pam_os_error(errno);
            pam_uri_free(&uri);
            free(c.method);
            return -1;
        }
    }
    unsigned max_redirects = request->follow_redirects ? (request->max_redirects ? request->max_redirects : 10) : 0;
    failure f = {0};
    exchange *x = NULL;
    for (unsigned redirects = 0;;) {
        if (c.global_deadline && pam_monotonic_ms() >= c.global_deadline) {
            fail(&f, FAIL_TIMEOUT, pam_strdup("global"));
            break;
        }
        x = hop(&c, &uri, &f);
        c.with_body = false;
        if (!x) break;
        long status = x->status;
        if (status < 300 || status >= 400 || status == 304) break;
        if (redirects >= max_redirects) {
            if (max_redirects > 0) {
                fail(&f, FAIL_OTHER, pam_strdup("too many redirects"));
                exchange_free(x);
                x = NULL;
            }
            break;
        }
        /* consume_redirect_body, then handle_redirect */
        uint8_t sink[4096];
        long read;
        while ((read = exchange_read(x, sink, sizeof sink)) > 0) {
        }
        if (read < 0) {
            fail(&f, x->failure.kind, x->failure.text);
            x->failure.text = NULL;
            exchange_free(x);
            x = NULL;
            break;
        }
        const char *location = exchange_header(x, "location");
        pam_uri next;
        bool joined = false;
        if (!location) fail(&f, FAIL_OTHER, pam_strdup("protocol: missing a location header"));
        else if (x->location_opaque || !(joined = pam_uri_join(&uri, location, &next)))
            fail(&f, FAIL_OTHER, pam_format("protocol: location header is malformed: %s", location));
        bool retain = status == 307 || status == 308;
        if (joined && retain &&
            (!strcmp(c.method, "POST") || !strcmp(c.method, "PUT") || !strcmp(c.method, "PATCH") ||
             !strcmp(c.method, "DELETE"))) {
            fail(&f, FAIL_OTHER, pam_strdup("redirect failed"));
            pam_uri_free(&next);
            joined = false;
        }
        exchange_free(x);
        x = NULL;
        if (!joined) break;
        if (!retain && strcmp(c.method, "GET") != 0 && strcmp(c.method, "HEAD") != 0) {
            free(c.method);
            c.method = pam_strdup("GET");
        }
        /* The Authorization header goes only to the same host, over the
         * same scheme or https; cookies never follow. */
        char *host_before = pam_uri_host(&uri), *host_after = pam_uri_host(&next);
        bool same = !strcmp(host_before, host_after) &&
                    (!strcmp(uri.scheme, next.scheme ? next.scheme : "") || (next.scheme && !strcmp(next.scheme, "https")));
        free(host_before);
        free(host_after);
        if (!same) c.drop_authorization = true;
        c.drop_cookie = true;
        pam_uri_free(&uri);
        uri = next;
        redirects++;
    }
    pam_uri_free(&uri);
    free(c.method);
    if (!x) {
        if (c.fd >= 0) close(c.fd);
        bool stopped = f.kind == FAIL_CANCELLED || (cancel && atomic_load(cancel));
        *error = stopped ? pam_strdup(CANCELLED) : request->ureq_errors ? ureq_display(&f) : module_message(&f);
        free(f.text);
        return -1;
    }
    free(f.text);
    x->fd = c.fd; /* closed with the exchange */
    x->owns_fd = true;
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
    pam_http_client *client = pam_xcalloc(1, sizeof *client);
    client->send = curl_send;
    client->destroy = curl_destroy;
    return client;
}

/* ---- raw streams (WebSocket; stream_windows.c on Windows) ------------------------------------------ */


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

#ifndef _WIN32
struct pam_stream {
    CURL *easy; /* NULL: plain */
    struct curl_slist *resolve;
    int fd;
};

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
#ifdef __APPLE__
        ssize_t count = send(stream->fd, bytes, length, 0); /* SO_NOSIGPIPE is set */
#else
        ssize_t count = send(stream->fd, bytes, length, MSG_NOSIGNAL);
#endif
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
#endif

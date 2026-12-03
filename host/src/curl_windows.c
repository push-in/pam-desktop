/* The slice of libcurl the HTTP client uses, for Windows, where no libcurl
 * comes with the system. http_client.c resolves, connects, times out,
 * follows redirects and words every failure itself (ureq's way) and hands
 * libcurl a connected socket: what is left is HTTP/1.1 framing and TLS.
 * Here that is a small HTTP/1.1 exchange over the socket, with TLS from
 * SChannel (stream_windows.c): the TLS stack the Rust host's ureq uses on
 * Windows (native-tls). The behaviour follows libcurl's where the client
 * sees it: the default Host, User-Agent and Accept headers, "Name:" in the
 * header list removing one and "Name;" sending it empty, Content-Length for
 * an upload, every header line (status line and blank line included) to
 * the header callback, 1xx heads skipped, the write callback's pause, the
 * progress callback each round, and the same CURLcode for each failure.
 * Proxies are not supported (the client connects itself). */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "curl_windows.h"
#include "stream.h"
#include "util.h"

#define E_OK 0
#define E_UNSUPPORTED_PROTOCOL 1
#define E_URL_MALFORMAT 3
#define E_COULDNT_CONNECT 7
#define E_WEIRD_SERVER_REPLY 8
#define E_PARTIAL_FILE 18
#define E_WRITE_ERROR 23
#define E_READ_ERROR 26
#define E_OUT_OF_MEMORY 27
#define E_SSL_CONNECT_ERROR 35
#define E_ABORTED_BY_CALLBACK 42
#define E_GOT_NOTHING 52
#define E_SEND_ERROR 55
#define E_RECV_ERROR 56
#define E_PEER_FAILED_VERIFICATION 60
#define E_TOO_LARGE 100
#define READFUNC_ABORT 0x10000000
#define WRITEFUNC_PAUSE 0x10000001
#define MAX_LINE (100u * 1024u)
#define UPLOAD_CHUNK 65536
#define ERROR_SIZE 256

struct curl_slist {
    char *data;
    struct curl_slist *next;
};

typedef size_t (*data_callback)(char *, size_t, size_t, void *);
typedef int (*progress_callback)(void *, int64_t, int64_t, int64_t, int64_t);

enum { S_START, S_HANDSHAKE, S_SEND, S_HEAD, S_BODY, S_DONE };
enum { BODY_NONE, BODY_LENGTH, BODY_CHUNKED, BODY_CLOSE };
enum { CHUNK_SIZE, CHUNK_DATA, CHUNK_DATA_END, CHUNK_TRAILER };

typedef struct easy {
    /* options */
    char *url, *user_agent, *custom_request;
    char *error_buffer;
    const struct curl_slist *headers;
    bool no_body, upload, no_progress;
    int64_t upload_size;
    data_callback on_header, on_write, on_read;
    void *header_data, *write_data, *read_data;
    progress_callback on_progress;
    void *progress_data;
    const pam_socket *socket;
    /* the exchange */
    int state;
    pam_stream *stream;
    uint64_t started;
    int64_t handshake_us;
    pam_buf out;
    size_t out_at;
    bool want_write, upload_done;
    int64_t uploaded, downloaded;
    pam_buf in;
    size_t in_at;
    uint64_t received; /* bytes of the current response so far */
    long status;
    bool status_seen, head_request;
    int body_kind, chunk_state;
    uint64_t remaining;
    bool has_length, chunked;
    uint64_t length;
    bool paused;
    int result;
    long os_error, verify_result;
} easy;

typedef struct multi {
    easy *handle;
    bool reported;
    pam_curl_message message;
} multi;

/* ---- lists and set-up ------------------------------------------------------------------------ */

struct curl_slist *pam_curl_slist_append(struct curl_slist *list, const char *text) {
    struct curl_slist *item = pam_xcalloc(1, sizeof *item);
    item->data = pam_strdup(text);
    if (!list) return item;
    struct curl_slist *last = list;
    while (last->next) last = last->next;
    last->next = item;
    return list;
}

void pam_curl_slist_free_all(struct curl_slist *list) {
    while (list) {
        struct curl_slist *next = list->next;
        free(list->data);
        free(list);
        list = next;
    }
}

int pam_curl_global_init(long flags) {
    (void)flags;
    return pam_net_start() ? E_OK : 2; /* CURLE_FAILED_INIT */
}

void *pam_curl_easy_init(void) {
    easy *e = pam_xcalloc(1, sizeof *e);
    e->upload_size = -1;
    return e;
}

static void replace(char **slot, const char *value) {
    free(*slot);
    *slot = value ? pam_strdup(value) : NULL;
}

int pam_curl_easy_setopt(void *handle, int option, ...) {
    easy *e = handle;
    va_list arguments;
    va_start(arguments, option);
    if (option < 10000) {
        long value = va_arg(arguments, long);
        switch (option) {
        case 43: e->no_progress = value != 0; break; /* NOPROGRESS */
        case 44: e->no_body = value != 0; break;     /* NOBODY */
        case 46: e->upload = value != 0; break;      /* UPLOAD */
        default: break; /* NOSIGNAL, HTTP_VERSION (1.1), PROTOCOLS, CONNECTTIMEOUT_MS */
        }
    } else if (option < 20000) {
        void *value = va_arg(arguments, void *);
        switch (option) {
        case 10002: replace(&e->url, value); break;            /* URL */
        case 10010: e->error_buffer = value; break;            /* ERRORBUFFER */
        case 10018: replace(&e->user_agent, value); break;     /* USERAGENT */
        case 10023: e->headers = value; break;                 /* HTTPHEADER */
        case 10036: replace(&e->custom_request, value); break; /* CUSTOMREQUEST */
        case 10029: e->header_data = value; break;             /* HEADERDATA */
        case 10001: e->write_data = value; break;              /* WRITEDATA */
        case 10009: e->read_data = value; break;               /* READDATA */
        case 10057: e->progress_data = value; break;           /* XFERINFODATA */
        case 10164: e->socket = value; break;                  /* OPENSOCKETDATA: the connected socket */
        default: break;                                        /* PROXY "", RESOLVE */
        }
    } else if (option < 30000) {
        void (*value)(void) = va_arg(arguments, void (*)(void));
        switch (option) {
        case 20079: e->on_header = (data_callback)value; break;       /* HEADERFUNCTION */
        case 20011: e->on_write = (data_callback)value; break;        /* WRITEFUNCTION */
        case 20012: e->on_read = (data_callback)value; break;         /* READFUNCTION */
        case 20219: e->on_progress = (progress_callback)value; break; /* XFERINFOFUNCTION */
        default: break; /* the socket callbacks: the socket is taken as given */
        }
    } else {
        int64_t value = va_arg(arguments, int64_t);
        if (option == 30115) e->upload_size = value; /* INFILESIZE_LARGE */
    }
    va_end(arguments);
    return E_OK;
}

int pam_curl_easy_getinfo(void *handle, int info, ...) {
    easy *e = handle;
    va_list arguments;
    va_start(arguments, info);
    void *out = va_arg(arguments, void *);
    va_end(arguments);
    switch (info) {
    case 0x200002: *(long *)out = e->status; return E_OK;          /* RESPONSE_CODE */
    case 0x200019: *(long *)out = e->os_error; return E_OK;        /* OS_ERRNO */
    case 0x20000D: *(long *)out = e->verify_result; return E_OK;   /* SSL_VERIFYRESULT */
    case 0x600038: *(int64_t *)out = e->handshake_us; return E_OK; /* APPCONNECT_TIME_T */
    default: return 48;                                            /* CURLE_UNKNOWN_OPTION */
    }
}

int pam_curl_easy_pause(void *handle, int bitmask) {
    easy *e = handle;
    if (bitmask == 0) e->paused = false;
    return E_OK;
}

void pam_curl_easy_cleanup(void *handle) {
    easy *e = handle;
    if (!e) return;
    pam_stream_free_keep_socket(e->stream); /* the socket is the client's */
    free(e->url);
    free(e->user_agent);
    free(e->custom_request);
    pam_buf_free(&e->out);
    pam_buf_free(&e->in);
    free(e);
}

const char *pam_curl_easy_strerror(int code) {
    switch (code) {
    case E_OK: return "No error";
    case E_COULDNT_CONNECT: return "Could not connect to server";
    case E_WEIRD_SERVER_REPLY: return "Weird server reply";
    case E_PARTIAL_FILE: return "Transferred a partial file";
    case E_WRITE_ERROR: return "Failed writing received data to disk/application";
    case E_READ_ERROR: return "Failed to open/read local data from file/application";
    case E_SSL_CONNECT_ERROR: return "SSL connect error";
    case E_ABORTED_BY_CALLBACK: return "Operation was aborted by an application callback";
    case E_GOT_NOTHING: return "Server returned nothing (no headers, no data)";
    case E_SEND_ERROR: return "Failed sending data to the peer";
    case E_RECV_ERROR: return "Failure when receiving data from the peer";
    case E_PEER_FAILED_VERIFICATION: return "SSL peer certificate or SSH remote key was not OK";
    default: return "Unknown error";
    }
}

/* ---- the exchange ---------------------------------------------------------------------------- */

static void finish(easy *e, int code, const char *detail) {
    if (e->state == S_DONE) return;
    e->state = S_DONE;
    e->result = code;
    if (e->error_buffer) snprintf(e->error_buffer, ERROR_SIZE, "%s", detail ? detail : "");
}

static void socket_failure(easy *e, int code, const char *detail) {
    int error = WSAGetLastError();
    if (error) e->os_error = PAM_WIN32_ERROR(error);
    finish(e, code, detail);
}

/* A TLS failure as libcurl reports a verification or handshake failure. */
static void tls_failure(easy *e, long status) {
    switch ((unsigned long)status) {
    case 0x80090325: /* SEC_E_UNTRUSTED_ROOT */
    case 0x800B0109: /* CERT_E_UNTRUSTEDROOT */
    case 0x800B010A: /* CERT_E_CHAINING */
    case 0x80090327: /* SEC_E_CERT_UNKNOWN */
        e->verify_result = 20; /* X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY */
        finish(e, E_PEER_FAILED_VERIFICATION, "SSL certificate problem: unable to get local issuer certificate");
        return;
    case 0x80090322: /* SEC_E_WRONG_PRINCIPAL */
    case 0x800B010F: /* CERT_E_CN_NO_MATCH */
        e->verify_result = 62; /* X509_V_ERR_HOSTNAME_MISMATCH */
        finish(e, E_PEER_FAILED_VERIFICATION, "SSL: no alternative certificate subject name matches target host name");
        return;
    case 0x80090328: /* SEC_E_CERT_EXPIRED */
    case 0x800B0101: /* CERT_E_EXPIRED */
        e->verify_result = 10; /* X509_V_ERR_CERT_HAS_EXPIRED */
        finish(e, E_PEER_FAILED_VERIFICATION, "SSL certificate problem: certificate has expired");
        return;
    default: break;
    }
    if (status < 0 && status > -100000) {
        e->os_error = status; /* a Winsock error, as PAM_WIN32_ERROR */
        finish(e, E_SSL_CONNECT_ERROR, "schannel: failed to receive handshake");
        return;
    }
    char detail[96];
    snprintf(detail, sizeof detail, "schannel: next InitializeSecurityContext failed: 0x%08lx", (unsigned long)status);
    finish(e, E_SSL_CONNECT_ERROR, detail);
}

static bool header_named(const char *line, const char *name) {
    size_t length = strlen(name);
    return !_strnicmp(line, name, length) && (line[length] == ':' || line[length] == ';');
}

/* The header list entry for `name` that replaces (or removes) a default. */
static const struct curl_slist *custom_header(const easy *e, const char *name) {
    for (const struct curl_slist *at = e->headers; at; at = at->next)
        if (header_named(at->data, name)) return at;
    return NULL;
}

static void build_request(easy *e, const char *method, const char *host_header, const char *target) {
    pam_buf *out = &e->out;
    pam_buf_append_str(out, method);
    pam_buf_append_str(out, " ");
    pam_buf_append_str(out, target);
    pam_buf_append_str(out, " HTTP/1.1\r\n");
    if (!custom_header(e, "Host")) {
        pam_buf_append_str(out, "Host: ");
        pam_buf_append_str(out, host_header);
        pam_buf_append_str(out, "\r\n");
    }
    if (e->user_agent && !custom_header(e, "User-Agent")) {
        pam_buf_append_str(out, "User-Agent: ");
        pam_buf_append_str(out, e->user_agent);
        pam_buf_append_str(out, "\r\n");
    }
    if (!custom_header(e, "Accept")) pam_buf_append_str(out, "Accept: */*\r\n");
    for (const struct curl_slist *at = e->headers; at; at = at->next) {
        const char *line = at->data;
        const char *colon = strchr(line, ':'), *semicolon = strchr(line, ';');
        if (colon && (!semicolon || colon < semicolon)) {
            const char *value = colon + 1;
            while (*value == ' ' || *value == '\t') value++;
            if (!*value) continue; /* "Name:" removes the header */
            pam_buf_append_str(out, line);
        } else if (semicolon && !semicolon[1]) {
            pam_buf_append(out, line, (size_t)(semicolon - line)); /* "Name;" sends it empty */
            pam_buf_append_str(out, ":");
        } else {
            continue;
        }
        pam_buf_append_str(out, "\r\n");
    }
    if (e->upload && e->upload_size >= 0 && !custom_header(e, "Content-Length")) {
        char text[48];
        snprintf(text, sizeof text, "Content-Length: %lld\r\n", (long long)e->upload_size);
        pam_buf_append_str(out, text);
    }
    if (e->upload && !custom_header(e, "Expect")) pam_buf_append_str(out, "Expect: 100-continue\r\n");
    pam_buf_append_str(out, "\r\n");
}

/* "scheme://host:port/target" as the client builds it. */
static bool start(easy *e) {
    const char *url = e->url ? e->url : "";
    const char *separator = strstr(url, "://");
    if (!separator) {
        finish(e, E_URL_MALFORMAT, "URL rejected: Malformed input to a URL function");
        return false;
    }
    bool https = (size_t)(separator - url) == 5 && !_strnicmp(url, "https", 5);
    if (!https && !((size_t)(separator - url) == 4 && !_strnicmp(url, "http", 4))) {
        finish(e, E_UNSUPPORTED_PROTOCOL, "Protocol not supported or disabled in libcurl");
        return false;
    }
    const char *authority = separator + 3;
    const char *slash = strchr(authority, '/');
    char *host_port = slash ? pam_strndup(authority, (size_t)(slash - authority)) : pam_strdup(authority);
    const char *target = slash ? slash : "/";
    /* host and port; a v6 host keeps its brackets in Host: */
    char *port_text = strrchr(host_port, ':');
    if (port_text && strchr(port_text, ']')) port_text = NULL;
    char *host = port_text ? pam_strndup(host_port, (size_t)(port_text - host_port)) : pam_strdup(host_port);
    int port = port_text ? atoi(port_text + 1) : (https ? 443 : 80);
    char *host_header = port == (https ? 443 : 80) ? pam_strdup(host) : pam_format("%s:%d", host, port);
    const char *method = e->custom_request ? e->custom_request : e->no_body ? "HEAD" : e->upload ? "PUT" : "GET";
    e->head_request = !strcmp(method, "HEAD") || e->no_body;
    build_request(e, method, host_header, target);
    free(host_header);
    free(host_port);
    if (!e->socket || *e->socket == PAM_NO_SOCKET) {
        free(host);
        finish(e, E_COULDNT_CONNECT, "Failed to connect: no connected socket");
        return false;
    }
    e->started = pam_monotonic_ms();
    if (https) {
        /* the name to verify: without the brackets of a v6 literal */
        size_t length = strlen(host);
        char *name = host[0] == '[' && length > 1 ? pam_strndup(host + 1, length - 2) : pam_strdup(host);
        long status = 0;
        e->stream = pam_stream_tls_start(*e->socket, name, &status);
        free(name);
        free(host);
        if (!e->stream) {
            tls_failure(e, status);
            return false;
        }
        e->state = S_HANDSHAKE;
    } else {
        free(host);
        e->stream = pam_stream_plain(*e->socket);
        e->state = S_SEND;
    }
    return true;
}

/* Hands `length` bytes to a callback; false when it failed the transfer
 * (or paused it: then nothing was taken). */
static bool deliver_header(easy *e, const char *line, size_t length) {
    if (!e->on_header) return true;
    size_t taken = e->on_header((char *)line, 1, length, e->header_data);
    if (taken != length) {
        finish(e, E_WRITE_ERROR, "Failed writing header");
        return false;
    }
    return true;
}

static bool deliver_body(easy *e, const uint8_t *data, size_t length) {
    if (!length) return true;
    size_t taken = e->on_write ? e->on_write((char *)data, 1, length, e->write_data) : length;
    if (taken == WRITEFUNC_PAUSE) {
        e->paused = true;
        return false;
    }
    if (taken != length) {
        finish(e, E_WRITE_ERROR, "Failed writing received data to disk/application");
        return false;
    }
    e->downloaded += (int64_t)length;
    return true;
}

/* The next line of the input (CRLF or LF ended), NULL when incomplete. */
static const char *next_line(easy *e, size_t *length) {
    const uint8_t *begin = e->in.data + e->in_at;
    size_t available = e->in.length - e->in_at;
    const uint8_t *end = memchr(begin, '\n', available);
    if (!end) {
        if (available > MAX_LINE) finish(e, E_TOO_LARGE, "Header too large");
        return NULL;
    }
    *length = (size_t)(end - begin) + 1;
    e->in_at += *length;
    return (const char *)begin;
}

static void status_line(easy *e, const char *line, size_t length) {
    size_t end = length;
    while (end && (line[end - 1] == '\n' || line[end - 1] == '\r')) end--;
    if (end < 5 || memcmp(line, "HTTP/", 5) != 0) {
        finish(e, E_UNSUPPORTED_PROTOCOL, "Received HTTP/0.9 when not allowed");
        return;
    }
    if (end < 12 || memcmp(line + 5, "1.", 2) != 0 || (line[7] != '0' && line[7] != '1') || line[8] != ' ') {
        finish(e, E_UNSUPPORTED_PROTOCOL, "Unsupported HTTP version in response");
        return;
    }
    long status = 0;
    for (int index = 9; index < 12; index++) {
        if (line[index] < '0' || line[index] > '9') {
            finish(e, E_WEIRD_SERVER_REPLY, "Unsupported response status code");
            return;
        }
        status = status * 10 + (line[index] - '0');
    }
    if (end > 12 && line[12] != ' ') {
        finish(e, E_WEIRD_SERVER_REPLY, "Unsupported response status code");
        return;
    }
    e->status = status;
    e->status_seen = true;
    e->has_length = e->chunked = false;
    deliver_header(e, line, length);
}

static void header_line(easy *e, const char *line, size_t length) {
    size_t end = length;
    while (end && (line[end - 1] == '\n' || line[end - 1] == '\r')) end--;
    if (end == 0) {
        if (!deliver_header(e, line, length)) return;
        if (e->status >= 100 && e->status < 200 && e->status != 101) {
            e->status_seen = false; /* an interim head: the real one follows */
            return;
        }
        if (e->head_request || e->status == 101 || e->status == 204 || e->status == 304) {
            finish(e, E_OK, NULL);
            return;
        }
        e->state = S_BODY;
        if (e->chunked) {
            e->body_kind = BODY_CHUNKED;
            e->chunk_state = CHUNK_SIZE;
        } else if (e->has_length) {
            e->body_kind = BODY_LENGTH;
            e->remaining = e->length;
            if (e->remaining == 0) finish(e, E_OK, NULL);
        } else {
            e->body_kind = BODY_CLOSE;
        }
        return;
    }
    if (line[0] != ' ' && line[0] != '\t') {
        const char *colon = memchr(line, ':', end);
        if (!colon) {
            finish(e, E_WEIRD_SERVER_REPLY, "Header without colon");
            return;
        }
        size_t name = (size_t)(colon - line);
        const char *value = colon + 1;
        while (value < line + end && (*value == ' ' || *value == '\t')) value++;
        size_t value_length = (size_t)(line + end - value);
        if (name == 14 && !_strnicmp(line, "content-length", 14)) {
            uint64_t parsed = 0;
            bool digits = value_length > 0;
            for (size_t index = 0; index < value_length && digits; index++) {
                char c = value[index];
                if (c == ' ' || c == '\t') break;
                digits = c >= '0' && c <= '9' && parsed <= (UINT64_MAX - 9) / 10;
                parsed = parsed * 10 + (uint64_t)(c - '0');
            }
            if (!digits) {
                finish(e, E_WEIRD_SERVER_REPLY, "Invalid Content-Length: value");
                return;
            }
            e->has_length = true;
            e->length = parsed;
        } else if (name == 17 && !_strnicmp(line, "transfer-encoding", 17)) {
            for (size_t index = 0; index + 7 <= value_length; index++)
                if (!_strnicmp(value + index, "chunked", 7)) e->chunked = true;
        }
    }
    deliver_header(e, line, length);
}

/* Moves body bytes from the input to the client; false to wait. */
static bool body_round(easy *e) {
    for (;;) {
        if (e->state != S_BODY || e->paused) return false;
        size_t available = e->in.length - e->in_at;
        const uint8_t *data = e->in.data + e->in_at;
        if (e->body_kind == BODY_CLOSE || (e->body_kind == BODY_CHUNKED && e->chunk_state == CHUNK_DATA) ||
            e->body_kind == BODY_LENGTH) {
            size_t count = available;
            if (e->body_kind != BODY_CLOSE && count > e->remaining) count = (size_t)e->remaining;
            if (count == 0) {
                if (e->body_kind == BODY_LENGTH && e->remaining == 0) {
                    finish(e, E_OK, NULL);
                    return false;
                }
                if (e->body_kind == BODY_CHUNKED && e->remaining == 0) {
                    e->chunk_state = CHUNK_DATA_END;
                    continue;
                }
                return false;
            }
            if (!deliver_body(e, data, count)) return false;
            e->in_at += count;
            if (e->body_kind != BODY_CLOSE) e->remaining -= count;
            continue;
        }
        size_t length;
        const char *line = next_line(e, &length);
        if (!line) return false;
        size_t end = length;
        while (end && (line[end - 1] == '\n' || line[end - 1] == '\r')) end--;
        if (e->chunk_state == CHUNK_DATA_END) {
            if (end != 0) {
                finish(e, E_RECV_ERROR, "Malformed encoding found in chunked-encoding: CRLF missing");
                return false;
            }
            e->chunk_state = CHUNK_SIZE;
        } else if (e->chunk_state == CHUNK_SIZE) {
            uint64_t size = 0;
            size_t index = 0;
            for (; index < end; index++) {
                char c = line[index];
                int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                                                     : c >= 'A' && c <= 'F'       ? c - 'A' + 10
                                                                                  : -1;
                if (digit < 0) break;
                if (size >> 60) index = end + 1;
                size = size * 16 + (uint64_t)digit;
            }
            if (index == 0 || index > end || (index < end && line[index] != ';' && line[index] != ' ' && line[index] != '\t')) {
                finish(e, E_RECV_ERROR, "Malformed encoding found in chunked-encoding: bad hex size");
                return false;
            }
            if (size == 0) {
                e->chunk_state = CHUNK_TRAILER;
            } else {
                e->remaining = size;
                e->chunk_state = CHUNK_DATA;
            }
        } else { /* trailer lines until the blank one */
            if (end == 0) {
                finish(e, E_OK, NULL);
                return false;
            }
        }
    }
}

/* Drives the exchange as far as it goes without waiting. */
static void perform(easy *e) {
    for (int rounds = 0; rounds < 1024 && e->state != S_DONE; rounds++) {
        e->want_write = false;
        if (e->state == S_START) {
            if (!start(e)) return;
            continue;
        }
        if (e->state == S_HANDSHAKE) {
            long status = 0;
            int step = pam_stream_tls_step(e->stream, &status);
            if (step == 0) return;
            if (step < 0) {
                tls_failure(e, status);
                return;
            }
            int64_t elapsed = (int64_t)(pam_monotonic_ms() - e->started) * 1000;
            e->handshake_us = elapsed > 0 ? elapsed : 1;
            e->state = S_SEND;
            continue;
        }
        if (e->state == S_SEND) {
            if (e->out_at < e->out.length) {
                WSASetLastError(0);
                long count = pam_stream_send(e->stream, e->out.data + e->out_at, e->out.length - e->out_at);
                if (count == PAM_STREAM_AGAIN) {
                    e->want_write = true;
                    return;
                }
                if (count < 0) {
                    socket_failure(e, E_SEND_ERROR, "Send failure");
                    return;
                }
                e->out_at += (size_t)count;
                continue;
            }
            e->out.length = e->out_at = 0;
            if (e->upload && !e->upload_done && (e->upload_size < 0 || e->uploaded < e->upload_size)) {
                size_t wanted = UPLOAD_CHUNK;
                if (e->upload_size >= 0 && (uint64_t)(e->upload_size - e->uploaded) < wanted)
                    wanted = (size_t)(e->upload_size - e->uploaded);
                pam_buf_reserve(&e->out, wanted);
                size_t got = e->on_read ? e->on_read((char *)e->out.data, 1, wanted, e->read_data) : 0;
                if (got == READFUNC_ABORT) {
                    finish(e, E_ABORTED_BY_CALLBACK, "operation aborted by callback");
                    return;
                }
                if (got > wanted) {
                    finish(e, E_READ_ERROR, "read function returned funny value");
                    return;
                }
                if (got == 0) {
                    if (e->upload_size >= 0) {
                        finish(e, E_READ_ERROR, "client read function EOF fail, only some bytes of the upload sent");
                        return;
                    }
                    e->upload_done = true;
                    continue;
                }
                e->out.length = got;
                e->uploaded += (int64_t)got;
                continue;
            }
            e->state = S_HEAD;
            continue;
        }
        /* S_HEAD, S_BODY: use what has arrived, then read more */
        if (e->state == S_HEAD) {
            size_t length;
            const char *line = next_line(e, &length);
            if (line) {
                if (!e->status_seen) status_line(e, line, length);
                else header_line(e, line, length);
                continue;
            }
            if (e->state == S_DONE) return;
        } else if (e->state == S_BODY) {
            body_round(e);
            if (e->state != S_BODY || e->paused) return;
        }
        if (e->in_at == e->in.length) e->in.length = e->in_at = 0;
        else if (e->in_at > 65536) {
            memmove(e->in.data, e->in.data + e->in_at, e->in.length - e->in_at);
            e->in.length -= e->in_at;
            e->in_at = 0;
        }
        uint8_t buffer[16384];
        WSASetLastError(0);
        long count = pam_stream_recv(e->stream, buffer, sizeof buffer);
        if (count == PAM_STREAM_AGAIN) return;
        if (count < 0) {
            socket_failure(e, E_RECV_ERROR, "Recv failure");
            return;
        }
        if (count == 0) {
            if (e->state == S_HEAD) {
                if (e->received == 0) finish(e, E_GOT_NOTHING, "Empty reply from server");
                else finish(e, E_PARTIAL_FILE, "end of response before its head");
            } else if (e->body_kind == BODY_CLOSE) {
                finish(e, E_OK, NULL);
            } else {
                finish(e, E_PARTIAL_FILE, "transfer closed with outstanding read data remaining");
            }
            return;
        }
        e->received += (uint64_t)count;
        pam_buf_append(&e->in, buffer, (size_t)count);
    }
}

/* ---- the multi interface (one transfer) --------------------------------------------------------- */

void *pam_curl_multi_init(void) { return pam_xcalloc(1, sizeof(multi)); }

int pam_curl_multi_add_handle(void *handle, void *easy_handle) {
    ((multi *)handle)->handle = easy_handle;
    return 0;
}

int pam_curl_multi_remove_handle(void *handle, void *easy_handle) {
    multi *m = handle;
    if (m->handle == easy_handle) m->handle = NULL;
    return 0;
}

int pam_curl_multi_perform(void *handle, int *running) {
    multi *m = handle;
    easy *e = m->handle;
    if (!e) {
        *running = 0;
        return 0;
    }
    if (e->state != S_DONE) perform(e);
    if (e->state != S_DONE && !e->no_progress && e->on_progress &&
        e->on_progress(e->progress_data, e->has_length ? (int64_t)e->length : 0, e->downloaded,
                       e->upload_size > 0 ? e->upload_size : 0, e->uploaded) != 0)
        finish(e, E_ABORTED_BY_CALLBACK, "Callback aborted");
    *running = e->state != S_DONE;
    return 0;
}

int pam_curl_multi_wait(void *handle, void *extra, unsigned extra_count, int timeout_ms, int *ready) {
    (void)extra, (void)extra_count;
    multi *m = handle;
    easy *e = m->handle;
    *ready = 0;
    if (!e || e->state == S_DONE || e->state == S_START) return 0;
    if (e->paused || !e->socket) {
        Sleep((DWORD)timeout_ms);
        return 0;
    }
    if (e->state == S_HEAD && memchr(e->in.data + e->in_at, '\n', e->in.length - e->in_at)) return 0;
    int result = pam_net_wait(*e->socket, e->want_write, timeout_ms);
    *ready = result > 0;
    return 0;
}

pam_curl_message *pam_curl_multi_info_read(void *handle, int *queued) {
    multi *m = handle;
    *queued = 0;
    easy *e = m->handle;
    if (!e || e->state != S_DONE || m->reported) return NULL;
    m->reported = true;
    m->message.msg = 1; /* CURLMSG_DONE */
    m->message.easy_handle = e;
    m->message.data.result = e->result;
    return &m->message;
}

int pam_curl_multi_cleanup(void *handle) {
    free(handle);
    return 0;
}
#endif

/* ASSUMED (stage 5h): verbatim copy of pam-desktop-s7-host host/include/pam_http.h
 * (commit 407830f), the HTTP client stage 7 provides. The core modules use only
 * the types and the client vtable; they read bodies through `pd_http` (see
 * pd_net_modules.h), so the core links without the host. Delete at merge. */
/* PAM Desktop host: the HTTP client the runtime and the host modules use
 * (the C form of `pam_desktop_ui::modules::fetch::HttpClient`).
 *
 * One call sends a request and returns once the response headers arrived;
 * the body is then read lazily. Any HTTP status is a success; a transport
 * failure is an error message in the words the Rust host uses ("Host not
 * found", "Connection timed out", "Request timed out", "Request
 * cancelled", an io::Error such as "Connection refused (os error 111)",
 * or ureq's own: "too many redirects", "protocol: ..."). Nothing here
 * logs: headers carry credentials. */
#ifndef PAM_HTTP_H
#define PAM_HTTP_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pam_http_body_kind {
    PAM_HTTP_BODY_NONE,
    PAM_HTTP_BODY_BYTES,  /* bytes, length */
    PAM_HTTP_BODY_FILE,   /* path, length */
    PAM_HTTP_BODY_STREAM, /* read, context, length */
} pam_http_body_kind;

typedef struct pam_http_header {
    const char *name, *value;
} pam_http_header;

typedef struct pam_http_request {
    const char *method; /* upper case */
    const char *url;
    const pam_http_header *headers; /* sent as given, in order */
    size_t header_count;
    pam_http_body_kind body_kind;
    const void *bytes;
    const char *path;
    /* PAM_HTTP_BODY_STREAM: fills up to `capacity` bytes; returns the count,
     * 0 at the end, -1 on an error (its message in *error, malloc'd). */
    long (*read)(void *context, void *buffer, size_t capacity, char **error);
    void *context;
    uint64_t length; /* the body's Content-Length */
    uint64_t connect_timeout_ms; /* default 10 000 */
    uint64_t read_timeout_ms;    /* longest time without data; default 30 000 */
    uint64_t total_timeout_ms;   /* 0: none */
    bool follow_redirects;       /* at most max_redirects */
    unsigned max_redirects;      /* 0: 10 */
    /* ureq's agent settings the downloads use: only https, a limit on the
     * wait for the response head, and errors as ureq::Error displays them
     * ("io: ...", "timeout: ...") instead of the fetch module's words. */
    bool https_only;
    uint64_t response_timeout_ms; /* 0: none */
    bool ureq_errors;
    bool accept_any; /* send ureq's default Accept header (any type) */
} pam_http_request;

/* HttpRequest::get: the defaults above. */
pam_http_request pam_http_get(const char *url);

typedef struct pam_http_body pam_http_body;

typedef struct pam_http_response {
    uint16_t status;
    /* Names lower-cased; repeated headers appear once per value. */
    pam_http_header *headers;
    size_t header_count;
    bool has_content_length;
    uint64_t content_length;
    pam_http_body *body;
} pam_http_response;

/* First value of a header (lower-case name), NULL when absent. */
const char *pam_http_response_header(const pam_http_response *response, const char *name);
/* Reads the body: the count, 0 at its end, -1 on an error (*error). */
long pam_http_body_read(pam_http_body *body, void *buffer, size_t capacity, char **error);
/* Ends the exchange and releases the response (body included). */
void pam_http_response_free(pam_http_response *response);

typedef void (*pam_http_progress)(void *context, uint64_t sent, uint64_t total);

typedef struct pam_http_client pam_http_client;
struct pam_http_client {
    /* 0 and `*response`, or -1 and the message in `*error` (malloc'd). */
    int (*send)(pam_http_client *self, const pam_http_request *request, pam_http_progress progress,
                void *progress_context, const atomic_bool *cancel, pam_http_response *response, char **error);
    void (*destroy)(pam_http_client *self);
};

/* The system's HTTP stack: libcurl loaded at run time on Linux and macOS
 * (WinHTTP on Windows is still to be written). NULL when unavailable. */
pam_http_client *pam_http_client_new(void);

#ifdef __cplusplus
}
#endif

#endif

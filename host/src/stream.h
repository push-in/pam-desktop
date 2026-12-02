/* A raw byte stream to an HTTP(S) origin, TLS included, over the same
 * run-time libcurl as the HTTP client (CONNECT_ONLY). The WebSocket module
 * speaks its protocol on top. */
#ifndef PAM_HOST_STREAM_H
#define PAM_HOST_STREAM_H

#include <stddef.h>
#include <stdint.h>

typedef struct pam_stream pam_stream;

typedef enum pam_stream_failure {
    PAM_STREAM_OK = 0,
    PAM_STREAM_UNAVAILABLE, /* no libcurl */
    PAM_STREAM_DNS,
    PAM_STREAM_CONNECT,
    PAM_STREAM_TLS,
} pam_stream_failure;

/* `url` is http:// or https://; `*socket` receives the descriptor (for poll
 * and shutdown only). */
pam_stream_failure pam_stream_connect(const char *url, uint64_t connect_timeout_ms, pam_stream **stream, int *socket);
/* Bytes moved, PAM_STREAM_AGAIN when it would block, -1 on an error;
 * pam_stream_recv returns 0 at the end of the stream. */
#define PAM_STREAM_AGAIN (-2)
long pam_stream_send(pam_stream *stream, const void *bytes, size_t length);
long pam_stream_recv(pam_stream *stream, void *buffer, size_t capacity);
void pam_stream_close(pam_stream *stream);

#endif

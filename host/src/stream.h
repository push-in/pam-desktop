/* A raw byte stream for the WebSocket module: a socket it connected
 * itself, plain or under TLS from the run-time libcurl (CONNECT_ONLY over
 * the already connected socket). */
#ifndef PAM_HOST_STREAM_H
#define PAM_HOST_STREAM_H

#include <stddef.h>
#include <stdint.h>

typedef struct pam_stream pam_stream;

/* A plain stream over a connected, non-blocking socket (takes it). */
pam_stream *pam_stream_plain(int socket);
/* TLS (libcurl, the HTTP client's verification) over a connected socket
 * to `host`:`port`; the stream takes the socket. NULL when libcurl is
 * missing or the handshake fails: the socket is then still the caller's. */
pam_stream *pam_stream_tls(int socket, const char *host, unsigned port, uint64_t timeout_ms);
/* Bytes moved, PAM_STREAM_AGAIN when it would block, -1 on an error;
 * pam_stream_recv returns 0 at the end of the stream. */
#define PAM_STREAM_AGAIN (-2)
long pam_stream_send(pam_stream *stream, const void *bytes, size_t length);
long pam_stream_recv(pam_stream *stream, void *buffer, size_t capacity);
void pam_stream_close(pam_stream *stream);

#endif

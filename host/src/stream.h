/* A raw byte stream for the WebSocket module: a socket it connected
 * itself, plain or under TLS: from the run-time libcurl on Linux and macOS
 * (CONNECT_ONLY over the already connected socket), from SChannel on
 * Windows (stream_windows.c). */
#ifndef PAM_HOST_STREAM_H
#define PAM_HOST_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include "net.h"

typedef struct pam_stream pam_stream;

/* A plain stream over a connected, non-blocking socket (takes it). */
pam_stream *pam_stream_plain(pam_socket socket);
/* TLS (libcurl, the HTTP client's verification) over a connected socket
 * to `host`:`port`; the stream takes the socket. NULL when libcurl is
 * missing or the handshake fails: the socket is then still the caller's. */
pam_stream *pam_stream_tls(pam_socket socket, const char *host, unsigned port, uint64_t timeout_ms);
/* Bytes moved, PAM_STREAM_AGAIN when it would block, -1 on an error;
 * pam_stream_recv returns 0 at the end of the stream. */
#define PAM_STREAM_AGAIN (-2)
long pam_stream_send(pam_stream *stream, const void *bytes, size_t length);
long pam_stream_recv(pam_stream *stream, void *buffer, size_t capacity);
void pam_stream_close(pam_stream *stream);

#ifdef _WIN32
/* The SChannel handshake in steps, for the HTTP client's own loop:
 * NULL when no credentials (*status, a SECURITY_STATUS). */
pam_stream *pam_stream_tls_start(pam_socket socket, const char *host, long *status);
/* 1 done, 0 waiting for the peer, -1 failed (*status). */
int pam_stream_tls_step(pam_stream *stream, long *status);
/* Releases the stream and leaves the socket open (the caller's). */
void pam_stream_free_keep_socket(pam_stream *stream);
#endif

#endif

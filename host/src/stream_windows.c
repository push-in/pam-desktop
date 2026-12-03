/* The WebSocket stream on Windows: Winsock, and TLS from SChannel over the
 * socket the module connected. The Rust host speaks TLS there with rustls
 * and the system's root certificates (tungstenite's rustls-tls-native-roots);
 * SChannel checks the chain against the same store and the name against
 * the host, and adds nothing to the binary. Post-handshake messages (TLS
 * 1.3 session tickets, SEC_I_RENEGOTIATE) go back through
 * InitializeSecurityContext as the schannel crate does. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#include "stream.h"

#include <windows.h>
#include <schannel.h>
#include <security.h>
#include <sspi.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MAX_INCOMING (1u << 20)
#define SEND_TIMEOUT_MS 10000
#define REQUEST_FLAGS                                                                                                  \
    (ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |            \
     ISC_REQ_STREAM)

struct pam_stream {
    pam_socket socket;
    bool tls, has_credentials, has_context, handshaking, closed;
    CredHandle credentials;
    CtxtHandle context;
    wchar_t *target;
    SecPkgContext_StreamSizes sizes;
    uint8_t *incoming; /* encrypted bytes not yet used */
    size_t incoming_length, incoming_capacity;
    uint8_t *plain; /* decrypted bytes not yet returned */
    size_t plain_at, plain_length, plain_capacity;
};

pam_stream *pam_stream_plain(pam_socket socket) {
    pam_stream *stream = pam_xcalloc(1, sizeof *stream);
    stream->socket = socket;
    return stream;
}

static bool send_raw(pam_stream *stream, const uint8_t *bytes, size_t length, uint64_t timeout_ms) {
    uint64_t deadline = pam_monotonic_ms() + timeout_ms;
    while (length) {
        long count = pam_net_send(stream->socket, bytes, length);
        if (count == -2) {
            uint64_t now = pam_monotonic_ms();
            if (now >= deadline || pam_net_wait(stream->socket, true, (int)(deadline - now)) < 0) return false;
            continue;
        }
        if (count <= 0) return false;
        bytes += count;
        length -= (size_t)count;
    }
    return true;
}

/* More encrypted bytes: >0 read, -2 none yet, 0 the peer closed, -1 error. */
static long read_raw(pam_stream *stream) {
    if (stream->incoming_length == stream->incoming_capacity) {
        if (stream->incoming_capacity >= MAX_INCOMING) return -1;
        stream->incoming_capacity = stream->incoming_capacity ? stream->incoming_capacity * 2 : 32768;
        stream->incoming = pam_xrealloc(stream->incoming, stream->incoming_capacity);
    }
    return pam_net_recv(stream->socket, stream->incoming + stream->incoming_length,
                        stream->incoming_capacity - stream->incoming_length);
}

/* Keeps the SECBUFFER_EXTRA bytes at the front of `incoming`. */
static void keep_extra(pam_stream *stream, const SecBuffer *extra) {
    if (extra && extra->BufferType == SECBUFFER_EXTRA && extra->cbBuffer) {
        memmove(stream->incoming, stream->incoming + stream->incoming_length - extra->cbBuffer, extra->cbBuffer);
        stream->incoming_length = extra->cbBuffer;
    } else {
        stream->incoming_length = 0;
    }
}

enum { STEP_DONE, STEP_NEED_DATA, STEP_AGAIN, STEP_FAIL };

/* One InitializeSecurityContext over what has arrived. */
static int handshake_step(pam_stream *stream, long *status_out) {
    SecBuffer in[2] = {{(unsigned long)stream->incoming_length, SECBUFFER_TOKEN, stream->incoming},
                       {0, SECBUFFER_EMPTY, NULL}};
    SecBufferDesc in_description = {SECBUFFER_VERSION, 2, in};
    SecBuffer out[1] = {{0, SECBUFFER_TOKEN, NULL}};
    SecBufferDesc out_description = {SECBUFFER_VERSION, 1, out};
    unsigned long attributes = 0;
    bool first = !stream->has_context;
    SECURITY_STATUS status =
        InitializeSecurityContextW(&stream->credentials, first ? NULL : &stream->context, stream->target,
                                   REQUEST_FLAGS, 0, 0, first ? NULL : &in_description, 0,
                                   first ? &stream->context : NULL, &out_description, &attributes, NULL);
    *status_out = status;
    if (first && (status == SEC_I_CONTINUE_NEEDED || status == SEC_E_OK)) stream->has_context = true;
    if (status == SEC_E_INCOMPLETE_MESSAGE) return STEP_NEED_DATA;
    bool sent = true;
    if (out[0].pvBuffer) {
        if (out[0].cbBuffer && (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED))
            sent = send_raw(stream, out[0].pvBuffer, out[0].cbBuffer, SEND_TIMEOUT_MS);
        FreeContextBuffer(out[0].pvBuffer);
    }
    if (!sent) return STEP_FAIL;
    if (!first) keep_extra(stream, &in[1]);
    switch (status) {
    case SEC_E_OK: return STEP_DONE;
    case SEC_I_CONTINUE_NEEDED: return stream->incoming_length ? STEP_AGAIN : STEP_NEED_DATA;
    case SEC_I_INCOMPLETE_CREDENTIALS: return STEP_AGAIN; /* no client certificate: go on without */
    default: return STEP_FAIL;
    }
}

pam_stream *pam_stream_tls_start(pam_socket socket, const char *host, long *status) {
    pam_stream *stream = pam_xcalloc(1, sizeof *stream);
    stream->socket = socket;
    stream->tls = true;
    stream->handshaking = true;
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host, -1, NULL, 0);
    if (size > 0) {
        stream->target = pam_xcalloc((size_t)size, sizeof(wchar_t));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host, -1, stream->target, size);
    }
    SCHANNEL_CRED settings = {0};
    settings.dwVersion = SCHANNEL_CRED_VERSION;
    /* The chain and the name checked by SChannel against the system store;
     * no client certificate offered; no weak ciphers; no revocation check
     * (rustls makes none). */
    settings.dwFlags = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO |
                       SCH_CRED_IGNORE_NO_REVOCATION_CHECK | SCH_CRED_IGNORE_REVOCATION_OFFLINE;
    *status = SEC_E_INTERNAL_ERROR;
    if (stream->target) {
        *status = AcquireCredentialsHandleW(NULL, (wchar_t *)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL, &settings,
                                            NULL, NULL, &stream->credentials, NULL);
    }
    stream->has_credentials = *status == SEC_E_OK;
    if (!stream->has_credentials) {
        pam_stream_free_keep_socket(stream);
        return NULL;
    }
    return stream;
}

int pam_stream_tls_step(pam_stream *stream, long *status) {
    for (;;) {
        int step = stream->incoming_length || !stream->has_context ? handshake_step(stream, status) : STEP_NEED_DATA;
        if (step == STEP_FAIL) return -1;
        if (step == STEP_DONE) {
            stream->handshaking = false;
            *status = QueryContextAttributesW(&stream->context, SECPKG_ATTR_STREAM_SIZES, &stream->sizes);
            return *status == SEC_E_OK ? 1 : -1;
        }
        if (step == STEP_AGAIN) continue;
        long count = read_raw(stream);
        if (count == -2) return 0;
        if (count <= 0) {
            *status = count == 0 ? SEC_E_INCOMPLETE_MESSAGE : (long)PAM_WIN32_ERROR(WSAGetLastError());
            return -1;
        }
        stream->incoming_length += (size_t)count;
    }
}

pam_stream *pam_stream_tls(pam_socket socket, const char *host, unsigned port, uint64_t timeout_ms) {
    (void)port;
    long status = 0;
    pam_stream *stream = pam_stream_tls_start(socket, host, &status);
    if (!stream) return NULL;
    uint64_t deadline = pam_monotonic_ms() + timeout_ms;
    for (;;) {
        int step = pam_stream_tls_step(stream, &status);
        if (step == 1) return stream;
        uint64_t now = pam_monotonic_ms();
        if (step < 0 || now >= deadline || pam_net_wait(socket, false, (int)(deadline - now)) <= 0) break;
    }
    /* The socket stays the caller's. */
    pam_stream_free_keep_socket(stream);
    return NULL;
}

long pam_stream_send(pam_stream *stream, const void *bytes, size_t length) {
    if (!stream->tls) return pam_net_send(stream->socket, bytes, length);
    size_t chunk = length < stream->sizes.cbMaximumMessage ? length : stream->sizes.cbMaximumMessage;
    size_t total = stream->sizes.cbHeader + chunk + stream->sizes.cbTrailer;
    uint8_t *record = pam_xmalloc(total);
    memcpy(record + stream->sizes.cbHeader, bytes, chunk);
    SecBuffer buffers[4] = {
        {stream->sizes.cbHeader, SECBUFFER_STREAM_HEADER, record},
        {(unsigned long)chunk, SECBUFFER_DATA, record + stream->sizes.cbHeader},
        {stream->sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, record + stream->sizes.cbHeader + chunk},
        {0, SECBUFFER_EMPTY, NULL},
    };
    SecBufferDesc description = {SECBUFFER_VERSION, 4, buffers};
    bool ok = EncryptMessage(&stream->context, 0, &description, 0) == SEC_E_OK &&
              send_raw(stream, record, buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer,
                       SEND_TIMEOUT_MS);
    SecureZeroMemory(record, total);
    free(record);
    return ok ? (long)chunk : -1;
}

long pam_stream_recv(pam_stream *stream, void *buffer, size_t capacity) {
    if (!stream->tls) return pam_net_recv(stream->socket, buffer, capacity);
    for (;;) {
        if (stream->plain_at < stream->plain_length) {
            size_t count = stream->plain_length - stream->plain_at;
            if (count > capacity) count = capacity;
            memcpy(buffer, stream->plain + stream->plain_at, count);
            stream->plain_at += count;
            return (long)count;
        }
        if (stream->closed) return 0;
        bool need_data = stream->incoming_length == 0;
        if (!need_data && stream->handshaking) {
            long status;
            int step = handshake_step(stream, &status);
            if (step == STEP_FAIL) return -1;
            if (step == STEP_DONE) stream->handshaking = false;
            need_data = step == STEP_NEED_DATA;
        } else if (!need_data) {
            SecBuffer buffers[4] = {{(unsigned long)stream->incoming_length, SECBUFFER_DATA, stream->incoming},
                                    {0, SECBUFFER_EMPTY, NULL},
                                    {0, SECBUFFER_EMPTY, NULL},
                                    {0, SECBUFFER_EMPTY, NULL}};
            SecBufferDesc description = {SECBUFFER_VERSION, 4, buffers};
            SECURITY_STATUS status = DecryptMessage(&stream->context, &description, 0, NULL);
            if (status == SEC_E_INCOMPLETE_MESSAGE) {
                need_data = true;
            } else if (status == SEC_E_OK || status == SEC_I_RENEGOTIATE || status == SEC_I_CONTEXT_EXPIRED) {
                const SecBuffer *data = NULL, *extra = NULL;
                for (int index = 1; index < 4; index++) {
                    if (buffers[index].BufferType == SECBUFFER_DATA && !data) data = &buffers[index];
                    if (buffers[index].BufferType == SECBUFFER_EXTRA && !extra) extra = &buffers[index];
                }
                stream->plain_at = stream->plain_length = 0;
                if (data && data->cbBuffer) {
                    if (data->cbBuffer > stream->plain_capacity) {
                        stream->plain_capacity = data->cbBuffer;
                        stream->plain = pam_xrealloc(stream->plain, stream->plain_capacity);
                    }
                    memcpy(stream->plain, data->pvBuffer, data->cbBuffer);
                    stream->plain_length = data->cbBuffer;
                }
                keep_extra(stream, extra);
                if (status == SEC_I_CONTEXT_EXPIRED) stream->closed = true;
                if (status == SEC_I_RENEGOTIATE) stream->handshaking = true;
                continue;
            } else {
                return -1;
            }
        }
        if (!need_data) continue;
        long count = read_raw(stream);
        if (count == -2) return PAM_STREAM_AGAIN;
        if (count == 0) return stream->incoming_length ? -1 : 0;
        if (count < 0) return -1;
        stream->incoming_length += (size_t)count;
    }
}

void pam_stream_close(pam_stream *stream) {
    if (!stream) return;
    pam_net_close(stream->socket);
    pam_stream_free_keep_socket(stream);
}

void pam_stream_free_keep_socket(pam_stream *stream) {
    if (!stream) return;
    if (stream->has_context) DeleteSecurityContext(&stream->context);
    if (stream->has_credentials) FreeCredentialsHandle(&stream->credentials);
    if (stream->plain) SecureZeroMemory(stream->plain, stream->plain_capacity);
    free(stream->plain);
    free(stream->incoming);
    free(stream->target);
    free(stream);
}
#endif

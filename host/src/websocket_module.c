#define _GNU_SOURCE
#include "websocket_module.h"

#include <errno.h>
#include <netdb.h>
#include <unistd.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "manifest.h"
#include "stream.h"
#include "util.h"

#define MAX_CONNECTIONS 4
#define MAX_MESSAGE (64 * 1024)
#define MAX_QUEUED_BYTES (256 * 1024)
#define MAX_EVENTS 32
#define SEND_CAPACITY 4
#define OPEN 1
#define TEXT 2
#define CLOSED 3
#define FAILED 4

/* ---- SHA-1 for the handshake ----------------------------------------------------------------- */

static uint32_t rotl(uint32_t value, int bits) { return value << bits | value >> (32 - bits); }

static void sha1(const uint8_t *data, size_t length, uint8_t digest[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    size_t total = ((length + 8) / 64 + 1) * 64;
    uint8_t *message = pam_xcalloc(total, 1);
    memcpy(message, data, length);
    message[length] = 0x80;
    uint64_t bits = (uint64_t)length * 8;
    for (int index = 0; index < 8; index++) message[total - 1 - index] = (uint8_t)(bits >> (8 * index));
    for (size_t chunk = 0; chunk < total; chunk += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)message[chunk + 4 * i] << 24 | (uint32_t)message[chunk + 4 * i + 1] << 16 |
                   (uint32_t)message[chunk + 4 * i + 2] << 8 | message[chunk + 4 * i + 3];
        for (int i = 16; i < 80; i++) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
            else f = b ^ c ^ d, k = 0xCA62C1D6;
            uint32_t t = rotl(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rotl(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    free(message);
    for (int i = 0; i < 5; i++) {
        digest[4 * i] = (uint8_t)(h[i] >> 24);
        digest[4 * i + 1] = (uint8_t)(h[i] >> 16);
        digest[4 * i + 2] = (uint8_t)(h[i] >> 8);
        digest[4 * i + 3] = (uint8_t)h[i];
    }
}

void pam_ws_accept_digest(const char *text, char out[29]) {
    uint8_t digest[20];
    sha1((const uint8_t *)text, strlen(text), digest);
    char *encoded = pam_base64_encode(digest, 20);
    memcpy(out, encoded, 29);
    free(encoded);
}

/* ---- the event queue ------------------------------------------------------------------------------ */

typedef struct event {
    long kind;
    char *text;
} event;

struct pam_ws_events {
    pthread_mutex_t lock;
    atomic_int references;
    event items[MAX_EVENTS];
    size_t head, count, bytes;
    pam_reply *waiter;
    bool terminal;
};

pam_ws_events *pam_ws_events_new(void) {
    pam_ws_events *events = pam_xcalloc(1, sizeof *events);
    pthread_mutex_init(&events->lock, NULL);
    atomic_init(&events->references, 1);
    return events;
}

static void events_clear(pam_ws_events *events) {
    for (size_t index = 0; index < events->count; index++) free(events->items[(events->head + index) % MAX_EVENTS].text);
    events->head = events->count = events->bytes = 0;
}

void pam_ws_events_release(pam_ws_events *events) {
    if (atomic_fetch_sub(&events->references, 1) != 1) return;
    events_clear(events);
    if (events->waiter) pam_reply_drop(events->waiter);
    pthread_mutex_destroy(&events->lock);
    free(events);
}

static void reply_event(pam_reply *reply, long kind, const char *text) {
    pam_wiremap map = {0};
    pam_wiremap_set_integer(&map, "kind", kind);
    pam_wiremap_set_str(&map, "text", text);
    pam_reply_map(reply, &map);
    pam_wiremap_free(&map);
}

bool pam_ws_events_offer(pam_ws_events *events, long kind, const char *text) {
    pthread_mutex_lock(&events->lock);
    if (events->terminal) {
        pthread_mutex_unlock(&events->lock);
        return false;
    }
    size_t length = strlen(text);
    if (events->count >= MAX_EVENTS || events->bytes + length > MAX_QUEUED_BYTES) {
        events_clear(events);
        kind = FAILED;
        text = "WebSocket receive queue exceeded its limit";
        length = strlen(text);
    }
    bool terminal = kind == CLOSED || kind == FAILED;
    events->terminal = terminal;
    pam_reply *waiter = events->waiter;
    events->waiter = NULL;
    if (!waiter) {
        events->bytes += length;
        events->items[(events->head + events->count) % MAX_EVENTS] = (event){kind, pam_strdup(text)};
        events->count++;
    }
    pthread_mutex_unlock(&events->lock);
    if (waiter) reply_event(waiter, kind, text);
    return !terminal;
}

void pam_ws_events_next(pam_ws_events *events, pam_reply *reply) {
    pthread_mutex_lock(&events->lock);
    if (events->count) {
        event item = events->items[events->head];
        events->head = (events->head + 1) % MAX_EVENTS;
        events->count--;
        events->bytes -= strlen(item.text);
        pthread_mutex_unlock(&events->lock);
        reply_event(reply, item.kind, item.text);
        free(item.text);
        return;
    }
    const char *failure = NULL;
    if (events->terminal) failure = "WebSocket is closed";
    else if (events->waiter) failure = "WebSocket already has a pending read";
    else events->waiter = reply;
    pthread_mutex_unlock(&events->lock);
    if (failure) pam_reply_failure(reply, failure);
}

static void events_stop(pam_ws_events *events) {
    pthread_mutex_lock(&events->lock);
    events_clear(events);
    events->terminal = true;
    pam_reply *waiter = events->waiter;
    events->waiter = NULL;
    pthread_mutex_unlock(&events->lock);
    if (waiter) pam_reply_failure(waiter, "WebSocket stopped");
}

/* ---- connections ------------------------------------------------------------------------------------ */

/* Arc<AtomicUsize>: running workers, shared with the module. */
typedef struct counter {
    atomic_size_t value;
    atomic_int references;
} counter;

static void counter_release(counter *shared) {
    if (atomic_fetch_sub(&shared->references, 1) == 1) free(shared);
}

typedef struct connection {
    atomic_int references;
    atomic_bool stopped;
    pthread_mutex_t lock;
    int socket; /* -1 when none; under `lock` */
    pam_ws_events *events;
    char *outgoing[SEND_CAPACITY];
    size_t out_head, out_count;
    bool receiver_gone;
    char id[37];
    char *url, *host;
    unsigned port;
    bool secure;
    counter *active;
} connection;

static void connection_release(connection *c) {
    if (atomic_fetch_sub(&c->references, 1) != 1) return;
    for (size_t index = 0; index < c->out_count; index++) free(c->outgoing[(c->out_head + index) % SEND_CAPACITY]);
    pam_ws_events_release(c->events);
    pthread_mutex_destroy(&c->lock);
    free(c->url);
    free(c->host);
    counter_release(c->active);
    free(c);
}

static void connection_stop(connection *c) {
    atomic_store(&c->stopped, true);
    pthread_mutex_lock(&c->lock);
    if (c->socket >= 0) shutdown(c->socket, SHUT_RDWR);
    pthread_mutex_unlock(&c->lock);
    events_stop(c->events);
}

typedef struct websockets {
    pam_module base;
    connection *connections[MAX_CONNECTIONS];
    size_t count;
    counter *active;
    bool development;
} websockets;

/* ---- the protocol ---------------------------------------------------------------------------------- */

typedef struct session {
    connection *c;
    pam_stream *stream;
    int fd;
    pam_buf input;
    size_t input_at;
} session;

/* Waits for the socket: 1 ready, 0 timeout, -1 error. */
static int wait_socket(int fd, short what, int timeout_ms) {
    struct pollfd entry = {.fd = fd, .events = what};
    int ready;
    do ready = poll(&entry, 1, timeout_ms);
    while (ready < 0 && errno == EINTR);
    if (ready < 0) return -1;
    return ready > 0;
}

static bool send_all(session *s, const uint8_t *bytes, size_t length) {
    uint64_t started = pam_monotonic_ms();
    size_t sent = 0;
    while (sent < length) {
        long count = pam_stream_send(s->stream, bytes + sent, length - sent);
        if (count < 0 && count != PAM_STREAM_AGAIN) return false;
        if (count > 0) {
            sent += (size_t)count;
            continue;
        }
        if (pam_monotonic_ms() - started > 10000) return false;
        if (wait_socket(s->fd, POLLOUT, 200) < 0) return false;
    }
    return true;
}

/* More input: 1 got some, 0 nothing within `timeout_ms`, -1 closed or error. */
static int fill(session *s, int timeout_ms) {
    if (s->input_at == s->input.length) s->input.length = s->input_at = 0;
    uint8_t buffer[4096];
    long count = pam_stream_recv(s->stream, buffer, sizeof buffer);
    if (count == PAM_STREAM_AGAIN) {
        int ready = wait_socket(s->fd, POLLIN, timeout_ms);
        if (ready <= 0) return ready;
        count = pam_stream_recv(s->stream, buffer, sizeof buffer);
        if (count == PAM_STREAM_AGAIN) return 0;
    }
    if (count <= 0) return -1;
    pam_buf_append(&s->input, buffer, (size_t)count);
    return 1;
}

static bool send_frame(session *s, uint8_t opcode, const uint8_t *payload, size_t length) {
    pam_buf frame = {0};
    pam_buf_push(&frame, (uint8_t)(0x80 | opcode));
    if (length < 126) {
        pam_buf_push(&frame, (uint8_t)(0x80 | length));
    } else if (length < 65536) {
        pam_buf_push(&frame, 0x80 | 126);
        pam_buf_push(&frame, (uint8_t)(length >> 8));
        pam_buf_push(&frame, (uint8_t)length);
    } else {
        pam_buf_push(&frame, 0x80 | 127);
        for (int index = 7; index >= 0; index--) pam_buf_push(&frame, (uint8_t)((uint64_t)length >> (8 * index)));
    }
    uint8_t mask[4];
    pam_random(mask, 4);
    pam_buf_append(&frame, mask, 4);
    for (size_t index = 0; index < length; index++) pam_buf_push(&frame, payload[index] ^ mask[index % 4]);
    bool ok = send_all(s, frame.data, frame.length);
    pam_buf_free(&frame);
    return ok;
}

static const char *handshake(session *s, const char *url, const pam_url *parsed) {
    const char *rest = strstr(url, "://") + 3;
    size_t authority = strcspn(rest, "/?#");
    const char *path = rest + authority;
    uint8_t nonce[16];
    pam_random(nonce, sizeof nonce);
    char *key = pam_base64_encode(nonce, sizeof nonce);
    char *request = pam_format("GET %s%s HTTP/1.1\r\nHost: %.*s\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
                               "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n\r\n",
                               *path == '/' ? "" : "/", path, (int)authority, rest, key);
    (void)parsed;
    bool ok = send_all(s, (const uint8_t *)request, strlen(request));
    free(request);
    const char *failure = ok ? NULL : "WebSocket TLS or handshake failed";
    uint64_t started = pam_monotonic_ms();
    const uint8_t *end = NULL;
    while (!failure) {
        end = s->input.length >= 4 ? memmem(s->input.data, s->input.length, "\r\n\r\n", 4) : NULL;
        if (end) break;
        if (s->input.length > 16 * 1024 || pam_monotonic_ms() - started > 10000) {
            failure = "WebSocket TLS or handshake failed";
            break;
        }
        if (fill(s, 200) < 0) failure = "WebSocket TLS or handshake failed";
    }
    if (!failure) {
        size_t head = (size_t)(end - s->input.data) + 4;
        char *text = pam_strndup((const char *)s->input.data, head);
        s->input_at = head;
        char *concatenated = pam_format("%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
        uint8_t digest[20];
        sha1((const uint8_t *)concatenated, strlen(concatenated), digest);
        free(concatenated);
        char *accept = pam_base64_encode(digest, 20);
        bool status = !strncmp(text, "HTTP/1.1 101", 12);
        bool upgrade = false, connection_upgrade = false, accepted = false;
        for (char *line = strstr(text, "\r\n"); line && line[2]; line = strstr(line + 2, "\r\n")) {
            char *start = line + 2;
            char *colon = strchr(start, ':');
            char *stop = strstr(start, "\r\n");
            if (!colon || !stop || colon > stop) continue;
            char *value = colon + 1;
            while (*value == ' ' || *value == '\t') value++;
            size_t value_length = (size_t)(stop - value);
            while (value_length && (value[value_length - 1] == ' ' || value[value_length - 1] == '\t')) value_length--;
            size_t name_length = (size_t)(colon - start);
            if (name_length == 7 && !strncasecmp(start, "upgrade", 7))
                upgrade = value_length == 9 && !strncasecmp(value, "websocket", 9);
            else if (name_length == 10 && !strncasecmp(start, "connection", 10))
                connection_upgrade = memmem(value, value_length, "pgrade", 6) != NULL;
            else if (name_length == 20 && !strncasecmp(start, "sec-websocket-accept", 20))
                accepted = value_length == strlen(accept) && !strncmp(value, accept, value_length);
        }
        if (!status || !upgrade || !connection_upgrade || !accepted) failure = "WebSocket TLS or handshake failed";
        free(accept);
        free(text);
    }
    free(key);
    return failure;
}

/* Frame reader state for one message. */
typedef struct message {
    pam_buf text;
    bool fragmented;
} message;

/* One step of reading: 0 nothing yet, 1 handled a frame, 2 closed, or a
 * failure through *failure. */
static int read_frame(session *s, message *m, const char **failure) {
    size_t available = s->input.length - s->input_at;
    const uint8_t *at = s->input.data + s->input_at;
    if (available < 2) return 0;
    bool fin = at[0] & 0x80;
    uint8_t opcode = at[0] & 0x0f;
    if (at[0] & 0x70 || at[1] & 0x80) {
        *failure = "WebSocket receive failed";
        return -1;
    }
    uint64_t length = at[1] & 0x7f;
    size_t header = 2;
    if (length == 126) {
        if (available < 4) return 0;
        length = (uint64_t)at[2] << 8 | at[3];
        header = 4;
    } else if (length == 127) {
        if (available < 10) return 0;
        length = 0;
        for (int index = 0; index < 8; index++) length = length << 8 | at[2 + index];
        header = 10;
    }
    if (length > MAX_MESSAGE) {
        *failure = "WebSocket receive failed";
        return -1;
    }
    if (available < header + length) return 0;
    const uint8_t *payload = at + header;
    s->input_at += header + (size_t)length;
    switch (opcode) {
    case 0x0:
    case 0x1:
        if ((opcode == 0 && !m->fragmented) || (opcode == 1 && m->fragmented) ||
            m->text.length + length > MAX_MESSAGE) {
            *failure = "WebSocket receive failed";
            return -1;
        }
        pam_buf_append(&m->text, payload, (size_t)length);
        m->fragmented = !fin;
        if (fin) {
            if (!pam_utf8_valid(m->text.data, m->text.length) || memchr(m->text.data, 0, m->text.length)) {
                if (!pam_utf8_valid(m->text.data, m->text.length)) {
                    *failure = "WebSocket receive failed";
                    return -1;
                }
            }
            pam_buf_push(&m->text, 0);
            bool keep = pam_ws_events_offer(s->c->events, TEXT, (const char *)m->text.data);
            m->text.length = 0;
            if (!keep) return 3;
        }
        return 1;
    case 0x2: *failure = "Binary WebSocket messages are not supported by the text transport"; return -1;
    case 0x8:
        if (!fin || length > 125) {
            *failure = "WebSocket receive failed";
            return -1;
        }
        send_frame(s, 0x8, payload, length >= 2 ? 2 : 0);
        pam_ws_events_offer(s->c->events, CLOSED, "");
        return 2;
    case 0x9:
        if (!fin || length > 125) {
            *failure = "WebSocket receive failed";
            return -1;
        }
        if (!send_frame(s, 0xA, payload, (size_t)length)) {
            *failure = "WebSocket pong failed";
            return -1;
        }
        return 1;
    case 0xA:
        if (!fin || length > 125) {
            *failure = "WebSocket receive failed";
            return -1;
        }
        return 1;
    default: *failure = "WebSocket receive failed"; return -1;
    }
}

/* TcpStream::connect_timeout: a non-blocking connect awaited for at most
 * `timeout_ms`; the socket stays non-blocking. */
static int connect_within(const struct addrinfo *address, uint64_t timeout_ms) {
    int fd = socket(address->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (connect(fd, address->ai_addr, address->ai_addrlen) == 0) return fd;
    if (errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    uint64_t deadline = pam_monotonic_ms() + timeout_ms;
    for (;;) {
        uint64_t now = pam_monotonic_ms();
        if (now >= deadline) break;
        struct pollfd entry = {.fd = fd, .events = POLLOUT};
        int ready = poll(&entry, 1, (int)(deadline - now));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) break;
        int error = 0;
        socklen_t size = sizeof error;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0) return fd;
        break;
    }
    close(fd);
    return -1;
}

/* run() of websocket.rs: resolve, then up to 8 addresses in order, 3 s each
 * and 10 s in all. -1 with *failure set, -2 when stopped meanwhile. */
static int connect_peer(connection *c, const char **failure) {
    char port[8];
    snprintf(port, sizeof port, "%u", (unsigned)c->port);
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *addresses = NULL;
    if (getaddrinfo(c->host, port, &hints, &addresses) != 0) {
        *failure = "WebSocket DNS lookup failed";
        return -1;
    }
    uint64_t deadline = pam_monotonic_ms() + 10000;
    int fd = -1, tried = 0;
    for (const struct addrinfo *address = addresses; address && tried < 8; address = address->ai_next, tried++) {
        if (atomic_load(&c->stopped)) {
            freeaddrinfo(addresses);
            return -2;
        }
        uint64_t now = pam_monotonic_ms();
        if (now >= deadline) break;
        uint64_t remaining = deadline - now;
        fd = connect_within(address, remaining < 3000 ? remaining : 3000);
        if (fd >= 0) break;
    }
    freeaddrinfo(addresses);
    if (fd < 0) *failure = "WebSocket connection failed";
    return fd;
}

static const char *run(session *s) {
    connection *c = s->c;
    const char *failure = NULL;
    int fd = connect_peer(c, &failure);
    if (fd == -2) return NULL;
    if (fd < 0) return failure;
    /* Published before TLS so that stopping interrupts the handshake. */
    pthread_mutex_lock(&c->lock);
    c->socket = fd;
    pthread_mutex_unlock(&c->lock);
    if (atomic_load(&c->stopped)) {
        pthread_mutex_lock(&c->lock);
        c->socket = -1;
        pthread_mutex_unlock(&c->lock);
        close(fd);
        return NULL;
    }
    pam_stream *stream = c->secure ? pam_stream_tls(fd, c->host, c->port, 10000) : pam_stream_plain(fd);
    if (!stream) {
        pthread_mutex_lock(&c->lock);
        c->socket = -1;
        close(fd);
        pthread_mutex_unlock(&c->lock);
        return "WebSocket TLS or handshake failed";
    }
    s->stream = stream;
    s->fd = fd;
    if (atomic_load(&c->stopped)) return NULL;
    pam_url parsed;
    pam_parse_url(c->url, &parsed);
    const char *error = handshake(s, c->url, &parsed);
    pam_url_free(&parsed);
    if (error) return error;
    if (!pam_ws_events_offer(c->events, OPEN, "")) return NULL;
    message m = {0};
    while (!atomic_load(&c->stopped)) {
        for (;;) {
            pthread_mutex_lock(&c->lock);
            char *text = NULL;
            if (c->out_count) {
                text = c->outgoing[c->out_head];
                c->out_head = (c->out_head + 1) % SEND_CAPACITY;
                c->out_count--;
            }
            pthread_mutex_unlock(&c->lock);
            if (!text) break;
            bool sent = send_frame(s, 0x1, (const uint8_t *)text, strlen(text));
            free(text);
            if (!sent) {
                pam_buf_free(&m.text);
                return "WebSocket send failed";
            }
        }
        int step;
        const char *problem = NULL;
        while ((step = read_frame(s, &m, &problem)) == 1) {
        }
        if (step < 0) {
            pam_buf_free(&m.text);
            return problem;
        }
        if (step >= 2) {
            pam_buf_free(&m.text);
            return NULL;
        }
        int got = fill(s, 200);
        if (got < 0) {
            pam_buf_free(&m.text);
            return atomic_load(&c->stopped) ? NULL : "WebSocket receive failed";
        }
    }
    pam_buf_free(&m.text);
    send_frame(s, 0x8, NULL, 0);
    return NULL;
}

static void *worker(void *data) {
    connection *c = data;
    session s = {.c = c, .fd = -1};
    const char *error = run(&s);
    if (!atomic_load(&c->stopped) && error) pam_ws_events_offer(c->events, FAILED, error);
    pthread_mutex_lock(&c->lock);
    if (c->socket >= 0) shutdown(c->socket, SHUT_RDWR);
    c->socket = -1;
    c->receiver_gone = true;
    pthread_mutex_unlock(&c->lock);
    pam_stream_close(s.stream);
    pam_buf_free(&s.input);
    atomic_fetch_sub(&c->active->value, 1);
    connection_release(c);
    return NULL;
}

/* ---- the module -------------------------------------------------------------------------------------- */

static connection *find(websockets *module, const char *id, size_t *slot) {
    for (size_t index = 0; index < module->count; index++) {
        if (!strcmp(module->connections[index]->id, id)) {
            if (slot) *slot = index;
            return module->connections[index];
        }
    }
    return NULL;
}

static void remove_at(websockets *module, size_t slot) {
    connection *c = module->connections[slot];
    module->connections[slot] = module->connections[--module->count];
    connection_stop(c);
    connection_release(c);
}

static void open_socket(websockets *module, const pam_wiremap *data, pam_reply *reply) {
    size_t length = 0;
    const char *url = pam_wiremap_text(data, "url", &length);
    if (!url) {
        pam_reply_failure(reply, "WebSocket URL required");
        return;
    }
    pam_url parsed;
    if (strlen(url) != length || !pam_parse_url(url, &parsed)) {
        pam_reply_failure(reply, "Invalid WebSocket URL");
        return;
    }
    bool ws = !strcmp(parsed.scheme, "ws"), wss = !strcmp(parsed.scheme, "wss");
    if (length > 2048 || strchr(url, '#') || parsed.credentials || (parsed.has_port && parsed.port == 0) ||
        !(ws || wss) || (ws && !module->development && !pam_url_is_loopback(&parsed))) {
        pam_url_free(&parsed);
        pam_reply_failure(reply, "WebSocket requires a secure URL without credentials");
        return;
    }
    if (module->count >= MAX_CONNECTIONS || atomic_load(&module->active->value) >= MAX_CONNECTIONS) {
        pam_url_free(&parsed);
        pam_reply_failure(reply, "WebSocket connection limit reached");
        return;
    }
    connection *c = pam_xcalloc(1, sizeof *c);
    atomic_init(&c->references, 2);
    atomic_init(&c->stopped, false);
    pthread_mutex_init(&c->lock, NULL);
    c->socket = -1;
    c->events = pam_ws_events_new();
    pam_uuid(c->id);
    c->url = pam_strdup(url);
    c->host = pam_strdup(parsed.host);
    c->port = parsed.has_port ? parsed.port : wss ? 443 : 80;
    c->secure = wss;
    c->active = module->active;
    atomic_fetch_add(&module->active->references, 1);
    pam_url_free(&parsed);
    module->connections[module->count++] = c;
    atomic_fetch_add(&module->active->value, 1);
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    int code = pthread_create(&thread, &attributes, worker, c);
    pthread_attr_destroy(&attributes);
    if (code) {
        atomic_fetch_sub(&module->active->value, 1);
        connection_release(c);
        size_t slot;
        if (find(module, c->id, &slot)) remove_at(module, slot);
        pam_reply_failure(reply, "WebSocket worker unavailable");
        return;
    }
    pam_wiremap result = {0};
    pam_wiremap_set_str(&result, "id", c->id);
    pam_reply_map(reply, &result);
    pam_wiremap_free(&result);
}

static void ws_call(pam_module *self, const char *method, const uint8_t *payload, size_t length, pam_reply *reply) {
    websockets *module = (websockets *)self;
    pam_wiremap data = {0};
    pam_wiremap_error problem = pam_wiremap_request(payload, length, &data);
    if (problem) {
        pam_reply_failure(reply, pam_wiremap_error_text(problem));
        return;
    }
    if (!strcmp(method, "open")) {
        open_socket(module, &data, reply);
        pam_wiremap_free(&data);
        return;
    }
    size_t id_length = 0;
    const char *id = pam_wiremap_text(&data, "id", &id_length);
    if (!id || strlen(id) != id_length) id = "";
    size_t slot;
    connection *c = find(module, id, &slot);
    if (!strcmp(method, "close")) {
        if (c) remove_at(module, slot);
        pam_reply_done(reply);
    } else if (!c) {
        pam_reply_failure(reply, "Unknown WebSocket");
    } else if (!strcmp(method, "next")) {
        pam_ws_events_next(c->events, reply);
    } else if (!strcmp(method, "send")) {
        size_t text_length = 0;
        const char *text = pam_wiremap_text(&data, "text", &text_length);
        if (!text) {
            pam_reply_failure(reply, "WebSocket text required");
        } else if (text_length > MAX_MESSAGE) {
            pam_reply_failure(reply, "WebSocket message exceeds 64 KiB");
        } else {
            pthread_mutex_lock(&c->lock);
            bool queued = !c->receiver_gone && c->out_count < SEND_CAPACITY;
            if (queued) {
                c->outgoing[(c->out_head + c->out_count) % SEND_CAPACITY] = pam_strndup(text, text_length);
                c->out_count++;
            }
            pthread_mutex_unlock(&c->lock);
            if (queued) pam_reply_done(reply);
            else pam_reply_failure(reply, "WebSocket send queue full or closed");
        }
    } else {
        pam_reply_failure(reply, "Unknown WebSocket method");
    }
    pam_wiremap_free(&data);
}

static void ws_reset(pam_module *self) {
    websockets *module = (websockets *)self;
    while (module->count) remove_at(module, module->count - 1);
}

static void ws_destroy(pam_module *self) {
    ws_reset(self);
    counter_release(((websockets *)self)->active);
    free(self);
}

pam_module *pam_websocket_module_new(bool development) {
    websockets *module = pam_xcalloc(1, sizeof *module);
    module->base.call = ws_call;
    module->base.reset = ws_reset;
    module->base.destroy = ws_destroy;
    module->development = development;
    module->active = pam_xcalloc(1, sizeof *module->active);
    atomic_init(&module->active->value, 0);
    atomic_init(&module->active->references, 1);
    return &module->base;
}

size_t pam_websocket_active(pam_module *module) { return atomic_load(&((websockets *)module)->active->value); }
size_t pam_websocket_connections(pam_module *module) { return ((websockets *)module)->count; }

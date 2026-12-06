/* A loopback HTTP/1.1 test server (the C counterpart of the Rust tests'
 * TestServer): one thread, one connection at a time, requests recorded. */
#ifndef PAM_HOST_TEST_SERVER_H
#define PAM_HOST_TEST_SERVER_H

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "net.h"
#include "util.h"

#ifdef _WIN32
#define strncasecmp _strnicmp
#define poll WSAPoll
#define MSG_NOSIGNAL 0
#define close_socket closesocket
static inline void *memmem(const void *haystack, size_t length, const void *needle, size_t size) {
    for (size_t at = 0; size <= length && at <= length - size; at++)
        if (!memcmp((const char *)haystack + at, needle, size)) return (char *)haystack + at;
    return NULL;
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <strings.h>
#define close_socket close
#ifdef __APPLE__
#define MSG_NOSIGNAL 0
#endif
#endif

typedef struct served {
    int status;
    const char *headers; /* extra "Name: value\r\n" lines */
    const uint8_t *body;
    size_t length;
    unsigned delay_ms;                 /* before answering */
    size_t trickle_chunk;              /* 0: all at once */
    unsigned trickle_ms;
} served;

typedef struct received {
    char method[16];
    char path[256];
    pam_buf head; /* the raw header block */
    pam_buf body;
} received;

typedef struct test_server test_server;
typedef served (*serve_fn)(const received *request, void *context);

struct test_server {
    pam_socket listener;
    unsigned port;
    pthread_t thread;
    serve_fn serve;
    void *context;
    pthread_mutex_t lock;
    received requests[64];
    size_t count;
    volatile bool stopping;
};

/* A recorded header value (case-insensitive name), copied into `out`. */
static inline bool received_header(const received *request, const char *name, char *out, size_t size) {
    const char *at = (const char *)request->head.data;
    size_t length = strlen(name);
    while (at && *at) {
        const char *line_end = strstr(at, "\r\n");
        if (!line_end) break;
        if ((size_t)(line_end - at) > length && !strncasecmp(at, name, length) && at[length] == ':') {
            const char *value = at + length + 1;
            while (*value == ' ') value++;
            size_t value_length = (size_t)(line_end - value);
            if (value_length >= size) value_length = size - 1;
            memcpy(out, value, value_length);
            out[value_length] = 0;
            return true;
        }
        at = line_end + 2;
    }
    return false;
}

/* A write to a peer that left raises no SIGPIPE (macOS has no MSG_NOSIGNAL). */
static inline void test_no_sigpipe(pam_socket socket) {
#ifdef __APPLE__
    int on = 1;
    setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#else
    (void)socket;
#endif
}

static inline void write_all_fd(pam_socket fd, const void *bytes, size_t length) {
    const uint8_t *at = bytes;
    while (length) {
        long count = send(fd, (const char *)at, (int)length, MSG_NOSIGNAL);
        if (count <= 0) return;
        at += count;
        length -= (size_t)count;
    }
}

static void *test_server_loop(void *data) {
    test_server *server = data;
    while (!server->stopping) {
        struct pollfd entry = {.fd = server->listener, .events = POLLIN};
        if (poll(&entry, 1, 100) <= 0) continue;
        pam_socket client = accept(server->listener, NULL, NULL);
        if (client == PAM_NO_SOCKET) continue;
        test_no_sigpipe(client);
        for (;;) { /* keep-alive: several requests per connection */
            received request;
            memset(&request, 0, sizeof request);
            pam_buf input = {0};
            uint8_t buffer[65536];
            const uint8_t *end = NULL;
            bool closed = false;
            while (!(end = input.length >= 4 ? memmem(input.data, input.length, "\r\n\r\n", 4) : NULL)) {
                struct pollfd wait = {.fd = client, .events = POLLIN};
                if (poll(&wait, 1, 5000) <= 0) {
                    closed = true;
                    break;
                }
                long count = recv(client, (char *)buffer, sizeof buffer, 0);
                if (count <= 0) {
                    closed = true;
                    break;
                }
                pam_buf_append(&input, buffer, (size_t)count);
            }
            if (closed) {
                pam_buf_free(&input);
                break;
            }
            size_t head = (size_t)(end - input.data) + 4;
            pam_buf_append(&request.head, input.data, head);
            pam_buf_push(&request.head, 0);
            /* The head is NUL-terminated; the input is not (macOS sscanf runs strlen). */
            sscanf((const char *)request.head.data, "%15s %255s", request.method, request.path);
            char value[64];
            size_t wanted = received_header(&request, "content-length", value, sizeof value) ? strtoul(value, NULL, 10) : 0;
            pam_buf_append(&request.body, input.data + head, input.length - head);
            pam_buf_free(&input);
            while (request.body.length < wanted) {
                struct pollfd wait = {.fd = client, .events = POLLIN};
                if (poll(&wait, 1, 3000) <= 0) break;
                long count = recv(client, (char *)buffer, sizeof buffer, 0);
                if (count <= 0) break;
                pam_buf_append(&request.body, buffer, (size_t)count);
            }
            if (request.body.length < wanted) {
                pam_buf_free(&request.head);
                pam_buf_free(&request.body);
                break;
            }
            served answer = server->serve(&request, server->context);
            pthread_mutex_lock(&server->lock);
            if (server->count < 64) server->requests[server->count++] = request;
            else pam_buf_free(&request.head), pam_buf_free(&request.body);
            pthread_mutex_unlock(&server->lock);
            if (answer.delay_ms) pam_sleep_ms(answer.delay_ms);
            char *head_text = pam_format("HTTP/1.1 %d X\r\nContent-Length: %zu\r\n%s\r\n", answer.status, answer.length,
                                         answer.headers ? answer.headers : "");
            write_all_fd(client, head_text, strlen(head_text));
            free(head_text);
            if (answer.trickle_chunk) {
                for (size_t at = 0; at < answer.length; at += answer.trickle_chunk) {
                    size_t size = answer.length - at < answer.trickle_chunk ? answer.length - at : answer.trickle_chunk;
                    write_all_fd(client, answer.body + at, size);
                    pam_sleep_ms(answer.trickle_ms);
                }
            } else {
                write_all_fd(client, answer.body, answer.length);
            }
        }
        close_socket(client);
    }
    return NULL;
}

static inline test_server *test_server_start(serve_fn serve, void *context) {
    test_server *server = pam_xcalloc(1, sizeof *server);
    server->serve = serve;
    server->context = context;
    pthread_mutex_init(&server->lock, NULL);
    pam_net_start();
    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    bind(server->listener, (struct sockaddr *)&address, sizeof address);
    listen(server->listener, 8);
    socklen_t size = sizeof address;
    getsockname(server->listener, (struct sockaddr *)&address, &size);
    server->port = ntohs(address.sin_port);
    pthread_create(&server->thread, NULL, test_server_loop, server);
    return server;
}

static inline char *test_server_url(const test_server *server, const char *path) {
    return pam_format("http://127.0.0.1:%u%s", server->port, path);
}

static inline size_t test_server_count(test_server *server) {
    pthread_mutex_lock(&server->lock);
    size_t count = server->count;
    pthread_mutex_unlock(&server->lock);
    return count;
}

static inline void test_server_stop(test_server *server) {
    server->stopping = true;
    pthread_join(server->thread, NULL);
    close_socket(server->listener);
    for (size_t index = 0; index < server->count; index++) {
        pam_buf_free(&server->requests[index].head);
        pam_buf_free(&server->requests[index].body);
    }
    pthread_mutex_destroy(&server->lock);
    free(server);
}

#endif

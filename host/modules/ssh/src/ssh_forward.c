/* forward.rs: local port forwarding (`ssh -L`), a listener on this machine
 * whose connections are carried to a host and port reachable from the
 * server. */
#include "ssh_conn.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

int ssh_bind_address(const char *host, size_t length, uint16_t port, bool allow_non_loopback,
                     struct sockaddr_storage *out, unsigned *out_length, ssh_err *err)
{
    memset(out, 0, sizeof(*out));
    char text[72];
    struct in_addr v4;
    struct in6_addr v6;
    int family = 0;
    if (length == 9 && strncasecmp(host, "localhost", 9) == 0) {
        family = AF_INET;
        v4.s_addr = htonl(INADDR_LOOPBACK);
    } else {
        size_t start = 0, end = length;
        while (start < end && host[start] == '[')
            start++;
        while (end > start && host[end - 1] == ']')
            end--;
        if (end - start < sizeof(text)) {
            memcpy(text, host + start, end - start);
            text[end - start] = 0;
            if (inet_pton(AF_INET, text, &v4) == 1)
                family = AF_INET;
            else if (inet_pton(AF_INET6, text, &v6) == 1)
                family = AF_INET6;
        }
        if (!family) {
            snprintf(err->text, sizeof(err->text),
                     "ssh: bindHost must be an IP address or localhost");
            return -1;
        }
    }
    bool loopback = family == AF_INET ? (ntohl(v4.s_addr) >> 24) == 127
                                      : IN6_IS_ADDR_LOOPBACK(&v6);
    if (!loopback && !allow_non_loopback) {
        snprintf(err->text, sizeof(err->text),
                 "ssh: bindHost must be a loopback address unless allowNonLoopback is set");
        return -1;
    }
    if (family == AF_INET) {
        struct sockaddr_in *a = (struct sockaddr_in *)out;
        a->sin_family = AF_INET;
        a->sin_port = htons(port);
        a->sin_addr = v4;
        *out_length = sizeof(*a);
    } else {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)out;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(port);
        a->sin6_addr = v6;
        *out_length = sizeof(*a);
    }
    return 0;
}

typedef struct forward_request {
    struct sockaddr_storage address;
    unsigned address_length;
    char *remote_host;
    uint16_t remote_port;
    ssh_shared *shared;
} forward_request;

static void free_request(void *request)
{
    forward_request *r = request;
    if (!r)
        return;
    free(r->remote_host);
    if (r->shared)
        ssh_shared_release(r->shared);
    free(r);
}

void ssh_forward_open_call(ssh_shared *shared, ssh_conn *conn, const pam_wiremap *data,
                           pam_reply *reply)
{
    ssh_err err = {{0}};
    const char *bind_host;
    size_t length;
    uint16_t bind_port, remote_port;
    forward_request *request = calloc(1, sizeof(*request));
    if (!request) {
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    if (ssh_input_text(data, "bindHost", 64, &bind_host, &length, &err) < 0)
        goto fail;
    if (!bind_host) {
        bind_host = "127.0.0.1";
        length = 9;
    }
    if (ssh_input_port(data, "bindPort", 0, &bind_port, &err) < 0 ||
        ssh_bind_address(bind_host, length, bind_port, ssh_input_bool(data, "allowNonLoopback"),
                         &request->address, &request->address_length, &err) < 0 ||
        ssh_input_host(data, "remoteHost", &request->remote_host, &err) < 0 ||
        ssh_input_port(data, "remotePort", 1, &remote_port, &err) < 0)
        goto fail;
    request->remote_port = remote_port;
    atomic_size_t *counter = ssh_conn_counter(conn, SSH_COUNT_FORWARDS);
    if (!ssh_permit_acquire(counter, SSH_MAX_FORWARDS)) {
        free_request(request);
        pam_reply_failure(reply, "ssh: too many forwards open");
        return;
    }
    ssh_cmd *cmd = calloc(1, sizeof(*cmd));
    if (!cmd) {
        ssh_permit_release(counter);
        free_request(request);
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    ssh_shared_retain(shared);
    request->shared = shared;
    cmd->kind = SSH_CMD_FORWARD_OPEN;
    cmd->reply = reply;
    cmd->permit = counter;
    cmd->request = request;
    cmd->free_request = free_request;
    if (!ssh_conn_post(conn, cmd))
        ssh_cmd_refuse(cmd, "ssh: session closed");
    return;
fail:
    free_request(request);
    pam_reply_failure(reply, err.text);
}

void ssh_forward_stop_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    ssh_err err = {{0}};
    char id[65];
    if (ssh_input_handle_copy(data, "forward", id, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    pthread_mutex_lock(&shared->lock);
    ssh_child *child = ssh_children_find(&shared->forwards, id);
    ssh_conn *conn = NULL;
    if (child) {
        atomic_store(&child->flag->set, true);
        conn = ssh_conn_retain(child->conn);
    }
    pthread_mutex_unlock(&shared->lock);
    if (conn) {
        ssh_conn_wake(conn);
        ssh_conn_release(conn);
    }
    pam_reply_done(reply);
}

/* ---- the forward task ----------------------------------------------------------- */

#define BUFFER (32 * 1024)

typedef struct carried {
    struct carried *next;
    int sock;
    ssh_open *open;
    LIBSSH2_CHANNEL *channel;
    uint8_t up[BUFFER], down[BUFFER];   /* local->remote, remote->local */
    size_t up_length, up_at, down_length, down_at;
    bool local_eof, eof_sent, remote_eof, shut;
} carried;

typedef struct forward_task {
    ssh_task task;
    ssh_shared *shared;
    atomic_size_t *permit;
    char id[SSH_ID_SIZE];
    ssh_flag *stop;
    int listener;
    char *remote_host;
    uint16_t remote_port;
    carried *connections;
    size_t active;
    uint64_t failures;
    bool registered;
} forward_task;

static void report(ssh_conn *conn, forward_task *t)
{
    ssh_event *event = ssh_event_new(SSH_FORWARD_CONNECTIONS, t->id);
    if (event) {
        event->a = (int64_t)t->active;
        event->b = t->failures > INT64_MAX ? INT64_MAX : (int64_t)t->failures;
    }
    ssh_events_offer(conn->events, event);
}

static void drop_connection(ssh_conn *conn, carried *c)
{
    if (c->open)
        ssh_open_finish(conn, c->open);
    if (c->channel)
        ssh_conn_free_channel(conn, c->channel);
    if (c->sock >= 0)
        close(c->sock);
    free(c);
}

static void finish(ssh_conn *conn, forward_task *t)
{
    if (t->listener >= 0) {
        close(t->listener);
        t->listener = -1;
    }
    while (t->connections) {
        carried *c = t->connections;
        t->connections = c->next;
        drop_connection(conn, c);
    }
    t->active = 0;
    if (t->registered) {
        pthread_mutex_lock(&t->shared->lock);
        ssh_children_remove(&t->shared->forwards, t->id);
        pthread_mutex_unlock(&t->shared->lock);
        t->registered = false;
    }
    if (t->permit) {
        ssh_permit_release(t->permit);
        t->permit = NULL;
    }
    t->task.done = true;
}

/* Moves bytes both ways; answers whether anything moved. *ended when the
 * connection is over (both directions finished, or an error). */
static bool carry(ssh_conn *conn, carried *c, bool *ended)
{
    bool progressed = false;
    *ended = false;
    for (int round = 0; round < 16; round++) {
        bool moved = false;
        /* local -> remote */
        if (c->up_at == c->up_length && !c->local_eof) {
            ssize_t n = recv(c->sock, c->up, BUFFER, 0);
            if (n > 0) {
                c->up_length = (size_t)n;
                c->up_at = 0;
                moved = true;
            } else if (n == 0) {
                c->local_eof = true;
                moved = true;
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                *ended = true; /* errors after the tunnel opened are the peers closing */
                return true;
            }
        }
        while (c->up_at < c->up_length) {
            ssize_t n = libssh2_channel_write(c->channel, (const char *)c->up + c->up_at,
                                              c->up_length - c->up_at);
            if (n == LIBSSH2_ERROR_EAGAIN) {
                ssh_would_block(conn, (int)n);
                break;
            }
            if (n < 0) {
                ssh_conn_note_transport_error(conn, (int)n);
                *ended = true;
                return true;
            }
            c->up_at += (size_t)n;
            moved = true;
        }
        if (c->local_eof && c->up_at == c->up_length && !c->eof_sent) {
            int rc = libssh2_channel_send_eof(c->channel);
            if (!ssh_would_block(conn, rc)) {
                c->eof_sent = true;
                moved = true;
            }
        }
        /* remote -> local */
        if (c->down_at == c->down_length && !c->remote_eof) {
            ssize_t n = libssh2_channel_read(c->channel, (char *)c->down, BUFFER);
            if (n > 0) {
                c->down_length = (size_t)n;
                c->down_at = 0;
                moved = true;
            } else if (n == 0 || n == LIBSSH2_ERROR_EAGAIN) {
                if (n == LIBSSH2_ERROR_EAGAIN)
                    ssh_would_block(conn, (int)n);
                if (libssh2_channel_eof(c->channel)) {
                    c->remote_eof = true;
                    moved = true;
                }
            } else {
                ssh_conn_note_transport_error(conn, (int)n);
                *ended = true;
                return true;
            }
        }
        while (c->down_at < c->down_length) {
            ssize_t n = send(c->sock, c->down + c->down_at, c->down_length - c->down_at,
                             MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                    break;
                *ended = true;
                return true;
            }
            c->down_at += (size_t)n;
            moved = true;
        }
        if (c->remote_eof && c->down_at == c->down_length && !c->shut) {
            shutdown(c->sock, SHUT_WR);
            c->shut = true;
            moved = true;
        }
        if (c->eof_sent && c->shut) {
            *ended = true;
            return true;
        }
        if (!moved)
            break;
        progressed = true;
    }
    return progressed;
}

static bool accept_all(ssh_conn *conn, forward_task *t)
{
    bool progressed = false;
    for (;;) {
        struct sockaddr_storage peer;
        socklen_t size = sizeof(peer);
        int sock = accept(t->listener, (struct sockaddr *)&peer, &size);
        if (sock < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                return progressed;
            ssh_events_offer(conn->events,
                             ssh_event_message(SSH_FORWARD_FAILED, t->id, "forward: listener failed"));
            finish(conn, t);
            return true;
        }
        progressed = true;
        fcntl(sock, F_SETFD, FD_CLOEXEC);
        if (t->active >= SSH_MAX_CONNECTIONS) {
            close(sock);
            t->failures++;
            report(conn, t);
            continue;
        }
        int flags = fcntl(sock, F_GETFL, 0);
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
        int one = 1;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
        setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        char ip[INET6_ADDRSTRLEN] = "";
        int port = 0;
        if (peer.ss_family == AF_INET) {
            struct sockaddr_in *a = (struct sockaddr_in *)&peer;
            inet_ntop(AF_INET, &a->sin_addr, ip, sizeof(ip));
            port = ntohs(a->sin_port);
        } else if (peer.ss_family == AF_INET6) {
            struct sockaddr_in6 *a = (struct sockaddr_in6 *)&peer;
            inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof(ip));
            port = ntohs(a->sin6_port);
        }
        carried *c = calloc(1, sizeof(*c));
        if (c)
            c->open = ssh_open_request(conn, SSH_OPEN_DIRECT_TCPIP, t->remote_host, t->remote_port,
                                       ip, port);
        if (!c || !c->open) {
            free(c);
            close(sock);
            t->failures++;
            report(conn, t);
            continue;
        }
        c->sock = sock;
        c->next = t->connections;
        t->connections = c;
        t->active++;
        report(conn, t);
    }
}

static bool step(ssh_conn *conn, ssh_task *task, int64_t now)
{
    (void)now;
    forward_task *t = (forward_task *)task;
    if (atomic_load(&t->stop->set)) {
        finish(conn, t);
        return true;
    }
    bool progressed = accept_all(conn, t);
    if (task->done)
        return true;
    carried **link = &t->connections;
    while (*link) {
        carried *c = *link;
        bool ended = false;
        if (c->open) {
            if (!c->open->done) {
                link = &c->next;
                continue;
            }
            c->channel = c->open->channel;
            c->open->channel = NULL;
            ssh_open_finish(conn, c->open);
            c->open = NULL;
            progressed = true;
            if (!c->channel) {
                *link = c->next;
                drop_connection(conn, c);
                t->active--;
                t->failures++;
                report(conn, t);
                continue;
            }
        }
        progressed |= carry(conn, c, &ended);
        if (ended) {
            *link = c->next;
            drop_connection(conn, c);
            t->active--;
            report(conn, t);
            progressed = true;
        } else {
            link = &c->next;
        }
    }
    return progressed;
}

static void add_fd(struct pollfd **fds, size_t *count, size_t *capacity, int fd, short events)
{
    if (*count == *capacity) {
        size_t grown_capacity = *capacity ? *capacity * 2 : 16;
        struct pollfd *grown = realloc(*fds, grown_capacity * sizeof(struct pollfd));
        if (!grown)
            return;
        *fds = grown;
        *capacity = grown_capacity;
    }
    (*fds)[(*count)++] = (struct pollfd){fd, events, 0};
}

static void poll_fds(ssh_conn *conn, ssh_task *task, struct pollfd **fds, size_t *count,
                     size_t *capacity)
{
    (void)conn;
    forward_task *t = (forward_task *)task;
    if (t->listener >= 0)
        add_fd(fds, count, capacity, t->listener, POLLIN);
    for (carried *c = t->connections; c; c = c->next) {
        if (!c->channel)
            continue;
        short events = 0;
        if (c->up_at == c->up_length && !c->local_eof)
            events |= POLLIN;
        if (c->down_at < c->down_length)
            events |= POLLOUT;
        if (events)
            add_fd(fds, count, capacity, c->sock, events);
    }
}

static void end(ssh_conn *conn, ssh_task *task, const char *message)
{
    (void)message;
    finish(conn, (forward_task *)task);
}

static void destroy(ssh_conn *conn, ssh_task *task)
{
    forward_task *t = (forward_task *)task;
    finish(conn, t);
    ssh_flag_release(t->stop);
    free(t->remote_host);
    ssh_shared_release(t->shared);
    free(t);
}

static const ssh_task_ops forward_ops = {step, end, poll_fds, destroy};

void ssh_forward_start(ssh_conn *conn, ssh_cmd *cmd)
{
    forward_request *request = cmd->request;
    int sock = socket(request->address.ss_family, SOCK_STREAM, 0);
    if (sock < 0) {
        ssh_cmd_refuse(cmd, "forward: cannot listen");
        return;
    }
    fcntl(sock, F_SETFD, FD_CLOEXEC);
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(sock, (struct sockaddr *)&request->address, request->address_length) < 0 ||
        listen(sock, 1024) < 0) {
        int error = errno;
        close(sock);
        ssh_cmd_refuse(cmd, error == EADDRINUSE                    ? "forward: address in use"
                            : (error == EACCES || error == EPERM) ? "forward: permission denied"
                                                                   : "forward: cannot listen");
        return;
    }
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    struct sockaddr_storage bound;
    socklen_t size = sizeof(bound);
    int port = 0;
    if (getsockname(sock, (struct sockaddr *)&bound, &size) == 0)
        port = ntohs(bound.ss_family == AF_INET ? ((struct sockaddr_in *)&bound)->sin_port
                                                : ((struct sockaddr_in6 *)&bound)->sin6_port);
    forward_task *t = calloc(1, sizeof(*t));
    ssh_flag *stop = ssh_flag_new();
    if (!t || !stop) {
        free(t);
        ssh_flag_release(stop);
        close(sock);
        ssh_cmd_refuse(cmd, "ssh: out of memory");
        return;
    }
    t->task.ops = &forward_ops;
    t->listener = sock;
    t->stop = stop;
    t->shared = request->shared;
    t->remote_host = request->remote_host;
    t->remote_port = request->remote_port;
    t->permit = cmd->permit;
    request->shared = NULL;
    request->remote_host = NULL;
    cmd->permit = NULL;
    pam_uuid(t->id);
    pthread_mutex_lock(&t->shared->lock);
    t->registered = ssh_children_add(&t->shared->forwards, t->id, conn->id, conn, stop, NULL);
    pthread_mutex_unlock(&t->shared->lock);
    pam_wiremap *map = pam_wiremap_new();
    if (map && pam_wiremap_insert_text(map, "forward", t->id, strlen(t->id)) &&
        pam_wiremap_insert_integer(map, "port", port))
        pam_reply_map(cmd->reply, map);
    else
        pam_reply_failure(cmd->reply, "ssh: out of memory");
    pam_wiremap_free(map);
    cmd->reply = NULL;
    ssh_cmd_free(cmd);
    ssh_event *opened = ssh_event_new(SSH_FORWARD_OPENED, t->id);
    if (opened)
        opened->a = port;
    ssh_events_offer(conn->events, opened);
    ssh_conn_add_task(conn, &t->task);
}

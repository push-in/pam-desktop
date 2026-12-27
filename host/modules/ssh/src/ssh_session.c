/* session.rs and runtime.rs: connecting, authenticating, the host key policy
 * and the life of a session, on its own `pam-ssh` thread. */
#include "ssh_conn.h"
#include "ssh_keys.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>

/* libssh2 internal: reads and handles one packet (transport.h). */
int _libssh2_transport_read(LIBSSH2_SESSION *session);
int _libssh2_transport_send(LIBSSH2_SESSION *session, const unsigned char *data, size_t data_len,
                            const unsigned char *data2, size_t data2_len);

/* russh's preferred host key order (negotiation.rs Preferred::DEFAULT). */
static const char HOSTKEY_ORDER[] = "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,"
                                    "ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256,ssh-rsa";
/* russh's SAFE_KEX_ORDER as far as libssh2 has it, with the extension
 * negotiation (server-sig-algs) and strict key exchange markers. */
static const char KEX_ORDER[] = "curve25519-sha256,curve25519-sha256@libssh.org,"
                                "diffie-hellman-group-exchange-sha256,"
                                "diffie-hellman-group18-sha512,diffie-hellman-group16-sha512,"
                                "diffie-hellman-group14-sha256,ext-info-c,"
                                "kex-strict-c-v00@openssh.com";
static const char CIPHER_ORDER[] = "chacha20-poly1305@openssh.com,aes256-gcm@openssh.com,"
                                   "aes256-ctr,aes192-ctr,aes128-ctr";
static const char MAC_ORDER[] = "hmac-sha2-512-etm@openssh.com,hmac-sha2-256-etm@openssh.com,"
                                "hmac-sha2-512,hmac-sha2-256";

/* ---- options ------------------------------------------------------------- */

char *ssh_normalize_fingerprint(const char *text, size_t n)
{
    /* trim() */
    size_t start = 0, end = n;
    for (size_t at = 0; at < n;) {
        size_t before = at;
        if (!ssh_char_is_whitespace(ssh_utf8_next(text, n, &at)))
            break;
        start = at;
        (void)before;
    }
    while (end > start) {
        /* walk back one code point */
        size_t back = end - 1;
        while (back > start && ((unsigned char)text[back] & 0xC0) == 0x80)
            back--;
        size_t at = back;
        if (!ssh_char_is_whitespace(ssh_utf8_next(text, end, &at)))
            break;
        end = back;
    }
    /* trim_start_matches("SHA256:"), trim_end_matches('=') */
    while (end - start >= 7 && memcmp(text + start, "SHA256:", 7) == 0)
        start += 7;
    while (end > start && text[end - 1] == '=')
        end--;
    return ssh_strndup(text + start, end - start);
}

void ssh_options_clear(ssh_options *o)
{
    free(o->host);
    free(o->username);
    if (o->password) {
        memset(o->password, 0, strlen(o->password));
        free(o->password);
    }
    if (o->private_key) {
        memset(o->private_key, 0, strlen(o->private_key));
        free(o->private_key);
    }
    if (o->passphrase) {
        memset(o->passphrase, 0, strlen(o->passphrase));
        free(o->passphrase);
    }
    free(o->expected);
    memset(o, 0, sizeof(*o));
}

static int optional_copy(const pam_wiremap *data, const char *key, size_t max, char **out,
                         ssh_err *err)
{
    const char *text;
    size_t n;
    if (ssh_input_text(data, key, max, &text, &n, err) < 0)
        return -1;
    *out = text ? ssh_strndup(text, n) : NULL;
    return 0;
}

int ssh_options_parse(const pam_wiremap *data, ssh_options *o, ssh_err *err)
{
    memset(o, 0, sizeof(*o));
    int64_t port, timeout, keepalive;
    const char *text;
    size_t n;
    if (ssh_input_host(data, "host", &o->host, err) < 0)
        goto fail;
    if (ssh_input_integer(data, "port", 22, 1, 65535, &port, err) < 0)
        goto fail;
    o->port = (uint16_t)port;
    if (ssh_input_required(data, "username", 256, &text, &n, err) < 0)
        goto fail;
    for (size_t at = 0; at < n;) {
        if (ssh_char_is_control(ssh_utf8_next(text, n, &at))) {
            snprintf(err->text, sizeof(err->text), "ssh: username is invalid");
            goto fail;
        }
    }
    o->username = ssh_strndup(text, n);
    if (optional_copy(data, "password", SSH_MAX_SECRET, &o->password, err) < 0 ||
        optional_copy(data, "privateKey", SSH_MAX_PRIVATE_KEY, &o->private_key, err) < 0 ||
        optional_copy(data, "passphrase", SSH_MAX_SECRET, &o->passphrase, err) < 0)
        goto fail;
    if (!o->password && !o->private_key) {
        snprintf(err->text, sizeof(err->text), "ssh: password or privateKey required");
        goto fail;
    }
    /* A pin that is not text (bytes, a number, a boolean) fails: read as
       absent, it would let any host key through. Empty text stays absent,
       because the PHP layer omits ''. */
    if (pam_wiremap_has(data, "expectedFingerprint") &&
        !pam_wiremap_text(data, "expectedFingerprint", &text, &n)) {
        snprintf(err->text, sizeof(err->text), "ssh: expectedFingerprint is invalid");
        goto fail;
    }
    if (ssh_input_text(data, "expectedFingerprint", 128, &text, &n, err) < 0)
        goto fail;
    if (text) {
        o->expected = ssh_normalize_fingerprint(text, n);
        bool valid = o->expected && o->expected[0];
        for (const char *c = o->expected; valid && *c; c++)
            if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                  *c == '+' || *c == '/'))
                valid = false;
        if (!valid) {
            snprintf(err->text, sizeof(err->text), "ssh: expectedFingerprint is invalid");
            goto fail;
        }
    }
    /* A protection the caller asked for: a value that is not a boolean fails
       instead of being read as false. */
    if (pam_wiremap_has(data, "requireKnownHostKey") &&
        !pam_wiremap_boolean(data, "requireKnownHostKey", &o->require_known_host_key)) {
        snprintf(err->text, sizeof(err->text), "ssh: requireKnownHostKey must be true or false");
        goto fail;
    }
    if (ssh_input_integer(data, "timeoutMs", 15000, 1000, 120000, &timeout, err) < 0)
        goto fail;
    if (ssh_input_integer(data, "keepaliveSeconds", 30, 0, 3600, &keepalive, err) < 0)
        goto fail;
    o->timeout_ms = timeout;
    o->keepalive_s = keepalive;
    return 0;
fail:
    ssh_options_clear(o);
    return -1;
}

/* ---- the connection object ------------------------------------------------ */

ssh_conn *ssh_conn_retain(ssh_conn *conn)
{
    if (conn)
        atomic_fetch_add(&conn->references, 1);
    return conn;
}

const char *ssh_conn_id(const ssh_conn *conn) { return conn->id; }

atomic_size_t *ssh_conn_counter(ssh_conn *conn, int which) { return &conn->counters[which]; }

void ssh_cmd_free(ssh_cmd *cmd)
{
    if (!cmd)
        return;
    if (cmd->permit)
        ssh_permit_release(cmd->permit);
    if (cmd->reply)
        pam_reply_drop(cmd->reply);
    if (cmd->free_request)
        cmd->free_request(cmd->request);
    free(cmd);
}

void ssh_cmd_refuse(ssh_cmd *cmd, const char *message)
{
    if (cmd->reply) {
        pam_reply_failure(cmd->reply, message);
        cmd->reply = NULL;
    }
    if (cmd->refused)
        cmd->refused(cmd, message);
    ssh_cmd_free(cmd);
}

void ssh_conn_release(ssh_conn *conn)
{
    if (!conn || atomic_fetch_sub(&conn->references, 1) != 1)
        return;
    ssh_cmd *cmd = conn->head;
    while (cmd) {
        ssh_cmd *next = cmd->next;
        ssh_cmd_refuse(cmd, "ssh: session closed");
        cmd = next;
    }
    ssh_wake_close(conn->wake);
    pthread_mutex_destroy(&conn->lock);
    ssh_options_clear(&conn->options);
    if (conn->connect_reply)
        pam_reply_drop(conn->connect_reply);
    ssh_events_release(conn->events);
    ssh_shared_release(conn->shared);
    free(conn->zombies);
    free(conn);
}

void ssh_conn_wake(ssh_conn *conn)
{
    ssh_wake_signal(conn->wake[1]);
}

static void wake_from_events(void *context) { ssh_conn_wake(context); }

bool ssh_conn_post(ssh_conn *conn, ssh_cmd *cmd)
{
    pthread_mutex_lock(&conn->lock);
    if (conn->queue_closed) {
        pthread_mutex_unlock(&conn->lock);
        return false;
    }
    cmd->next = NULL;
    if (conn->tail)
        conn->tail->next = cmd;
    else
        conn->head = cmd;
    conn->tail = cmd;
    pthread_mutex_unlock(&conn->lock);
    ssh_conn_wake(conn);
    return true;
}

void ssh_conn_stop(ssh_conn *conn)
{
    atomic_store(&conn->stop, true);
    ssh_conn_wake(conn);
}

void ssh_conn_drop_permit(ssh_conn *conn)
{
    if (atomic_exchange(&conn->holds_permit, false))
        ssh_permit_release(&conn->shared->active);
}

/* ---- libssh2 helpers ------------------------------------------------------- */

bool ssh_would_block(ssh_conn *conn, int rc)
{
    if (rc != LIBSSH2_ERROR_EAGAIN)
        return false;
    conn->block_directions |= (short)libssh2_session_block_directions(conn->session);
    return true;
}

bool ssh_transport_error(int rc)
{
    switch (rc) {
    case LIBSSH2_ERROR_SOCKET_NONE:
    case LIBSSH2_ERROR_SOCKET_SEND:
    case LIBSSH2_ERROR_SOCKET_RECV:
    case LIBSSH2_ERROR_SOCKET_DISCONNECT:
    case LIBSSH2_ERROR_SOCKET_TIMEOUT:
    case LIBSSH2_ERROR_TIMEOUT:
    case LIBSSH2_ERROR_DECRYPT:
    case LIBSSH2_ERROR_MAC_FAILURE:
    case LIBSSH2_ERROR_PROTO:
    case LIBSSH2_ERROR_KEX_FAILURE:
    case LIBSSH2_ERROR_BAD_SOCKET:
        return true;
    default:
        return false;
    }
}

void ssh_conn_note_transport_error(ssh_conn *conn, int rc)
{
    if (ssh_transport_error(rc))
        conn->transport_failed = true;
}

/* session.rs channel_error, from the reason libssh2 put in its last error. */
void ssh_channel_error(void *session, ssh_err *err)
{
    char *message = NULL;
    int length = 0;
    int code = libssh2_session_last_error(session, &message, &length, 0);
    if (code == LIBSSH2_ERROR_CHANNEL_FAILURE && message &&
        strncmp(message, "Channel open failure", 20) == 0) {
        const char *reason = "Unknown";
        if (strstr(message, "(administratively prohibited)"))
            reason = "AdministrativelyProhibited";
        else if (strstr(message, "(connect failed)"))
            reason = "ConnectFailed";
        else if (strstr(message, "(unknown channel type)"))
            reason = "UnknownChannelType";
        else if (strstr(message, "(resource shortage)"))
            reason = "ResourceShortage";
        snprintf(err->text, sizeof(err->text), "ssh: channel refused (%s)", reason);
        return;
    }
    snprintf(err->text, sizeof(err->text), "ssh: channel unavailable");
}

/* ---- tasks and opens ------------------------------------------------------- */

void ssh_conn_add_task(ssh_conn *conn, ssh_task *task)
{
    task->next = conn->tasks;
    conn->tasks = task;
}

void ssh_conn_free_channel(ssh_conn *conn, LIBSSH2_CHANNEL *channel)
{
    if (!channel)
        return;
    int rc = libssh2_channel_free(channel);
    if (!ssh_would_block(conn, rc))
        return;
    if (conn->zombie_count == conn->zombie_capacity) {
        size_t capacity = conn->zombie_capacity ? conn->zombie_capacity * 2 : 8;
        LIBSSH2_CHANNEL **grown = realloc(conn->zombies, capacity * sizeof(*grown));
        if (!grown)
            return; /* freed with the session */
        conn->zombies = grown;
        conn->zombie_capacity = capacity;
    }
    conn->zombies[conn->zombie_count++] = channel;
}

static bool step_zombies(ssh_conn *conn)
{
    bool progressed = false;
    for (size_t i = 0; i < conn->zombie_count;) {
        int rc = libssh2_channel_free(conn->zombies[i]);
        if (ssh_would_block(conn, rc)) {
            i++;
            continue;
        }
        conn->zombies[i] = conn->zombies[--conn->zombie_count];
        progressed = true;
    }
    return progressed;
}

ssh_open *ssh_open_request(ssh_conn *conn, ssh_open_kind kind, const char *host, int port,
                           const char *source_host, int source_port)
{
    ssh_open *open = calloc(1, sizeof(*open));
    if (!open)
        return NULL;
    open->kind = kind;
    open->port = port;
    open->source_port = source_port;
    if (host && !(open->host = strdup(host))) {
        free(open);
        return NULL;
    }
    if (source_host && !(open->source_host = strdup(source_host))) {
        free(open->host);
        free(open);
        return NULL;
    }
    if (conn->opens_tail)
        conn->opens_tail->next = open;
    else
        conn->opens = open;
    conn->opens_tail = open;
    return open;
}

static void open_free(ssh_conn *conn, ssh_open *open)
{
    if (open->channel)
        ssh_conn_free_channel(conn, open->channel);
    if (open->sftp)
        ssh_sftp_adopt(conn, open->sftp);
    free(open->host);
    free(open->source_host);
    free(open);
}

void ssh_open_finish(ssh_conn *conn, ssh_open *open)
{
    if (!open)
        return;
    if (open->done)
        open_free(conn, open);
    else
        open->orphan = true;
}

/* Runs the head of the open queue. */
static bool step_opens(ssh_conn *conn)
{
    bool progressed = false;
    while (conn->opens) {
        ssh_open *open = conn->opens;
        if (open->kind == SSH_OPEN_SFTP) {
            /* (an asker that times out leaves it running to the end) */
            open->sftp = libssh2_sftp_init(conn->session);
            if (!open->sftp) {
                int rc = libssh2_session_last_errno(conn->session);
                if (ssh_would_block(conn, rc)) {
                    /* Rust times the subsystem start and the version exchange,
                     * not the channel open (session.rs Connection::sftp) */
                    if (!open->deadline && libssh2_sftp_init_channel_open(conn->session))
                        open->deadline = ssh_now_ms() + SSH_SFTP_INIT_TIMEOUT_MS;
                    return progressed;
                }
                char *message = NULL;
                libssh2_session_last_error(conn->session, &message, NULL, 0);
                if (message && strncmp(message, "Channel open failure", 20) == 0)
                    ssh_channel_error(conn->session, &open->err);
                else if (message && strcmp(message, "Unable to startup channel") == 0)
                    snprintf(open->err.text, sizeof(open->err.text), "ssh: channel unavailable");
                else
                    snprintf(open->err.text, sizeof(open->err.text),
                             "sftp: subsystem unavailable");
                ssh_conn_note_transport_error(conn, rc);
            }
        } else {
            LIBSSH2_CHANNEL *channel;
            if (open->kind == SSH_OPEN_SESSION)
                channel = libssh2_channel_open_session(conn->session);
            else
                channel = libssh2_channel_direct_tcpip_ex(conn->session, open->host, open->port,
                                                          open->source_host, open->source_port);
            if (!channel) {
                int rc = libssh2_session_last_errno(conn->session);
                if (ssh_would_block(conn, rc))
                    return progressed;
                ssh_channel_error(conn->session, &open->err);
                ssh_conn_note_transport_error(conn, rc);
            }
            open->channel = channel;
        }
        open->done = true;
        progressed = true;
        conn->opens = open->next;
        if (!conn->opens)
            conn->opens_tail = NULL;
        open->next = NULL;
        if (open->orphan)
            open_free(conn, open);
    }
    return progressed;
}

/* ---- sockets --------------------------------------------------------------- */

static ssize_t receive(libssh2_socket_t sock, void *buffer, size_t length, int flags,
                       void **abstract)
{
    (void)flags;
    ssh_conn *conn = *abstract;
    ptrdiff_t rc = ssh_socket_recv(sock, buffer, length);
    if (rc < 0) {
        int error = ssh_net_error();
        if (ssh_net_would_block(error) || error == ENOENT)
            return -EAGAIN;
        return -error;
    }
    if (rc > 0)
        conn->received_data = true;
    return rc;
}

static void disconnected(LIBSSH2_SESSION *session, int reason, const char *message,
                         int message_length, const char *language, int language_length,
                         void **abstract)
{
    (void)session;
    (void)reason;
    (void)message;
    (void)message_length;
    (void)language;
    (void)language_length;
    ssh_conn *conn = *abstract;
    conn->received_disconnect = true;
}

static int remaining(int64_t deadline)
{
    int64_t left = deadline - ssh_now_ms();
    if (left < 0)
        return 0;
    return left > 1000000 ? 1000000 : (int)left;
}

/* Name resolution on a helper thread, so that it counts against timeoutMs
 * like tokio's lookup inside the Rust connect timeout. On timeout the caller
 * leaves; the helper finishes getaddrinfo alone and the last of the two frees
 * the job (as tokio's blocking thread outlives the timed-out future). */
typedef struct resolve_job {
    pthread_mutex_t lock;
    pthread_cond_t done_cond;
    int refs;
    bool done;
    int rc;
    struct addrinfo *list;
    char *host;
    char port[8];
} resolve_job;

static void resolve_release(resolve_job *job)
{
    pthread_mutex_lock(&job->lock);
    bool last = --job->refs == 0;
    pthread_mutex_unlock(&job->lock);
    if (!last)
        return;
    if (job->list)
        freeaddrinfo(job->list);
    free(job->host);
    pthread_cond_destroy(&job->done_cond);
    pthread_mutex_destroy(&job->lock);
    free(job);
}

static void resolve_run(resolve_job *job)
{
    struct addrinfo hints = {0}, *list = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    int rc = getaddrinfo(job->host, job->port, &hints, &list);
    pthread_mutex_lock(&job->lock);
    job->rc = rc;
    job->list = rc == 0 ? list : NULL;
    job->done = true;
    pthread_cond_broadcast(&job->done_cond);
    pthread_mutex_unlock(&job->lock);
    if (rc != 0 && list)
        freeaddrinfo(list);
}

static void *resolve_thread(void *argument)
{
    resolve_job *job = argument;
    /* its own Winsock reference: it may outlive the module */
    bool net = ssh_net_start();
    resolve_run(job);
    if (net)
        ssh_net_stop();
    resolve_release(job);
    return NULL;
}

/* 0 with *out set, -1 not found, -2 the deadline passed. */
static int resolve(const char *host, unsigned port, int64_t deadline, struct addrinfo **out)
{
    resolve_job *job = calloc(1, sizeof(*job));
    if (!job)
        return -1;
    job->host = strdup(host);
    if (!job->host) {
        free(job);
        return -1;
    }
    snprintf(job->port, sizeof(job->port), "%u", port);
    pthread_mutex_init(&job->lock, NULL);
    pthread_cond_init(&job->done_cond, NULL);
    job->refs = 2;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_t thread;
    if (pthread_create(&thread, &attr, resolve_thread, job) != 0) {
        job->refs = 1;
        resolve_run(job);
    }
    pthread_attr_destroy(&attr);
    pthread_mutex_lock(&job->lock);
    while (!job->done) {
        int left = remaining(deadline);
        if (left == 0)
            break;
        /* relative waits against the monotonic deadline: portable to the
         * platforms without pthread_condattr_setclock */
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        int64_t step = left > 100 ? 100 : left;
        until.tv_nsec += (long)(step % 1000) * 1000000L;
        until.tv_sec += (time_t)(step / 1000) + until.tv_nsec / 1000000000L;
        until.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&job->done_cond, &job->lock, &until);
    }
    int result;
    if (!job->done) {
        result = -2;
    } else if (job->rc != 0 || !job->list) {
        result = -1;
    } else {
        *out = job->list;
        job->list = NULL;
        result = 0;
    }
    pthread_mutex_unlock(&job->lock);
    resolve_release(job);
    return result;
}

/* tokio's TcpStream::connect: every resolved address in turn; the last error
 * decides the message. */
/* 0 with conn->sock set, or -1 with err set. */
static int tcp_connect(ssh_conn *conn, int64_t deadline, ssh_err *err)
{
    struct addrinfo *list = NULL;
    int resolved = resolve(conn->options.host, (unsigned)conn->options.port, deadline, &list);
    if (resolved < 0) {
        if (resolved == -2 || ssh_now_ms() >= deadline)
            snprintf(err->text, sizeof(err->text), "timeout");
        else
            snprintf(err->text, sizeof(err->text), "connect-failed: host not found");
        return -1;
    }
    int last = 0;
    for (struct addrinfo *a = list; a; a = a->ai_next) {
        ssh_socket sock = ssh_socket_open(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (sock == SSH_NO_SOCKET) {
            last = ssh_net_error();
            continue;
        }
        int error = 0;
        if (connect(sock, a->ai_addr, (socklen_t)a->ai_addrlen) != 0) {
            error = ssh_net_error();
            /* EAGAIN: Winsock's WSAEWOULDBLOCK for a connect under way */
            while (error == EINPROGRESS || error == EAGAIN || error == EINTR) {
                int left = remaining(deadline);
                if (left == 0 || ssh_connect_wait(sock, left, &error) < 0) {
                    ssh_socket_close(sock);
                    freeaddrinfo(list);
                    snprintf(err->text, sizeof(err->text), "timeout");
                    return -1;
                }
            }
        }
        if (error == 0) {
            freeaddrinfo(list);
            int one = 1;
            setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const void *)&one, sizeof(one));
            conn->sock = sock;
            return 0;
        }
        last = error;
        ssh_socket_close(sock);
    }
    freeaddrinfo(list);
    if (last == ECONNREFUSED)
        snprintf(err->text, sizeof(err->text), "connect-failed: refused");
    else if (last == ETIMEDOUT)
        snprintf(err->text, sizeof(err->text), "connect-failed: timeout");
    else
        snprintf(err->text, sizeof(err->text), "connect-failed: unreachable");
    return -1;
}

/* Waits for the socket in the directions libssh2 asked, until the deadline.
 * false at the deadline. */
static bool wait_socket(ssh_conn *conn, int64_t deadline)
{
    int directions = libssh2_session_block_directions(conn->session);
    struct pollfd p = {conn->sock, 0, 0};
    if (directions & LIBSSH2_SESSION_BLOCK_INBOUND)
        p.events |= POLLIN;
    if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND)
        p.events |= POLLOUT;
    if (!p.events)
        p.events = POLLIN;
    for (;;) {
        int left = remaining(deadline);
        if (left == 0)
            return false;
        int ready = ssh_poll(&p, 1, left);
        if (ready < 0 && ssh_net_error() == EINTR)
            continue;
        return true;
    }
}

/* ---- authentication -------------------------------------------------------- */

static int sign_with_key(LIBSSH2_SESSION *session, unsigned char **sig, size_t *sig_len,
                         const unsigned char *data, size_t data_len, void **abstract)
{
    (void)session;
    const ssh_key *key = *abstract;
    /* data: string session id, byte 50, string user, string service,
     * string "publickey", bool, string algorithm, string key */
    size_t at = 0;
    const uint8_t *algorithm = NULL;
    size_t algorithm_length = 0;
    for (int field = 0; field < 7; field++) {
        if (field == 1 || field == 5) {
            if (at + 1 > data_len)
                return -1;
            at += 1;
            continue;
        }
        if (at + 4 > data_len)
            return -1;
        size_t n = ((size_t)data[at] << 24) | ((size_t)data[at + 1] << 16) |
                   ((size_t)data[at + 2] << 8) | data[at + 3];
        at += 4;
        if (n > data_len - at)
            return -1;
        if (field == 6) {
            algorithm = data + at;
            algorithm_length = n;
        }
        at += n;
    }
    uint8_t *signature = NULL;
    size_t length = 0;
    if (ssh_key_sign(key, (const char *)algorithm, algorithm_length, data, data_len, &signature,
                     &length) < 0)
        return -1;
    *sig = signature;
    *sig_len = length;
    return 0;
}

static void keyboard_interactive(const char *name, int name_len, const char *instruction,
                                 int instruction_len, int num_prompts,
                                 const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
                                 LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses, void **abstract)
{
    (void)name;
    (void)name_len;
    (void)instruction;
    (void)instruction_len;
    ssh_conn *conn = *abstract;
    /* russh answers at most 4 info requests (session.rs authenticate); a
     * fifth one fails the authentication, see authenticate(). */
    conn->kbdint_rounds++;
    const char *password = conn->options.password ? conn->options.password : "";
    for (int i = 0; i < num_prompts; i++) {
        const char *answer = prompts[i].echo ? "" : password;
        responses[i].text = strdup(answer);
        responses[i].length = responses[i].text ? (unsigned int)strlen(answer) : 0;
    }
}

/* 0 authenticated, -1 with err set (deadline: "timeout"). */
static int authenticate(ssh_conn *conn, int64_t deadline, ssh_err *err)
{
    ssh_options *o = &conn->options;
    const char *user = o->username;
    unsigned int user_length = (unsigned int)strlen(user);
    int rc;
    if (o->private_key) {
        const char *error = NULL;
        ssh_key *key = ssh_key_decode(o->private_key, strlen(o->private_key), o->passphrase,
                                      o->passphrase ? strlen(o->passphrase) : 0, &error);
        if (!key) {
            snprintf(err->text, sizeof(err->text), "%s", error);
            return -1;
        }
        size_t blob_length;
        const uint8_t *blob = ssh_key_public_blob(key, &blob_length);
        void *abstract = key;
        while ((rc = libssh2_userauth_publickey(conn->session, user, blob, blob_length,
                                                sign_with_key, &abstract)) ==
               LIBSSH2_ERROR_EAGAIN) {
            if (!wait_socket(conn, deadline)) {
                ssh_key_free(key);
                snprintf(err->text, sizeof(err->text), "timeout");
                return -1;
            }
        }
        ssh_key_free(key);
        if (rc == 0)
            return 0;
        if (rc != LIBSSH2_ERROR_AUTHENTICATION_FAILED && rc != LIBSSH2_ERROR_PUBLICKEY_UNVERIFIED) {
            snprintf(err->text, sizeof(err->text), "auth-failed");
            return -1;
        }
    }
    if (o->password) {
        unsigned int length = (unsigned int)strlen(o->password);
        while ((rc = libssh2_userauth_password_ex(conn->session, user, user_length, o->password,
                                                  length, NULL)) == LIBSSH2_ERROR_EAGAIN) {
            if (!wait_socket(conn, deadline)) {
                snprintf(err->text, sizeof(err->text), "timeout");
                return -1;
            }
        }
        if (rc == 0)
            return 0;
        if (rc != LIBSSH2_ERROR_AUTHENTICATION_FAILED && rc != LIBSSH2_ERROR_PASSWORD_EXPIRED) {
            snprintf(err->text, sizeof(err->text), "auth-failed");
            return -1;
        }
        /* Servers that only take passwords through keyboard-interactive. */
        conn->kbdint_rounds = 0;
        while ((rc = libssh2_userauth_keyboard_interactive_ex(conn->session, user, user_length,
                                                              keyboard_interactive)) ==
               LIBSSH2_ERROR_EAGAIN) {
            if (conn->kbdint_rounds > SSH_KBDINT_ROUNDS)
                break;
            if (!wait_socket(conn, deadline)) {
                snprintf(err->text, sizeof(err->text), "timeout");
                return -1;
            }
        }
        if (rc == 0 && conn->kbdint_rounds <= SSH_KBDINT_ROUNDS)
            return 0;
    }
    snprintf(err->text, sizeof(err->text), "auth-failed");
    return -1;
}

/* ---- establishing ------------------------------------------------------------ */

typedef struct host_key {
    char fingerprint[64];
    char algorithm[64];
    bool seen;
} host_key;

static void fingerprint_of(const uint8_t *blob, size_t length, host_key *seen)
{
    uint8_t digest[32];
    mbedtls_sha256(blob, length, digest, 0);
    size_t written = 0;
    unsigned char text[64];
    mbedtls_base64_encode(text, sizeof(text), &written, digest, sizeof(digest));
    while (written > 0 && text[written - 1] == '=')
        written--;
    memcpy(seen->fingerprint, text, written);
    seen->fingerprint[written] = 0;
    /* the algorithm is the key's own type, the first string of the blob */
    seen->algorithm[0] = 0;
    if (length >= 4) {
        size_t n = ((size_t)blob[0] << 24) | ((size_t)blob[1] << 16) | ((size_t)blob[2] << 8) |
                   blob[3];
        if (n <= length - 4 && n < sizeof(seen->algorithm)) {
            memcpy(seen->algorithm, blob + 4, n);
            seen->algorithm[n] = 0;
        }
    }
    seen->seen = true;
}

static bool no_common_algorithm(LIBSSH2_SESSION *session)
{
    static const int kinds[] = {LIBSSH2_METHOD_KEX,     LIBSSH2_METHOD_HOSTKEY,
                                LIBSSH2_METHOD_CRYPT_CS, LIBSSH2_METHOD_CRYPT_SC,
                                LIBSSH2_METHOD_MAC_CS,   LIBSSH2_METHOD_MAC_SC};
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (!libssh2_session_methods(session, kinds[i]))
            return true;
    return false;
}

static pthread_once_t libssh2_once = PTHREAD_ONCE_INIT;
static int libssh2_ready = -1;
static bool mbedtls_unlocked;

/* Every session runs on a thread of its own and libssh2 draws its random
 * numbers from one Mbed TLS generator, which is locked only when the library
 * was built with MBEDTLS_THREADING_C (mbedtls-config/). A library built
 * without it (a stale object in an incremental build, a build that lost the
 * user config) is refused instead of shared between threads. */
static void libssh2_start(void)
{
    if (mbedtls_version_check_feature("MBEDTLS_THREADING_C") != 0) {
        mbedtls_unlocked = true;
        return;
    }
    libssh2_ready = libssh2_init(0);
}

static int establish(ssh_conn *conn, host_key *seen, ssh_err *err)
{
    int64_t deadline = ssh_now_ms() + conn->options.timeout_ms;
    pthread_once(&libssh2_once, libssh2_start);
    if (mbedtls_unlocked) {
        snprintf(err->text, sizeof(err->text),
                 "handshake-failed: Mbed TLS built without MBEDTLS_THREADING_C");
        return -1;
    }
    if (libssh2_ready != 0) {
        snprintf(err->text, sizeof(err->text), "handshake-failed");
        return -1;
    }
    if (tcp_connect(conn, deadline, err) < 0)
        return -1;
    conn->session = libssh2_session_init_ex(NULL, NULL, NULL, conn);
    if (!conn->session) {
        snprintf(err->text, sizeof(err->text), "handshake-failed");
        return -1;
    }
    libssh2_session_set_blocking(conn->session, 0);
    libssh2_session_callback_set2(conn->session, LIBSSH2_CALLBACK_RECV,
                                  (libssh2_cb_generic *)receive);
    libssh2_session_callback_set2(conn->session, LIBSSH2_CALLBACK_DISCONNECT,
                                  (libssh2_cb_generic *)disconnected);
    libssh2_session_method_pref(conn->session, LIBSSH2_METHOD_HOSTKEY, HOSTKEY_ORDER);
    libssh2_session_method_pref(conn->session, LIBSSH2_METHOD_KEX, KEX_ORDER);
    libssh2_session_method_pref(conn->session, LIBSSH2_METHOD_CRYPT_CS, CIPHER_ORDER);
    libssh2_session_method_pref(conn->session, LIBSSH2_METHOD_CRYPT_SC, CIPHER_ORDER);
    libssh2_session_method_pref(conn->session, LIBSSH2_METHOD_MAC_CS, MAC_ORDER);
    libssh2_session_method_pref(conn->session, LIBSSH2_METHOD_MAC_SC, MAC_ORDER);
    int rc;
    while ((rc = libssh2_session_handshake(conn->session, conn->sock)) == LIBSSH2_ERROR_EAGAIN) {
        if (!wait_socket(conn, deadline)) {
            snprintf(err->text, sizeof(err->text), "timeout");
            return -1;
        }
    }
    size_t blob_length = 0;
    int type = 0;
    const char *blob = libssh2_session_hostkey(conn->session, &blob_length, &type);
    if (blob && blob_length)
        fingerprint_of((const uint8_t *)blob, blob_length, seen);
    if (rc != 0) {
        if (rc == LIBSSH2_ERROR_KEX_FAILURE && no_common_algorithm(conn->session))
            snprintf(err->text, sizeof(err->text), "handshake-failed: no common algorithm");
        else
            snprintf(err->text, sizeof(err->text), "handshake-failed");
        return -1;
    }
    if (conn->options.expected && strcmp(conn->options.expected, seen->fingerprint) != 0) {
        snprintf(err->text, sizeof(err->text), "host-key-rejected");
        return -1;
    }
    /* requireKnownHostKey without an expected key: the application has not
       confirmed this server yet, so no authentication request follows the
       key exchange (the handshake already asked for the ssh-userauth service,
       which carries no user name or credential). It gets the key to show. */
    if (conn->options.require_known_host_key && !conn->options.expected) {
        if (seen->seen)
            snprintf(err->text, sizeof(err->text), "host-key-unknown:%s", seen->fingerprint);
        else
            snprintf(err->text, sizeof(err->text), "handshake-failed");
        return -1;
    }
    if (authenticate(conn, deadline, err) < 0)
        return -1;
    if (ssh_now_ms() > deadline) {
        snprintf(err->text, sizeof(err->text), "timeout");
        return -1;
    }
    return 0;
}

/* ---- the session loop -------------------------------------------------------- */

static void take_commands(ssh_conn *conn)
{
    pthread_mutex_lock(&conn->lock);
    ssh_cmd *cmd = conn->head;
    conn->head = conn->tail = NULL;
    pthread_mutex_unlock(&conn->lock);
    while (cmd) {
        ssh_cmd *next = cmd->next;
        cmd->next = NULL;
        switch (cmd->kind) {
        case SSH_CMD_EXEC: ssh_exec_start(conn, cmd); break;
        case SSH_CMD_SHELL_OPEN: ssh_shell_start(conn, cmd); break;
        case SSH_CMD_FORWARD_OPEN: ssh_forward_start(conn, cmd); break;
        case SSH_CMD_SFTP: ssh_sftp_start(conn, cmd); break;
        case SSH_CMD_TRANSFER: ssh_transfer_start(conn, cmd); break;
        default: ssh_cmd_refuse(cmd, "ssh: unknown method"); break;
        }
        cmd = next;
    }
}

static bool step_tasks(ssh_conn *conn, int64_t now)
{
    bool progressed = false;
    ssh_task **link = &conn->tasks;
    while (*link) {
        ssh_task *task = *link;
        if (!task->done && task->ops->step(conn, task, now))
            progressed = true;
        if (task->done) {
            *link = task->next;
            ssh_sftp_forget_task(conn, task);
            task->ops->destroy(conn, task);
            progressed = true;
        } else {
            link = &task->next;
        }
    }
    return progressed;
}

/* Reads what the server sent while no task asked for it (keepalive replies,
 * window adjustments, the end of the session). */
static bool pump_transport(ssh_conn *conn)
{
    bool progressed = false;
    for (int i = 0; i < 256; i++) {
        int rc = _libssh2_transport_read(conn->session);
        if (ssh_would_block(conn, rc))
            break;
        if (rc < 0) {
            conn->transport_failed = true;
            break;
        }
        progressed = true;
    }
    return progressed;
}

static void drain_wake(ssh_conn *conn)
{
    ssh_wake_drain(conn->wake[0]);
}

typedef struct poll_set {
    struct pollfd *fds;
    size_t count, capacity;
} poll_set;

/* russh's keepalive (client::Config keepalive_interval, keepalive_max: 3):
 * the timer restarts whenever data arrives or it fires; each firing without
 * data in between counts, the fourth one ends the session, the others send
 * keepalive@openssh.com with want-reply. Sent through the transport directly:
 * libssh2_keepalive_send rounds to whole seconds and passes a stack buffer, so
 * a keepalive it left half-sent could never be resumed. Ours lives in static
 * storage and is retried until it is out. */
static const unsigned char KEEPALIVE_PACKET[] =
    "\x50\x00\x00\x00\x15keepalive@openssh.com\x01";

static void keepalive_flush(ssh_conn *conn)
{
    if (!conn->keepalive_pending)
        return;
    int rc = _libssh2_transport_send(conn->session, KEEPALIVE_PACKET,
                                     sizeof(KEEPALIVE_PACKET) - 1, NULL, 0);
    if (rc == 0) {
        conn->keepalive_pending = false;
    } else if (!ssh_would_block(conn, rc)) {
        conn->keepalive_pending = false;
        if (ssh_transport_error(rc))
            conn->transport_failed = true;
    }
}

static bool keepalive(ssh_conn *conn, int64_t now)
{
    if (conn->options.keepalive_s <= 0)
        return true;
    int64_t interval = conn->options.keepalive_s * 1000;
    if (conn->received_data) {
        conn->received_data = false;
        conn->keepalive_timeouts = 0;
        conn->keepalive_at = now + interval;
    }
    if (now >= conn->keepalive_at) {
        conn->keepalive_timeouts++;
        if (conn->keepalive_timeouts > 3)
            return false;
        conn->keepalive_pending = true;
        conn->keepalive_at = now + interval;
    }
    keepalive_flush(conn);
    return true;
}

static ssh_outcome supervise(ssh_conn *conn, const char **message)
{
    poll_set set = {0};
    conn->keepalive_at = ssh_now_ms() + conn->options.keepalive_s * 1000;
    ssh_outcome outcome = SSH_OUTCOME_NONE;
    for (;;) {
        conn->block_directions = 0;
        if (atomic_load(&conn->stop)) {
            outcome = SSH_OUTCOME_NONE;
            break;
        }
        take_commands(conn);
        int64_t now = ssh_now_ms();
        for (int round = 0; round < 64; round++) {
            bool progressed = step_opens(conn);
            progressed |= step_tasks(conn, now);
            progressed |= step_zombies(conn);
            progressed |= ssh_sftp_collect(conn);
            progressed |= pump_transport(conn);
            if (!progressed || conn->transport_failed)
                break;
            now = ssh_now_ms();
        }
        if (conn->transport_failed || conn->received_disconnect) {
            if (conn->received_disconnect) {
                outcome = SSH_OUTCOME_CLOSED;
            } else {
                outcome = SSH_OUTCOME_FAILED;
                *message = "connection-lost";
            }
            break;
        }
        if (ssh_events_overflowed(conn->events)) {
            outcome = SSH_OUTCOME_FAILED;
            *message = "ssh event queue exceeded its limit";
            break;
        }
        now = ssh_now_ms();
        if (!keepalive(conn, now)) {
            outcome = SSH_OUTCOME_FAILED;
            *message = "connection-lost";
            break;
        }
        /* sleep until the socket, a command, a task's descriptor or a deadline */
        set.count = 0;
        if (set.capacity < 2) {
            struct pollfd *grown = realloc(set.fds, 16 * sizeof(struct pollfd));
            if (grown) {
                set.fds = grown;
                set.capacity = 16;
            }
        }
        if (!set.fds) {
            outcome = SSH_OUTCOME_FAILED;
            *message = "connection-lost";
            break;
        }
        short events = POLLIN;
        if (conn->block_directions & LIBSSH2_SESSION_BLOCK_OUTBOUND)
            events |= POLLOUT;
        set.fds[set.count++] = (struct pollfd){conn->sock, events, 0};
        set.fds[set.count++] = (struct pollfd){conn->wake[0], POLLIN, 0};
        int64_t wake_at = conn->options.keepalive_s > 0 ? conn->keepalive_at : 0;
        for (ssh_task *task = conn->tasks; task; task = task->next) {
            if (task->ops->poll)
                task->ops->poll(conn, task, &set.fds, &set.count, &set.capacity);
            if (task->deadline && (!wake_at || task->deadline < wake_at))
                wake_at = task->deadline;
        }
        for (ssh_open *open = conn->opens; open; open = open->next)
            if (open->deadline && (!wake_at || open->deadline < wake_at))
                wake_at = open->deadline;
        int timeout = -1;
        if (wake_at) {
            int64_t left = wake_at - ssh_now_ms();
            timeout = left <= 0 ? 0 : (left > 3600000 ? 3600000 : (int)left);
        }
        int ready = ssh_poll(set.fds, set.count, timeout);
        if (ready > 0 && (set.fds[1].revents & POLLIN))
            drain_wake(conn);
    }
    free(set.fds);
    return outcome;
}

static void end_everything(ssh_conn *conn)
{
    /* Shared::ended: shells close, transfers stop, forwards stop. */
    int64_t now = ssh_now_ms();
    for (ssh_task *task = conn->tasks; task; task = task->next)
        if (!task->done && !task->ending) {
            task->ending = true;
            task->ops->end(conn, task, "ssh: session closed");
        }
    /* let them finish what does not need the server any more */
    for (int round = 0; round < 8 && conn->tasks; round++)
        step_tasks(conn, now);
    while (conn->tasks) {
        ssh_task *task = conn->tasks;
        conn->tasks = task->next;
        ssh_sftp_forget_task(conn, task);
        task->ops->destroy(conn, task);
    }
    while (conn->opens) {
        ssh_open *open = conn->opens;
        conn->opens = open->next;
        if (open->orphan)
            open_free(conn, open);
        else {
            open->done = true;
            open->next = NULL;
        }
    }
    conn->opens_tail = NULL;
}

static void close_queue(ssh_conn *conn)
{
    pthread_mutex_lock(&conn->lock);
    conn->queue_closed = true;
    ssh_cmd *cmd = conn->head;
    conn->head = conn->tail = NULL;
    pthread_mutex_unlock(&conn->lock);
    while (cmd) {
        ssh_cmd *next = cmd->next;
        ssh_cmd_refuse(cmd, "ssh: session closed");
        cmd = next;
    }
}

static void free_session(ssh_conn *conn)
{
    if (conn->session) {
        if (conn->sock != SSH_NO_SOCKET)
            shutdown(conn->sock, SHUT_RDWR);
        ssh_sftp_teardown(conn);
        for (int i = 0; i < 1000; i++)
            if (libssh2_session_free(conn->session) != LIBSSH2_ERROR_EAGAIN)
                break;
        conn->session = NULL;
    }
    if (conn->sock != SSH_NO_SOCKET) {
        ssh_socket_close(conn->sock);
        conn->sock = SSH_NO_SOCKET;
    }
    conn->zombie_count = 0;
}

static void *session_thread(void *argument)
{
    ssh_conn *conn = argument;
    ssh_shared *shared = conn->shared;
#if defined(__linux__)
    pthread_setname_np(pthread_self(), "pam-ssh");
#elif defined(__APPLE__)
    pthread_setname_np("pam-ssh");
#endif
    host_key seen = {0};
    ssh_err err = {{0}};
    pam_reply *reply = conn->connect_reply;
    conn->connect_reply = NULL;
    if (establish(conn, &seen, &err) < 0) {
        if (conn->options.expected && seen.seen && strcmp(conn->options.expected, seen.fingerprint) != 0)
            snprintf(err.text, sizeof(err.text), "host-key-mismatch:%s", seen.fingerprint);
        pam_reply_failure(reply, err.text);
        close_queue(conn);
        free_session(conn);
        ssh_conn_drop_permit(conn);
        ssh_events_set_waker(conn->events, NULL, NULL);
        atomic_fetch_sub(&shared->threads, 1);
        ssh_conn_release(conn);
        return NULL;
    }
    pam_uuid(conn->id);
    pthread_mutex_lock(&shared->lock);
    bool inserted = false;
    if (shared->slot_count == shared->slot_capacity) {
        size_t capacity = shared->slot_capacity ? shared->slot_capacity * 2 : 8;
        ssh_slot *grown = realloc(shared->slots, capacity * sizeof(ssh_slot));
        if (grown) {
            shared->slots = grown;
            shared->slot_capacity = capacity;
        }
    }
    if (shared->slot_count < shared->slot_capacity) {
        ssh_slot *slot = &shared->slots[shared->slot_count++];
        memcpy(slot->id, conn->id, SSH_ID_SIZE);
        ssh_events_retain(conn->events);
        slot->events = conn->events;
        slot->live = ssh_conn_retain(conn);
        slot->order = shared->next_order++;
        inserted = true;
    }
    pthread_mutex_unlock(&shared->lock);
    const char *message = NULL;
    ssh_outcome outcome;
    if (!inserted) {
        pam_reply_failure(reply, "ssh: out of memory");
        reply = NULL;
        outcome = SSH_OUTCOME_NONE;
    } else {
        pam_wiremap *result = pam_wiremap_new();
        if (result && pam_wiremap_insert_text(result, "id", conn->id, strlen(conn->id)) &&
            pam_wiremap_insert_text(result, "fingerprint", seen.fingerprint,
                                    strlen(seen.fingerprint)) &&
            pam_wiremap_insert_text(result, "algorithm", seen.algorithm, strlen(seen.algorithm)))
            pam_reply_map(reply, result);
        else
            pam_reply_failure(reply, "ssh: out of memory");
        pam_wiremap_free(result);
        outcome = supervise(conn, &message);
    }
    /* connection.stop(); shared.ended(id) */
    atomic_store(&conn->stop, true);
    close_queue(conn);
    end_everything(conn);
    if (outcome != SSH_OUTCOME_CLOSED && !conn->transport_failed) {
        /* goodbye, for at most two seconds */
        int64_t deadline = ssh_now_ms() + 2000;
        int rc;
        while ((rc = libssh2_session_disconnect_ex(conn->session, SSH_DISCONNECT_BY_APPLICATION,
                                                   "", "en")) == LIBSSH2_ERROR_EAGAIN)
            if (!wait_socket(conn, deadline))
                break;
    }
    ssh_shared_ended(shared, conn->id);
    if (outcome == SSH_OUTCOME_FAILED)
        ssh_events_offer(conn->events, ssh_event_message(SSH_SESSION_FAILED, NULL, message));
    else
        ssh_events_offer(conn->events, ssh_event_new(SSH_SESSION_CLOSED, NULL));
    pthread_mutex_lock(&shared->lock);
    ssh_slot *slot = ssh_shared_slot(shared, conn->id);
    if (slot && !slot->live && ssh_events_finished(slot->events)) {
        ssh_events_release(slot->events);
        *slot = shared->slots[--shared->slot_count];
    }
    pthread_mutex_unlock(&shared->lock);
    free_session(conn);
    ssh_events_set_waker(conn->events, NULL, NULL);
    ssh_conn_drop_permit(conn);
    atomic_fetch_sub(&shared->threads, 1);
    ssh_conn_release(conn);
    return NULL;
}

void ssh_session_connect(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    ssh_options options;
    ssh_err err = {{0}};
    if (ssh_options_parse(data, &options, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    if (!ssh_permit_acquire(&shared->active, SSH_MAX_SESSIONS)) {
        ssh_options_clear(&options);
        pam_reply_failure(reply, "ssh: session limit reached");
        return;
    }
    if (atomic_load(&shared->threads) >= SSH_MAX_THREADS) {
        /* as many sessions closing as open: the app reconnects faster than
         * servers take goodbyes */
        ssh_permit_release(&shared->active);
        ssh_options_clear(&options);
        pam_reply_failure(reply, "ssh: session limit reached");
        return;
    }
    ssh_conn *conn = calloc(1, sizeof(*conn));
    ssh_events *events = ssh_events_new();
    if (!conn || !events || !ssh_wake_open(conn->wake)) {
        free(conn);
        ssh_events_release(events);
        ssh_options_clear(&options);
        ssh_permit_release(&shared->active);
        pam_reply_failure(reply, "ssh: runtime unavailable");
        return;
    }
    atomic_init(&conn->references, 1);
    atomic_init(&conn->holds_permit, true);
    pthread_mutex_init(&conn->lock, NULL);
    conn->sock = SSH_NO_SOCKET;
    conn->options = options;
    conn->events = events;
    conn->connect_reply = reply;
    ssh_shared_retain(shared);
    conn->shared = shared;
    for (int i = 0; i < 4; i++)
        atomic_init(&conn->counters[i], 0);
    ssh_events_set_waker(events, wake_from_events, conn);
    atomic_fetch_add(&shared->threads, 1);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attributes, 512 * 1024);
    pthread_t thread;
    int rc = pthread_create(&thread, &attributes, session_thread, conn);
    pthread_attr_destroy(&attributes);
    if (rc != 0) {
        atomic_fetch_sub(&shared->threads, 1);
        conn->connect_reply = NULL;
        ssh_events_set_waker(events, NULL, NULL);
        ssh_conn_drop_permit(conn);
        ssh_conn_release(conn);
        pam_reply_failure(reply, "ssh: runtime unavailable");
    }
}

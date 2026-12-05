/* shell.rs: interactive shells, a pseudo-terminal channel registered in the
 * terminal hub.
 *
 * The channel id PHP receives is the hub id. Keystrokes and resizes reach the
 * remote end through the hub (`shellWrite` and `shellResize` use the same path
 * a native element would); output goes to the hub subscriber when there is
 * one, and to PHP's `next` otherwise. */
#include "ssh_conn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the input queue (shell.rs Writer + Entry) ----------------------------- */

typedef enum { INPUT_DATA = 1, INPUT_RESIZE, INPUT_CLOSE } input_kind;

typedef struct input_item {
    struct input_item *next;
    input_kind kind;
    uint16_t cols, rows;
    size_t length;
    uint8_t bytes[];
} input_item;

struct ssh_shell_input {
    atomic_int references;
    pthread_mutex_t lock;
    input_item *head, *tail;
    size_t count;
    bool closed;          /* the pump stopped: the receiver is gone */
    atomic_bool closing;  /* Entry::close was called */
    ssh_conn *conn;       /* to wake its thread */
};

static ssh_shell_input *input_new(ssh_conn *conn)
{
    ssh_shell_input *input = calloc(1, sizeof(*input));
    if (!input)
        return NULL;
    atomic_init(&input->references, 1);
    atomic_init(&input->closing, false);
    pthread_mutex_init(&input->lock, NULL);
    input->conn = ssh_conn_retain(conn);
    return input;
}

static void input_retain(ssh_shell_input *input) { atomic_fetch_add(&input->references, 1); }

static void drop_items(input_item *item)
{
    while (item) {
        input_item *next = item->next;
        free(item);
        item = next;
    }
}

void ssh_shell_input_release(ssh_shell_input *input)
{
    if (!input || atomic_fetch_sub(&input->references, 1) != 1)
        return;
    drop_items(input->head);
    pthread_mutex_destroy(&input->lock);
    ssh_conn_release(input->conn);
    free(input);
}

/* mpsc::Sender::try_send */
static bool try_send(ssh_shell_input *input, input_item *item)
{
    pthread_mutex_lock(&input->lock);
    if (input->closed || input->count >= SSH_SHELL_QUEUE) {
        pthread_mutex_unlock(&input->lock);
        free(item);
        return false;
    }
    item->next = NULL;
    if (input->tail)
        input->tail->next = item;
    else
        input->head = item;
    input->tail = item;
    input->count++;
    pthread_mutex_unlock(&input->lock);
    ssh_conn_wake(input->conn);
    return true;
}

static input_item *pop(ssh_shell_input *input)
{
    pthread_mutex_lock(&input->lock);
    input_item *item = input->head;
    if (item) {
        input->head = item->next;
        if (!input->head)
            input->tail = NULL;
        input->count--;
    }
    pthread_mutex_unlock(&input->lock);
    return item;
}

/* the receiver is dropped: later sends fail */
static void input_shut(ssh_shell_input *input)
{
    pthread_mutex_lock(&input->lock);
    input->closed = true;
    input_item *items = input->head;
    input->head = input->tail = NULL;
    input->count = 0;
    pthread_mutex_unlock(&input->lock);
    drop_items(items);
}

static bool writer_write(void *context, const uint8_t *bytes, size_t length)
{
    if (length > SSH_MAX_WRITE)
        return false;
    input_item *item = malloc(sizeof(*item) + length);
    if (!item)
        return false;
    item->kind = INPUT_DATA;
    item->length = length;
    if (length)
        memcpy(item->bytes, bytes, length);
    return try_send(context, item);
}

static bool writer_resize(void *context, uint16_t cols, uint16_t rows)
{
    if (cols == 0 || rows == 0)
        return false;
    input_item *item = malloc(sizeof(*item));
    if (!item)
        return false;
    item->kind = INPUT_RESIZE;
    item->cols = cols;
    item->rows = rows;
    item->length = 0;
    return try_send(context, item);
}

static void writer_release(void *context) { ssh_shell_input_release(context); }

void ssh_shell_input_close(ssh_shell_input *input)
{
    atomic_store(&input->closing, true);
    input_item *item = malloc(sizeof(*item));
    if (item) {
        item->kind = INPUT_CLOSE;
        item->length = 0;
        if (!try_send(input, item))
            ssh_conn_wake(input->conn);
    } else {
        ssh_conn_wake(input->conn);
    }
}

/* ---- module calls (UI thread) ----------------------------------------------- */

static int size_of(const pam_wiremap *data, uint16_t *cols, uint16_t *rows, ssh_err *err)
{
    int64_t c, r;
    if (ssh_input_integer(data, "cols", 80, 1, SSH_MAX_CELLS, &c, err) < 0 ||
        ssh_input_integer(data, "rows", 24, 1, SSH_MAX_CELLS, &r, err) < 0)
        return -1;
    *cols = (uint16_t)c;
    *rows = (uint16_t)r;
    return 0;
}

typedef struct shell_request {
    uint16_t cols, rows;
    char *term;
    ssh_shared *shared;
} shell_request;

static void free_request(void *request)
{
    shell_request *r = request;
    if (!r)
        return;
    free(r->term);
    if (r->shared)
        ssh_shared_release(r->shared);
    free(r);
}

void ssh_shell_open_call(ssh_shared *shared, ssh_conn *conn, const pam_wiremap *data,
                         pam_reply *reply)
{
    ssh_err err = {{0}};
    uint16_t cols, rows;
    const char *term;
    size_t length;
    if (size_of(data, &cols, &rows, &err) < 0 ||
        ssh_input_text(data, "term", 64, &term, &length, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    if (!term) {
        term = "xterm-256color";
        length = strlen(term);
    }
    for (size_t i = 0; i < length; i++) {
        char c = term[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_' || c == '.' || c == '+')) {
            pam_reply_failure(reply, "ssh: term is invalid");
            return;
        }
    }
    atomic_size_t *counter = ssh_conn_counter(conn, SSH_COUNT_SHELLS);
    if (!ssh_permit_acquire(counter, SSH_MAX_SHELLS)) {
        pam_reply_failure(reply, "ssh: too many shells open");
        return;
    }
    shell_request *request = calloc(1, sizeof(*request));
    ssh_cmd *cmd = calloc(1, sizeof(*cmd));
    if (!request || !cmd || !(request->term = ssh_strndup(term, length))) {
        free_request(request);
        free(cmd);
        ssh_permit_release(counter);
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    request->cols = cols;
    request->rows = rows;
    ssh_shared_retain(shared);
    request->shared = shared;
    cmd->kind = SSH_CMD_SHELL_OPEN;
    cmd->reply = reply;
    cmd->permit = counter;
    cmd->request = request;
    cmd->free_request = free_request;
    if (!ssh_conn_post(conn, cmd))
        ssh_cmd_refuse(cmd, "ssh: session closed");
}

/* the known shell's id as a C string, or -1 with err */
static int channel_id(const pam_wiremap *data, char out[65], ssh_err *err)
{
    return ssh_input_handle_copy(data, "channel", out, err);
}

static bool known(ssh_shared *shared, const char *id)
{
    pthread_mutex_lock(&shared->lock);
    bool found = ssh_children_find(&shared->shells, id) != NULL;
    pthread_mutex_unlock(&shared->lock);
    return found;
}

void ssh_shell_write_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    ssh_err err = {{0}};
    char id[65];
    const uint8_t *bytes;
    size_t length;
    if (channel_id(data, id, &err) < 0 ||
        ssh_input_bytes(data, "bytes", SSH_MAX_WRITE, &bytes, &length, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    if (!known(shared, id)) {
        pam_reply_failure(reply, "ssh: unknown channel");
        return;
    }
    if (pam_terminal_hub_write(shared->hub, id, bytes, length))
        pam_reply_done(reply);
    else
        pam_reply_failure(reply, "ssh: channel input queue full or closed");
}

void ssh_shell_resize_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    ssh_err err = {{0}};
    char id[65];
    uint16_t cols, rows;
    if (channel_id(data, id, &err) < 0 || size_of(data, &cols, &rows, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    if (!known(shared, id)) {
        pam_reply_failure(reply, "ssh: unknown channel");
        return;
    }
    if (pam_terminal_hub_resize(shared->hub, id, cols, rows))
        pam_reply_done(reply);
    else
        pam_reply_failure(reply, "ssh: channel input queue full or closed");
}

void ssh_shell_close_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    ssh_err err = {{0}};
    char id[65];
    if (channel_id(data, id, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    pthread_mutex_lock(&shared->lock);
    ssh_child *child = ssh_children_find(&shared->shells, id);
    ssh_shell_input *input = child ? child->input : NULL;
    if (input)
        input_retain(input);
    pthread_mutex_unlock(&shared->lock);
    if (input) {
        ssh_shell_input_close(input);
        ssh_shell_input_release(input);
    }
    pam_reply_done(reply);
}

/* ---- the shell task (session thread) ----------------------------------------- */

typedef enum { OPENING, PTY, SHELL, RUNNING } shell_stage;

typedef struct shell_task {
    ssh_task task;
    shell_stage stage;
    pam_reply *reply;
    atomic_size_t *permit;
    ssh_shared *shared;
    uint16_t cols, rows;
    char *term;
    ssh_open *open;
    LIBSSH2_CHANNEL *channel;
    char id[SSH_ID_SIZE];
    ssh_shell_input *input;
    pam_terminal_channel *terminal;
    bool registered;
    /* input pump */
    bool pump_done;
    input_item *current;   /* being written */
    size_t written;
    bool eof_sent, close_sent, close_done;
    /* output */
    uint8_t *pending;      /* a piece waiting for room in the event queue */
    size_t pending_length, pending_at;
    bool reading_done;
    bool remote_eof;
    int64_t grace;         /* close grace deadline */
} shell_task;

static void exit_shell(ssh_conn *conn, shell_task *t)
{
    /* Registration::drop, then the exit event, then the permit */
    bool has_status = libssh2_channel_exit_status_received(t->channel) != 0;
    int64_t status = has_status ? libssh2_channel_get_exit_status(t->channel) : 0;
    input_shut(t->input);
    pthread_mutex_lock(&t->shared->lock);
    ssh_children_remove(&t->shared->shells, t->id);
    pthread_mutex_unlock(&t->shared->lock);
    pam_terminal_hub_unregister(t->shared->hub, t->id, has_status, status);
    if (t->terminal) {
        pam_terminal_channel_release(t->terminal);
        t->terminal = NULL;
    }
    t->registered = false;
    ssh_event *event = ssh_event_new(SSH_SHELL_EXIT, t->id);
    if (event) {
        event->has_code = has_status;
        event->a = status;
    }
    ssh_events_offer(conn->events, event);
    if (t->permit) {
        ssh_permit_release(t->permit);
        t->permit = NULL;
    }
    ssh_conn_free_channel(conn, t->channel);
    t->channel = NULL;
    t->task.done = true;
}

static void fail(ssh_conn *conn, shell_task *t, const char *message)
{
    if (t->reply) {
        pam_reply_failure(t->reply, message);
        t->reply = NULL;
    }
    if (t->open) {
        ssh_open_finish(conn, t->open);
        t->open = NULL;
    }
    if (t->channel) {
        ssh_conn_free_channel(conn, t->channel);
        t->channel = NULL;
    }
    t->task.done = true;
}

static bool start_running(ssh_conn *conn, shell_task *t)
{
    pam_uuid(t->id);
    t->input = input_new(conn);
    if (!t->input) {
        fail(conn, t, "ssh: out of memory");
        return true;
    }
    input_retain(t->input); /* the hub's reference */
    pam_terminal_input writer = {t->input, writer_write, writer_resize, writer_release};
    t->terminal = pam_terminal_hub_register(t->shared->hub, t->id, &writer);
    if (!t->terminal) {
        ssh_shell_input_release(t->input); /* not retained by the hub */
        fail(conn, t, "ssh: terminal limit reached");
        return true;
    }
    pthread_mutex_lock(&t->shared->lock);
    input_retain(t->input);
    bool added = ssh_children_add(&t->shared->shells, t->id, conn->id, conn, NULL, t->input);
    pthread_mutex_unlock(&t->shared->lock);
    if (!added)
        ssh_shell_input_release(t->input);
    t->registered = true;
    pam_wiremap *map = pam_wiremap_new();
    if (map && pam_wiremap_insert_text(map, "channel", t->id, strlen(t->id)))
        pam_reply_map(t->reply, map);
    else
        pam_reply_failure(t->reply, "ssh: out of memory");
    pam_wiremap_free(map);
    t->reply = NULL;
    t->stage = RUNNING;
    t->task.deadline = 0;
    return true;
}

/* The input pump: writes, resizes and the close, in order. */
static bool pump(ssh_conn *conn, shell_task *t)
{
    bool progressed = false;
    while (!t->pump_done) {
        if (!t->current) {
            t->current = pop(t->input);
            t->written = 0;
            if (!t->current)
                break;
        }
        input_item *item = t->current;
        int rc = 0;
        if (item->kind == INPUT_DATA) {
            while (t->written < item->length) {
                ssize_t n = libssh2_channel_write(t->channel, (const char *)item->bytes + t->written,
                                                  item->length - t->written);
                if (n == LIBSSH2_ERROR_EAGAIN) {
                    ssh_would_block(conn, (int)n);
                    return progressed;
                }
                if (n < 0) {
                    rc = (int)n;
                    break;
                }
                t->written += (size_t)n;
                progressed = true;
            }
        } else if (item->kind == INPUT_RESIZE) {
            rc = libssh2_channel_request_pty_size_ex(t->channel, item->cols, item->rows, 0, 0);
            if (ssh_would_block(conn, rc))
                return progressed;
        } else {
            if (!t->eof_sent) {
                rc = libssh2_channel_send_eof(t->channel);
                if (ssh_would_block(conn, rc))
                    return progressed;
                t->eof_sent = true;
            }
            t->close_sent = true; /* the close itself goes out from step() */
            free(item);
            t->current = NULL;
            t->pump_done = true;
            input_shut(t->input);
            return true;
        }
        free(item);
        t->current = NULL;
        progressed = true;
        if (rc < 0) {
            ssh_conn_note_transport_error(conn, rc);
            t->pump_done = true;
            input_shut(t->input);
        }
    }
    return progressed;
}

/* Hands a piece of output on; false while the event queue is full. */
static bool deliver(ssh_conn *conn, shell_task *t)
{
    while (t->pending_at < t->pending_length) {
        size_t piece = t->pending_length - t->pending_at;
        if (piece > SSH_MAX_CHUNK)
            piece = SSH_MAX_CHUNK;
        ssh_push push = ssh_events_push_data(conn->events, t->id, t->pending + t->pending_at, piece);
        if (push == SSH_PUSH_FULL)
            return false;
        if (push == SSH_PUSH_CLOSED) {
            t->reading_done = true;
            break;
        }
        t->pending_at += piece;
    }
    free(t->pending);
    t->pending = NULL;
    t->pending_length = t->pending_at = 0;
    return true;
}

static bool read_output(ssh_conn *conn, shell_task *t)
{
    bool progressed = false;
    uint8_t buffer[32 * 1024];
    if (t->pending) {
        if (!deliver(conn, t))
            return false;
        progressed = true;
    }
    while (!t->reading_done) {
        ssize_t n = libssh2_channel_read_ex(t->channel, 0, (char *)buffer, sizeof(buffer));
        if (n == LIBSSH2_ERROR_EAGAIN || n == 0) {
            ssize_t m = libssh2_channel_read_ex(t->channel, 1, (char *)buffer, sizeof(buffer));
            if (m != LIBSSH2_ERROR_EAGAIN && m != 0)
                n = m;
        }
        if (n > 0) {
            progressed = true;
            if (pam_terminal_channel_output(t->terminal, buffer, (size_t)n))
                continue;
            t->pending = malloc((size_t)n);
            if (!t->pending) {
                t->reading_done = true;
                break;
            }
            memcpy(t->pending, buffer, (size_t)n);
            t->pending_length = (size_t)n;
            t->pending_at = 0;
            if (!deliver(conn, t))
                return progressed;
            continue;
        }
        if (n == LIBSSH2_ERROR_EAGAIN || n == 0) {
            ssh_would_block(conn, LIBSSH2_ERROR_EAGAIN);
            if (libssh2_channel_eof(t->channel)) {
                int rc = libssh2_channel_wait_closed(t->channel);
                if (ssh_would_block(conn, rc))
                    break;
                t->reading_done = true; /* ChannelMsg::Close */
                progressed = true;
            }
            break;
        }
        /* the channel is gone */
        ssh_conn_note_transport_error(conn, (int)n);
        t->reading_done = true;
        progressed = true;
    }
    return progressed;
}

static bool step(ssh_conn *conn, ssh_task *task, int64_t now)
{
    shell_task *t = (shell_task *)task;
    switch (t->stage) {
    case OPENING:
        if (!t->open->done)
            return false;
        t->channel = t->open->channel;
        t->open->channel = NULL;
        if (!t->channel) {
            ssh_err err = t->open->err;
            fail(conn, t, err.text);
            return true;
        }
        ssh_open_finish(conn, t->open);
        t->open = NULL;
        t->stage = PTY;
        t->task.deadline = now + 10000;
        /* fall through */
    case PTY: {
        if (now >= t->task.deadline) {
            fail(conn, t, "ssh: pty refused");
            return true;
        }
        int rc = libssh2_channel_request_pty_ex(t->channel, t->term, (unsigned int)strlen(t->term),
                                                NULL, 0, t->cols, t->rows, 0, 0);
        if (ssh_would_block(conn, rc))
            return false;
        if (rc < 0) {
            ssh_conn_note_transport_error(conn, rc);
            fail(conn, t, "ssh: pty refused");
            return true;
        }
        t->stage = SHELL;
        t->task.deadline = now + 10000;
    }
        /* fall through */
    case SHELL: {
        if (now >= t->task.deadline) {
            fail(conn, t, "ssh: shell refused");
            return true;
        }
        int rc = libssh2_channel_shell(t->channel);
        if (ssh_would_block(conn, rc))
            return false;
        if (rc < 0) {
            ssh_conn_note_transport_error(conn, rc);
            fail(conn, t, "ssh: shell refused");
            return true;
        }
        return start_running(conn, t);
    }
    case RUNNING: {
        bool progressed = pump(conn, t);
        if (t->close_sent && !t->close_done) {
            /* sends the close, then waits for the server's (which the reader
             * also sees) */
            int rc = libssh2_channel_close(t->channel);
            if (!ssh_would_block(conn, rc)) {
                t->close_done = true;
                progressed = true;
            }
        }
        if (atomic_load(&t->input->closing) && !t->grace) {
            t->grace = now + SSH_CLOSE_GRACE_MS;
            t->task.deadline = t->grace;
        }
        if (!t->reading_done)
            progressed |= read_output(conn, t);
        if (t->reading_done || (t->grace && now >= t->grace)) {
            exit_shell(conn, t);
            return true;
        }
        return progressed;
    }
    }
    return false;
}

static void end(ssh_conn *conn, ssh_task *task, const char *message)
{
    shell_task *t = (shell_task *)task;
    if (t->stage == RUNNING)
        exit_shell(conn, t);
    else
        fail(conn, t, message);
}

static void destroy(ssh_conn *conn, ssh_task *task)
{
    shell_task *t = (shell_task *)task;
    if (t->reply)
        pam_reply_failure(t->reply, "ssh: session closed");
    if (t->open)
        ssh_open_finish(conn, t->open);
    if (t->registered)
        exit_shell(conn, t);
    if (t->channel)
        ssh_conn_free_channel(conn, t->channel);
    if (t->terminal)
        pam_terminal_channel_release(t->terminal);
    if (t->input) {
        input_shut(t->input);
        ssh_shell_input_release(t->input);
    }
    if (t->permit)
        ssh_permit_release(t->permit);
    free(t->current);
    free(t->pending);
    free(t->term);
    ssh_shared_release(t->shared);
    free(t);
}

static const ssh_task_ops shell_ops = {step, end, NULL, destroy};

void ssh_shell_start(ssh_conn *conn, ssh_cmd *cmd)
{
    shell_request *request = cmd->request;
    shell_task *t = calloc(1, sizeof(*t));
    if (!t || !(t->open = ssh_open_request(conn, SSH_OPEN_SESSION, NULL, 0, NULL, 0))) {
        free(t);
        ssh_cmd_refuse(cmd, "ssh: out of memory");
        return;
    }
    t->task.ops = &shell_ops;
    t->reply = cmd->reply;
    t->permit = cmd->permit;
    t->cols = request->cols;
    t->rows = request->rows;
    t->term = request->term;
    t->shared = request->shared;
    request->term = NULL;
    request->shared = NULL;
    cmd->reply = NULL;
    cmd->permit = NULL;
    ssh_cmd_free(cmd);
    ssh_conn_add_task(conn, &t->task);
}

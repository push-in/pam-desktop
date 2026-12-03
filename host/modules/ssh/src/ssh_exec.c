/* exec.rs: runs one command and answers with its exit code and bounded
 * output. */
#include "ssh_conn.h"

#include <stdlib.h>
#include <string.h>

void ssh_output_init(ssh_output *output, size_t max)
{
    memset(output, 0, sizeof(*output));
    output->max = max;
}

void ssh_output_clear(ssh_output *output)
{
    free(output->stdout_bytes);
    free(output->stderr_bytes);
    memset(output, 0, sizeof(*output));
}

/* Output::push: keeps what fits; the rest is read and dropped so the command
 * can end. */
void ssh_output_push(ssh_output *output, bool is_stderr, const uint8_t *bytes, size_t length)
{
    size_t used = output->stdout_length + output->stderr_length;
    size_t room = output->max > used ? output->max - used : 0;
    if (length > room)
        output->truncated = true;
    size_t kept = length < room ? length : room;
    if (kept == 0)
        return;
    uint8_t **buffer = is_stderr ? &output->stderr_bytes : &output->stdout_bytes;
    size_t *size = is_stderr ? &output->stderr_length : &output->stdout_length;
    uint8_t *grown = realloc(*buffer, *size + kept);
    if (!grown) {
        output->failed = true;
        return;
    }
    memcpy(grown + *size, bytes, kept);
    *buffer = grown;
    *size += kept;
}

typedef struct exec_request {
    char *command;
    int64_t timeout_ms;
    size_t max;
} exec_request;

static void free_request(void *request)
{
    exec_request *r = request;
    if (!r)
        return;
    free(r->command);
    free(r);
}

void ssh_exec_call(ssh_conn *conn, const pam_wiremap *data, pam_reply *reply)
{
    ssh_err err = {{0}};
    const char *command;
    size_t length;
    int64_t timeout, max;
    if (ssh_input_required(data, "command", SSH_MAX_COMMAND, &command, &length, &err) < 0 ||
        ssh_input_integer(data, "timeoutMs", 30000, 100, 600000, &timeout, &err) < 0 ||
        ssh_input_integer(data, "maxBytes", SSH_MAX_BYTES_VALUE, 1, SSH_MAX_BYTES_VALUE, &max, &err) <
            0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    atomic_size_t *counter = ssh_conn_counter(conn, SSH_COUNT_EXECS);
    if (!ssh_permit_acquire(counter, SSH_MAX_EXECS)) {
        pam_reply_failure(reply, "ssh: too many commands running");
        return;
    }
    exec_request *request = calloc(1, sizeof(*request));
    ssh_cmd *cmd = calloc(1, sizeof(*cmd));
    if (!request || !cmd || !(request->command = ssh_strndup(command, length))) {
        free_request(request);
        free(cmd);
        ssh_permit_release(counter);
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    request->timeout_ms = timeout;
    request->max = (size_t)max;
    cmd->kind = SSH_CMD_EXEC;
    cmd->reply = reply;
    cmd->permit = counter;
    cmd->request = request;
    cmd->free_request = free_request;
    if (!ssh_conn_post(conn, cmd))
        ssh_cmd_refuse(cmd, "ssh: session closed");
}

typedef enum { OPENING, STARTING, READING, CLOSING } exec_stage;

typedef struct exec_task {
    ssh_task task;
    exec_stage stage;
    pam_reply *reply;
    atomic_size_t *permit;
    char *command;
    ssh_open *open;
    LIBSSH2_CHANNEL *channel;
    ssh_output output;
    int64_t code;
    bool has_code;
} exec_task;

static void finish(ssh_conn *conn, exec_task *t)
{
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

static void fail(ssh_conn *conn, exec_task *t, const char *message)
{
    if (t->reply) {
        pam_reply_failure(t->reply, message);
        t->reply = NULL;
    }
    finish(conn, t);
}

static void succeed(ssh_conn *conn, exec_task *t)
{
    if (t->output.failed) {
        fail(conn, t, "ssh: out of memory");
        return;
    }
    pam_wiremap *map = pam_wiremap_new();
    if (map && pam_wiremap_insert_integer(map, "exitCode", t->has_code ? t->code : -1) &&
        pam_wiremap_insert_bytes(map, "stdout", t->output.stdout_bytes, t->output.stdout_length) &&
        pam_wiremap_insert_bytes(map, "stderr", t->output.stderr_bytes, t->output.stderr_length) &&
        pam_wiremap_insert_boolean(map, "truncated", t->output.truncated)) {
        pam_reply_map(t->reply, map);
    } else {
        pam_reply_failure(t->reply, "ssh: out of memory");
    }
    t->reply = NULL;
    pam_wiremap_free(map);
    finish(conn, t);
}

/* Reads stdout and stderr until both would block; true when anything came. */
static bool drain(ssh_conn *conn, exec_task *t, int *error)
{
    uint8_t buffer[16 * 1024];
    bool progressed = false;
    *error = 0;
    for (int stream = 0; stream <= 1; stream++) {
        for (;;) {
            ssize_t n = libssh2_channel_read_ex(t->channel, stream, (char *)buffer, sizeof(buffer));
            if (n > 0) {
                ssh_output_push(&t->output, stream == 1, buffer, (size_t)n);
                progressed = true;
                continue;
            }
            if (n < 0 && !ssh_would_block(conn, (int)n))
                *error = (int)n;
            break;
        }
    }
    return progressed;
}

static bool step(ssh_conn *conn, ssh_task *task, int64_t now)
{
    exec_task *t = (exec_task *)task;
    if (task->deadline && now >= task->deadline) {
        fail(conn, t, "exec-timeout");
        return true;
    }
    switch (t->stage) {
    case OPENING:
        if (!t->open->done)
            return false;
        t->channel = t->open->channel;
        t->open->channel = NULL;
        if (!t->channel) {
            fail(conn, t, t->open->err.text);
            return true;
        }
        ssh_open_finish(conn, t->open);
        t->open = NULL;
        t->stage = STARTING;
        /* fall through */
    case STARTING: {
        int rc = libssh2_channel_process_startup(t->channel, "exec", 4, t->command,
                                                 (unsigned int)strlen(t->command));
        if (ssh_would_block(conn, rc))
            return false;
        if (rc == LIBSSH2_ERROR_CHANNEL_REQUEST_DENIED) {
            fail(conn, t, "ssh: exec refused");
            return true;
        }
        if (rc < 0) {
            ssh_conn_note_transport_error(conn, rc);
            fail(conn, t, "ssh: exec failed");
            return true;
        }
        t->stage = READING;
        return true;
    }
    case READING: {
        int error;
        bool progressed = drain(conn, t, &error);
        if (error) {
            /* the channel is gone: what arrived is the answer */
            ssh_conn_note_transport_error(conn, error);
            if (conn->transport_failed)
                return progressed;
            t->stage = CLOSING;
            progressed = true;
        } else if (libssh2_channel_eof(t->channel)) {
            int rc = libssh2_channel_wait_closed(t->channel);
            if (ssh_would_block(conn, rc))
                return progressed;
            t->stage = CLOSING;
            progressed = true;
        } else {
            return progressed;
        }
    }
        /* fall through */
    case CLOSING:
        if (libssh2_channel_exit_status_received(t->channel)) {
            t->code = libssh2_channel_get_exit_status(t->channel);
            t->has_code = true;
        }
        succeed(conn, t);
        return true;
    }
    return false;
}

static void end(ssh_conn *conn, ssh_task *task, const char *message)
{
    fail(conn, (exec_task *)task, message);
}

static void destroy(ssh_conn *conn, ssh_task *task)
{
    exec_task *t = (exec_task *)task;
    if (t->reply)
        pam_reply_failure(t->reply, "ssh: session closed");
    if (t->open)
        ssh_open_finish(conn, t->open);
    if (t->channel)
        ssh_conn_free_channel(conn, t->channel);
    if (t->permit)
        ssh_permit_release(t->permit);
    ssh_output_clear(&t->output);
    free(t->command);
    free(t);
}

static const ssh_task_ops exec_ops = {step, end, NULL, destroy};

void ssh_exec_start(ssh_conn *conn, ssh_cmd *cmd)
{
    exec_request *request = cmd->request;
    exec_task *t = calloc(1, sizeof(*t));
    if (!t) {
        ssh_cmd_refuse(cmd, "ssh: out of memory");
        return;
    }
    t->open = ssh_open_request(conn, SSH_OPEN_SESSION, NULL, 0, NULL, 0);
    if (!t->open) {
        free(t);
        ssh_cmd_refuse(cmd, "ssh: out of memory");
        return;
    }
    t->task.ops = &exec_ops;
    t->task.deadline = ssh_now_ms() + request->timeout_ms;
    t->reply = cmd->reply;
    t->permit = cmd->permit;
    t->command = request->command;
    request->command = NULL;
    ssh_output_init(&t->output, request->max);
    cmd->reply = NULL;
    cmd->permit = NULL;
    ssh_cmd_free(cmd);
    ssh_conn_add_task(conn, &t->task);
}

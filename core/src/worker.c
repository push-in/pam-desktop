/* The PHP worker process and its binary channel (worker.rs). POSIX
 * implementation (Linux, macOS); the Windows one (CreateProcessW with
 * CREATE_NO_WINDOW, anonymous pipes, CreateThread) is stage 9's. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "pd_worker.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_trace.h"

/* ---- messages ------------------------------------------------------------------ */

static uint8_t *copy_bytes(const uint8_t *bytes, size_t len) {
    uint8_t *copy = pd_xmalloc(len + 1);
    if (len) {
        memcpy(copy, bytes, len);
    }
    copy[len] = 0;
    return copy;
}

void pd_worker_message_free(pd_worker_message *message) {
    free(message->module);
    free(message->method);
    free(message->payload);
    memset(message, 0, sizeof *message);
}

void pd_worker_message_clone(const pd_worker_message *src, pd_worker_message *dst) {
    *dst = *src;
    dst->module = src->module ? pd_xstrndup(src->module, src->module_len) : NULL;
    dst->method = src->method ? pd_xstrndup(src->method, src->method_len) : NULL;
    dst->payload = src->payload ? copy_bytes(src->payload, src->payload_len) : NULL;
}

static uint64_t le64(const uint8_t *p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; i--) {
        value = (value << 8) | p[i];
    }
    return value;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

char *pd_utf8_lossy(const uint8_t *bytes, size_t len, size_t *out_len) {
    pd_string out = {0};
    size_t i = 0;
    while (i < len) {
        /* Rust's validation: the maximal invalid prefix becomes one U+FFFD. */
        uint8_t first = bytes[i];
        size_t width = 0, bad = 0;
        if (first < 0x80) {
            pd_string_push(&out, (const char *)&bytes[i], 1);
            i++;
            continue;
        }
        if (first >= 0xC2 && first <= 0xDF) {
            width = 2;
        } else if (first >= 0xE0 && first <= 0xEF) {
            width = 3;
        } else if (first >= 0xF0 && first <= 0xF4) {
            width = 4;
        }
        if (width == 0) {
            bad = 1;
        } else {
            size_t k = 1;
            for (; k < width; k++) {
                if (i + k >= len) {
                    break;
                }
                uint8_t b = bytes[i + k];
                uint8_t lo = 0x80, hi = 0xBF;
                if (k == 1) {
                    if (first == 0xE0) {
                        lo = 0xA0;
                    } else if (first == 0xED) {
                        hi = 0x9F;
                    } else if (first == 0xF0) {
                        lo = 0x90;
                    } else if (first == 0xF4) {
                        hi = 0x8F;
                    }
                }
                if (b < lo || b > hi) {
                    break;
                }
            }
            if (k < width) {
                bad = k;
            }
        }
        if (bad) {
            pd_string_push(&out, "\xEF\xBF\xBD", 3);
            i += bad;
        } else {
            pd_string_push(&out, (const char *)&bytes[i], width);
            i += width;
        }
    }
    if (out_len) {
        *out_len = out.len;
    }
    return pd_string_finish(&out);
}

bool pd_worker_decode(uint8_t kind, const uint8_t *payload, size_t len, pd_worker_message *out) {
    memset(out, 0, sizeof *out);
    switch (kind) {
    case PD_WORKER_COMMIT:
        out->kind = PD_MESSAGE_COMMIT;
        out->payload = copy_bytes(payload, len);
        out->payload_len = len;
        return true;
    case PD_WORKER_CALL: {
        if (len < 12) {
            return false;
        }
        size_t module_length = le16(payload + 8);
        size_t method_length = le16(payload + 10);
        size_t module_end = 12 + module_length;
        size_t method_end = module_end + method_length;
        if (module_end > len || method_end > len || !pd_utf8_valid((const char *)payload + 12, module_length) ||
            !pd_utf8_valid((const char *)payload + module_end, method_length)) {
            return false;
        }
        out->kind = PD_MESSAGE_CALL;
        out->request = le64(payload);
        out->module = pd_xstrndup((const char *)payload + 12, module_length);
        out->module_len = module_length;
        out->method = pd_xstrndup((const char *)payload + module_end, method_length);
        out->method_len = method_length;
        out->payload = copy_bytes(payload + method_end, len - method_end);
        out->payload_len = len - method_end;
        return true;
    }
    case PD_WORKER_CALL_TYPED:
        if (len < 10) {
            return false;
        }
        out->kind = PD_MESSAGE_CALL_TYPED;
        out->request = le64(payload);
        out->operation = le16(payload + 8);
        out->payload = copy_bytes(payload + 10, len - 10);
        out->payload_len = len - 10;
        return true;
    case PD_WORKER_ERROR: {
        size_t text_len = 0;
        out->kind = PD_MESSAGE_ERROR;
        out->payload = (uint8_t *)pd_utf8_lossy(payload, len, &text_len);
        out->payload_len = text_len;
        return true;
    }
    case PD_WORKER_READY:
        out->kind = PD_MESSAGE_READY;
        return true;
    case PD_WORKER_IDLE:
        out->kind = PD_MESSAGE_IDLE;
        return true;
    default:
        return false;
    }
}

uint8_t *pd_worker_frame(uint8_t kind, const uint8_t *const *parts, const size_t *lengths, size_t count,
                         size_t *out_len) {
    size_t length = 1;
    for (size_t i = 0; i < count; i++) {
        length += lengths[i];
    }
    uint8_t *message = pd_xmalloc(length + 4);
    uint32_t value = (uint32_t)length;
    message[0] = (uint8_t)value;
    message[1] = (uint8_t)(value >> 8);
    message[2] = (uint8_t)(value >> 16);
    message[3] = (uint8_t)(value >> 24);
    message[4] = kind;
    size_t at = 5;
    for (size_t i = 0; i < count; i++) {
        if (lengths[i]) {
            memcpy(message + at, parts[i], lengths[i]);
        }
        at += lengths[i];
    }
    *out_len = length + 4;
    return message;
}

/* ---- commands -------------------------------------------------------------------- */

void pd_worker_command_init(pd_worker_command *command, const char *program, const char *entry) {
    memset(command, 0, sizeof *command);
    command->program = pd_xstrndup(program, strlen(program));
    command->entry = pd_xstrndup(entry, strlen(entry));
}

void pd_worker_command_add_argument(pd_worker_command *command, const char *argument) {
    command->arguments = pd_xrealloc(command->arguments, sizeof(char *) * (command->argument_count + 1));
    command->arguments[command->argument_count++] = pd_xstrndup(argument, strlen(argument));
}

/* Appends like Rust's `Vec::push` of `(key, value)`: `Command::env` applies
 * them in order, so a later value of the same key wins. */
void pd_worker_command_set_env(pd_worker_command *command, const char *key, const char *value) {
    command->env_keys = pd_xrealloc(command->env_keys, sizeof(char *) * (command->env_count + 1));
    command->env_values = pd_xrealloc(command->env_values, sizeof(char *) * (command->env_count + 1));
    command->env_keys[command->env_count] = pd_xstrndup(key, strlen(key));
    command->env_values[command->env_count] = pd_xstrndup(value, strlen(value));
    command->env_count++;
}

void pd_worker_command_clone(const pd_worker_command *src, pd_worker_command *dst) {
    pd_worker_command_init(dst, src->program, src->entry);
    for (size_t i = 0; i < src->argument_count; i++) {
        pd_worker_command_add_argument(dst, src->arguments[i]);
    }
    if (src->working_directory) {
        dst->working_directory = pd_xstrndup(src->working_directory, strlen(src->working_directory));
    }
    for (size_t i = 0; i < src->env_count; i++) {
        pd_worker_command_set_env(dst, src->env_keys[i], src->env_values[i]);
    }
}

void pd_worker_command_free(pd_worker_command *command) {
    free(command->program);
    free(command->entry);
    free(command->working_directory);
    for (size_t i = 0; i < command->argument_count; i++) {
        free(command->arguments[i]);
    }
    free(command->arguments);
    for (size_t i = 0; i < command->env_count; i++) {
        free(command->env_keys[i]);
        free(command->env_values[i]);
    }
    free(command->env_keys);
    free(command->env_values);
    memset(command, 0, sizeof *command);
}

#if defined(_WIN32)
#error "pd_worker: the Windows implementation belongs to stage 9 (CreateProcessW, pipes, threads)"
#else

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* ---- writer: a queue drained by its own thread (Rust's mpsc + BufWriter) ---- */

typedef struct pd_outgoing {
    uint8_t *bytes;
    size_t len;
    struct pd_outgoing *next;
} pd_outgoing;

typedef struct pd_writer_state {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    pd_outgoing *head, *tail;
    bool closed;  /* the sender was dropped */
    bool failed;  /* a write failed: later sends are dropped */
    int refs;     /* owner + thread */
    int fd;
} pd_writer_state;

static void writer_release(pd_writer_state *state) {
    pthread_mutex_lock(&state->lock);
    int refs = --state->refs;
    pthread_mutex_unlock(&state->lock);
    if (refs > 0) {
        return;
    }
    for (pd_outgoing *item = state->head; item;) {
        pd_outgoing *next = item->next;
        free(item->bytes);
        free(item);
        item = next;
    }
    pthread_mutex_destroy(&state->lock);
    pthread_cond_destroy(&state->ready);
    free(state);
}

static bool write_all(int fd, const uint8_t *bytes, size_t len) {
    while (len > 0) {
        ssize_t written = write(fd, bytes, len);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        bytes += written;
        len -= (size_t)written;
    }
    return true;
}

static void *writer_main(void *argument) {
    pd_writer_state *state = argument;
    pd_string buffer = {0};
    for (;;) {
        pthread_mutex_lock(&state->lock);
        while (state->head == NULL && !state->closed) {
            pthread_cond_wait(&state->ready, &state->lock);
        }
        if (state->head == NULL) {
            pthread_mutex_unlock(&state->lock);
            break;
        }
        /* Coalesce whatever is already queued into one write. */
        pd_outgoing *items = state->head;
        state->head = state->tail = NULL;
        pthread_mutex_unlock(&state->lock);
        buffer.len = 0;
        while (items) {
            pd_outgoing *next = items->next;
            pd_string_push(&buffer, (const char *)items->bytes, items->len);
            free(items->bytes);
            free(items);
            items = next;
        }
        if (!write_all(state->fd, (const uint8_t *)buffer.ptr, buffer.len)) {
            pthread_mutex_lock(&state->lock);
            state->failed = true;
            pthread_mutex_unlock(&state->lock);
            break;
        }
    }
    pd_string_free(&buffer);
    close(state->fd);
    writer_release(state);
    return NULL;
}

/* ---- reader --------------------------------------------------------------------- */

typedef struct pd_reader_state {
    int fd;
    pd_worker_sink sink;
    void *context;
} pd_reader_state;

/* Fills `out` entirely: 1 done, 0 end of input or error. */
static int read_exact(int fd, uint8_t *out, size_t len) {
    while (len > 0) {
        ssize_t got = read(fd, out, len);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 0;
        }
        if (got == 0) {
            return 0;
        }
        out += got;
        len -= (size_t)got;
    }
    return 1;
}

static void *reader_main(void *argument) {
    pd_reader_state *state = argument;
    uint8_t header[5];
    /* Until the worker closes its output or sends something unreadable. */
    while (read_exact(state->fd, header, 5)) {
        size_t length = (size_t)header[0] | ((size_t)header[1] << 8) | ((size_t)header[2] << 16) |
                        ((size_t)header[3] << 24);
        if (length == 0 || length > PD_WORKER_MAX_MESSAGE_BYTES) {
            break;
        }
        uint8_t *payload = pd_xmalloc(length);
        if (!read_exact(state->fd, payload, length - 1)) {
            free(payload);
            break;
        }
        pd_worker_message message;
        if (pd_worker_decode(header[4], payload, length - 1, &message)) {
            state->sink(state->context, &message);
        }
        free(payload);
    }
    pd_worker_message exited;
    memset(&exited, 0, sizeof exited);
    exited.kind = PD_MESSAGE_EXITED;
    state->sink(state->context, &exited);
    /* The last call: the sink releases its context on EXITED. */
    close(state->fd);
    free(state);
    return NULL;
}

/* ---- the worker ------------------------------------------------------------------ */

struct pd_worker {
    pid_t pid; /* 0: detached */
    bool reaped;
    pd_writer_state *writer; /* NULL once dropped */
    bool events_since_flush;
};

static pthread_once_t ignore_sigpipe_once = PTHREAD_ONCE_INIT;

/* Rust ignores SIGPIPE at startup: a worker that died must surface as a
 * failed write, not kill the host. */
static void ignore_sigpipe(void) { signal(SIGPIPE, SIG_IGN); }

static void set_error(char *error, size_t capacity, const char *what, int code) {
    if (error && capacity) {
        snprintf(error, capacity, "%s: %s", what, strerror(code));
    }
}

/* The environment of the child: the parent's, with the command's pairs
 * applied in order (`Command::env`). */
static char **child_environment(const pd_worker_command *command) {
    size_t base = 0;
    while (environ && environ[base]) {
        base++;
    }
    char **env = pd_xcalloc(base + command->env_count + 1, sizeof(char *));
    size_t count = 0;
    for (size_t i = 0; i < base; i++) {
        env[count++] = pd_xstrndup(environ[i], strlen(environ[i]));
    }
    for (size_t i = 0; i < command->env_count; i++) {
        const char *key = command->env_keys[i];
        size_t key_len = strlen(key);
        size_t value_len = strlen(command->env_values[i]);
        char *pair = pd_xmalloc(key_len + value_len + 2);
        memcpy(pair, key, key_len);
        pair[key_len] = '=';
        memcpy(pair + key_len + 1, command->env_values[i], value_len + 1);
        size_t slot = count;
        for (size_t j = 0; j < count; j++) {
            if (strncmp(env[j], key, key_len) == 0 && env[j][key_len] == '=') {
                slot = j;
                break;
            }
        }
        if (slot == count) {
            env[count++] = pair;
        } else {
            free(env[slot]);
            env[slot] = pair;
        }
    }
    env[count] = NULL;
    return env;
}

static void free_strings(char **strings) {
    for (size_t i = 0; strings && strings[i]; i++) {
        free(strings[i]);
    }
    free(strings);
}

pd_worker *pd_worker_spawn(const pd_worker_command *command, pd_worker_sink sink, void *context, char *error,
                           size_t error_capacity) {
    pthread_once(&ignore_sigpipe_once, ignore_sigpipe);
    int input[2], output[2];
    if (pipe(input) != 0) {
        set_error(error, error_capacity, "worker stdin", errno);
        return NULL;
    }
    if (pipe(output) != 0) {
        int code = errno;
        close(input[0]);
        close(input[1]);
        set_error(error, error_capacity, "worker stdout", code);
        return NULL;
    }
    fcntl(input[1], F_SETFD, FD_CLOEXEC);
    fcntl(output[0], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, input[0], 0);
    posix_spawn_file_actions_adddup2(&actions, output[1], 1);
    posix_spawn_file_actions_addclose(&actions, input[0]);
    posix_spawn_file_actions_addclose(&actions, output[1]);
    if (command->working_directory) {
        posix_spawn_file_actions_addchdir_np(&actions, command->working_directory);
    }
    char **argv = pd_xcalloc(command->argument_count + 3, sizeof(char *));
    argv[0] = command->program;
    for (size_t i = 0; i < command->argument_count; i++) {
        argv[i + 1] = command->arguments[i];
    }
    argv[command->argument_count + 1] = command->entry;
    char **env = child_environment(command);
    pid_t pid = 0;
    /* PATH lookup with the parent's PATH, as std::process::Command. */
    int status = strchr(command->program, '/') ? posix_spawn(&pid, command->program, &actions, NULL, argv, env)
                                                : posix_spawnp(&pid, command->program, &actions, NULL, argv, env);
    posix_spawn_file_actions_destroy(&actions);
    free(argv);
    free_strings(env);
    close(input[0]);
    close(output[1]);
    if (status != 0) {
        close(input[1]);
        close(output[0]);
        set_error(error, error_capacity, command->program, status);
        return NULL;
    }

    pd_reader_state *reader = pd_xmalloc(sizeof *reader);
    reader->fd = output[0];
    reader->sink = sink;
    reader->context = context;
    pd_writer_state *writer = pd_xcalloc(1, sizeof *writer);
    pthread_mutex_init(&writer->lock, NULL);
    pthread_cond_init(&writer->ready, NULL);
    writer->fd = input[1];
    writer->refs = 2;

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    int failed = pthread_create(&thread, &attributes, reader_main, reader);
    if (failed == 0) {
        failed = pthread_create(&thread, &attributes, writer_main, writer);
        if (failed != 0) {
            writer->refs = 1;
        }
    } else {
        free(reader);
        close(output[0]);
        writer->refs = 1;
    }
    pthread_attr_destroy(&attributes);

    pd_worker *worker = pd_xcalloc(1, sizeof *worker);
    worker->pid = pid;
    worker->writer = writer;
    if (failed != 0) {
        set_error(error, error_capacity, "worker thread", failed);
        pd_worker_free(worker);
        return NULL;
    }
    return worker;
}

pd_worker *pd_worker_detached(void) { return pd_xcalloc(1, sizeof(pd_worker)); }

static void drop_sender(pd_worker *worker) {
    pd_writer_state *writer = worker->writer;
    if (!writer) {
        return;
    }
    worker->writer = NULL;
    pthread_mutex_lock(&writer->lock);
    writer->closed = true;
    pthread_cond_signal(&writer->ready);
    pthread_mutex_unlock(&writer->lock);
    writer_release(writer);
}

static bool try_wait(pd_worker *worker) {
    if (worker->reaped) {
        return true;
    }
    int status = 0;
    pid_t done = waitpid(worker->pid, &status, WNOHANG);
    if (done == worker->pid || (done < 0 && errno != EINTR)) {
        worker->reaped = true;
        return true;
    }
    return false;
}

void pd_worker_free(pd_worker *worker) {
    if (!worker) {
        return;
    }
    /* Closing stdin ends the worker loop; do not leave an orphan behind. */
    drop_sender(worker);
    if (worker->pid > 0) {
        bool gone = false;
        for (int i = 0; i < 50 && !gone; i++) {
            gone = try_wait(worker);
            if (!gone) {
                struct timespec pause = {0, 10 * 1000 * 1000};
                nanosleep(&pause, NULL);
            }
        }
        if (!gone) {
            kill(worker->pid, SIGKILL);
            int status = 0;
            while (waitpid(worker->pid, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }
    free(worker);
}

static void send_message(pd_worker *worker, uint8_t *message, size_t len) {
    pd_trace_worker_message(message, len);
    pd_writer_state *writer = worker->writer;
    if (!writer) {
        free(message);
        return;
    }
    pthread_mutex_lock(&writer->lock);
    bool failed = writer->failed;
    if (!failed) {
        pd_outgoing *item = pd_xmalloc(sizeof *item);
        item->bytes = message;
        item->len = len;
        item->next = NULL;
        if (writer->tail) {
            writer->tail->next = item;
        } else {
            writer->head = item;
        }
        writer->tail = item;
        pthread_cond_signal(&writer->ready);
    }
    pthread_mutex_unlock(&writer->lock);
    if (failed) {
        /* The receiver is gone: stop sending (`outbox = None`). */
        free(message);
        drop_sender(worker);
    }
}

bool pd_worker_is_alive(pd_worker *worker) { return worker->pid <= 0 || !try_wait(worker); }

#endif /* !_WIN32 */

static void put64(uint8_t out[8], uint64_t value) {
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(value >> (8 * i));
    }
}

void pd_worker_send_event(pd_worker *worker, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len) {
    uint8_t node_bytes[8], kind_bytes[2] = {(uint8_t)kind, (uint8_t)(kind >> 8)};
    put64(node_bytes, node);
    const uint8_t *parts[3] = {node_bytes, kind_bytes, payload};
    size_t lengths[3] = {8, 2, len};
    size_t total = 0;
    uint8_t *message = pd_worker_frame(PD_HOST_EVENT, parts, lengths, 3, &total);
    send_message(worker, message, total);
    worker->events_since_flush = true;
}

void pd_worker_send_module_result(pd_worker *worker, uint64_t request, uint8_t status, const uint8_t *payload,
                                  size_t len) {
    uint8_t request_bytes[8];
    put64(request_bytes, request);
    const uint8_t *parts[3] = {request_bytes, &status, payload};
    size_t lengths[3] = {8, 1, len};
    size_t total = 0;
    uint8_t *message = pd_worker_frame(PD_HOST_MODULE_RESULT, parts, lengths, 3, &total);
    send_message(worker, message, total);
    worker->events_since_flush = true;
}

static void send_bare(pd_worker *worker, uint8_t kind) {
    size_t total = 0;
    uint8_t *message = pd_worker_frame(kind, NULL, NULL, 0, &total);
    send_message(worker, message, total);
}

void pd_worker_flush(pd_worker *worker) {
    if (worker->events_since_flush) {
        worker->events_since_flush = false;
        send_bare(worker, PD_HOST_FLUSH);
    }
}

void pd_worker_resynchronize(pd_worker *worker) {
    send_bare(worker, PD_HOST_RESYNC);
    send_bare(worker, PD_HOST_FLUSH);
}

void pd_worker_checkpoint(pd_worker *worker) { send_bare(worker, PD_HOST_CHECKPOINT); }

void pd_worker_shutdown(pd_worker *worker) {
    send_bare(worker, PD_HOST_SHUTDOWN);
    drop_sender(worker);
}

/* The PHP worker process and its binary channel (worker.rs).
 *
 * The application runs in a separate `php`/`pam exec` process. Its stdout
 * carries frames, module calls and errors to the host; its stdin receives
 * events and module results. Both directions use
 * `u32 length (LE) · u8 type · payload`, at most 64 MiB.
 *
 * A reader thread decodes the worker's messages and hands each to `sink`
 * (which must post it to the UI thread and return quickly); a writer thread
 * drains the outgoing queue, coalescing what is already queued into one
 * write. */
#ifndef PD_WORKER_H
#define PD_WORKER_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PD_WORKER_MAX_MESSAGE_BYTES ((size_t)64 * 1024 * 1024)

/* Worker -> host. */
#define PD_WORKER_COMMIT 0x01
#define PD_WORKER_CALL 0x02
#define PD_WORKER_CALL_TYPED 0x03
#define PD_WORKER_ERROR 0x04
#define PD_WORKER_READY 0x05
#define PD_WORKER_IDLE 0x06

/* Host -> worker. */
#define PD_HOST_EVENT 0x01
#define PD_HOST_MODULE_RESULT 0x02
#define PD_HOST_FLUSH 0x03
#define PD_HOST_RESYNC 0x04
#define PD_HOST_SHUTDOWN 0x05
#define PD_HOST_CHECKPOINT 0x06
/* The boot environment of a worker started before the window
 * (PAM_BOOT_DEFERRED=1): NUL-separated name, value pairs. */
#define PD_HOST_BOOT 0x07

typedef enum pd_worker_message_kind {
    PD_MESSAGE_COMMIT = 0, /* payload: a PNT1 tree or PNP1 patch frame */
    PD_MESSAGE_CALL,       /* request, module, method, payload */
    PD_MESSAGE_CALL_TYPED, /* request, operation, payload */
    PD_MESSAGE_ERROR,      /* payload: the report (lossy UTF-8) */
    PD_MESSAGE_READY,      /* the entry script finished booting */
    PD_MESSAGE_IDLE,       /* every message up to the last flush was handled */
    PD_MESSAGE_EXITED      /* the process ended (has_code: exit code) */
} pd_worker_message_kind;

/* `WorkerMessage`. Strings and payload are owned (malloc). */
typedef struct pd_worker_message {
    pd_worker_message_kind kind;
    uint64_t request;
    char *module;
    size_t module_len;
    char *method;
    size_t method_len;
    uint16_t operation;
    uint8_t *payload;
    size_t payload_len;
    bool has_code;
    int32_t code;
} pd_worker_message;

void pd_worker_message_free(pd_worker_message *message);
void pd_worker_message_clone(const pd_worker_message *src, pd_worker_message *dst);
/* Decodes one message (`decode` in Rust); false for an unknown type or a
 * malformed call. `payload` is copied. */
bool pd_worker_decode(uint8_t kind, const uint8_t *payload, size_t len, pd_worker_message *out);
/* `String::from_utf8_lossy` appended to `out` (net_support.c)... */
void pd_string_push_utf8_lossy(pd_string *out, const uint8_t *bytes, size_t len);
/* ...and into a malloc'd NUL-terminated string. */
char *pd_utf8_lossy(const uint8_t *bytes, size_t len, size_t *out_len);

/* `WorkerCommand`. Everything owned (malloc). */
typedef struct pd_worker_command {
    char *program;
    char **arguments; /* before the entry script (interpreter flags, bootstrap) */
    size_t argument_count;
    char *entry;
    char *working_directory; /* NULL: inherit */
    char **env_keys;
    char **env_values;
    size_t env_count;
} pd_worker_command;

void pd_worker_command_init(pd_worker_command *command, const char *program, const char *entry);
void pd_worker_command_add_argument(pd_worker_command *command, const char *argument);
void pd_worker_command_set_env(pd_worker_command *command, const char *key, const char *value);
void pd_worker_command_clone(const pd_worker_command *src, pd_worker_command *dst);
void pd_worker_command_free(pd_worker_command *command);

/* Called on the reader thread for every message, and once with
 * PD_MESSAGE_EXITED when the output ends. The struct is the reader's; the
 * buffers it points to move to the sink (take them or free them with
 * pd_worker_message_free). */
typedef void (*pd_worker_sink)(void *context, pd_worker_message *message);

typedef struct pd_worker pd_worker;

/* Starts the worker; NULL with a message in `error` on failure. */
pd_worker *pd_worker_spawn(const pd_worker_command *command, pd_worker_sink sink, void *context,
                           char *error, size_t error_capacity);
/* A worker without a process (the trace driver): messages are only traced. */
pd_worker *pd_worker_detached(void);
/* Closes stdin (ending the worker loop), waits up to 500 ms for the process
 * and kills it if it is still there, then joins the threads. */
void pd_worker_free(pd_worker *worker);
/* The worker's process in the background band or out of it (macOS). */
void pd_worker_set_background(pd_worker *worker, bool background);

void pd_worker_send_event(pd_worker *worker, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len);
void pd_worker_send_module_result(pd_worker *worker, uint64_t request, uint8_t status, const uint8_t *payload,
                                  size_t len);
/* Ends a batch: the worker renders once for everything sent since the
 * previous marker. A no-op when nothing was sent. */
void pd_worker_flush(pd_worker *worker);
/* The engine rejected a frame: ask for a complete tree. */
void pd_worker_resynchronize(pd_worker *worker);
void pd_worker_checkpoint(pd_worker *worker);
/* Sends PD_HOST_BOOT; not traced (the trace records the boot environment
 * of an ordinary start). */
void pd_worker_send_boot(pd_worker *worker, const uint8_t *payload, size_t len);
void pd_worker_shutdown(pd_worker *worker);
bool pd_worker_is_alive(pd_worker *worker);

/* Frames a message (`frame`): malloc'd `u32 length · type · parts`. */
uint8_t *pd_worker_frame(uint8_t kind, const uint8_t *const *parts, const size_t *lengths, size_t count,
                         size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif

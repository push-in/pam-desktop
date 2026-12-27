/* The ssh module of the pam-desktop host, in C on libssh2 + mbedTLS.
 *
 * A port of crates/pam-desktop-host/src/modules/ssh (russh on tokio). The
 * request/response protocol to PHP, the events, the limits and the failure
 * messages are the same; the execution model differs: each session runs on
 * its own `pam-ssh` thread that owns its libssh2 session in non-blocking mode
 * and multiplexes commands, shells, SFTP, transfers and forwards with poll().
 * No thread exists while no session is open or connecting.
 *
 * Every call is validated and bounded on the caller's thread (the UI thread)
 * and then handed to the session thread, which answers.
 *
 * Nothing here logs hosts, users, secrets, commands, paths or payloads.
 */
#ifndef PAM_SSH_INTERNAL_H
#define PAM_SSH_INTERNAL_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pam_module_assumed.h"
#include "pam_terminal_hub_assumed.h"
#include "pam_wiremap_assumed.h"

/* mod.rs */
#define SSH_MAX_SESSIONS 16
/* session threads alive, the closing ones (disconnected, still saying
 * goodbye for at most two seconds) included */
#define SSH_MAX_THREADS (2 * SSH_MAX_SESSIONS)
#define SSH_MAX_EXECS 8
#define SSH_MAX_SHELLS 8
#define SSH_MAX_FORWARDS 16
#define SSH_MAX_TRANSFERS 4
#define SSH_SFTP_INIT_TIMEOUT_MS 15000 /* subsystem start and version exchange */
#define SSH_KBDINT_ROUNDS 4      /* keyboard-interactive info requests answered */
#define SSH_MAX_BYTES_VALUE (960 * 1024)
#define SSH_MAX_PATH 4096
#define SSH_MAX_ENDED 16
/* events.rs */
#define SSH_MAX_EVENTS 256
#define SSH_MAX_DATA_BYTES (512 * 1024)
#define SSH_MAX_CHUNK (64 * 1024)
/* session.rs */
#define SSH_MAX_SECRET 4096
#define SSH_MAX_PRIVATE_KEY (64 * 1024)
/* exec.rs */
#define SSH_MAX_COMMAND (64 * 1024)
/* shell.rs */
#define SSH_MAX_WRITE (64 * 1024)
#define SSH_SHELL_QUEUE 256
#define SSH_MAX_CELLS 1000
#define SSH_CLOSE_GRACE_MS 2000
/* forward.rs */
#define SSH_MAX_CONNECTIONS 64
/* sftp.rs */
#define SSH_MAX_ENTRIES 5000
#define SSH_MAX_LISTING_BYTES (900 * 1024)
#define SSH_CHUNK (32 * 1024)
#define SSH_PIPELINE 16
#define SSH_PROGRESS_INTERVAL_MS 100
#define SSH_MAX_REMOVE 100000
#define SSH_MAX_DEPTH 64

enum {
    SSH_SHELL_DATA = 1,
    SSH_SHELL_EXIT = 2,
    SSH_TRANSFER_PROGRESS = 3,
    SSH_TRANSFER_DONE = 4,
    SSH_TRANSFER_FAILED = 5,
    SSH_FORWARD_OPENED = 6,
    SSH_FORWARD_FAILED = 7,
    SSH_FORWARD_CONNECTIONS = 8,
    SSH_SESSION_CLOSED = 9,
    SSH_SESSION_FAILED = 10,
};

#define SSH_ID_SIZE 37 /* a uuid and its NUL */

typedef struct ssh_err {
    char text[192];
} ssh_err;

/* ---- time ---------------------------------------------------------------- */
int64_t ssh_now_ms(void);

/* ---- input.rs (mod.rs `input`) ------------------------------------------- */
/* Each answers 0 on success, -1 with err set. Text results point into the map
 * and are not NUL-terminated; *out is NULL when absent. */
int ssh_input_text(const pam_wiremap *data, const char *key, size_t max,
                   const char **out, size_t *length, ssh_err *err);
int ssh_input_required(const pam_wiremap *data, const char *key, size_t max,
                       const char **out, size_t *length, ssh_err *err);
int ssh_input_integer(const pam_wiremap *data, const char *key, int64_t fallback,
                      int64_t min, int64_t max, int64_t *out, ssh_err *err);
int ssh_input_port(const pam_wiremap *data, const char *key, int64_t min,
                   uint16_t *out, ssh_err *err);
/* malloc'd, NUL-terminated host without brackets */
int ssh_input_host(const pam_wiremap *data, const char *key, char **out, ssh_err *err);
int ssh_input_path(const pam_wiremap *data, const char *key, const char **out,
                   size_t *length, ssh_err *err);
bool ssh_input_bool(const pam_wiremap *data, const char *key);
int ssh_input_bytes(const pam_wiremap *data, const char *key, size_t max,
                    const uint8_t **out, size_t *length, ssh_err *err);
int ssh_input_handle(const pam_wiremap *data, const char *key, const char **out,
                     size_t *length, ssh_err *err);
/* the handle as a NUL-terminated copy in out (at most 64 bytes + NUL) */
int ssh_input_handle_copy(const pam_wiremap *data, const char *key, char out[65],
                          ssh_err *err);

/* UTF-8 helpers (input is valid UTF-8, as a WireMap text always is) */
uint32_t ssh_utf8_next(const char *text, size_t length, size_t *at);
bool ssh_char_is_whitespace(uint32_t c);
bool ssh_char_is_control(uint32_t c);
char *ssh_strndup(const char *text, size_t length);
/* String::from_utf8_lossy: malloc'd, NUL-terminated, *out_length set */
char *ssh_utf8_lossy(const uint8_t *bytes, size_t length, size_t *out_length);

/* ---- events.rs ----------------------------------------------------------- */
typedef struct ssh_event {
    struct ssh_event *next;
    int kind;
    char id[SSH_ID_SIZE]; /* channel, transfer or forward */
    uint8_t *data;        /* shell data */
    size_t length, capacity;
    int64_t a, b;         /* bytes/total, port, connections/failures, exit code */
    bool has_code;
    char *message;
} ssh_event;

ssh_event *ssh_event_new(int kind, const char *id);
ssh_event *ssh_event_message(int kind, const char *id, const char *message);
void ssh_event_free(ssh_event *event);
/* Event::map */
pam_wiremap *ssh_event_map(const ssh_event *event);

typedef struct ssh_events ssh_events;
typedef enum { SSH_PUSH_DONE, SSH_PUSH_CLOSED, SSH_PUSH_FULL } ssh_push;

ssh_events *ssh_events_new(void);
void ssh_events_retain(ssh_events *events);
void ssh_events_release(ssh_events *events);
/* Who to wake when room appears or the queue overflows (the session thread). */
void ssh_events_set_waker(ssh_events *events, void (*wake)(void *), void *context);
/* Events::offer: takes the event. */
bool ssh_events_offer(ssh_events *events, ssh_event *event);
/* Events::push_data for one piece of at most SSH_MAX_CHUNK bytes. */
ssh_push ssh_events_push_data(ssh_events *events, const char *channel,
                              const uint8_t *bytes, size_t length);
void ssh_events_next(ssh_events *events, pam_reply *reply);
bool ssh_events_finished(ssh_events *events);
bool ssh_events_overflowed(ssh_events *events);
void ssh_events_stop(ssh_events *events);
size_t ssh_events_data_bytes(ssh_events *events); /* tests */

/* ---- module state (mod.rs Shared) ---------------------------------------- */
typedef struct ssh_conn ssh_conn;
typedef struct ssh_shared ssh_shared;
typedef struct ssh_shell_input ssh_shell_input;

typedef struct ssh_flag {
    atomic_int references;
    atomic_bool set;
} ssh_flag;
ssh_flag *ssh_flag_new(void);
void ssh_flag_retain(ssh_flag *flag);
void ssh_flag_release(ssh_flag *flag);

typedef struct ssh_slot {
    char id[SSH_ID_SIZE];
    ssh_events *events;
    ssh_conn *live; /* reference, NULL once the session ended */
    uint64_t order;
} ssh_slot;

/* a shell, transfer or forward known to the module */
typedef struct ssh_child {
    char id[SSH_ID_SIZE];
    char session[SSH_ID_SIZE];
    ssh_conn *conn;          /* reference */
    ssh_flag *flag;          /* transfer cancel / forward stop (reference) */
    ssh_shell_input *input;  /* shells (reference) */
} ssh_child;

typedef struct ssh_children {
    ssh_child *items;
    size_t count, capacity;
} ssh_children;

struct ssh_shared {
    atomic_int references;
    pam_terminal_hub *hub;
    pthread_mutex_t lock;
    ssh_slot *slots;
    size_t slot_count, slot_capacity;
    uint64_t next_order;
    ssh_children shells, transfers, forwards;
    atomic_size_t active;  /* sessions connecting or open */
    atomic_size_t threads; /* session threads alive (the Rust runtime) */
    bool net_started;      /* this instance's WSAStartup (Windows) */
};

void ssh_shared_retain(ssh_shared *shared);
void ssh_shared_release(ssh_shared *shared);
/* under shared->lock */
ssh_slot *ssh_shared_slot(ssh_shared *shared, const char *id);
bool ssh_children_add(ssh_children *children, const char *id, const char *session,
                      ssh_conn *conn, ssh_flag *flag, ssh_shell_input *input);
void ssh_children_remove(ssh_children *children, const char *id);
ssh_child *ssh_children_find(ssh_children *children, const char *id);
/* Shared::ended: the session is over; forget it once PHP read its end. */
void ssh_shared_ended(ssh_shared *shared, const char *id);

/* A slot in a bounded count (Permit). */
bool ssh_permit_acquire(atomic_size_t *counter, size_t limit);
void ssh_permit_release(atomic_size_t *counter);

/* ---- connection (session.rs Connection) ---------------------------------- */
typedef enum {
    SSH_CMD_EXEC = 1,
    SSH_CMD_SHELL_OPEN,
    SSH_CMD_FORWARD_OPEN,
    SSH_CMD_SFTP,
    SSH_CMD_TRANSFER,
} ssh_cmd_kind;

typedef struct ssh_cmd {
    struct ssh_cmd *next;
    ssh_cmd_kind kind;
    pam_reply *reply;            /* answered by the task, or failed if refused */
    atomic_size_t *permit;       /* released unless a task took it over */
    void *request;               /* owned, freed by the handler or ssh_cmd_free */
    void (*free_request)(void *request);
    /* extra work when the command is refused (transfers) */
    void (*refused)(struct ssh_cmd *cmd, const char *message);
} ssh_cmd;

void ssh_cmd_free(ssh_cmd *cmd);
ssh_conn *ssh_conn_retain(ssh_conn *conn);
void ssh_conn_release(ssh_conn *conn);
const char *ssh_conn_id(const ssh_conn *conn);
atomic_size_t *ssh_conn_counter(ssh_conn *conn, int which);
enum { SSH_COUNT_EXECS, SSH_COUNT_SHELLS, SSH_COUNT_FORWARDS, SSH_COUNT_TRANSFERS };
/* Hands a command to the session thread; false (command untouched) when the
 * session already ended. */
bool ssh_conn_post(ssh_conn *conn, ssh_cmd *cmd);
void ssh_conn_wake(ssh_conn *conn);
/* Connection::stop: the session says goodbye and offers the closed event. */
void ssh_conn_stop(ssh_conn *conn);
/* Gives the session's place in SSH_MAX_SESSIONS back, once: on disconnect, so
 * a connect right after it is not refused while the session says goodbye, or
 * at the end of its thread. */
void ssh_conn_drop_permit(ssh_conn *conn);

/* session.c: `connect` (validates, then starts the session thread) */
void ssh_session_connect(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply);
/* session.rs normalize_fingerprint: malloc'd */
char *ssh_normalize_fingerprint(const char *text, size_t length);
/* session.rs options(): 0 or -1 with err; tests */
typedef struct ssh_options {
    char *host;
    uint16_t port;
    char *username;
    char *password, *private_key, *passphrase, *expected;
    /* requireKnownHostKey: without `expected`, stop after the key exchange */
    bool require_known_host_key;
    int64_t timeout_ms;
    int64_t keepalive_s; /* 0 = off */
} ssh_options;
int ssh_options_parse(const pam_wiremap *data, ssh_options *options, ssh_err *err);
void ssh_options_clear(ssh_options *options);
/* session.rs channel_error, from libssh2's last error */
void ssh_channel_error(void *session /* LIBSSH2_SESSION */, ssh_err *err);

/* exec.c */
typedef struct ssh_output {
    uint8_t *stdout_bytes, *stderr_bytes;
    size_t stdout_length, stderr_length, max;
    bool truncated;
    bool failed; /* out of memory */
} ssh_output;
void ssh_output_init(ssh_output *output, size_t max);
void ssh_output_push(ssh_output *output, bool is_stderr, const uint8_t *bytes, size_t length);
void ssh_output_clear(ssh_output *output);
void ssh_exec_call(ssh_conn *conn, const pam_wiremap *data, pam_reply *reply);

/* shell.c */
void ssh_shell_open_call(ssh_shared *shared, ssh_conn *conn, const pam_wiremap *data, pam_reply *reply);
void ssh_shell_write_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply);
void ssh_shell_resize_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply);
void ssh_shell_close_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply);
void ssh_shell_input_close(ssh_shell_input *input); /* Entry::close */
void ssh_shell_input_release(ssh_shell_input *input);

/* forward.c */
/* forward.rs bind_address: 0 with the address, -1 with err */
struct sockaddr_storage;
int ssh_bind_address(const char *host, size_t length, uint16_t port, bool allow_non_loopback,
                     struct sockaddr_storage *out, unsigned *out_length, ssh_err *err);
void ssh_forward_open_call(ssh_shared *shared, ssh_conn *conn, const pam_wiremap *data, pam_reply *reply);
void ssh_forward_stop_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply);

/* sftp.c */
void ssh_sftp_call(ssh_shared *shared, ssh_conn *conn, const char *method,
                   const pam_wiremap *data, pam_reply *reply);
void ssh_sftp_cancel_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply);
/* helpers exposed for tests */
const char *ssh_sftp_status_name(unsigned long code); /* NULL when unknown */
void ssh_owner_group(const char *longname, size_t length, const char **owner, size_t *owner_length,
                     const char **group, size_t *group_length);
char *ssh_home_relative(const char *path, size_t length);
/* attribute flags (SFTP v3, as libssh2's LIBSSH2_SFTP_ATTR_*) */
#define SSH_ATTR_SIZE 0x1
#define SSH_ATTR_UIDGID 0x2
#define SSH_ATTR_PERMISSIONS 0x4
#define SSH_ATTR_ACMODTIME 0x8
typedef struct ssh_attributes {
    unsigned long flags;
    uint64_t size;
    unsigned long uid, gid, permissions, mtime;
    const char *user, *group; /* SFTP v4+ names; NULL on v3 */
} ssh_attributes;
const char *ssh_kind(const ssh_attributes *attributes);
/* entry_json: malloc'd compact JSON with serde_json's sorted keys */
char *ssh_entry_json(const uint8_t *name, size_t name_length, const uint8_t *longname,
                     size_t longname_length, const ssh_attributes *attributes, size_t *length);
int ssh_sftp_parse_check(const char *method, const pam_wiremap *data, ssh_err *err); /* tests */

/* ---- session thread internals shared by exec/shell/forward/sftp ---------- */
/* Defined in ssh_conn.h, included only by the files that run on the thread. */

#endif

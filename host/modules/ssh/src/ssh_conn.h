/* The session thread: one per SSH session, owning the libssh2 session in
 * non-blocking mode. Commands from the module arrive through a queue and a
 * wake pipe; the work of the session (commands, shells, SFTP requests,
 * transfers, forwards) are tasks stepped until none progresses, then the
 * thread sleeps in poll() on the socket, the wake pipe and the forwards'
 * sockets, until the nearest deadline. */
#ifndef PAM_SSH_CONN_H
#define PAM_SSH_CONN_H

#include "ssh_platform.h"

#include <libssh2.h>
#include <libssh2_sftp.h>

#include "ssh_internal.h"

typedef struct ssh_task ssh_task;

typedef struct ssh_task_ops {
    /* One step; answers whether anything progressed. Sets task->done when
     * finished (the task is then freed). */
    bool (*step)(ssh_conn *conn, ssh_task *task, int64_t now);
    /* The session is ending: answer what is pending with `message` and finish
     * (task->done). Called once, then step is called until done. */
    void (*end)(ssh_conn *conn, ssh_task *task, const char *message);
    /* Adds the task's own descriptors (forwards). */
    void (*poll)(ssh_conn *conn, ssh_task *task, struct pollfd **fds, size_t *count,
                 size_t *capacity);
    void (*destroy)(ssh_conn *conn, ssh_task *task);
} ssh_task_ops;

struct ssh_task {
    ssh_task *next;
    const ssh_task_ops *ops;
    bool done;
    bool ending;
    int64_t deadline; /* when the task wants to run again on its own; 0 = never */
};

/* The SFTP subsystem of a session, opened on first use and reused. libssh2
 * keeps one state machine per request kind in it (and the read state for all
 * handles), so at most one libssh2 SFTP call may be in progress (started and
 * answered EAGAIN) at a time: its task owns the subsystem until that call
 * completes, and a task never abandons a call it started (a cancelled
 * transfer finishes the call in flight first). */
typedef struct ssh_grave {
    struct ssh_grave *next;
    LIBSSH2_SFTP_HANDLE *handle;
} ssh_grave;

typedef struct ssh_sftp {
    LIBSSH2_SFTP *sftp;
    ssh_task *owner;         /* the task with a call in progress */
    int64_t call_started;
    int users;               /* tasks holding it */
    bool broken;
    char broken_message[48];
    ssh_grave *graves;       /* handles to close */
    struct ssh_sftp *next;   /* retired list */
} ssh_sftp;

typedef enum { SSH_OUTCOME_NONE, SSH_OUTCOME_CLOSED, SSH_OUTCOME_FAILED } ssh_outcome;

/* libssh2 opens channels (and starts SFTP, which opens one) through a single
 * state machine per session, so opens run one at a time, in order, driven by
 * the session loop. A task asks for one and looks at it in its steps; a task
 * that ends first orphans it and the loop frees what it yields. */
typedef enum { SSH_OPEN_SESSION = 1, SSH_OPEN_DIRECT_TCPIP, SSH_OPEN_SFTP } ssh_open_kind;
typedef struct ssh_open {
    struct ssh_open *next;
    ssh_open_kind kind;
    char *host;           /* direct-tcpip */
    int port;
    char *source_host;
    int source_port;
    bool orphan;
    bool done;
    int64_t deadline;     /* SFTP: subsystem timeout */
    LIBSSH2_CHANNEL *channel;
    LIBSSH2_SFTP *sftp;
    ssh_err err;          /* when done without a result */
} ssh_open;

struct ssh_conn {
    atomic_int references;
    char id[SSH_ID_SIZE];
    ssh_shared *shared;
    ssh_events *events;

    pthread_mutex_t lock; /* the command queue */
    ssh_cmd *head, *tail;
    bool queue_closed;
    ssh_socket wake[2]; /* [0] read end, [1] write end */
    atomic_bool stop;
    atomic_bool holds_permit; /* counts in shared->active (ssh_conn_drop_permit) */
    atomic_size_t counters[4];

    /* ---- owned by the session thread ---- */
    ssh_options options;
    pam_reply *connect_reply;
    ssh_socket sock;
    LIBSSH2_SESSION *session;
    ssh_task *tasks;
    bool received_disconnect;
    bool received_data;
    bool transport_failed;
    int64_t keepalive_at;
    int keepalive_timeouts;
    bool keepalive_pending;
    int kbdint_rounds;       /* keyboard-interactive info requests answered */

    ssh_sftp *sftp;          /* current subsystem, NULL until first use */
    ssh_sftp *retired;       /* broken subsystems still holding handles */
    ssh_open *sftp_open;     /* the subsystem on its way (shared by its askers) */

    ssh_open *opens, *opens_tail;
    short block_directions;  /* what libssh2 waited for in this round */

    LIBSSH2_CHANNEL **zombies; /* channels being freed */
    size_t zombie_count, zombie_capacity;
};

void ssh_conn_add_task(ssh_conn *conn, ssh_task *task);
/* Frees a channel without blocking: tried now, finished by the loop. */
void ssh_conn_free_channel(ssh_conn *conn, LIBSSH2_CHANNEL *channel);
/* Whether libssh2 answered "would block". */
bool ssh_would_block(ssh_conn *conn, int rc);
/* Errors that mean the transport is gone. */
bool ssh_transport_error(int rc);
void ssh_conn_note_transport_error(ssh_conn *conn, int rc);

/* Queues an open; NULL when out of memory. */
ssh_open *ssh_open_request(ssh_conn *conn, ssh_open_kind kind, const char *host, int port,
                           const char *source_host, int source_port);
/* The asker is done with it: frees it when done, orphans it otherwise. */
void ssh_open_finish(ssh_conn *conn, ssh_open *open);

/* The SFTP subsystem for `task` (held until ssh_sftp_unuse): 1 ready (*out),
 * 0 still opening, -1 with err set. */
int ssh_sftp_acquire(ssh_conn *conn, ssh_task *task, int64_t now, ssh_sftp **out, ssh_err *err);
void ssh_sftp_unuse(ssh_conn *conn, ssh_sftp *sftp);
/* An SFTP subsystem that came out of an open nobody waits for any more. */
void ssh_sftp_adopt(ssh_conn *conn, LIBSSH2_SFTP *sftp);
/* Runs the closes of abandoned handles and retires broken subsystems. */
bool ssh_sftp_collect(ssh_conn *conn);
/* The session is over (its socket shut): frees every subsystem and handle. */
void ssh_sftp_teardown(ssh_conn *conn);
/* A task is freed: a call it left in progress breaks the subsystem. */
void ssh_sftp_forget_task(ssh_conn *conn, ssh_task *task);

/* task constructors (run on the session thread) */
void ssh_exec_start(ssh_conn *conn, ssh_cmd *cmd);
void ssh_shell_start(ssh_conn *conn, ssh_cmd *cmd);
void ssh_forward_start(ssh_conn *conn, ssh_cmd *cmd);
void ssh_sftp_start(ssh_conn *conn, ssh_cmd *cmd);
void ssh_transfer_start(ssh_conn *conn, ssh_cmd *cmd);
/* the session thread could not take the command: answer it */
void ssh_cmd_refuse(ssh_cmd *cmd, const char *message);

#endif

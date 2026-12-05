/* Child processes as `std::process::Command` starts them, on POSIX
 * (posix_spawn, SIGPIPE back to its default) and on Windows (CreateProcessW
 * with Rust's command-line quoting and environment block). */
#ifndef PAM_HOST_PROCESS_H
#define PAM_HOST_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum pam_stdio {
    PAM_STDIO_INHERIT = 0,
    PAM_STDIO_NULL,
    PAM_STDIO_PIPE, /* stdout only: read with pam_process_read */
} pam_stdio;

typedef struct pam_command {
    const char *program;            /* a path; searched in PATH when `search_path` */
    const char *const *arguments;   /* after the program, NULL-terminated; may be NULL */
    const char *directory;          /* NULL: the current one */
    const char *const *environment; /* "NAME=value" set in the child, NULL-terminated; may be NULL */
    pam_stdio in, out, err;         /* `in` and `err`: inherit or null */
    bool search_path;               /* `Command::new("name")` */
    bool hidden;                    /* Windows: no console window (console.rs `hidden`) */
} pam_command;

typedef struct pam_process pam_process;

typedef struct pam_exit {
    bool exited; /* false: killed by a signal (POSIX) */
    int code;    /* exit code, or the signal */
} pam_exit;

/* 0 and *process, or an error code for pam_os_error. */
int pam_process_spawn(const pam_command *command, pam_process **process);
/* Waits up to `timeout_ms` (UINT64_MAX: for ever); false on a timeout. */
bool pam_process_wait(pam_process *process, uint64_t timeout_ms, pam_exit *status);
/* Kills the child (our own, by its handle or exact pid). */
void pam_process_kill(pam_process *process);
uint32_t pam_process_id(const pam_process *process);
/* Reads what the child wrote to its piped stdout: blocking while it runs;
 * once waited for, only what is already in the pipe (a grandchild holding
 * the pipe open cannot block the caller). 0 at the end, -1 on an error. */
long pam_process_read(pam_process *process, void *buffer, size_t capacity);
/* Releases the handle; a running child keeps running. */
void pam_process_free(pam_process *process);

/* Rust's `ExitStatus` display: "exit status: 3", "signal: 9 (SIGKILL)",
 * on Windows "exit code: 3". */
char *pam_exit_display(const pam_exit *status);

/* The process id of this process. */
uint32_t pam_current_pid(void);

#endif

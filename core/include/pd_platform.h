/* The little the core needs from the operating system, behind one
 * interface: child processes with piped stdin/stdout, pipe I/O, sleeping,
 * the process id, directories and atomic file replacement.
 * src/platform_posix.c (Linux, macOS) and src/platform_win32.c (Windows)
 * implement it; threads, mutexes and the monotonic clock stay on pthreads
 * and clock_gettime (winpthreads on Windows). Paths and strings are UTF-8. */
#ifndef PD_PLATFORM_H
#define PD_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* A pipe end: a file descriptor or a HANDLE. */
typedef intptr_t pd_pipe;
#define PD_PIPE_NONE ((pd_pipe)-1)

typedef struct pd_child pd_child;

typedef struct pd_spawn_options {
    const char *program; /* searched in PATH when it has no directory separator */
    const char *const *arguments; /* after the program */
    size_t argument_count;
    /* Applied over the parent's environment, in order (`Command::env`). */
    const char *const *env_keys;
    const char *const *env_values;
    size_t env_count;
    const char *working_directory; /* NULL: the parent's */
} pd_spawn_options;

/* Starts the child with stdin and stdout piped (stderr inherited; on Windows
 * with CREATE_NO_WINDOW). The parent's ends are not inherited by later
 * children. NULL with a message in `error` on failure. */
pd_child *pd_child_spawn(const pd_spawn_options *options, pd_pipe *stdin_write, pd_pipe *stdout_read, char *error,
                         size_t capacity);
/* Whether the child has exited (reaps it). */
bool pd_child_try_wait(pd_child *child);
/* Kills the child and waits for it. */
void pd_child_kill(pd_child *child);
void pd_child_free(pd_child *child);
/* macOS: puts the child in the background band (low CPU and I/O priority,
 * PRIO_DARWIN_BG) or takes it out again. Elsewhere it does nothing. */
void pd_child_set_background(pd_child *child, bool background);

/* Bytes read (> 0), 0 at the end of the stream, < 0 on error. */
long pd_pipe_read(pd_pipe pipe, void *buffer, size_t len);
/* False when the reader is gone or the write failed (never a signal). */
bool pd_pipe_write_all(pd_pipe pipe, const void *bytes, size_t len);
void pd_pipe_close(pd_pipe pipe);

/* pd_sleep_ms: pd_thread.h. */
long pd_process_id(void);
/* `create_dir_all`. */
bool pd_make_dirs(const char *path);
/* Removes a directory and everything under it (best effort). */
void pd_remove_tree(const char *path);
/* Writes `bytes` to `temporary`, flushes them to disk and moves the file over
 * `path` (replacing it). False with errno-style failure; `temporary` is
 * removed then. */
bool pd_replace_file(const char *temporary, const char *path, const uint8_t *bytes, size_t len);
/* The directory for temporary files ($TMPDIR or /tmp; GetTempPath). malloc'd,
 * without a trailing separator. */
char *pd_temporary_directory(void);
/* A second stream on standard output (the driver's `out` when no file is
 * given). */
FILE *pd_stdout_stream(void);

#endif

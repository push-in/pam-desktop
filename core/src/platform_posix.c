/* pd_platform.h on Linux and macOS. */
#ifndef _WIN32
#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "pd_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "pd_base.h"

extern char **environ;

struct pd_child {
    pid_t pid;
    bool reaped;
};

static pthread_once_t ignore_sigpipe_once = PTHREAD_ONCE_INIT;

/* Rust ignores SIGPIPE at startup: a child that died must surface as a
 * failed write, not kill the host. */
static void ignore_sigpipe(void) { signal(SIGPIPE, SIG_IGN); }

static void set_error(char *error, size_t capacity, const char *what, int code) {
    if (error && capacity) {
        snprintf(error, capacity, "%s: %s", what, strerror(code));
    }
}

/* The parent's environment with the options' pairs applied in order. */
static char **child_environment(const pd_spawn_options *options) {
    size_t base = 0;
    while (environ && environ[base]) {
        base++;
    }
    char **env = pd_xcalloc(base + options->env_count + 1, sizeof(char *));
    size_t count = 0;
    for (size_t i = 0; i < base; i++) {
        env[count++] = pd_xstrndup(environ[i], strlen(environ[i]));
    }
    for (size_t i = 0; i < options->env_count; i++) {
        const char *key = options->env_keys[i];
        size_t key_len = strlen(key);
        size_t value_len = strlen(options->env_values[i]);
        char *pair = pd_xmalloc(key_len + value_len + 2);
        memcpy(pair, key, key_len);
        pair[key_len] = '=';
        memcpy(pair + key_len + 1, options->env_values[i], value_len + 1);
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

pd_child *pd_child_spawn(const pd_spawn_options *options, pd_pipe *stdin_write, pd_pipe *stdout_read, char *error,
                         size_t capacity) {
    pthread_once(&ignore_sigpipe_once, ignore_sigpipe);
    int input[2], output[2];
    if (pipe(input) != 0) {
        set_error(error, capacity, "worker stdin", errno);
        return NULL;
    }
    if (pipe(output) != 0) {
        int code = errno;
        close(input[0]);
        close(input[1]);
        set_error(error, capacity, "worker stdout", code);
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
    if (options->working_directory) {
        posix_spawn_file_actions_addchdir_np(&actions, options->working_directory);
    }
    char **argv = pd_xcalloc(options->argument_count + 2, sizeof(char *));
    argv[0] = (char *)options->program;
    for (size_t i = 0; i < options->argument_count; i++) {
        argv[i + 1] = (char *)options->arguments[i];
    }
    char **env = child_environment(options);
    pid_t pid = 0;
    /* PATH lookup with the parent's PATH, as std::process::Command. */
    int status = strchr(options->program, '/')
                     ? posix_spawn(&pid, options->program, &actions, NULL, argv, env)
                     : posix_spawnp(&pid, options->program, &actions, NULL, argv, env);
    posix_spawn_file_actions_destroy(&actions);
    free(argv);
    free_strings(env);
    close(input[0]);
    close(output[1]);
    if (status != 0) {
        close(input[1]);
        close(output[0]);
        set_error(error, capacity, options->program, status);
        return NULL;
    }
    pd_child *child = pd_xcalloc(1, sizeof *child);
    child->pid = pid;
    *stdin_write = input[1];
    *stdout_read = output[0];
    return child;
}

bool pd_child_try_wait(pd_child *child) {
    if (child->reaped) {
        return true;
    }
    int status = 0;
    pid_t done = waitpid(child->pid, &status, WNOHANG);
    if (done == child->pid || (done < 0 && errno != EINTR)) {
        child->reaped = true;
        return true;
    }
    return false;
}

void pd_child_kill(pd_child *child) {
    if (child->reaped) {
        return;
    }
    kill(child->pid, SIGKILL);
    int status = 0;
    while (waitpid(child->pid, &status, 0) < 0 && errno == EINTR) {
    }
    child->reaped = true;
}

void pd_child_free(pd_child *child) { free(child); }

void pd_child_set_background(pd_child *child, bool background) {
#ifdef __APPLE__
    if (child && !child->reaped) {
        (void)setpriority(PRIO_DARWIN_PROCESS, child->pid, background ? PRIO_DARWIN_BG : 0);
    }
#else
    (void)child;
    (void)background;
#endif
}

long pd_pipe_read(pd_pipe pipe_end, void *buffer, size_t len) {
    for (;;) {
        ssize_t got = read((int)pipe_end, buffer, len);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        return (long)got;
    }
}

bool pd_pipe_write_all(pd_pipe pipe_end, const void *bytes, size_t len) {
    const uint8_t *at = bytes;
    while (len > 0) {
        ssize_t written = write((int)pipe_end, at, len);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        at += written;
        len -= (size_t)written;
    }
    return true;
}

void pd_pipe_close(pd_pipe pipe_end) {
    if (pipe_end != PD_PIPE_NONE) {
        close((int)pipe_end);
    }
}

long pd_process_id(void) { return (long)getpid(); }

bool pd_make_dirs(const char *path) {
    char *copy = pd_xstrndup(path, strlen(path));
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    bool ok = mkdir(copy, 0777) == 0 || errno == EEXIST;
    free(copy);
    return ok;
}

static int remove_entry(const char *path, const struct stat *status, int flag, struct FTW *walk) {
    (void)status;
    (void)flag;
    (void)walk;
    remove(path);
    return 0;
}

void pd_remove_tree(const char *path) { nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS); }

bool pd_replace_file(const char *temporary, const char *path, const uint8_t *bytes, size_t len) {
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) {
        return false;
    }
    if (!pd_pipe_write_all(fd, bytes, len)) {
        int saved = errno;
        close(fd);
        unlink(temporary);
        errno = saved;
        return false;
    }
    bool synced = fsync(fd) == 0;
    close(fd);
    if (!synced || rename(temporary, path) != 0) {
        int saved = errno;
        unlink(temporary);
        errno = saved;
        return false;
    }
    return true;
}

char *pd_temporary_directory(void) {
    const char *directory = getenv("TMPDIR");
    if (!directory || !*directory) {
        directory = "/tmp";
    }
    size_t len = strlen(directory);
    while (len > 1 && directory[len - 1] == '/') {
        len--;
    }
    return pd_xstrndup(directory, len);
}

FILE *pd_stdout_stream(void) { return fdopen(dup(STDOUT_FILENO), "wb"); }

#endif

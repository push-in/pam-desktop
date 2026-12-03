/* See process.h. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "process.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

struct pam_process {
    pid_t pid;
    int output; /* read end of the stdout pipe, -1 */
    bool reaped;
    pam_exit status;
};

/* environ with `overrides` ("NAME=value") replacing or adding names. */
static char **merged_environment(const char *const *overrides) {
    size_t count = 0, extra = 0;
    while (environ[count]) count++;
    while (overrides[extra]) extra++;
    char **result = pam_xcalloc(count + extra + 1, sizeof *result);
    size_t at = 0;
    for (size_t i = 0; i < count; i++) {
        const char *equals = strchr(environ[i], '=');
        size_t name = equals ? (size_t)(equals - environ[i]) : strlen(environ[i]);
        bool replaced = false;
        for (size_t j = 0; j < extra && !replaced; j++)
            replaced = !strncmp(overrides[j], environ[i], name) && overrides[j][name] == '=';
        if (!replaced) result[at++] = environ[i];
    }
    for (size_t j = 0; j < extra; j++) result[at++] = (char *)overrides[j];
    return result;
}

int pam_process_spawn(const pam_command *command, pam_process **process) {
    *process = NULL;
    int pipes[2] = {-1, -1};
    if (command->out == PAM_STDIO_PIPE && pipe(pipes) != 0) return errno;
    if (pipes[0] >= 0) fcntl(pipes[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (command->in == PAM_STDIO_NULL) posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    if (command->out == PAM_STDIO_NULL) posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    if (command->out == PAM_STDIO_PIPE) {
        posix_spawn_file_actions_adddup2(&actions, pipes[1], 1);
        posix_spawn_file_actions_addclose(&actions, pipes[0]);
    }
    if (command->err == PAM_STDIO_NULL) posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    if (command->directory) posix_spawn_file_actions_addchdir_np(&actions, command->directory);
    size_t count = 0;
    while (command->arguments && command->arguments[count]) count++;
    char **argv = pam_xcalloc(count + 2, sizeof *argv);
    argv[0] = (char *)command->program;
    for (size_t i = 0; i < count; i++) argv[i + 1] = (char *)command->arguments[i];
    char **environment = command->environment ? merged_environment(command->environment) : environ;
    pid_t pid;
    int code = command->search_path
                   ? posix_spawnp(&pid, command->program, &actions, pam_spawn_attributes(), argv, environment)
                   : posix_spawn(&pid, command->program, &actions, pam_spawn_attributes(), argv, environment);
    posix_spawn_file_actions_destroy(&actions);
    if (environment != environ) free(environment);
    free(argv);
    if (pipes[1] >= 0) close(pipes[1]);
    if (code) {
        if (pipes[0] >= 0) close(pipes[0]);
        return code;
    }
    pam_process *p = pam_xcalloc(1, sizeof *p);
    p->pid = pid;
    p->output = pipes[0];
    *process = p;
    return 0;
}

static void record(pam_process *process, int status) {
    process->reaped = true;
    process->status.exited = WIFEXITED(status);
    process->status.code = WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status);
}

bool pam_process_wait(pam_process *process, uint64_t timeout_ms, pam_exit *status) {
    if (!process->reaped) {
        int raw = 0;
        if (timeout_ms == UINT64_MAX) {
            while (waitpid(process->pid, &raw, 0) < 0 && errno == EINTR) {
            }
            record(process, raw);
        } else {
            uint64_t started = pam_monotonic_ms();
            for (;;) {
                pid_t done = waitpid(process->pid, &raw, WNOHANG);
                if (done == process->pid) {
                    record(process, raw);
                    break;
                }
                if (done < 0 && errno != EINTR) {
                    process->reaped = true;
                    process->status = (pam_exit){true, -1};
                    break;
                }
                if (pam_monotonic_ms() - started >= timeout_ms) return false;
                pam_sleep_ms(10);
            }
        }
    }
    if (status) *status = process->status;
    return true;
}

void pam_process_kill(pam_process *process) {
    if (!process->reaped) kill(process->pid, SIGKILL); /* our own child, by its exact pid */
}

uint32_t pam_process_id(const pam_process *process) { return (uint32_t)process->pid; }

long pam_process_read(pam_process *process, void *buffer, size_t capacity) {
    if (process->output < 0) return 0;
    if (process->reaped) fcntl(process->output, F_SETFL, O_NONBLOCK);
    for (;;) {
        ssize_t count = read(process->output, buffer, capacity);
        if (count >= 0) return (long)count;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        if (errno != EINTR) return -1;
    }
}

void pam_process_free(pam_process *process) {
    if (!process) return;
    if (process->output >= 0) close(process->output);
    free(process);
}

uint32_t pam_current_pid(void) { return (uint32_t)getpid(); }

static const char *signal_name(int signal) {
    switch (signal) {
    case SIGHUP: return " (SIGHUP)";
    case SIGINT: return " (SIGINT)";
    case SIGQUIT: return " (SIGQUIT)";
    case SIGILL: return " (SIGILL)";
    case SIGTRAP: return " (SIGTRAP)";
    case SIGABRT: return " (SIGABRT)";
    case SIGBUS: return " (SIGBUS)";
    case SIGFPE: return " (SIGFPE)";
    case SIGKILL: return " (SIGKILL)";
    case SIGUSR1: return " (SIGUSR1)";
    case SIGSEGV: return " (SIGSEGV)";
    case SIGUSR2: return " (SIGUSR2)";
    case SIGPIPE: return " (SIGPIPE)";
    case SIGALRM: return " (SIGALRM)";
    case SIGTERM: return " (SIGTERM)";
    case SIGCHLD: return " (SIGCHLD)";
    case SIGCONT: return " (SIGCONT)";
    case SIGSTOP: return " (SIGSTOP)";
    case SIGTSTP: return " (SIGTSTP)";
    case SIGTTIN: return " (SIGTTIN)";
    case SIGTTOU: return " (SIGTTOU)";
    case SIGURG: return " (SIGURG)";
    case SIGXCPU: return " (SIGXCPU)";
    case SIGXFSZ: return " (SIGXFSZ)";
    case SIGVTALRM: return " (SIGVTALRM)";
    case SIGPROF: return " (SIGPROF)";
    case SIGWINCH: return " (SIGWINCH)";
    case SIGIO: return " (SIGIO)";
    case SIGSYS: return " (SIGSYS)";
    default: return "";
    }
}

char *pam_exit_display(const pam_exit *status) {
    if (status->exited) return pam_format("exit status: %d", status->code);
    return pam_format("signal: %d%s", status->code, signal_name(status->code));
}

#else /* _WIN32 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct pam_process {
    HANDLE process;
    HANDLE output; /* read end of the stdout pipe, NULL */
    DWORD id;
    bool exited;
};

static wchar_t *wide(const char *text) {
    int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (size <= 0) return NULL;
    wchar_t *result = pam_xcalloc((size_t)size, sizeof *result);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, result, size);
    return result;
}

static void push_wide(pam_buf *buffer, const wchar_t *text, size_t length) {
    pam_buf_append(buffer, text, length * sizeof(wchar_t));
}

static void push_char(pam_buf *buffer, wchar_t c) { pam_buf_append(buffer, &c, sizeof c); }

/* Rust's make_command_line: the program always quoted, an argument quoted
 * when empty or holding a space or a tab, backslashes doubled before a
 * quote (and before the closing quote). */
static void append_argument(pam_buf *line, const wchar_t *argument) {
    size_t length = wcslen(argument);
    bool quote = length == 0 || wcschr(argument, L' ') || wcschr(argument, L'\t');
    if (quote) push_char(line, L'"');
    size_t backslashes = 0;
    for (size_t i = 0; i < length; i++) {
        wchar_t c = argument[i];
        if (c == L'\\') {
            backslashes++;
        } else {
            if (c == L'"') {
                for (size_t k = 0; k < backslashes + 1; k++) push_char(line, L'\\');
            }
            backslashes = 0;
        }
        push_char(line, c);
    }
    if (quote) {
        for (size_t k = 0; k < backslashes; k++) push_char(line, L'\\');
        push_char(line, L'"');
    }
}

static int compare_names(const void *left, const void *right) {
    const wchar_t *a = *(const wchar_t *const *)left, *b = *(const wchar_t *const *)right;
    const wchar_t *ae = wcschr(a + (a[0] == L'='), L'='), *be = wcschr(b + (b[0] == L'='), L'=');
    size_t al = ae ? (size_t)(ae - a) : wcslen(a), bl = be ? (size_t)(be - b) : wcslen(b);
    int order = CompareStringOrdinal(a, (int)al, b, (int)bl, TRUE) - CSTR_EQUAL;
    return order;
}

/* The inherited environment with `overrides` set, sorted by name without
 * case as Rust's CommandEnv does, as a CREATE_UNICODE_ENVIRONMENT block. */
static wchar_t *environment_block(const char *const *overrides) {
    size_t capacity = 64, count = 0;
    wchar_t **entries = pam_xcalloc(capacity, sizeof *entries);
    wchar_t *inherited = GetEnvironmentStringsW();
    for (const wchar_t *at = inherited; at && *at; at += wcslen(at) + 1) {
        if (count == capacity) entries = pam_xrealloc(entries, (capacity *= 2) * sizeof *entries);
        entries[count++] = _wcsdup(at);
    }
    if (inherited) FreeEnvironmentStringsW(inherited);
    for (size_t j = 0; overrides[j]; j++) {
        wchar_t *entry = wide(overrides[j]);
        if (!entry) continue;
        size_t i = 0;
        for (; i < count; i++) {
            if (compare_names(&entries[i], &entry) == 0) break;
        }
        if (i < count) {
            free(entries[i]);
            entries[i] = entry;
        } else {
            if (count == capacity) entries = pam_xrealloc(entries, (capacity *= 2) * sizeof *entries);
            entries[count++] = entry;
        }
    }
    qsort(entries, count, sizeof *entries, compare_names);
    pam_buf block = {0};
    for (size_t i = 0; i < count; i++) {
        push_wide(&block, entries[i], wcslen(entries[i]) + 1);
        free(entries[i]);
    }
    free(entries);
    push_char(&block, 0);
    if (count == 0) push_char(&block, 0);
    return (wchar_t *)block.data;
}

static HANDLE null_device(bool write) {
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    return CreateFileW(L"NUL", write ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                       OPEN_EXISTING, 0, NULL);
}

static HANDLE inherited(DWORD which) {
    HANDLE handle = GetStdHandle(which), copy = NULL;
    if (handle && handle != INVALID_HANDLE_VALUE)
        DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS);
    return copy;
}

/* Command::new("name") without a path: PATH, with ".exe" added. */
static wchar_t *search(const wchar_t *program) {
    if (wcschr(program, L'\\') || wcschr(program, L'/')) return _wcsdup(program);
    wchar_t found[MAX_PATH * 4];
    DWORD length = SearchPathW(NULL, program, L".exe", MAX_PATH * 4, found, NULL);
    if (length == 0 || length >= MAX_PATH * 4) return NULL;
    return _wcsdup(found);
}

int pam_process_spawn(const pam_command *command, pam_process **process) {
    *process = NULL;
    wchar_t *program = wide(command->program);
    if (!program) return PAM_WIN32_ERROR(ERROR_INVALID_NAME);
    wchar_t *application = command->search_path ? search(program) : _wcsdup(program);
    if (!application) {
        free(program);
        return PAM_WIN32_ERROR(ERROR_FILE_NOT_FOUND);
    }
    pam_buf line = {0};
    push_char(&line, L'"');
    push_wide(&line, program, wcslen(program));
    push_char(&line, L'"');
    for (size_t i = 0; command->arguments && command->arguments[i]; i++) {
        wchar_t *argument = wide(command->arguments[i]);
        push_char(&line, L' ');
        append_argument(&line, argument ? argument : L"");
        free(argument);
    }
    push_char(&line, 0);
    wchar_t *directory = command->directory ? wide(command->directory) : NULL;
    wchar_t *environment = command->environment ? environment_block(command->environment) : NULL;

    HANDLE read_end = NULL, write_end = NULL;
    if (command->out == PAM_STDIO_PIPE) {
        SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
        if (CreatePipe(&read_end, &write_end, &inherit, 0)) SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    }
    STARTUPINFOW startup = {0};
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = command->in == PAM_STDIO_NULL ? null_device(false) : inherited(STD_INPUT_HANDLE);
    startup.hStdOutput = command->out == PAM_STDIO_NULL   ? null_device(true)
                         : command->out == PAM_STDIO_PIPE ? write_end
                                                          : inherited(STD_OUTPUT_HANDLE);
    startup.hStdError = command->err == PAM_STDIO_NULL ? null_device(true) : inherited(STD_ERROR_HANDLE);
    PROCESS_INFORMATION information = {0};
    DWORD flags = CREATE_UNICODE_ENVIRONMENT | (command->hidden ? CREATE_NO_WINDOW : 0);
    BOOL started = CreateProcessW(application, (wchar_t *)line.data, NULL, NULL, TRUE, flags, environment, directory,
                                  &startup, &information);
    DWORD code = GetLastError();
    if (startup.hStdInput && startup.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(startup.hStdInput);
    if (startup.hStdOutput && startup.hStdOutput != INVALID_HANDLE_VALUE) CloseHandle(startup.hStdOutput);
    if (startup.hStdError && startup.hStdError != INVALID_HANDLE_VALUE) CloseHandle(startup.hStdError);
    free(environment);
    free(directory);
    pam_buf_free(&line);
    free(application);
    free(program);
    if (!started) {
        if (read_end) CloseHandle(read_end);
        return PAM_WIN32_ERROR(code);
    }
    CloseHandle(information.hThread);
    pam_process *p = pam_xcalloc(1, sizeof *p);
    p->process = information.hProcess;
    p->id = information.dwProcessId;
    p->output = read_end;
    *process = p;
    return 0;
}

bool pam_process_wait(pam_process *process, uint64_t timeout_ms, pam_exit *status) {
    DWORD wait = timeout_ms == UINT64_MAX ? INFINITE : timeout_ms >= INFINITE ? INFINITE - 1 : (DWORD)timeout_ms;
    if (WaitForSingleObject(process->process, wait) != WAIT_OBJECT_0) return false;
    process->exited = true;
    DWORD code = 0;
    GetExitCodeProcess(process->process, &code);
    if (status) *status = (pam_exit){true, (int)code};
    return true;
}

void pam_process_kill(pam_process *process) { TerminateProcess(process->process, 1); }

uint32_t pam_process_id(const pam_process *process) { return process->id; }

long pam_process_read(pam_process *process, void *buffer, size_t capacity) {
    if (!process->output) return 0;
    DWORD count = 0;
    if (process->exited) {
        DWORD available = 0;
        if (!PeekNamedPipe(process->output, NULL, 0, NULL, &available, NULL))
            return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
        if (available == 0) return 0;
        if (capacity > available) capacity = available;
    }
    if (!ReadFile(process->output, buffer, capacity > 0x10000 ? 0x10000 : (DWORD)capacity, &count, NULL))
        return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
    return (long)count;
}

void pam_process_free(pam_process *process) {
    if (!process) return;
    if (process->output) CloseHandle(process->output);
    CloseHandle(process->process);
    free(process);
}

uint32_t pam_current_pid(void) { return GetCurrentProcessId(); }

char *pam_exit_display(const pam_exit *status) {
    uint32_t code = (uint32_t)status->code;
    if (code & 0x80000000u) return pam_format("exit code: %#x", code);
    return pam_format("exit code: %u", code);
}
#endif

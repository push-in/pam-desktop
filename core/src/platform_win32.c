/* pd_platform.h on Windows: CreateProcessW with anonymous pipes and
 * CREATE_NO_WINDOW (worker.rs), wide-character file APIs. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "pd_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "pd_base.h"

struct pd_child {
    HANDLE process;
    bool reaped;
};

/* ---- strings ------------------------------------------------------------------------------ */

static wchar_t *wide(const char *text) {
    int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (count <= 0) {
        wchar_t *empty = pd_xcalloc(1, sizeof(wchar_t));
        return empty;
    }
    wchar_t *out = pd_xcalloc((size_t)count, sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out, count);
    return out;
}

static char *narrow(const wchar_t *text, size_t len) {
    int count = WideCharToMultiByte(CP_UTF8, 0, text, (int)len, NULL, 0, NULL, NULL);
    char *out = pd_xcalloc((size_t)(count > 0 ? count : 0) + 1, 1);
    if (count > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text, (int)len, out, count, NULL, NULL);
    }
    return out;
}

typedef struct wbuffer {
    wchar_t *ptr;
    size_t len, cap;
} wbuffer;

static void wpush(wbuffer *b, const wchar_t *text, size_t len) {
    if (b->len + len + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->len + len + 1) {
            cap *= 2;
        }
        b->ptr = realloc(b->ptr, cap * sizeof(wchar_t));
        if (!b->ptr) {
            abort();
        }
        b->cap = cap;
    }
    memcpy(b->ptr + b->len, text, len * sizeof(wchar_t));
    b->len += len;
    b->ptr[b->len] = 0;
}

static void wpush_char(wbuffer *b, wchar_t c) { wpush(b, &c, 1); }

static void set_error(char *error, size_t capacity, const char *what, DWORD code) {
    if (!error || !capacity) {
        return;
    }
    wchar_t message[512];
    DWORD len = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, message,
                               512, NULL);
    while (len > 0 && (message[len - 1] == L'\n' || message[len - 1] == L'\r' || message[len - 1] == L' ')) {
        len--;
    }
    char *text = narrow(message, len);
    snprintf(error, capacity, "%s: %s (os error %lu)", what, text, (unsigned long)code);
    free(text);
}

/* ---- command line and environment (Rust's std::sys::windows::process) ---------------------- */

/* `append_arg`: quoted when forced, empty or containing a space or tab;
 * backslashes before a quote (or the closing quote) are doubled. */
static void append_argument(wbuffer *line, const wchar_t *arg, bool force) {
    bool quote = force || arg[0] == 0 || wcschr(arg, L' ') || wcschr(arg, L'\t');
    if (quote) {
        wpush_char(line, L'"');
    }
    size_t backslashes = 0;
    for (const wchar_t *c = arg; *c; c++) {
        if (*c == L'\\') {
            backslashes++;
        } else {
            if (*c == L'"') {
                for (size_t i = 0; i < backslashes + 1; i++) {
                    wpush_char(line, L'\\');
                }
            }
            backslashes = 0;
        }
        wpush_char(line, *c);
    }
    if (quote) {
        for (size_t i = 0; i < backslashes; i++) {
            wpush_char(line, L'\\');
        }
        wpush_char(line, L'"');
    }
}

typedef struct env_entry {
    wchar_t *text; /* KEY=VALUE */
    size_t key_len;
} env_entry;

static size_t key_length(const wchar_t *entry) {
    /* A name may start with '=' (`=C:`): the separator is the next one. */
    const wchar_t *equals = entry[0] ? wcschr(entry + 1, L'=') : NULL;
    return equals ? (size_t)(equals - entry) : wcslen(entry);
}

static int compare_keys(const wchar_t *a, size_t a_len, const wchar_t *b, size_t b_len) {
    int result = CompareStringOrdinal(a, (int)a_len, b, (int)b_len, TRUE);
    return result - CSTR_EQUAL;
}

static int compare_entries(const void *left, const void *right) {
    const env_entry *a = left, *b = right;
    return compare_keys(a->text, a->key_len, b->text, b->key_len);
}

/* The parent's environment with the options' pairs over it, sorted by name
 * as Rust's `EnvKey` sorts them, as a double-NUL-terminated block. */
static wchar_t *environment_block(const pd_spawn_options *options) {
    env_entry *entries = NULL;
    size_t count = 0, cap = 0;
    wchar_t *strings = GetEnvironmentStringsW();
    for (const wchar_t *at = strings; at && *at; at += wcslen(at) + 1) {
        if (count == cap) {
            cap = cap ? cap * 2 : 64;
            entries = realloc(entries, cap * sizeof *entries);
            if (!entries) {
                abort();
            }
        }
        entries[count].text = _wcsdup(at);
        entries[count].key_len = key_length(at);
        count++;
    }
    if (strings) {
        FreeEnvironmentStringsW(strings);
    }
    for (size_t i = 0; i < options->env_count; i++) {
        size_t len = strlen(options->env_keys[i]) + strlen(options->env_values[i]) + 2;
        char *pair = pd_xmalloc(len);
        snprintf(pair, len, "%s=%s", options->env_keys[i], options->env_values[i]);
        wchar_t *text = wide(pair);
        free(pair);
        size_t key_len = key_length(text);
        size_t slot = count;
        for (size_t j = 0; j < count; j++) {
            if (compare_keys(entries[j].text, entries[j].key_len, text, key_len) == 0) {
                slot = j;
                break;
            }
        }
        if (slot == count) {
            if (count == cap) {
                cap = cap ? cap * 2 : 64;
                entries = realloc(entries, cap * sizeof *entries);
                if (!entries) {
                    abort();
                }
            }
            count++;
        } else {
            free(entries[slot].text);
        }
        entries[slot].text = text;
        entries[slot].key_len = key_len;
    }
    qsort(entries, count, sizeof *entries, compare_entries);
    wbuffer block = {0};
    for (size_t i = 0; i < count; i++) {
        wpush(&block, entries[i].text, wcslen(entries[i].text) + 1);
        free(entries[i].text);
    }
    wpush_char(&block, 0);
    if (count == 0) {
        wpush_char(&block, 0);
    }
    free(entries);
    return block.ptr;
}

/* `resolve_exe`: a bare name is looked up with `.exe` the way Rust's
 * `Command` does since 1.58: the application's directory, the system
 * directories, then PATH; never the current directory. */
static void wpush_dir(wbuffer *out, const wchar_t *dir, size_t len) {
    if (len == 0) {
        return;
    }
    if (out->len > 0) {
        wpush_char(out, L';');
    }
    wpush(out, dir, len);
}

static wchar_t *resolve_program(const char *program) {
    wchar_t *name = wide(program);
    if (strchr(program, '/') || strchr(program, '\\')) {
        return name;
    }
    wbuffer path = {0};
    wchar_t dir[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH * 4);
    if (n > 0 && n < MAX_PATH * 4) {
        while (n > 0 && dir[n - 1] != L'\\' && dir[n - 1] != L'/') {
            n--;
        }
        wpush_dir(&path, dir, n > 0 ? n - 1 : 0);
    }
    n = GetSystemDirectoryW(dir, MAX_PATH * 4);
    if (n < MAX_PATH * 4) {
        wpush_dir(&path, dir, n);
    }
    n = GetWindowsDirectoryW(dir, MAX_PATH * 4);
    if (n < MAX_PATH * 4) {
        wpush_dir(&path, dir, n);
    }
    const wchar_t *env = _wgetenv(L"PATH");
    if (env) {
        wpush_dir(&path, env, wcslen(env));
    }
    wchar_t found[MAX_PATH * 4];
    /* A NULL path would search the current directory too. */
    DWORD len = SearchPathW(path.ptr ? path.ptr : L"", name, L".exe", MAX_PATH * 4, found, NULL);
    free(path.ptr);
    if (len == 0 || len >= MAX_PATH * 4) {
        return name;
    }
    free(name);
    return _wcsdup(found);
}

/* Handles become inheritable only around CreateProcessW: one spawn at a time
 * (Rust takes a lock too). */
static pthread_mutex_t spawn_lock = PTHREAD_MUTEX_INITIALIZER;

pd_child *pd_child_spawn(const pd_spawn_options *options, pd_pipe *stdin_write, pd_pipe *stdout_read, char *error,
                         size_t capacity) {
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE input_read = NULL, input_write = NULL, output_read = NULL, output_write = NULL;
    if (!CreatePipe(&input_read, &input_write, &inherit, 0)) {
        set_error(error, capacity, "worker stdin", GetLastError());
        return NULL;
    }
    if (!CreatePipe(&output_read, &output_write, &inherit, 0)) {
        DWORD code = GetLastError();
        CloseHandle(input_read);
        CloseHandle(input_write);
        set_error(error, capacity, "worker stdout", code);
        return NULL;
    }
    SetHandleInformation(input_write, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(output_read, HANDLE_FLAG_INHERIT, 0);

    wchar_t *program = resolve_program(options->program);
    wbuffer line = {0};
    wchar_t *quoted = wide(options->program);
    append_argument(&line, quoted, true);
    free(quoted);
    for (size_t i = 0; i < options->argument_count; i++) {
        wpush_char(&line, L' ');
        wchar_t *arg = wide(options->arguments[i]);
        append_argument(&line, arg, false);
        free(arg);
    }
    wchar_t *environment = environment_block(options);
    wchar_t *directory = options->working_directory ? wide(options->working_directory) : NULL;

    STARTUPINFOW startup;
    memset(&startup, 0, sizeof startup);
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input_read;
    startup.hStdOutput = output_write;
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION info;
    memset(&info, 0, sizeof info);
    pthread_mutex_lock(&spawn_lock);
    BOOL started = CreateProcessW(program, line.ptr, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                  environment, directory, &startup, &info);
    DWORD code = GetLastError();
    pthread_mutex_unlock(&spawn_lock);
    free(program);
    free(line.ptr);
    free(environment);
    free(directory);
    CloseHandle(input_read);
    CloseHandle(output_write);
    if (!started) {
        CloseHandle(input_write);
        CloseHandle(output_read);
        set_error(error, capacity, options->program, code);
        return NULL;
    }
    CloseHandle(info.hThread);
    pd_child *child = pd_xcalloc(1, sizeof *child);
    child->process = info.hProcess;
    *stdin_write = (pd_pipe)input_write;
    *stdout_read = (pd_pipe)output_read;
    return child;
}

bool pd_child_try_wait(pd_child *child) {
    if (!child->reaped && WaitForSingleObject(child->process, 0) != WAIT_TIMEOUT) {
        child->reaped = true;
    }
    return child->reaped;
}

void pd_child_kill(pd_child *child) {
    if (child->reaped) {
        return;
    }
    TerminateProcess(child->process, 1);
    WaitForSingleObject(child->process, INFINITE);
    child->reaped = true;
}

void pd_child_set_background(pd_child *child, bool background) {
    (void)child;
    (void)background;
}

void pd_child_free(pd_child *child) {
    if (child) {
        CloseHandle(child->process);
        free(child);
    }
}

long pd_pipe_read(pd_pipe pipe_end, void *buffer, size_t len) {
    DWORD got = 0;
    DWORD want = len > 0x40000000u ? 0x40000000u : (DWORD)len;
    if (!ReadFile((HANDLE)pipe_end, buffer, want, &got, NULL)) {
        /* The writer closed its end: the end of the stream. */
        return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
    }
    return (long)got;
}

bool pd_pipe_write_all(pd_pipe pipe_end, const void *bytes, size_t len) {
    const uint8_t *at = bytes;
    while (len > 0) {
        DWORD written = 0;
        DWORD chunk = len > 0x40000000u ? 0x40000000u : (DWORD)len;
        if (!WriteFile((HANDLE)pipe_end, at, chunk, &written, NULL)) {
            return false;
        }
        at += written;
        len -= written;
    }
    return true;
}

void pd_pipe_close(pd_pipe pipe_end) {
    if (pipe_end != PD_PIPE_NONE) {
        CloseHandle((HANDLE)pipe_end);
    }
}


long pd_process_id(void) { return (long)GetCurrentProcessId(); }

static bool is_directory(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool pd_make_dirs(const char *path) {
    wchar_t *copy = wide(path);
    /* Prefixes (`C:`, `\\server`) fail harmlessly; only the result counts. */
    for (wchar_t *p = copy + 1; *p; p++) {
        if (*p == L'/' || *p == L'\\') {
            wchar_t saved = *p;
            *p = 0;
            if (!is_directory(copy)) {
                CreateDirectoryW(copy, NULL);
            }
            *p = saved;
        }
    }
    bool ok = CreateDirectoryW(copy, NULL) || is_directory(copy);
    free(copy);
    return ok;
}

static void remove_tree_wide(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
            RemoveDirectoryW(path);
        } else {
            DeleteFileW(path);
        }
        return;
    }
    wbuffer pattern = {0};
    wpush(&pattern, path, wcslen(path));
    wpush(&pattern, L"\\*", 2);
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern.ptr, &found);
    free(pattern.ptr);
    if (search != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(found.cFileName, L".") == 0 || wcscmp(found.cFileName, L"..") == 0) {
                continue;
            }
            wbuffer child = {0};
            wpush(&child, path, wcslen(path));
            wpush_char(&child, L'\\');
            wpush(&child, found.cFileName, wcslen(found.cFileName));
            remove_tree_wide(child.ptr);
            free(child.ptr);
        } while (FindNextFileW(search, &found));
        FindClose(search);
    }
    RemoveDirectoryW(path);
}

void pd_remove_tree(const char *path) {
    wchar_t *target = wide(path);
    remove_tree_wide(target);
    free(target);
}

bool pd_replace_file(const char *temporary, const char *path, const uint8_t *bytes, size_t len) {
    wchar_t *from = wide(temporary);
    wchar_t *to = wide(path);
    bool ok = false;
    HANDLE file = CreateFileW(from, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        bool written = pd_pipe_write_all((pd_pipe)file, bytes, len) && FlushFileBuffers(file);
        CloseHandle(file);
        /* fs::rename: MoveFileExW replacing the target. */
        ok = written && MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) {
            DeleteFileW(from);
        }
    }
    if (!ok) {
        errno = EIO;
    }
    free(from);
    free(to);
    return ok;
}

char *pd_temporary_directory(void) {
    wchar_t buffer[MAX_PATH + 2];
    DWORD len = GetTempPathW(MAX_PATH + 2, buffer);
    if (len == 0 || len > MAX_PATH + 1) {
        return pd_xstrndup(".", 1);
    }
    while (len > 1 && (buffer[len - 1] == L'\\' || buffer[len - 1] == L'/')) {
        len--;
    }
    return narrow(buffer, len);
}

FILE *pd_stdout_stream(void) {
    int fd = _dup(1);
    if (fd < 0) {
        return NULL;
    }
    _setmode(fd, _O_BINARY);
    return _fdopen(fd, "wb");
}

#endif

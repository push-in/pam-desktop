/* Small platform modules (modules/system.rs): device status, permissions,
 * deep links, cache accounting, background tokens, the toast fallback and
 * the process environment (locale, time zone, opening URLs). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_core_modules.h"
#include "pd_thread.h"
#include "pd_unicode.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>
extern char **environ;
#endif

static pd_str trim(pd_str text) {
    size_t start = 0, end = text.len;
    while (start < end) {
        size_t next = start;
        if (!pd_char_is_whitespace(pd_utf8_next(text.ptr, end, &next))) {
            break;
        }
        start = next;
    }
    while (end > start) {
        size_t before = end;
        if (!pd_char_is_whitespace(pd_utf8_prev(text.ptr, &before))) {
            break;
        }
        end = before;
    }
    return pd_str_make(text.ptr + start, end - start);
}

/* "<prefix><name>" failure. */
static void fail_unknown(pd_reply reply, const char *prefix, pd_str name) {
    pd_string message = {0};
    pd_string_push(&message, prefix, strlen(prefix));
    pd_string_push_str(&message, name);
    char *text = pd_string_finish(&message);
    pd_reply_failure(reply, text);
    free(text);
}

/* ---- device ---------------------------------------------------------------------- */

pd_wiremap pd_device_status_map_of(pd_device_status status) {
    pd_wiremap map = {0};
    pd_wiremap_insert_float(&map, "batteryLevel", status.battery_level);
    pd_wiremap_insert_boolean(&map, "charging", status.charging);
    pd_wiremap_insert_integer(&map, "networkType", status.network);
    pd_wiremap_insert_boolean(&map, "expensiveNetwork", status.network == PD_NETWORK_CELLULAR);
    pd_wiremap_insert_boolean(&map, "lowPowerMode", status.low_power);
    return map;
}

pd_wiremap pd_device_status_map(void) { return pd_device_status_map_of(pd_probe_status()); }

static uint8_t *device_status_bytes(size_t *len) {
    pd_wiremap map = pd_device_status_map();
    uint8_t *bytes = pd_wiremap_encode(&map, len);
    pd_wiremap_free(&map);
    return bytes;
}

typedef struct subscription {
    int64_t id;
    uint64_t interval_ms;
    uint8_t *delivered; /* NULL before the first read */
    size_t delivered_len;
    bool has_waiter;
    pd_reply waiter;
} subscription;

typedef struct device_state {
    pd_mutex lock;
    subscription *items;
    size_t len, cap;
    int64_t next;
    bool polling;
    size_t references;
} device_state;

typedef struct device_module {
    pd_host_module base;
    device_state *state;
} device_module;

static void device_state_release(device_state *s) {
    pd_mutex_lock(&s->lock);
    bool last = --s->references == 0;
    pd_mutex_unlock(&s->lock);
    if (!last) {
        return;
    }
    for (size_t i = 0; i < s->len; i++) {
        free(s->items[i].delivered);
        if (s->items[i].has_waiter) {
            pd_reply_drop(s->items[i].waiter);
        }
    }
    free(s->items);
    pd_mutex_destroy(&s->lock);
    free(s);
}

static bool same_status(const subscription *item, const uint8_t *status, size_t len) {
    return item->delivered && item->delivered_len == len && memcmp(item->delivered, status, len) == 0;
}

static void deliver_status(subscription *item, const uint8_t *status, size_t len) {
    free(item->delivered);
    item->delivered = pd_xmalloc(len ? len : 1);
    memcpy(item->delivered, status, len);
    item->delivered_len = len;
}

static void device_poll(void *argument) {
    device_state *s = argument;
    for (;;) {
        pd_mutex_lock(&s->lock);
        if (s->len == 0) {
            s->polling = false;
            pd_mutex_unlock(&s->lock);
            device_state_release(s);
            return;
        }
        size_t len = 0;
        uint8_t *status = device_status_bytes(&len);
        uint64_t interval = UINT64_MAX;
        for (size_t i = 0; i < s->len; i++) {
            subscription *item = &s->items[i];
            if (!same_status(item, status, len) && item->has_waiter) {
                item->has_waiter = false;
                deliver_status(item, status, len);
                pd_reply_send(item->waiter, PD_MODULE_SUCCESS, status, len);
            }
            interval = item->interval_ms < interval ? item->interval_ms : interval;
        }
        free(status);
        pd_mutex_unlock(&s->lock);
        pd_sleep_ms(interval == UINT64_MAX ? 1000 : interval);
    }
}

static void device_ensure_polling(device_state *s) {
    pd_mutex_lock(&s->lock);
    if (s->polling) {
        pd_mutex_unlock(&s->lock);
        return;
    }
    s->polling = true;
    s->references++;
    if (!pd_thread_spawn("pam-device", device_poll, s)) {
        /* Rust keeps `polling` set when the spawn fails. */
        s->references--;
    }
    pd_mutex_unlock(&s->lock);
}

static subscription *find_subscription(device_state *s, int64_t id, size_t *index) {
    for (size_t i = 0; i < s->len; i++) {
        if (s->items[i].id == id) {
            if (index) {
                *index = i;
            }
            return &s->items[i];
        }
    }
    return NULL;
}

static void device_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    device_state *s = ((device_module *)self)->state;
    pd_wiremap request;
    const char *error = NULL;
    if (!pd_request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    if (pd_str_eq_c(method, "status")) {
        pd_wiremap status = pd_device_status_map();
        pd_reply_map(reply, &status);
        pd_wiremap_free(&status);
    } else if (pd_str_eq_c(method, "watch")) {
        int64_t interval = 1000;
        pd_wiremap_integer(&request, "intervalMs", &interval);
        interval = interval < 250 ? 250 : interval > 60000 ? 60000 : interval;
        pd_mutex_lock(&s->lock);
        s->next++;
        int64_t id = s->next;
        subscription item = {id, (uint64_t)interval, NULL, 0, false, {0}};
        PD_VEC_PUSH(s->items, s->len, s->cap, item);
        pd_mutex_unlock(&s->lock);
        device_ensure_polling(s);
        pd_wiremap answer = {0};
        pd_wiremap_insert_integer(&answer, "subscription", id);
        pd_reply_map(reply, &answer);
        pd_wiremap_free(&answer);
    } else if (pd_str_eq_c(method, "next")) {
        int64_t id;
        if (!pd_wiremap_integer(&request, "subscription", &id)) {
            pd_reply_failure(reply, "Missing device subscription");
        } else {
            pd_mutex_lock(&s->lock);
            subscription *item = find_subscription(s, id, NULL);
            if (!item) {
                pd_mutex_unlock(&s->lock);
                pd_reply_failure(reply, "Unknown device subscription");
            } else if (item->has_waiter) {
                pd_mutex_unlock(&s->lock);
                pd_reply_failure(reply, "Observation already has a pending read");
            } else {
                size_t status_len = 0;
                uint8_t *status = device_status_bytes(&status_len);
                if (same_status(item, status, status_len)) {
                    /* Nothing new: park until the status changes. */
                    item->has_waiter = true;
                    item->waiter = reply;
                } else {
                    deliver_status(item, status, status_len);
                    pd_reply_send(reply, PD_MODULE_SUCCESS, status, status_len);
                }
                free(status);
                pd_mutex_unlock(&s->lock);
            }
        }
    } else if (pd_str_eq_c(method, "stop")) {
        int64_t id;
        if (!pd_wiremap_integer(&request, "subscription", &id)) {
            pd_reply_failure(reply, "Missing device subscription");
        } else {
            pd_mutex_lock(&s->lock);
            size_t index;
            subscription *item = find_subscription(s, id, &index);
            bool had_waiter = false;
            pd_reply waiter = {0};
            if (item) {
                had_waiter = item->has_waiter;
                waiter = item->waiter;
                free(item->delivered);
                s->items[index] = s->items[--s->len];
            }
            pd_mutex_unlock(&s->lock);
            if (had_waiter) {
                pd_reply_failure(waiter, "Observation stopped");
            }
            pd_reply_done(reply);
        }
    } else {
        fail_unknown(reply, "Unknown device method ", method);
    }
    pd_wiremap_free(&request);
}

static void device_clear(device_state *s) {
    pd_mutex_lock(&s->lock);
    for (size_t i = 0; i < s->len; i++) {
        free(s->items[i].delivered);
        if (s->items[i].has_waiter) {
            pd_reply_drop(s->items[i].waiter);
        }
    }
    s->len = 0;
    pd_mutex_unlock(&s->lock);
}

static void device_reset(pd_host_module *self) { device_clear(((device_module *)self)->state); }

static void device_free(pd_host_module *self) {
    device_module *module = (device_module *)self;
    /* Rust keeps polling while subscriptions remain after the module is
     * dropped; here the subscriptions go with it so the thread ends. */
    device_clear(module->state);
    device_state_release(module->state);
    free(module);
}

pd_host_module *pd_device_module_new(void) {
    device_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = device_call;
    module->base.reset = device_reset;
    module->base.free = device_free;
    module->state = pd_xcalloc(1, sizeof *module->state);
    pd_mutex_init(&module->state->lock);
    module->state->references = 1;
    return &module->base;
}

/* ---- permissions ------------------------------------------------------------------ */

static void permissions_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len,
                             pd_reply reply) {
    (void)self;
    pd_wiremap request;
    const char *error = NULL;
    if (!pd_request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    pd_wiremap answer = {0};
    if (pd_str_eq_c(method, "status") || pd_str_eq_c(method, "request")) {
        int64_t kind;
        if (!pd_wiremap_integer(&request, "kind", &kind)) {
            pd_reply_failure(reply, "Missing permission kind");
        } else if (kind >= 1 && kind <= 9) {
            pd_wiremap_insert_integer(&answer, "status", 1);
            pd_wiremap_insert_boolean(&answer, "canAskAgain", false);
            pd_reply_map(reply, &answer);
        } else {
            char message[64];
            snprintf(message, sizeof message, "Unknown permission kind %lld", (long long)kind);
            pd_reply_failure(reply, message);
        }
    } else if (pd_str_eq_c(method, "shouldShowRationale")) {
        pd_wiremap_insert_boolean(&answer, "show", false);
        pd_reply_map(reply, &answer);
    } else if (pd_str_eq_c(method, "openSettings")) {
        pd_reply_done(reply);
    } else {
        fail_unknown(reply, "Unknown permissions method ", method);
    }
    pd_wiremap_free(&answer);
    pd_wiremap_free(&request);
}

static void plain_free(pd_host_module *self) { free(self); }

pd_host_module *pd_permissions_module_new(void) {
    pd_host_module *module = pd_xcalloc(1, sizeof *module);
    module->call = permissions_call;
    module->free = plain_free;
    return module;
}

/* ---- linking -------------------------------------------------------------------- */

#define MAX_PENDING_LINKS 32
#define MAX_LINK_BYTES 8192

typedef struct linking_module {
    pd_host_module base;
    pd_mutex lock;
    char *initial; /* NULL: none (or already read) */
    pd_string pending[MAX_PENDING_LINKS];
    size_t head, count;
    bool has_waiter;
    pd_reply waiter;
} linking_module;

static void reply_url(pd_reply reply, pd_str url) {
    pd_wiremap answer = {0};
    pd_wiremap_insert_text(&answer, "url", url);
    pd_reply_map(reply, &answer);
    pd_wiremap_free(&answer);
}

void pd_linking_deliver(pd_host_module *self, pd_str url) {
    linking_module *module = (linking_module *)self;
    url = trim(url);
    if (url.len == 0 || url.len > MAX_LINK_BYTES) {
        return;
    }
    pd_mutex_lock(&module->lock);
    if (module->has_waiter) {
        module->has_waiter = false;
        reply_url(module->waiter, url);
    } else {
        if (module->count == MAX_PENDING_LINKS) {
            pd_string_free(&module->pending[module->head]);
            module->head = (module->head + 1) % MAX_PENDING_LINKS;
            module->count--;
        }
        pd_string *slot = &module->pending[(module->head + module->count) % MAX_PENDING_LINKS];
        memset(slot, 0, sizeof *slot);
        pd_string_push_str(slot, url);
        module->count++;
    }
    pd_mutex_unlock(&module->lock);
}

static void linking_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    (void)payload;
    (void)len;
    linking_module *module = (linking_module *)self;
    pd_mutex_lock(&module->lock);
    if (pd_str_eq_c(method, "initialUrl")) {
        /* Consumed by the first read. */
        char *initial = module->initial;
        module->initial = NULL;
        reply_url(reply, pd_str_c(initial ? initial : ""));
        free(initial);
    } else if (pd_str_eq_c(method, "nextUrl")) {
        if (module->count > 0) {
            pd_string url = module->pending[module->head];
            module->head = (module->head + 1) % MAX_PENDING_LINKS;
            module->count--;
            reply_url(reply, pd_string_view(&url));
            pd_string_free(&url);
        } else if (module->has_waiter) {
            pd_reply_failure(reply, "Only one deep-link listener can wait at a time");
        } else {
            module->has_waiter = true;
            module->waiter = reply;
        }
    } else {
        fail_unknown(reply, "Unknown linking method ", method);
    }
    pd_mutex_unlock(&module->lock);
}

static void linking_reset(pd_host_module *self) {
    linking_module *module = (linking_module *)self;
    pd_mutex_lock(&module->lock);
    /* The parked listener belongs to the previous worker. */
    if (module->has_waiter) {
        module->has_waiter = false;
        pd_reply_drop(module->waiter);
    }
    pd_mutex_unlock(&module->lock);
}

static void linking_free(pd_host_module *self) {
    linking_module *module = (linking_module *)self;
    linking_reset(self);
    for (size_t i = 0; i < module->count; i++) {
        pd_string_free(&module->pending[(module->head + i) % MAX_PENDING_LINKS]);
    }
    free(module->initial);
    pd_mutex_destroy(&module->lock);
    free(module);
}

pd_host_module *pd_linking_new(const char *launch_url) {
    linking_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = linking_call;
    module->base.reset = linking_reset;
    module->base.free = linking_free;
    pd_mutex_init(&module->lock);
    if (launch_url && trim(pd_str_c(launch_url)).len > 0) {
        module->initial = pd_xstrndup(launch_url, strlen(launch_url));
    }
    return &module->base;
}

bool pd_can_open_url(pd_str url) {
    const char *colon = url.len ? memchr(url.ptr, ':', url.len) : NULL;
    if (!colon) {
        return false;
    }
    size_t scheme_len = (size_t)(colon - url.ptr);
    if (url.len - scheme_len - 1 == 0) {
        return false;
    }
    char scheme[8];
    if (scheme_len >= sizeof scheme) {
        return false;
    }
    for (size_t i = 0; i < scheme_len; i++) {
        char c = url.ptr[i];
        scheme[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    scheme[scheme_len] = 0;
    return strcmp(scheme, "https") == 0 || strcmp(scheme, "http") == 0 || strcmp(scheme, "mailto") == 0 ||
           strcmp(scheme, "tel") == 0 || strcmp(scheme, "geo") == 0;
}

static char *owned(const char *text) { return pd_xstrndup(text, strlen(text)); }

#if defined(_WIN32)
char *pd_open_url(pd_str url) {
    if (!pd_can_open_url(url)) {
        return owned("Unsupported URL scheme");
    }
    /* `rundll32` avoids the shell: the URL is never parsed as a command line. */
    pd_string line = {0};
    pd_string_push(&line, "rundll32 url.dll,FileProtocolHandler \"", 38);
    for (size_t i = 0; i < url.len; i++) {
        if (url.ptr[i] == '"') {
            pd_string_push(&line, "\\\"", 2);
        } else {
            pd_string_push(&line, url.ptr + i, 1);
        }
    }
    pd_string_push(&line, "\"", 1);
    int count = MultiByteToWideChar(CP_UTF8, 0, line.ptr, -1, NULL, 0);
    wchar_t *wide = pd_xmalloc(sizeof(wchar_t) * (size_t)(count > 0 ? count : 1));
    MultiByteToWideChar(CP_UTF8, 0, line.ptr, -1, wide, count);
    pd_string_free(&line);
    STARTUPINFOW startup;
    memset(&startup, 0, sizeof startup);
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process;
    BOOL ok = CreateProcessW(NULL, wide, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process);
    free(wide);
    if (!ok) {
        return owned("Cannot open URL");
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return NULL;
}
#else
/* `Command::spawn`, not waited for (as Rust drops the `Child`). */
static int spawn(const char *program, char *const arguments[], bool quiet, char *const *environment) {
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (quiet) {
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    }
    pid_t pid;
    int failed = posix_spawnp(&pid, program, &actions, NULL, arguments, environment);
    posix_spawn_file_actions_destroy(&actions);
    return failed;
}

char *pd_open_url(pd_str url) {
    if (!pd_can_open_url(url)) {
        return owned("Unsupported URL scheme");
    }
    char *target = pd_xstrndup(url.ptr, url.len);
    int failed;
#if defined(__APPLE__)
    char *const arguments[] = {"open", target, NULL};
    failed = spawn("open", arguments, true, environ);
#else
    char *const arguments[] = {"xdg-open", target, NULL};
    failed = spawn("xdg-open", arguments, false, environ);
    if (failed == 0) {
        free(target);
        return NULL;
    }
    if (failed != ENOENT) {
        free(target);
        return pd_io_error_text(failed);
    }
    /* `gio open` with GIO_USE_PORTALS=1 added to the environment. */
    size_t count = 0;
    while (environ[count]) {
        count++;
    }
    char **environment = pd_xcalloc(count + 2, sizeof *environment);
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        if (strncmp(environ[i], "GIO_USE_PORTALS=", 16) != 0) {
            environment[used++] = environ[i];
        }
    }
    environment[used++] = "GIO_USE_PORTALS=1";
    char *const fallback[] = {"gio", "open", target, NULL};
    failed = spawn("gio", fallback, true, environment);
    free(environment);
#endif
    free(target);
    return failed == 0 ? NULL : owned("Cannot open URL");
}
#endif

/* ---- cache ---------------------------------------------------------------------- */

#define SHARES_DIRECTORY "pam-incoming-shares"

#if defined(_WIN32)
static wchar_t *wide_of(const char *path) {
    int count = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t *wide = pd_xmalloc(sizeof(wchar_t) * (size_t)(count > 0 ? count : 1));
    if (count <= 0 || MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, count) <= 0) {
        wide[0] = 0;
    }
    return wide;
}
static char *narrow_of(const wchar_t *wide) {
    int count = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char *text = pd_xmalloc((size_t)(count > 0 ? count : 1));
    if (count <= 0 || WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, count, NULL, NULL) <= 0) {
        text[0] = 0;
    }
    return text;
}
#endif

/* Calls `each` for every entry of `directory` (not `.`/`..`) with its path,
 * whether it is a directory (not following links) and its length. */
static void each_entry(const char *directory, void (*each)(void *context, const char *path, bool dir, uint64_t len),
                       void *context) {
#if defined(_WIN32)
    char *pattern = pd_path_join(directory, "*");
    wchar_t *wide = wide_of(pattern);
    free(pattern);
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileW(wide, &data);
    free(wide);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) {
            continue;
        }
        char *name = narrow_of(data.cFileName);
        char *path = pd_path_join(directory, name);
        free(name);
        bool dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                   (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
        each(context, path, dir, ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow);
        free(path);
    } while (FindNextFileW(find, &data));
    FindClose(find);
#else
    DIR *entries = opendir(directory);
    if (!entries) {
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(entries)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char *path = pd_path_join(directory, entry->d_name);
        struct stat info;
        if (lstat(path, &info) == 0) {
            each(context, path, S_ISDIR(info.st_mode), (uint64_t)info.st_size);
        }
        free(path);
    }
    closedir(entries);
#endif
}

typedef struct usage {
    int64_t files, bytes;
    char **stack;
    size_t len, cap;
} usage;

static void count_entry(void *context, const char *path, bool dir, uint64_t len) {
    usage *u = context;
    if (dir) {
        char *copy = pd_xstrndup(path, strlen(path));
        PD_VEC_PUSH(u->stack, u->len, u->cap, copy);
    } else {
        u->files++;
        u->bytes += len > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)len;
    }
}

static void directory_usage(const char *root, const char *name, int64_t *files, int64_t *bytes) {
    usage u = {0};
    char *start = pd_path_join(root, name);
    PD_VEC_PUSH(u.stack, u.len, u.cap, start);
    while (u.len > 0) {
        char *current = u.stack[--u.len];
        each_entry(current, count_entry, &u);
        free(current);
    }
    free(u.stack);
    *files = u.files;
    *bytes = u.bytes;
}

static void remove_entry(void *context, const char *path, bool dir, uint64_t len);

/* `fs::remove_dir_all` (links are removed, never followed). */
static void remove_dir_all(const char *path) {
    each_entry(path, remove_entry, NULL);
#if defined(_WIN32)
    wchar_t *wide = wide_of(path);
    RemoveDirectoryW(wide);
    free(wide);
#else
    rmdir(path);
#endif
}

static void remove_file(const char *path) {
#if defined(_WIN32)
    wchar_t *wide = wide_of(path);
    DeleteFileW(wide);
    free(wide);
#else
    unlink(path);
#endif
}

static void remove_entry(void *context, const char *path, bool dir, uint64_t len) {
    (void)context;
    (void)len;
    if (dir) {
        remove_dir_all(path);
    } else {
        remove_file(path);
    }
}

static bool is_directory(const char *path) {
#if defined(_WIN32)
    wchar_t *wide = wide_of(path);
    DWORD attributes = GetFileAttributesW(wide);
    free(wide);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

static bool path_exists(const char *path) {
#if defined(_WIN32)
    wchar_t *wide = wide_of(path);
    DWORD attributes = GetFileAttributesW(wide);
    free(wide);
    return attributes != INVALID_FILE_ATTRIBUTES;
#else
    struct stat info;
    return stat(path, &info) == 0;
#endif
}

typedef struct cache_module {
    pd_host_module base;
    char *root;
} cache_module;

static pd_wiremap cache_usage(const cache_module *cache, int64_t freed) {
    int64_t image_files, image_bytes, media_files, media_bytes, share_files, share_bytes;
    directory_usage(cache->root, PD_IMAGE_CACHE_DIRECTORY, &image_files, &image_bytes);
    directory_usage(cache->root, PD_MEDIA_CACHE_DIRECTORY, &media_files, &media_bytes);
    directory_usage(cache->root, SHARES_DIRECTORY, &share_files, &share_bytes);
    pd_wiremap map = {0};
    pd_wiremap_insert_integer(&map, "fileCount", image_files + media_files + share_files);
    pd_wiremap_insert_integer(&map, "imageBytes", image_bytes);
    pd_wiremap_insert_integer(&map, "mediaBytes", media_bytes);
    pd_wiremap_insert_integer(&map, "temporaryBytes", share_bytes);
    pd_wiremap_insert_integer(&map, "totalBytes", image_bytes + media_bytes + share_bytes);
    pd_wiremap_insert_integer(&map, "freedBytes", freed > 0 ? freed : 0);
    return map;
}

static int64_t cache_total(const cache_module *cache) {
    static const char *const names[] = {PD_IMAGE_CACHE_DIRECTORY, PD_MEDIA_CACHE_DIRECTORY, SHARES_DIRECTORY};
    int64_t total = 0;
    for (size_t i = 0; i < 3; i++) {
        int64_t files, bytes;
        directory_usage(cache->root, names[i], &files, &bytes);
        total += bytes;
    }
    return total;
}

/* `Path::with_extension("pin")` and `extension() == "pin"`. */
static bool pinned(const char *path) {
    const char *slash = strrchr(path, '/');
#if defined(_WIN32)
    const char *backslash = strrchr(path, '\\');
    if (backslash && (!slash || backslash > slash)) {
        slash = backslash;
    }
#endif
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    bool has_extension = dot && dot != base;
    if (has_extension && strcmp(dot + 1, "pin") == 0) {
        return true;
    }
    size_t stem = has_extension ? (size_t)(dot - path) : strlen(path);
    char *pin = pd_xmalloc(stem + 5);
    memcpy(pin, path, stem);
    memcpy(pin + stem, ".pin", 5);
    bool found = path_exists(pin);
    free(pin);
    return found;
}

typedef struct media_entries {
    char **paths;
    size_t len, cap;
} media_entries;

static void collect_entry(void *context, const char *path, bool dir, uint64_t len) {
    (void)dir;
    (void)len;
    media_entries *list = context;
    char *copy = pd_xstrndup(path, strlen(path));
    PD_VEC_PUSH(list->paths, list->len, list->cap, copy);
}

static void cache_clear(const cache_module *cache, bool preserve_offline) {
    char *images = pd_path_join(cache->root, PD_IMAGE_CACHE_DIRECTORY);
    char *shares = pd_path_join(cache->root, SHARES_DIRECTORY);
    char *media = pd_path_join(cache->root, PD_MEDIA_CACHE_DIRECTORY);
    remove_dir_all(images);
    remove_dir_all(shares);
    if (!preserve_offline) {
        remove_dir_all(media);
    } else {
        /* Media pinned for offline use (`<name>.media` with a `<name>.pin`) stays. */
        media_entries list = {0};
        each_entry(media, collect_entry, &list);
        for (size_t i = 0; i < list.len; i++) {
            if (!pinned(list.paths[i])) {
                if (is_directory(list.paths[i])) {
                    remove_dir_all(list.paths[i]);
                } else {
                    remove_file(list.paths[i]);
                }
            }
            free(list.paths[i]);
        }
        free(list.paths);
    }
    free(images);
    free(shares);
    free(media);
}

static void cache_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    cache_module *cache = (cache_module *)self;
    pd_wiremap request;
    const char *error = NULL;
    if (!pd_request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    if (pd_str_eq_c(method, "usage")) {
        pd_wiremap answer = cache_usage(cache, 0);
        pd_reply_map(reply, &answer);
        pd_wiremap_free(&answer);
    } else if (pd_str_eq_c(method, "clear")) {
        int64_t before = cache_total(cache);
        bool preserve = true;
        pd_wiremap_boolean(&request, "preserveOffline", &preserve);
        cache_clear(cache, preserve);
        pd_wiremap answer = cache_usage(cache, before - cache_total(cache));
        pd_reply_map(reply, &answer);
        pd_wiremap_free(&answer);
    } else {
        fail_unknown(reply, "Unknown cache method ", method);
    }
    pd_wiremap_free(&request);
}

static void cache_free(pd_host_module *self) {
    cache_module *cache = (cache_module *)self;
    free(cache->root);
    free(cache);
}

pd_host_module *pd_cache_module_new(const char *cache_directory) {
    cache_module *cache = pd_xcalloc(1, sizeof *cache);
    cache->base.call = cache_call;
    cache->base.free = cache_free;
    cache->root = owned(cache_directory);
    return &cache->base;
}

/* ---- background, toast ------------------------------------------------------------ */

typedef struct background_module {
    pd_host_module base;
    int64_t next;
} background_module;

static void background_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len,
                            pd_reply reply) {
    background_module *module = (background_module *)self;
    pd_wiremap request;
    const char *error = NULL;
    if (!pd_request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    if (pd_str_eq_c(method, "begin")) {
        module->next++;
        pd_wiremap answer = {0};
        pd_wiremap_insert_integer(&answer, "token", module->next);
        pd_reply_map(reply, &answer);
        pd_wiremap_free(&answer);
    } else if (pd_str_eq_c(method, "end")) {
        int64_t token;
        if (pd_wiremap_integer(&request, "token", &token)) {
            pd_reply_done(reply);
        } else {
            pd_reply_failure(reply, "Missing background token");
        }
    } else {
        fail_unknown(reply, "Unknown background method ", method);
    }
    pd_wiremap_free(&request);
}

pd_host_module *pd_background_module_new(void) {
    background_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = background_call;
    module->base.free = plain_free;
    return &module->base;
}

static void toast_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    (void)self;
    (void)method;
    (void)payload;
    (void)len;
    pd_reply_done(reply);
}

pd_host_module *pd_toast_module_new(void) {
    pd_host_module *module = pd_xcalloc(1, sizeof *module);
    module->call = toast_call;
    module->free = plain_free;
    return module;
}

/* ---- environment ------------------------------------------------------------------ */

char *pd_locale_tag(void) {
    pd_string raw = pd_system_locale();
    size_t end = 0;
    while (end < raw.len && raw.ptr[end] != '.' && raw.ptr[end] != '@') {
        end++;
    }
    char *tag;
    if (end == 0) {
        tag = owned("en-US");
    } else {
        tag = pd_xstrndup(raw.ptr, end);
        for (size_t i = 0; i < end; i++) {
            if (tag[i] == '_') {
                tag[i] = '-';
            }
        }
    }
    pd_string_free(&raw);
    return tag;
}

char *pd_time_zone(void) {
    const char *zone = getenv("TZ");
    if (zone && pd_utf8_valid(zone, strlen(zone))) {
        while (*zone == ':') {
            zone++;
        }
        if (*zone && *zone != '/') {
            return owned(zone);
        }
    }
#if !defined(_WIN32)
    char target[4096];
    ssize_t n = readlink("/etc/localtime", target, sizeof target - 1);
    if (n > 0) {
        target[n] = 0;
        const char *at = strstr(target, "zoneinfo/");
        if (at) {
            /* `to_string_lossy` of a valid UTF-8 path is the path itself. */
            return owned(at + 9);
        }
    }
#endif
    uint8_t *bytes = NULL;
    size_t len = 0;
    if (pd_read_file("/etc/timezone", &bytes, &len)) {
        if (pd_utf8_valid((const char *)bytes, len)) {
            pd_str text = trim(pd_str_make((const char *)bytes, len));
            if (text.len > 0) {
                char *result = pd_xstrndup(text.ptr, text.len);
                free(bytes);
                return result;
            }
        }
        free(bytes);
    }
    return owned("UTC");
}

/* ---- registration ------------------------------------------------------------------ */

void pd_core_modules_create(const char *data_directory, const char *cache_directory, const char *launch_url,
                            void (*add)(void *context, const char *name, pd_host_module *module), void *context,
                            pd_host_module **linking) {
    add(context, "timers", pd_timers_module_new());
    add(context, "storage", pd_storage_module_new(data_directory));
    add(context, "device", pd_device_module_new());
    add(context, "permissions", pd_permissions_module_new());
    pd_host_module *link = pd_linking_new(launch_url);
    if (linking) {
        *linking = link;
    }
    add(context, "linking", link);
    add(context, "cache", pd_cache_module_new(cache_directory));
    add(context, "background", pd_background_module_new());
    add(context, "toast", pd_toast_module_new());
}

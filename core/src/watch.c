/* Development file watcher, ported from watch.rs (see pd_watch.h). A save
 * reaches the window in about a quarter of a second: half a poll on
 * average, the settle delay and the worker restart. A scan of a few hundred
 * files costs well under a millisecond. */
#include "pd_watch.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "pd_thread.h"

#define POLL_INTERVAL_MS 150
/* How long the tree must stay unchanged before the reload: editors write in
 * several steps (temporary file, rename, formatter). */
#define SETTLE_INTERVAL_MS 80
#define MAX_DEPTH 12

static const char *const IGNORED_DIRECTORIES[] = {"vendor", "node_modules", "dist", "target",
                                                  "build",  "storage",      "cache", "tmp"};
static const char *const WATCHED_EXTENSIONS[] = {"php", "pam", "json", "css", "svg", "png", "jpg", "ttf"};

/* FNV-1a, 64 bits: any stable hash does (the value never leaves the
 * process; Rust's DefaultHasher is SipHash). */
static uint64_t mix(uint64_t hash, const void *bytes, size_t length) {
    const unsigned char *p = bytes;
    for (size_t i = 0; i < length; i++) {
        hash = (hash ^ p[i]) * 0x100000001b3ULL;
    }
    return hash;
}

static bool listed(const char *name, const char *const *list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (strcmp(name, list[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool watched(const char *name) {
    const char *dot = strrchr(name, '.');
    /* Path::extension: none for ".hidden" or a name without a dot. */
    if (!dot || dot == name) {
        return false;
    }
    return listed(dot + 1, WATCHED_EXTENSIONS, sizeof WATCHED_EXTENSIONS / sizeof *WATCHED_EXTENSIONS);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static uint64_t modified_ns(const struct stat *st) {
#if defined(_WIN32)
    return (uint64_t)st->st_mtime * 1000000000ULL;
#elif defined(__APPLE__)
    return (uint64_t)st->st_mtimespec.tv_sec * 1000000000ULL + (uint64_t)st->st_mtimespec.tv_nsec;
#else
    return (uint64_t)st->st_mtim.tv_sec * 1000000000ULL + (uint64_t)st->st_mtim.tv_nsec;
#endif
}

static uint64_t fingerprint_directory(const char *directory, size_t depth, uint64_t hash) {
    if (depth > MAX_DEPTH) {
        return hash;
    }
    DIR *dir = opendir(directory);
    if (!dir) {
        return hash;
    }
    char **names = NULL;
    size_t count = 0, capacity = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 32;
            names = realloc(names, capacity * sizeof *names);
            if (!names) {
                abort();
            }
        }
        names[count++] = strdup(entry->d_name);
    }
    closedir(dir);
    if (count) {
        qsort(names, count, sizeof *names, by_name);
    }
    size_t base = strlen(directory);
    for (size_t i = 0; i < count; i++) {
        const char *name = names[i];
        size_t length = strlen(name);
        char *path = malloc(base + 1 + length + 1);
        if (!path) {
            abort();
        }
        memcpy(path, directory, base);
        path[base] = '/';
        memcpy(path + base + 1, name, length + 1);
        struct stat st;
        /* DirEntry::file_type does not follow links: a link is neither. */
#if defined(_WIN32)
        bool known = stat(path, &st) == 0;
#else
        bool known = lstat(path, &st) == 0;
#endif
        if (known && S_ISDIR(st.st_mode)) {
            if (name[0] != '.' &&
                !listed(name, IGNORED_DIRECTORIES, sizeof IGNORED_DIRECTORIES / sizeof *IGNORED_DIRECTORIES)) {
                hash = fingerprint_directory(path, depth + 1, hash);
            }
        } else if (known && S_ISREG(st.st_mode) && watched(name)) {
            uint64_t size = (uint64_t)st.st_size, modified = modified_ns(&st);
            hash = mix(hash, name, length + 1);
            hash = mix(hash, &size, sizeof size);
            hash = mix(hash, &modified, sizeof modified);
        }
        free(path);
        free(names[i]);
    }
    free(names);
    return hash;
}

uint64_t pd_watch_fingerprint(char *const *roots, size_t count) {
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < count; i++) {
        hash = fingerprint_directory(roots[i], 0, hash);
    }
    return hash;
}

typedef struct watcher {
    char **roots;
    size_t count;
    pd_inbox *inbox;
} watcher;

static void run(void *data) {
    watcher *w = data;
    uint64_t current = pd_watch_fingerprint(w->roots, w->count);
    for (;;) {
        pd_sleep_ms(POLL_INTERVAL_MS);
        uint64_t next = pd_watch_fingerprint(w->roots, w->count);
        if (next == current) {
            continue;
        }
        /* Editors write in several steps: wait until the tree is quiet. */
        uint64_t settled = next;
        for (;;) {
            pd_sleep_ms(SETTLE_INTERVAL_MS);
            uint64_t again = pd_watch_fingerprint(w->roots, w->count);
            if (again == settled) {
                break;
            }
            settled = again;
        }
        current = settled;
        pd_inbox_post(w->inbox, pd_inbound_new(PD_INBOUND_RELOAD));
    }
}

void pd_watch_start(char *const *roots, size_t count, pd_inbox *inbox) {
    watcher *w = calloc(1, sizeof *w);
    if (!w) {
        abort();
    }
    w->roots = calloc(count ? count : 1, sizeof *w->roots);
    if (!w->roots) {
        abort();
    }
    for (size_t i = 0; i < count; i++) {
        w->roots[i] = strdup(roots[i]);
    }
    w->count = count;
    w->inbox = pd_inbox_retain(inbox);
    if (!pd_thread_spawn("pam-watch", run, w)) {
        /* `let _ = spawn(...)`: no watcher, nothing else changes. */
        pd_inbox_release(w->inbox);
        for (size_t i = 0; i < count; i++) {
            free(w->roots[i]);
        }
        free(w->roots);
        free(w);
    }
}

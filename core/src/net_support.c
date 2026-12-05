/* Shared pieces of the files, http and image modules (see net_internal.h). */
#include "net_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#define open _open
#define close _close
#define read _read
#define write _write
#else
#include <ftw.h>
#include <unistd.h>
#endif

#include "pd_frame_dump.h"
#include "pd_unicode.h"

/* ---- text ------------------------------------------------------------------------ */

bool pd_has_control(pd_str text, bool allow_tab) {
    size_t offset = 0;
    while (offset < text.len) {
        uint32_t c = pd_utf8_next(text.ptr, text.len, &offset);
        if (pd_char_is_control(c) && !(allow_tab && c == '\t')) {
            return true;
        }
    }
    return false;
}

pd_str pd_str_trim(pd_str text) {
    size_t start = 0;
    while (start < text.len) {
        size_t next = start;
        uint32_t c = pd_utf8_next(text.ptr, text.len, &next);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        start = next;
    }
    size_t end = text.len;
    while (end > start) {
        size_t previous = end;
        uint32_t c = pd_utf8_prev(text.ptr, &previous);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = previous;
    }
    return pd_str_make(text.ptr + start, end - start);
}

char *pd_ascii_lower(pd_str text) {
    char *out = pd_xstrndup(text.ptr, text.len);
    for (size_t i = 0; i < text.len; i++) {
        if (out[i] >= 'A' && out[i] <= 'Z') {
            out[i] = (char)(out[i] + 32);
        }
    }
    return out;
}

static char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool pd_str_eq_ignore_ascii_case(pd_str a, pd_str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        if (lower_ascii(a.ptr[i]) != lower_ascii(b.ptr[i])) {
            return false;
        }
    }
    return true;
}

char *pd_str_replace(pd_str text, const char *from, const char *to) {
    pd_string out = {0};
    size_t n = strlen(from), start = 0;
    for (size_t i = 0; n > 0 && i + n <= text.len;) {
        if (memcmp(text.ptr + i, from, n) == 0) {
            pd_string_push(&out, text.ptr + start, i - start);
            pd_string_push(&out, to, strlen(to));
            i += n;
            start = i;
        } else {
            i++;
        }
    }
    pd_string_push(&out, text.ptr + start, text.len - start);
    return pd_string_finish(&out);
}

void pd_string_push_utf8_lossy(pd_string *out, const uint8_t *bytes, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t b = bytes[i];
        size_t need;
        uint8_t low = 0x80, high = 0xBF;
        if (b < 0x80) {
            pd_string_push(out, (const char *)bytes + i, 1);
            i++;
            continue;
        } else if (b >= 0xC2 && b <= 0xDF) {
            need = 1;
        } else if (b >= 0xE0 && b <= 0xEF) {
            need = 2;
            low = b == 0xE0 ? 0xA0 : 0x80;
            high = b == 0xED ? 0x9F : 0xBF;
        } else if (b >= 0xF0 && b <= 0xF4) {
            need = 3;
            low = b == 0xF0 ? 0x90 : 0x80;
            high = b == 0xF4 ? 0x8F : 0xBF;
        } else {
            pd_string_push(out, "\xEF\xBF\xBD", 3);
            i++;
            continue;
        }
        size_t j = 1;
        for (; j <= need && i + j < len; j++) {
            uint8_t c = bytes[i + j];
            uint8_t lo = j == 1 ? low : 0x80, hi = j == 1 ? high : 0xBF;
            if (c < lo || c > hi) {
                break;
            }
        }
        if (j == need + 1) {
            pd_string_push(out, (const char *)bytes + i, need + 1);
            i += need + 1;
        } else {
            pd_string_push(out, "\xEF\xBF\xBD", 3);
            i += j;
        }
    }
}

/* ---- base64 --------------------------------------------------------------------------- */

static const char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void pd_base64_encode(pd_string *out, const uint8_t *bytes, size_t len) {
    char quad[4];
    size_t i = 0;
    for (; i + 3 <= len; i += 3) {
        uint32_t v = (uint32_t)bytes[i] << 16 | (uint32_t)bytes[i + 1] << 8 | bytes[i + 2];
        quad[0] = BASE64[v >> 18];
        quad[1] = BASE64[(v >> 12) & 63];
        quad[2] = BASE64[(v >> 6) & 63];
        quad[3] = BASE64[v & 63];
        pd_string_push(out, quad, 4);
    }
    if (len - i == 1) {
        uint32_t v = (uint32_t)bytes[i] << 16;
        quad[0] = BASE64[v >> 18];
        quad[1] = BASE64[(v >> 12) & 63];
        quad[2] = quad[3] = '=';
        pd_string_push(out, quad, 4);
    } else if (len - i == 2) {
        uint32_t v = (uint32_t)bytes[i] << 16 | (uint32_t)bytes[i + 1] << 8;
        quad[0] = BASE64[v >> 18];
        quad[1] = BASE64[(v >> 12) & 63];
        quad[2] = BASE64[(v >> 6) & 63];
        quad[3] = '=';
        pd_string_push(out, quad, 4);
    }
}

static int base64_value(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

bool pd_base64_decode(pd_str text, uint8_t **bytes, size_t *len) {
    *bytes = NULL;
    *len = 0;
    if (text.len % 4 != 0) {
        return false;
    }
    uint8_t *out = pd_xmalloc(text.len / 4 * 3 + 1);
    size_t n = 0;
    for (size_t i = 0; i < text.len; i += 4) {
        bool last = i + 4 == text.len;
        int v[4];
        size_t pad = 0;
        for (int k = 0; k < 4; k++) {
            char c = text.ptr[i + k];
            if (c == '=' && last && k >= 2) {
                v[k] = 0;
                pad++;
                continue;
            }
            if (pad > 0 || (v[k] = base64_value(c)) < 0) {
                free(out);
                return false;
            }
        }
        uint32_t word = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
        /* Canonical: the bits past the last whole byte are zero. */
        if ((pad == 2 && (v[1] & 15)) || (pad == 1 && (v[2] & 3))) {
            free(out);
            return false;
        }
        out[n++] = (uint8_t)(word >> 16);
        if (pad < 2) {
            out[n++] = (uint8_t)(word >> 8);
        }
        if (pad < 1) {
            out[n++] = (uint8_t)word;
        }
    }
    *bytes = out;
    *len = n;
    return true;
}

/* ---- paths and files ------------------------------------------------------------------- */

bool pd_path_starts_with(const char *path, const char *prefix) {
    size_t n = strlen(prefix);
    while (n > 1 && prefix[n - 1] == '/') {
        n--;
    }
    if (strncmp(path, prefix, n) != 0) {
        return false;
    }
    return path[n] == 0 || path[n] == '/' || (n == 1 && prefix[0] == '/');
}

const char *pd_path_file_name(const char *path) {
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') {
        len--;
    }
    size_t start = len;
    while (start > 0 && path[start - 1] != '/') {
        start--;
    }
    if (start == len || (len - start == 2 && path[start] == '.' && path[start + 1] == '.')) {
        return NULL;
    }
    return path + start; /* our paths carry no trailing separator */
}

char *pd_path_parent(const char *path) {
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') {
        len--;
    }
    if (len == 1 && path[0] == '/') {
        return NULL;
    }
    while (len > 0 && path[len - 1] != '/') {
        len--;
    }
    if (len == 0) {
        return pd_xstrndup("", 0);
    }
    while (len > 1 && path[len - 1] == '/') {
        len--;
    }
    return pd_xstrndup(path, len);
}

char *pd_canonicalize(const char *path) {
#if defined(_WIN32)
    char *full = _fullpath(NULL, path, 0);
    if (full && !pd_exists(full)) {
        free(full);
        errno = ENOENT;
        return NULL;
    }
    return full;
#else
    return realpath(path, NULL);
#endif
}

bool pd_is_file(const char *path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

bool pd_is_dir(const char *path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

bool pd_exists(const char *path) {
    struct stat info;
    return stat(path, &info) == 0;
}

bool pd_file_size(const char *path, uint64_t *size) {
    struct stat info;
    if (stat(path, &info) != 0) {
        return false;
    }
    *size = (uint64_t)info.st_size;
    return true;
}

char *pd_errno_text(void) { return pd_io_error_text(errno); }

long pd_fd_read(void *context, void *buffer, size_t capacity, char **error) {
    int fd = *(int *)context;
    for (;;) {
        long count = (long)read(fd, buffer, capacity > (size_t)INT_MAX ? (size_t)INT_MAX : capacity);
        if (count >= 0) {
            return count;
        }
        if (errno != EINTR) {
            *error = pd_errno_text();
            return -1;
        }
    }
}

bool pd_fd_write(void *context, const void *bytes, size_t len, char **error) {
    int fd = *(int *)context;
    const char *at = bytes;
    while (len > 0) {
        long count = (long)write(fd, at, len > (size_t)INT_MAX ? (size_t)INT_MAX : len);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            *error = pd_errno_text();
            return false;
        }
        if (count == 0) {
            *error = pd_xstrndup("failed to write whole buffer", 28);
            return false;
        }
        at += count;
        len -= (size_t)count;
    }
    return true;
}

bool pd_fd_sync(int fd) {
#if defined(_WIN32)
    return _commit(fd) == 0;
#elif defined(__APPLE__)
    return fcntl(fd, F_FULLFSYNC) == 0 || fsync(fd) == 0;
#else
    return fsync(fd) == 0;
#endif
}

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

int pd_create_new(const char *path) { return open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_BINARY, 0666); }

int pd_open_read(const char *path) { return open(path, O_RDONLY | O_CLOEXEC | O_BINARY); }

void pd_close(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

bool pd_staged_create(pd_staged *staged, char *path) {
    staged->path = NULL;
    staged->fd = pd_create_new(path);
    if (staged->fd < 0) {
        int saved = errno;
        free(path);
        errno = saved;
        return false;
    }
    staged->path = path;
    return true;
}

bool pd_staged_publish(pd_staged *staged, const char *target) {
    pd_close(staged->fd);
    staged->fd = -1;
    if (rename(staged->path, target) != 0) {
        return false;
    }
    free(staged->path);
    staged->path = NULL;
    return true;
}

void pd_staged_keep(pd_staged *staged) {
    pd_close(staged->fd);
    staged->fd = -1;
    free(staged->path);
    staged->path = NULL;
}

void pd_staged_drop(pd_staged *staged) {
    pd_close(staged->fd);
    staged->fd = -1;
    if (staged->path) {
        int saved = errno;
        remove(staged->path);
        errno = saved;
        free(staged->path);
        staged->path = NULL;
    }
}

char *pd_staging_path(const char *parent, const char *file) {
    const char *name = pd_path_file_name(file);
    char id[37];
    pd_uuid(id);
    pd_string leaf = {0};
    pd_string_push(&leaf, name ? name : "", name ? strlen(name) : 0);
    pd_string_push(&leaf, ".tmp-", 5);
    pd_string_push(&leaf, id, 36);
    char *joined = pd_path_join(parent, leaf.ptr);
    pd_string_free(&leaf);
    return joined;
}

#if !defined(_WIN32)
static int remove_entry(const char *path, const struct stat *info, int flag, struct FTW *ftw) {
    (void)info;
    (void)flag;
    (void)ftw;
    remove(path);
    return 0;
}
#endif

bool pd_remove_dir_all(const char *path) {
#if defined(_WIN32)
    return _rmdir(path) == 0;
#else
    struct stat info;
    if (lstat(path, &info) != 0) {
        return false;
    }
    if (!S_ISDIR(info.st_mode)) {
        return remove(path) == 0;
    }
    nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    return !pd_exists(path);
#endif
}

/* ---- JSON output ------------------------------------------------------------------------------ */

static void object_push(pd_json_object *object, pd_str key, char *value) {
    if (object->len == object->cap) {
        object->cap = object->cap ? object->cap * 2 : 8;
        object->items = pd_xrealloc(object->items, object->cap * sizeof *object->items);
    }
    object->items[object->len].key = pd_xstrndup(key.ptr, key.len);
    object->items[object->len++].value = value;
}

void pd_json_object_string(pd_json_object *object, pd_str key, pd_str value) {
    pd_string text = {0};
    pd_json_write_str(&text, value);
    object_push(object, key, pd_string_finish(&text));
}

void pd_json_object_u64(pd_json_object *object, pd_str key, uint64_t value) {
    char digits[24];
    snprintf(digits, sizeof digits, "%llu", (unsigned long long)value);
    object_push(object, key, pd_xstrndup(digits, strlen(digits)));
}

static int compare_entries(const void *a, const void *b) {
    const struct pd_json_entry *x = a, *y = b;
    return strcmp(x->key, y->key); /* keys hold no NUL: byte order */
}

void pd_json_object_finish(pd_json_object *object, pd_string *out) {
    if (object->len > 1) {
        qsort(object->items, object->len, sizeof *object->items, compare_entries);
    }
    pd_string_push(out, "{", 1);
    for (size_t i = 0; i < object->len; i++) {
        if (i > 0) {
            pd_string_push(out, ",", 1);
        }
        pd_json_write_str(out, pd_str_c(object->items[i].key));
        pd_string_push(out, ":", 1);
        pd_string_push(out, object->items[i].value, strlen(object->items[i].value));
        free(object->items[i].key);
        free(object->items[i].value);
    }
    pd_string_push(out, "}", 1);
    free(object->items);
    memset(object, 0, sizeof *object);
}

/* ---- flags ---------------------------------------------------------------------------------------- */

pd_flag *pd_flag_new(void) {
    pd_flag *flag = pd_xcalloc(1, sizeof *flag);
    atomic_init(&flag->value, false);
    atomic_init(&flag->references, 1);
    return flag;
}

pd_flag *pd_flag_retain(pd_flag *flag) {
    atomic_fetch_add(&flag->references, 1);
    return flag;
}

void pd_flag_release(pd_flag *flag) {
    if (flag && atomic_fetch_sub(&flag->references, 1) == 1) {
        free(flag);
    }
}

/* ---- HTTP ----------------------------------------------------------------------------------------- */

pam_http_request pd_http_get(const char *url) {
    pam_http_request request;
    memset(&request, 0, sizeof request);
    request.method = "GET";
    request.url = url;
    request.body_kind = PAM_HTTP_BODY_NONE;
    request.connect_timeout_ms = 10000;
    request.read_timeout_ms = 30000;
    return request;
}

const char *pd_http_response_header(const pam_http_response *response, const char *name) {
    for (size_t i = 0; i < response->header_count; i++) {
        if (strcmp(response->headers[i].name, name) == 0) {
            return response->headers[i].value;
        }
    }
    return NULL;
}

long pd_http_body_reader_read(void *context, void *buffer, size_t capacity, char **error) {
    pd_http_body_reader *reader = context;
    if (!reader->body) {
        return 0;
    }
    return reader->http->body_read(reader->body, buffer, capacity, error);
}

static void headers_grow(pd_http_headers *headers) {
    if (headers->len == headers->cap) {
        headers->cap = headers->cap ? headers->cap * 2 : 8;
        headers->items = pd_xrealloc(headers->items, headers->cap * sizeof *headers->items);
    }
}

void pd_http_headers_push(pd_http_headers *headers, pd_str name, pd_str value) {
    headers_grow(headers);
    headers->items[headers->len].name = pd_xstrndup(name.ptr, name.len);
    headers->items[headers->len++].value = pd_xstrndup(value.ptr, value.len);
}

void pd_http_headers_insert_front(pd_http_headers *headers, pd_str name, pd_str value) {
    headers_grow(headers);
    memmove(headers->items + 1, headers->items, headers->len * sizeof *headers->items);
    headers->items[0].name = pd_xstrndup(name.ptr, name.len);
    headers->items[0].value = pd_xstrndup(value.ptr, value.len);
    headers->len++;
}

bool pd_http_headers_has(const pd_http_headers *headers, const char *name) {
    for (size_t i = 0; i < headers->len; i++) {
        if (pd_str_eq_ignore_ascii_case(pd_str_c(headers->items[i].name), pd_str_c(name))) {
            return true;
        }
    }
    return false;
}

void pd_http_headers_free(pd_http_headers *headers) {
    for (size_t i = 0; i < headers->len; i++) {
        free((char *)headers->items[i].name);
        free((char *)headers->items[i].value);
    }
    free(headers->items);
    memset(headers, 0, sizeof *headers);
}

bool pd_header_token(pd_str name) {
    if (name.len < 1 || name.len > 64) {
        return false;
    }
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c && strchr("!#$%&'*+.^_`|~-", c));
        if (!ok) {
            return false;
        }
    }
    return true;
}

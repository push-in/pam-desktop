#define _GNU_SOURCE
#include "tar_gz.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/time.h>
#endif
#include <unistd.h>
#include "zlib.h"

#include "util.h"

#define BLOCK 512

#ifdef Z_SOLO
/* The vendored zlib (Windows) is built without its default allocator. */
static voidpf zlib_alloc(voidpf opaque, uInt items, uInt size) {
    (void)opaque;
    return calloc(items, size);
}
static void zlib_free(voidpf opaque, voidpf address) {
    (void)opaque;
    free(address);
}
#endif

/* ---- the gzip stream ------------------------------------------------------------ */

typedef struct stream {
    int fd;
    z_stream z;
    uint8_t input[64 * 1024];
    bool ended, failed;
    bool short_file; /* under the 10 bytes flate2 reads before looking */
    char *error;
    uint64_t position; /* decompressed bytes consumed */
} stream;

/* Like a Read: up to `length` bytes, 0 at the end, -1 on an error. */
static long stream_read(stream *s, uint8_t *buffer, size_t length) {
    if (s->failed) return -1;
    if (s->ended || length == 0) return 0;
    s->z.next_out = buffer;
    s->z.avail_out = (uInt)(length > 0x40000000 ? 0x40000000 : length);
    while (s->z.avail_out == (uInt)(length > 0x40000000 ? 0x40000000 : length)) {
        if (s->z.avail_in == 0) {
            ssize_t count;
            do count = read(s->fd, s->input, sizeof s->input);
            while (count < 0 && errno == EINTR);
            if (count < 0) {
                s->failed = true;
                s->error = pam_os_error(errno);
                return -1;
            }
            if (count == 0) {
                /* flate2 reports a stream cut short as an unexpected EOF. */
                s->failed = true;
                s->error = pam_strdup("unexpected end of file");
                return -1;
            }
            s->z.next_in = s->input;
            s->z.avail_in = (uInt)count;
        }
        int rc = inflate(&s->z, Z_NO_FLUSH);
        if (rc == Z_STREAM_END) {
            s->ended = true;
            break;
        }
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            s->failed = true;
            /* flate2's words: its own header parser, its CRC check, and
             * "corrupt deflate stream" for the body. */
            const char *reason = "corrupt deflate stream";
            const char *message = s->z.msg ? s->z.msg : "";
            if (!strcmp(message, "incorrect header check") || !strcmp(message, "unknown compression method") ||
                !strcmp(message, "unknown header flags set"))
                reason = s->short_file ? "unexpected end of file" : "invalid gzip header";
            else if (!strcmp(message, "header crc mismatch") || !strcmp(message, "incorrect data check") ||
                     !strcmp(message, "incorrect length check"))
                reason = "corrupt gzip stream does not have a matching checksum";
            s->error = pam_strdup(reason);
            return -1;
        }
    }
    long produced = (long)((uInt)(length > 0x40000000 ? 0x40000000 : length) - s->z.avail_out);
    s->position += (uint64_t)produced;
    return produced;
}

/* try_read_all: 1 a full block, 0 nothing at all, -1 an error (*error). */
static int read_block(stream *s, uint8_t *block, char **error) {
    size_t have = 0;
    while (have < BLOCK) {
        long count = stream_read(s, block + have, BLOCK - have);
        if (count < 0) {
            *error = pam_strdup(s->error);
            return -1;
        }
        if (count == 0) {
            if (have == 0) return 0;
            *error = pam_strdup("failed to read entire block");
            return -1;
        }
        have += (size_t)count;
    }
    return 1;
}

static bool skip_to(stream *s, uint64_t target, char **error) {
    uint8_t buffer[32 * 1024];
    while (s->position < target) {
        uint64_t wanted = target - s->position;
        long count = stream_read(s, buffer, wanted < sizeof buffer ? (size_t)wanted : sizeof buffer);
        if (count < 0) {
            *error = pam_strdup(s->error);
            return false;
        }
        if (count == 0) {
            *error = pam_strdup("unexpected EOF during skip");
            return false;
        }
    }
    return true;
}

/* ---- headers ---------------------------------------------------------------------- */

static size_t field_length(const uint8_t *field, size_t size) {
    size_t length = 0;
    while (length < size && field[length]) length++;
    return length;
}

static bool is_ustar(const uint8_t *header) { return !memcmp(header + 257, "ustar\0", 6) && !memcmp(header + 263, "00", 2); }
static bool is_gnu(const uint8_t *header) { return !memcmp(header + 257, "ustar ", 6) && !memcmp(header + 263, " \0", 2); }

/* Header::path_bytes. */
static void header_path(const uint8_t *header, pam_buf *path) {
    path->length = 0;
    size_t name = field_length(header, 100);
    if (is_ustar(header) && (header[345] != 0 || memchr(header, '\\', 100))) {
        size_t prefix = field_length(header + 345, 155);
        if (prefix) {
            pam_buf_append(path, header + 345, prefix);
            pam_buf_push(path, '/');
        }
    }
    pam_buf_append(path, header, name);
}

static char *lossy(const uint8_t *bytes, size_t length) {
    pam_buf text = {0};
    pam_buf_utf8_lossy(&text, bytes, length);
    return pam_buf_take_string(&text);
}

/* octal_from: NULL and the value, or the error text. */
static char *octal_from(const uint8_t *field, size_t size, uint64_t *value) {
    size_t length = field_length(field, size);
    if (!pam_utf8_valid(field, length)) {
        char *text = lossy(field, length);
        char *error = pam_format("numeric field did not have utf-8 text: %s", text);
        free(text);
        return error;
    }
    /* str::trim: Unicode whitespace; for these fields ASCII suffices. */
    size_t start = 0, end = length;
    while (start < end && (field[start] == ' ' || (field[start] >= 9 && field[start] <= 13))) start++;
    while (end > start && (field[end - 1] == ' ' || (field[end - 1] >= 9 && field[end - 1] <= 13))) end--;
    uint64_t result = 0;
    bool valid = end > start;
    size_t at = start;
    if (valid && field[at] == '+') {
        at++;
        valid = at < end;
    }
    for (; valid && at < end; at++) {
        if (field[at] < '0' || field[at] > '7' || result > (UINT64_MAX >> 3)) valid = false;
        else result = result << 3 | (uint64_t)(field[at] - '0');
    }
    if (!valid) {
        char *text = pam_strndup((const char *)field, length);
        char *error = pam_format("numeric field was not a number: %s", text);
        free(text);
        return error;
    }
    *value = result;
    return NULL;
}

static char *numeric_field(const uint8_t *field, size_t size, uint64_t *value) {
    if (field[0] & 0x80) {
        uint64_t result = 0;
        size_t skip = 1;
        if (size == 8) result = (uint64_t)(field[0] ^ 0x80);
        else skip = size - 8;
        for (size_t index = skip; index < size; index++) result = result << 8 | field[index];
        *value = result;
        return NULL;
    }
    return octal_from(field, size, value);
}

static char *field_error(char *error, const char *what, const uint8_t *header) {
    pam_buf path = {0};
    header_path(header, &path);
    char *shown = lossy(path.data, path.length);
    char *message = pam_format("%s when getting %s for %s", error, what, shown);
    free(shown);
    free(error);
    pam_buf_free(&path);
    return message;
}

/* A pax record's value for `key` (raw bytes), NULL when absent. */
static const uint8_t *pax_value(const pam_buf *pax, const char *key, size_t *length, bool *malformed) {
    *malformed = false;
    size_t at = 0, key_length = strlen(key);
    while (at <= pax->length) {
        const uint8_t *line = pax->data + at;
        const uint8_t *newline = memchr(line, '\n', pax->length - at);
        size_t line_length = newline ? (size_t)(newline - line) : pax->length - at;
        if (line_length == 0) return NULL;
        const uint8_t *space = memchr(line, ' ', line_length);
        bool ok = space != NULL;
        size_t reported = 0, kv = 0;
        if (ok) {
            size_t digits = (size_t)(space - line);
            ok = digits > 0;
            for (size_t index = 0; ok && index < digits; index++) {
                if (line[index] < '0' || line[index] > '9') ok = false;
                else reported = reported * 10 + (size_t)(line[index] - '0');
            }
            kv = digits + 1;
            ok = ok && line_length + 1 == reported;
        }
        const uint8_t *equals = ok ? memchr(line + kv, '=', line_length - kv) : NULL;
        if (!equals) {
            *malformed = true;
            return NULL;
        }
        size_t this_key = (size_t)(equals - (line + kv));
        if (this_key == key_length && !memcmp(line + kv, key, key_length)) {
            *length = line_length - kv - this_key - 1;
            return equals + 1;
        }
        if (!newline) return NULL;
        at += line_length + 1;
    }
    return NULL;
}

/* pax_extensions_value: the u64 of `key`, stopping at a malformed record. */
static bool pax_number(const pam_buf *pax, const char *key, uint64_t *value) {
    size_t at = 0, key_length = strlen(key);
    while (at < pax->length) {
        const uint8_t *line = pax->data + at;
        const uint8_t *newline = memchr(line, '\n', pax->length - at);
        size_t line_length = newline ? (size_t)(newline - line) : pax->length - at;
        if (line_length == 0) return false;
        const uint8_t *space = memchr(line, ' ', line_length);
        if (!space) return false;
        size_t digits = (size_t)(space - line), reported = 0;
        for (size_t index = 0; index < digits; index++) {
            if (line[index] < '0' || line[index] > '9') return false;
            reported = reported * 10 + (size_t)(line[index] - '0');
        }
        if (!digits || line_length + 1 != reported) return false;
        const uint8_t *kv = space + 1;
        const uint8_t *equals = memchr(kv, '=', line_length - digits - 1);
        if (!equals) return false;
        size_t this_key = (size_t)(equals - kv);
        if (this_key == key_length && !memcmp(kv, key, key_length)) {
            size_t value_length = line_length - digits - 1 - this_key - 1;
            const uint8_t *text = equals + 1;
            if (!value_length || !pam_utf8_valid(text, value_length)) return false;
            uint64_t result = 0;
            size_t index = 0;
            if (text[0] == '+') index = 1;
            if (index == value_length) return false;
            for (; index < value_length; index++) {
                if (text[index] < '0' || text[index] > '9') return false;
                if (result > (UINT64_MAX - (uint64_t)(text[index] - '0')) / 10) return false;
                result = result * 10 + (uint64_t)(text[index] - '0');
            }
            *value = result;
            return true;
        }
        if (!newline) return false;
        at += line_length + 1;
    }
    return false;
}

/* ---- entries ------------------------------------------------------------------------- */

typedef struct entry {
    uint8_t header[BLOCK];
    uint64_t size;
    uint64_t data_start;
    pam_buf long_name, long_link, pax;
    bool has_long_name, has_long_link, has_pax;
} entry;

static void entry_reset(entry *e) {
    pam_buf_free(&e->long_name);
    pam_buf_free(&e->long_link);
    pam_buf_free(&e->pax);
    memset(e, 0, sizeof *e);
}

typedef struct archive {
    stream s;
    uint64_t next;
    bool done;
} archive;

/* next_entry_raw: 1 an entry, 0 the end, -1 an error. */
static int next_raw(archive *a, const pam_buf *pax, entry *e, char **error) {
    for (;;) {
        if (!skip_to(&a->s, a->next, error)) return -1;
        int got = read_block(&a->s, e->header, error);
        if (got <= 0) return got;
        bool zeros = true;
        for (size_t index = 0; index < BLOCK; index++) {
            if (e->header[index]) {
                zeros = false;
                break;
            }
        }
        if (!zeros) {
            a->next += BLOCK;
            break;
        }
        return 0;
    }
    uint32_t sum = 8 * 32;
    for (size_t index = 0; index < BLOCK; index++) {
        if (index < 148 || index >= 156) sum += e->header[index];
    }
    uint64_t cksum;
    char *problem = octal_from(e->header + 148, 8, &cksum);
    if (problem) {
        *error = field_error(problem, "cksum", e->header);
        return -1;
    }
    if (sum != (uint32_t)cksum) {
        *error = pam_strdup("archive header checksum mismatch");
        return -1;
    }
    uint8_t type = e->header[156];
    bool extension = type == 'L' || type == 'K' || type == 'x' || type == 'g';
    uint64_t pax_size = 0;
    bool has_pax_size = pax && !extension && pax_number(pax, "size", &pax_size);
    problem = numeric_field(e->header + 124, 12, &e->size);
    if (problem) {
        *error = field_error(problem, "size", e->header);
        return -1;
    }
    if (has_pax_size) e->size = pax_size;
    e->data_start = a->next;
    if (e->size > UINT64_MAX - (BLOCK - 1)) {
        *error = pam_strdup("size overflow");
        return -1;
    }
    uint64_t rounded = (e->size + BLOCK - 1) & ~(uint64_t)(BLOCK - 1);
    if (a->next > UINT64_MAX - rounded) {
        *error = pam_strdup("size overflow");
        return -1;
    }
    a->next += rounded;
    return 1;
}

static bool read_data(archive *a, const entry *e, pam_buf *out, char **error) {
    out->length = 0;
    if (!skip_to(&a->s, e->data_start, error)) return false;
    uint64_t left = e->size;
    uint8_t buffer[32 * 1024];
    while (left) {
        long count = stream_read(&a->s, buffer, left < sizeof buffer ? (size_t)left : sizeof buffer);
        if (count < 0) {
            *error = pam_strdup(a->s.error);
            return false;
        }
        if (count == 0) break;
        pam_buf_append(out, buffer, (size_t)count);
        left -= (uint64_t)count;
    }
    return true;
}

/* next_entry: long names, long links and pax records fold into the entry. */
static int next_entry(archive *a, entry *e, char **error) {
    entry_reset(e);
    pam_buf long_name = {0}, long_link = {0}, pax = {0};
    bool has_name = false, has_link = false, has_pax = false;
    int processed = 0;
    for (;;) {
        processed++;
        entry raw = {0};
        int got = next_raw(a, has_pax ? &pax : NULL, &raw, error);
        if (got < 0 || (got == 0 && processed > 1)) {
            if (got == 0)
                *error = pam_strdup("members found describing a future member but no future member found");
            pam_buf_free(&long_name);
            pam_buf_free(&long_link);
            pam_buf_free(&pax);
            return -1;
        }
        if (got == 0) return 0;
        bool recognized = is_gnu(raw.header) || is_ustar(raw.header);
        uint8_t type = raw.header[156];
        pam_buf *target = NULL;
        bool *flag = NULL;
        const char *twice = NULL;
        if (recognized && type == 'L') target = &long_name, flag = &has_name, twice = "two long name entries describing the same member";
        else if (recognized && type == 'K') target = &long_link, flag = &has_link, twice = "two long name entries describing the same member";
        else if (recognized && type == 'x') target = &pax, flag = &has_pax, twice = "two pax extensions entries describing the same member";
        if (target) {
            if (*flag) {
                *error = pam_strdup(twice);
                pam_buf_free(&long_name);
                pam_buf_free(&long_link);
                pam_buf_free(&pax);
                return -1;
            }
            if (!read_data(a, &raw, target, error)) {
                pam_buf_free(&long_name);
                pam_buf_free(&long_link);
                pam_buf_free(&pax);
                return -1;
            }
            *flag = true;
            continue;
        }
        *e = raw;
        e->long_name = long_name, e->has_long_name = has_name;
        e->long_link = long_link, e->has_long_link = has_link;
        e->pax = pax, e->has_pax = has_pax;
        if (type == 'S' && !is_gnu(raw.header)) {
            *error = pam_strdup("sparse entry type listed but not GNU header");
            return -1;
        }
        return 1;
    }
}

/* EntryFields::path_bytes. */
static void entry_path(const entry *e, pam_buf *path) {
    path->length = 0;
    if (e->has_long_name) {
        size_t length = e->long_name.length;
        if (length && e->long_name.data[length - 1] == 0) length--;
        pam_buf_append(path, e->long_name.data, length);
        return;
    }
    if (e->has_pax) {
        size_t length;
        bool malformed;
        const uint8_t *value = pax_value(&e->pax, "path", &length, &malformed);
        if (value) {
            pam_buf_append(path, value, length);
            return;
        }
    }
    header_path(e->header, path);
}

/* EntryFields::link_name_bytes: false when there is none. */
static bool entry_link(const entry *e, pam_buf *link) {
    link->length = 0;
    if (e->has_long_link) {
        size_t length = e->long_link.length;
        if (length && e->long_link.data[length - 1] == 0) length--;
        pam_buf_append(link, e->long_link.data, length);
        return true;
    }
    if (e->has_pax) {
        size_t length;
        bool malformed;
        const uint8_t *value = pax_value(&e->pax, "linkpath", &length, &malformed);
        if (value) {
            pam_buf_append(link, value, length);
            return true;
        }
    }
    if (e->header[157] == 0) return false;
    pam_buf_append(link, e->header + 157, field_length(e->header + 157, 100));
    return true;
}

/* ---- Rust's Path::components on Unix bytes ----------------------------------------- */

typedef enum component { C_ROOT, C_CURDIR, C_PARENT, C_NORMAL } component;

/* Calls `visit` per component; stops when it returns false. */
static size_t components(const uint8_t *path, size_t length, component *kinds, size_t *starts, size_t *sizes,
                         size_t capacity) {
    size_t count = 0, at = 0;
    if (length && path[0] == '/') {
        if (count < capacity) kinds[count] = C_ROOT, starts[count] = 0, sizes[count] = 1;
        count++;
        while (at < length && path[at] == '/') at++;
    }
    bool first = true;
    while (at < length) {
        size_t start = at;
        while (at < length && path[at] != '/') at++;
        size_t size = at - start;
        while (at < length && path[at] == '/') at++;
        component kind;
        if (size == 0) continue;
        if (size == 1 && path[start] == '.') {
            if (!(first && count == 0)) {
                first = false;
                continue;
            }
            kind = C_CURDIR;
        } else if (size == 2 && path[start] == '.' && path[start + 1] == '.') {
            kind = C_PARENT;
        } else {
            kind = C_NORMAL;
        }
        first = false;
        if (count < capacity) kinds[count] = kind, starts[count] = start, sizes[count] = size;
        count++;
    }
    return count;
}

/* ---- unpacking ------------------------------------------------------------------------ */

static char *display(const char *path) {
    pam_buf text = {0};
    pam_buf_utf8_lossy(&text, (const uint8_t *)path, strlen(path));
    return pam_buf_take_string(&text);
}

static bool symlink_metadata_ok(const char *path) {
    struct stat status;
    return pam_lstat(path, &status) == 0;
}

/* validate_inside_dst: the canonical destination, or NULL and *error. */
static char *validate_inside(const char *destination, const char *path, char **error) {
    char *canon_parent = pam_canonicalize(path);
    if (!canon_parent) {
        char *reason = pam_os_error(errno);
        char *shown = display(path);
        *error = pam_format("%s while canonicalizing %s", reason, shown);
        free(reason);
        free(shown);
        return NULL;
    }
    char *canon_target = pam_canonicalize(destination);
    if (!canon_target) {
        char *reason = pam_os_error(errno);
        char *shown = display(destination);
        *error = pam_format("%s while canonicalizing %s", reason, shown);
        free(reason);
        free(shown);
        free(canon_parent);
        return NULL;
    }
    size_t length = strlen(canon_target);
    bool inside = !strncmp(canon_parent, canon_target, length) &&
                  (canon_parent[length] == 0 || canon_parent[length] == '/' || !strcmp(canon_target, "/"));
    free(canon_parent);
    if (!inside) {
        char *shown = display(canon_target);
        *error = pam_format("trying to unpack outside of destination path: %s", shown);
        free(shown);
        free(canon_target);
        return NULL;
    }
    return canon_target;
}

static bool ensure_dir_created(const char *destination, const char *directory) {
    /* Ancestors that do not exist, innermost first. */
    char **missing = NULL;
    size_t count = 0;
    char *ancestor = pam_strdup(directory);
    while (ancestor && !symlink_metadata_ok(ancestor)) {
        missing = pam_xrealloc(missing, (count + 1) * sizeof *missing);
        missing[count++] = ancestor;
        ancestor = pam_path_parent(ancestor);
    }
    free(ancestor);
    bool ok = true;
    for (size_t index = count; ok && index-- > 0;) {
        char *parent = pam_path_parent(missing[index]);
        if (parent) {
            char *error = NULL;
            char *canonical = validate_inside(destination, parent, &error);
            free(error);
            free(canonical);
            if (!canonical) ok = false;
            free(parent);
        }
        if (ok && pam_mkdir_all(missing[index], 0777) != 0) ok = false;
    }
    for (size_t index = 0; index < count; index++) free(missing[index]);
    free(missing);
    return ok;
}

static bool header_mode(const uint8_t *header, uint32_t *mode) {
    uint64_t value;
    char *error = octal_from(header + 100, 8, &value);
    if (error) {
        free(error);
        return false;
    }
    *mode = (uint32_t)value;
    return true;
}

static bool header_mtime(const uint8_t *header, struct timespec times[2]) {
    uint64_t value;
    char *error = numeric_field(header + 136, 12, &value);
    if (error) {
        free(error);
        return false;
    }
    if (value == 0) value = 1;
    times[0].tv_sec = times[1].tv_sec = (time_t)value;
    times[0].tv_nsec = times[1].tv_nsec = 0;
    return true;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static wchar_t *wide(const char *text) {
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (size <= 0) return NULL;
    wchar_t *result = pam_xcalloc((size_t)size, sizeof *result);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, result, size);
    return result;
}

static FILETIME file_time(const struct timespec *time) {
    uint64_t ticks = (uint64_t)time->tv_sec * 10000000ull + (uint64_t)time->tv_nsec / 100 + 116444736000000000ull;
    return (FILETIME){(DWORD)ticks, (DWORD)(ticks >> 32)};
}

static bool set_handle_times(HANDLE handle, const struct timespec times[2]) {
    FILETIME access = file_time(&times[0]), modified = file_time(&times[1]);
    return SetFileTime(handle, NULL, &access, &modified) != 0;
}

/* filetime::set_file_times / set_symlink_file_times. */
static bool set_path_times(const char *path, const struct timespec times[2], bool link) {
    wchar_t *name = wide(path);
    if (!name) return false;
    HANDLE handle = CreateFileW(name, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | (link ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
    free(name);
    if (handle == INVALID_HANDLE_VALUE) return false;
    bool ok = set_handle_times(handle, times);
    CloseHandle(handle);
    return ok;
}

/* tar's Windows set_perms: only a mode without the owner's write bit
 * matters, and it makes the entry read-only. */
static bool set_mode(const char *path, uint32_t mode) {
    if ((mode & 0200) == 0200) return true;
    wchar_t *name = wide(path);
    if (!name) return false;
    DWORD attributes = GetFileAttributesW(name);
    bool ok = attributes != INVALID_FILE_ATTRIBUTES && SetFileAttributesW(name, attributes | FILE_ATTRIBUTE_READONLY);
    free(name);
    return ok;
}

/* std::os::windows::fs::symlink_file, which tar uses for every link. */
static bool make_symlink(const char *target, const char *path) {
    wchar_t *to = wide(target), *at = wide(path);
    bool ok = to && at;
    if (ok) {
        for (wchar_t *c = to; *c; c++)
            if (*c == L'/') *c = L'\\';
        ok = CreateSymbolicLinkW(at, to, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0;
        if (!ok && GetLastError() == ERROR_INVALID_PARAMETER) ok = CreateSymbolicLinkW(at, to, 0) != 0;
    }
    free(to);
    free(at);
    return ok;
}
#endif

/* Entry::unpack; false on failure (the caller words the message). */
static bool unpack(archive *a, const entry *e, const char *target, bool as_directory) {
    uint8_t type = e->header[156];
    uint32_t mode;
    if (type == '5' || as_directory) {
        if (pam_make_dir(target, 0777) != 0) {
            struct stat status;
            if (errno != EEXIST || pam_lstat(target, &status) != 0 || !S_ISDIR(status.st_mode)) return false;
        }
#ifdef _WIN32
        if (header_mode(e->header, &mode) && !set_mode(target, mode)) return false;
#else
        if (header_mode(e->header, &mode) && chmod(target, mode & 0777) != 0) return false;
#endif
        return true;
    }
    if (type == '2') {
        pam_buf link = {0};
        entry_link(e, &link);
        bool ok = link.length > 0;
        if (ok) {
            pam_buf_push(&link, 0);
#ifdef _WIN32
            ok = make_symlink((const char *)link.data, target);
#else
            ok = symlink((const char *)link.data, target) == 0;
#endif
        }
        pam_buf_free(&link);
        struct timespec times[2];
#ifdef _WIN32
        if (ok && header_mtime(e->header, times)) ok = set_path_times(target, times, true);
#else
        if (ok && header_mtime(e->header, times)) ok = utimensat(AT_FDCWD, target, times, AT_SYMLINK_NOFOLLOW) == 0;
#endif
        return ok;
    }
    int fd = pam_open(target, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0) return false;
    char *error = NULL;
    bool ok = skip_to(&a->s, e->data_start, &error);
    uint64_t left = e->size;
    uint8_t buffer[64 * 1024];
    while (ok && left) {
        long count = stream_read(&a->s, buffer, left < sizeof buffer ? (size_t)left : sizeof buffer);
        if (count <= 0) {
            ok = false;
            break;
        }
        size_t written = 0;
        while (ok && written < (size_t)count) {
            ssize_t n = write(fd, buffer + written, (size_t)count - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) ok = false;
            else written += (size_t)n;
        }
        left -= (uint64_t)count;
    }
    free(error);
    struct timespec times[2];
#ifdef _WIN32
    if (ok && header_mtime(e->header, times)) ok = set_handle_times((HANDLE)_get_osfhandle(fd), times);
    close(fd);
    if (ok && header_mode(e->header, &mode)) ok = set_mode(target, mode);
#else
    if (ok && header_mtime(e->header, times)) ok = futimens(fd, times) == 0;
    if (ok && header_mode(e->header, &mode)) ok = fchmod(fd, mode & 0777) == 0;
    close(fd);
#endif
    return ok;
}

/* Entry::unpack_in: 1 unpacked, 0 escapes, -1 an error (*error). */
static int unpack_in(archive *a, const entry *e, const pam_buf *path, const char *destination, char **error) {
    component kinds[4096];
    size_t starts[4096], sizes[4096];
    size_t count = components(path->data, path->length, kinds, starts, sizes, 4096);
    if (count > 4096) count = 4096;
    pam_buf file = {0};
    pam_buf_append_str(&file, destination);
    for (size_t index = 0; index < count; index++) {
        if (kinds[index] == C_PARENT) {
            pam_buf_free(&file);
            return 0;
        }
        if (kinds[index] != C_NORMAL) continue;
        if (file.length && file.data[file.length - 1] != '/') pam_buf_push(&file, '/');
        pam_buf_append(&file, path->data + starts[index], sizes[index]);
    }
    char *target = pam_buf_take_string(&file);
    if (!strcmp(target, destination)) {
        free(target);
        return 1;
    }
    char *parent = pam_path_parent(target);
    if (!parent) {
        free(target);
        return 0;
    }
    if (!ensure_dir_created(destination, parent)) {
        char *shown = display(parent);
        *error = pam_format("failed to create `%s`", shown);
        free(shown);
        free(parent);
        free(target);
        return -1;
    }
    char *canonical = validate_inside(destination, parent, error);
    free(parent);
    if (!canonical) {
        free(target);
        return -1;
    }
    free(canonical);
    bool as_directory = !is_ustar(e->header) && path->length && path->data[path->length - 1] == '/' &&
                        (e->header[156] == '0' || e->header[156] == 0);
    if (!unpack(a, e, target, as_directory)) {
        char *shown = display(target);
        *error = pam_format("failed to unpack `%s`", shown);
        free(shown);
        free(target);
        return -1;
    }
    free(target);
    return 1;
}

/* The update archive (`root` NULL) or the PAM runtime archive of
 * runtime_install.rs (`root` the release folder). */
static char *walk(const char *archive_path, const char *destination, const char *root) {
    const char *what = root ? "the PAM archive" : "the update archive";
    archive a;
    memset(&a, 0, sizeof a);
    a.s.fd = pam_open(archive_path, O_RDONLY | O_CLOEXEC, 0);
    if (a.s.fd < 0) {
        char *reason = pam_os_error(errno);
        char *message = root ? pam_format("cannot read the PAM archive: %s", reason)
                             : pam_format("cannot read the update archive: %s", reason);
        free(reason);
        return message;
    }
    struct stat status;
    a.s.short_file = fstat(a.s.fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_size < 10;
#ifdef Z_SOLO
    a.s.z.zalloc = zlib_alloc;
    a.s.z.zfree = zlib_free;
#endif
    if (inflateInit2(&a.s.z, 16 + MAX_WBITS) != Z_OK) {
        close(a.s.fd);
        return pam_format("%s is unreadable: cannot start zlib", what);
    }
    char *message = NULL;
    entry e = {0};
    pam_buf path = {0}, link = {0};
    size_t entries = 0;
    uint64_t total = 0;
    size_t root_length = root ? strlen(root) : 0;
    for (;;) {
        char *error = NULL;
        int got = next_entry(&a, &e, &error);
        if (got < 0) {
            message = pam_format("%s is unreadable: %s", what, error);
            free(error);
            break;
        }
        if (got == 0) break;
        entry_path(&e, &path);
        char *shown = lossy(path.data, path.length);
        component kinds[4096];
        size_t starts[4096], sizes[4096];
        size_t count = components(path.data, path.length, kinds, starts, sizes, 4096);
        if (count > 4096) count = 4096;
        uint8_t type = e.header[156];
        if (root) {
            entries++;
            bool inside = count > 0 && kinds[0] == C_NORMAL && sizes[0] == root_length &&
                          !memcmp(path.data + starts[0], root, root_length);
            for (size_t index = 1; inside && index < count; index++) inside = kinds[index] == C_NORMAL;
            if (entries > 100000) {
                message = pam_strdup("the PAM archive has too many entries");
            } else if (!inside) {
                message = pam_format("the PAM archive has a path outside %s: %s", root, shown);
            } else if (type != '0' && type != 0 && type != '5') {
                message = pam_format("the PAM archive has an unexpected special entry: %s", shown);
            } else {
                total = total > UINT64_MAX - e.size ? UINT64_MAX : total + e.size;
                if (total > (4ull << 30)) message = pam_strdup("the PAM archive expands beyond 4 GiB");
            }
        } else {
            bool outside = false;
            for (size_t index = 0; index < count; index++) {
                if (kinds[index] != C_NORMAL && kinds[index] != C_CURDIR) outside = true;
            }
            if (outside) {
                message = pam_format("the update archive has a path outside its folder: %s", shown);
            } else if (type == '2') {
                if (!entry_link(&e, &link)) {
                    message = pam_strdup("the update archive has a symlink without a target");
                } else {
                    long depth = (long)count - 1;
                    if (depth < 0) depth = 0;
                    component link_kinds[4096];
                    size_t link_starts[4096], link_sizes[4096];
                    size_t link_count = components(link.data, link.length, link_kinds, link_starts, link_sizes, 4096);
                    if (link_count > 4096) link_count = 4096;
                    for (size_t index = 0; index < link_count; index++) {
                        switch (link_kinds[index]) {
                        case C_NORMAL: depth++; break;
                        case C_CURDIR: break;
                        case C_PARENT: depth--; break;
                        default: depth = -1; break;
                        }
                        if (depth < 0) {
                            message = pam_format("the update archive has a symlink leaving it: %s", shown);
                            break;
                        }
                    }
                }
            } else if (type != '0' && type != 0 && type != '5') {
                message = pam_format("the update archive has an unexpected special entry: %s", shown);
            }
        }
        if (!message) {
            int unpacked = unpack_in(&a, &e, &path, destination, &error);
            if (unpacked < 0) {
                message = pam_format("cannot unpack %s: %s", shown, error);
                free(error);
            } else if (unpacked == 0) {
                message = pam_format("%s escapes its folder: %s", what, shown);
            }
        }
        free(shown);
        if (message) break;
    }
    entry_reset(&e);
    pam_buf_free(&path);
    pam_buf_free(&link);
    inflateEnd(&a.s.z);
    free(a.s.error);
    close(a.s.fd);
    if (!message && root) {
        char *folder = pam_path_join(destination, root);
        if (!pam_is_dir(folder)) message = pam_format("the PAM archive has no %s folder", root);
        free(folder);
    }
    return message;
}

char *pam_extract_tar_gz(const char *archive_path, const char *destination) {
    return walk(archive_path, destination, NULL);
}

char *pam_extract_pam_archive(const char *archive_path, const char *destination, const char *root) {
    return walk(archive_path, destination, root);
}

/* modules/files.rs: the application's private file sandbox.
 *
 * Every path on the wire is relative to `<data dir>/pam-files/` and goes
 * through `pd_files_resolve`, which refuses anything that would leave the
 * sandbox, symbolic links included. File operations run in call order on one
 * worker thread; downloads run on their own pool and report through a watch
 * channel. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>

#if !defined(_WIN32)
#include <dirent.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#include "net_internal.h"
#include "pd_thread.h"
#include "pd_unicode.h"

#define MEBIBYTE ((uint64_t)1024 * 1024)
#define MAX_CONTENT_BASE64 ((PD_FILES_MAX_CONTENT_BYTES + 2) / 3 * 4)
#define DEFAULT_TRANSFER_BYTES (64 * MEBIBYTE)
#define MAX_DOWNLOAD_BYTES (256 * MEBIBYTE)
#define MAX_PICK_BYTES (8 * 1024 * MEBIBYTE)
#define MIN_SELECTION_BYTES (256 * MEBIBYTE)
#define MAX_PATH_BYTES 4096
#define MAX_ASSET_PATH_BYTES 1024
#define MAX_URL_CHARACTERS 2048
#define MAX_DOWNLOAD_HEADERS 32
#define MAX_HEADER_VALUE_CHARACTERS 8192
#define DEFAULT_PICK_LIMIT 10
#define MAX_PICK_LIMIT 50
#define MAX_LISTING_BYTES ((size_t)1048576 - 64)
#define DOWNLOAD_THREADS 8

#define DOWNLOAD_PROGRESS 1
#define DOWNLOAD_COMPLETE 2
#define DOWNLOAD_FAILED 3

/* A wire map entry is a u16 key length, the key, a tag and a u32 length;
 * the map starts with a u16 count. The largest request carrying content is
 * `write` with a MAX_PATH_BYTES path, and `save` with its longest title and
 * name; the `read` reply holds `data` alone. */
#define WIRE_TEXT_ENTRY(key, value) ((size_t)2 + sizeof(key) - 1 + 1 + 4 + (value))
_Static_assert(2 + WIRE_TEXT_ENTRY("data", MAX_CONTENT_BASE64) + WIRE_TEXT_ENTRY("path", MAX_PATH_BYTES) <=
                   PD_MAX_WIRE_MAP_BYTES,
               "write content and the longest path fit one wire map");
_Static_assert(2 + WIRE_TEXT_ENTRY("data", MAX_CONTENT_BASE64) + WIRE_TEXT_ENTRY("defaultName", 255) +
                       WIRE_TEXT_ENTRY("title", 512) <=
                   PD_MAX_WIRE_MAP_BYTES,
               "save content, name and title fit one wire map");

#define ESCAPES_SANDBOX "File path escapes sandbox"
#define INVALID_PATH "Invalid file path"
#define EMPTY_PATH "File path cannot be empty"
#define BRIDGE_LIMIT PD_FILES_CONTENT_LIMIT
#define FALLBACK "File operation failed"
#define DOWNLOAD_LIMIT "Download exceeds configured size limit"
#define DOWNLOAD_CANCELLED "Download cancelled"
#define NO_APPLICATION "No application can open this file type"
#define UNREADABLE_SELECTION "Unable to read selected file"
#define DEFAULT_MIME "application/octet-stream"

static char *dup_c(const char *text) { return pd_xstrndup(text, strlen(text)); }

/* ---- MIME types ------------------------------------------------------------------- */

static const char *const MIME_TYPES[][2] = {
    {"3gp", "video/3gpp"},
    {"7z", "application/x-7z-compressed"},
    {"aac", "audio/aac"},
    {"apk", "application/vnd.android.package-archive"},
    {"avi", "video/x-msvideo"},
    {"avif", "image/avif"},
    {"bin", "application/octet-stream"},
    {"bmp", "image/bmp"},
    {"bz2", "application/x-bzip2"},
    {"css", "text/css"},
    {"csv", "text/csv"},
    {"doc", "application/msword"},
    {"docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
    {"eot", "application/vnd.ms-fontobject"},
    {"epub", "application/epub+zip"},
    {"flac", "audio/flac"},
    {"gif", "image/gif"},
    {"gz", "application/gzip"},
    {"heic", "image/heic"},
    {"heif", "image/heif"},
    {"htm", "text/html"},
    {"html", "text/html"},
    {"ico", "image/vnd.microsoft.icon"},
    {"ics", "text/calendar"},
    {"jpeg", "image/jpeg"},
    {"jpg", "image/jpeg"},
    {"js", "text/javascript"},
    {"json", "application/json"},
    {"m4a", "audio/mp4"},
    {"m4v", "video/x-m4v"},
    {"md", "text/markdown"},
    {"mid", "audio/midi"},
    {"midi", "audio/midi"},
    {"mjs", "text/javascript"},
    {"mkv", "video/x-matroska"},
    {"mov", "video/quicktime"},
    {"mp3", "audio/mpeg"},
    {"mp4", "video/mp4"},
    {"mpeg", "video/mpeg"},
    {"mpg", "video/mpeg"},
    {"odp", "application/vnd.oasis.opendocument.presentation"},
    {"ods", "application/vnd.oasis.opendocument.spreadsheet"},
    {"odt", "application/vnd.oasis.opendocument.text"},
    {"oga", "audio/ogg"},
    {"ogg", "audio/ogg"},
    {"ogv", "video/ogg"},
    {"opus", "audio/opus"},
    {"otf", "font/otf"},
    {"pdf", "application/pdf"},
    {"png", "image/png"},
    {"ppt", "application/vnd.ms-powerpoint"},
    {"pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
    {"rar", "application/vnd.rar"},
    {"rtf", "application/rtf"},
    {"sqlite", "application/vnd.sqlite3"},
    {"svg", "image/svg+xml"},
    {"tar", "application/x-tar"},
    {"tif", "image/tiff"},
    {"tiff", "image/tiff"},
    {"ttf", "font/ttf"},
    {"txt", "text/plain"},
    {"vcf", "text/vcard"},
    {"wav", "audio/wav"},
    {"weba", "audio/webm"},
    {"webm", "video/webm"},
    {"webp", "image/webp"},
    {"woff", "font/woff"},
    {"woff2", "font/woff2"},
    {"xhtml", "application/xhtml+xml"},
    {"xls", "application/vnd.ms-excel"},
    {"xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
    {"xml", "application/xml"},
    {"yaml", "application/yaml"},
    {"yml", "application/yaml"},
    {"zip", "application/zip"},
};
#define MIME_COUNT (sizeof MIME_TYPES / sizeof MIME_TYPES[0])

const char *pd_mime_for_name(pd_str name) {
    size_t dot = name.len;
    while (dot > 0 && name.ptr[dot - 1] != '.') {
        dot--;
    }
    if (dot == 0) {
        return DEFAULT_MIME;
    }
    size_t stem = dot - 1, extension = name.len - dot;
    if (stem == 0 || extension > 8) {
        return DEFAULT_MIME;
    }
    char *lower = pd_ascii_lower(pd_str_make(name.ptr + dot, extension));
    size_t low = 0, high = MIME_COUNT;
    const char *found = DEFAULT_MIME;
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = strcmp(MIME_TYPES[middle][0], lower);
        if (order == 0) {
            found = MIME_TYPES[middle][1];
            break;
        }
        if (order < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    free(lower);
    return found;
}

const char *pd_mime_for_path(const char *path) {
    const char *name = pd_path_file_name(path);
    if (!name || !pd_utf8_valid(name, strlen(name))) {
        return DEFAULT_MIME;
    }
    return pd_mime_for_name(pd_str_c(name));
}

const char **pd_extensions_for_mime(pd_str pattern, size_t *count) {
    char *lower = pd_ascii_lower(pattern);
    size_t len = strlen(lower);
    const char *family = NULL;
    size_t family_len = 0;
    if (len >= 2 && strcmp(lower + len - 2, "/*") == 0 && !(len == 3 && lower[0] == '*')) {
        family = lower;
        family_len = len - 2;
    }
    const char **out = pd_xcalloc(MIME_COUNT + 1, sizeof *out);
    size_t n = 0;
    for (size_t i = 0; i < MIME_COUNT; i++) {
        const char *mime = MIME_TYPES[i][1];
        bool match = family ? strncmp(mime, family, family_len) == 0 && mime[family_len] == '/'
                            : strcmp(mime, lower) == 0 && strlen(lower) == len;
        if (match) {
            out[n++] = MIME_TYPES[i][0];
        }
    }
    free(lower);
    *count = n;
    return out;
}

/* ---- paths --------------------------------------------------------------------------- */

char *pd_sandbox_root(const char *data_directory) { return pd_path_join(data_directory, PD_SANDBOX_DIRECTORY); }

/* `segments`: false with the message. The segments are views into `path`. */
static bool segments(pd_str path, pd_str **out, size_t *count, const char **error) {
    *out = NULL;
    *count = 0;
    if (pd_str_trim(path).len == 0) {
        *error = EMPTY_PATH;
        return false;
    }
    if (path.len > MAX_PATH_BYTES || pd_has_control(path, false)) {
        *error = INVALID_PATH;
        return false;
    }
    if (path.ptr[0] == '/' || memchr(path.ptr, '\\', path.len)) {
        *error = ESCAPES_SANDBOX;
        return false;
    }
    size_t n = 1;
    for (size_t i = 0; i < path.len; i++) {
        n += path.ptr[i] == '/';
    }
    pd_str *items = pd_xcalloc(n, sizeof *items);
    size_t start = 0, at = 0;
    for (size_t i = 0; i <= path.len; i++) {
        if (i == path.len || path.ptr[i] == '/') {
            items[at++] = pd_str_make(path.ptr + start, i - start);
            start = i + 1;
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (items[i].len == 0 || pd_str_eq_c(items[i], ".") || pd_str_eq_c(items[i], "..")) {
            free(items);
            *error = ESCAPES_SANDBOX;
            return false;
        }
#if defined(_WIN32)
        pd_str s = items[i];
        bool bad = s.ptr[s.len - 1] == '.' || s.ptr[s.len - 1] == ' ';
        for (size_t k = 0; k < s.len && !bad; k++) {
            bad = strchr("<>:\"|?*", s.ptr[k]) != NULL && s.ptr[k];
        }
        if (bad) {
            free(items);
            *error = INVALID_PATH;
            return false;
        }
#endif
    }
    *out = items;
    *count = n;
    return true;
}

static char *canonical_root(const char *root, const char **error) {
    char *canonical = pd_create_private_dir(root) ? pd_canonicalize(root) : NULL;
    if (!canonical) {
        *error = "Private files directory is unavailable";
    }
    return canonical;
}

static char *join_str(const char *directory, pd_str name) {
    char *leaf = pd_xstrndup(name.ptr, name.len);
    char *joined = pd_path_join(directory, leaf);
    free(leaf);
    return joined;
}

char *pd_files_resolve(const char *root_path, pd_str path, const char **error) {
    pd_str *parts;
    size_t count;
    if (!segments(path, &parts, &count, error)) {
        return NULL;
    }
    char *root = canonical_root(root_path, error);
    if (!root) {
        free(parts);
        return NULL;
    }
    char *resolved = dup_c(root);
    size_t index = 0;
    while (index < count) {
        char *candidate = join_str(resolved, parts[index++]);
        struct stat info;
#if defined(_WIN32)
        bool present = stat(candidate, &info) == 0, link = false;
#else
        bool present = lstat(candidate, &info) == 0, link = present && S_ISLNK(info.st_mode);
#endif
        free(resolved);
        if (!present) {
            /* Nothing exists from here on, so no link can redirect the rest. */
            resolved = candidate;
            break;
        }
        if (link) {
            resolved = pd_canonicalize(candidate);
            free(candidate);
            if (!resolved) {
                free(root);
                free(parts);
                *error = ESCAPES_SANDBOX;
                return NULL;
            }
        } else {
            resolved = candidate;
        }
        if (!pd_path_starts_with(resolved, root)) {
            free(resolved);
            free(root);
            free(parts);
            *error = ESCAPES_SANDBOX;
            return NULL;
        }
    }
    for (; index < count; index++) {
        char *next = join_str(resolved, parts[index]);
        free(resolved);
        resolved = next;
    }
    bool same = strcmp(resolved, root) == 0;
    free(root);
    free(parts);
    if (same) {
        free(resolved);
        *error = ESCAPES_SANDBOX;
        return NULL;
    }
    return resolved;
}

/* `relative`: the wire form of a path inside the canonical root. */
static char *relative(const char *root, const char *path, const char **error) {
    if (!pd_path_starts_with(path, root)) {
        *error = ESCAPES_SANDBOX;
        return NULL;
    }
    size_t skip = strlen(root);
    while (skip > 1 && root[skip - 1] == '/') {
        skip--;
    }
    const char *rest = path + skip;
    pd_string out = {0};
    size_t i = 0, len = strlen(rest);
    bool any = false;
    while (i < len) {
        while (i < len && rest[i] == '/') {
            i++;
        }
        size_t start = i;
        while (i < len && rest[i] != '/') {
            i++;
        }
        size_t n = i - start;
        if (n == 0 || (n == 1 && rest[start] == '.') || !pd_utf8_valid(rest + start, n)) {
            continue; /* `components()` skips `.`; non-UTF-8 names are left out */
        }
        if (any) {
            pd_string_push(&out, "/", 1);
        }
        pd_string_push(&out, rest + start, n);
        any = true;
    }
    if (!any) {
        pd_string_free(&out);
        *error = ESCAPES_SANDBOX;
        return NULL;
    }
    return pd_string_finish(&out);
}

static bool percent_decode(pd_str segment, pd_string *out) {
    for (size_t i = 0; i < segment.len;) {
        if (segment.ptr[i] == '%') {
            if (i + 3 > segment.len) {
                return false;
            }
            /* `u8::from_str_radix` takes an optional leading `+`. */
            int value = 0;
            for (int k = segment.ptr[i + 1] == '+' ? 2 : 1; k <= 2; k++) {
                char c = segment.ptr[i + k];
                int digit = c >= '0' && c <= '9'   ? c - '0'
                            : c >= 'a' && c <= 'f' ? c - 'a' + 10
                            : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                   : -1;
                /* `str::get` refuses a range that splits a char, then
                 * `from_str_radix` refuses anything but hex digits. */
                if (digit < 0) {
                    return false;
                }
                value = value * 16 + digit;
            }
            char byte = (char)value;
            pd_string_push(out, &byte, 1);
            i += 3;
        } else {
            pd_string_push(out, segment.ptr + i, 1);
            i++;
        }
    }
    return pd_utf8_valid(out->ptr ? out->ptr : "", out->len);
}

char *pd_files_resolve_uri(const char *root, pd_str uri) {
    if (uri.len < 11 || !pd_utf8_valid(uri.ptr, 11) ||
        !pd_str_eq_ignore_ascii_case(pd_str_make(uri.ptr, 11), pd_str_c("pam-file://"))) {
        return NULL;
    }
    pd_str rest = pd_str_make(uri.ptr + 11, uri.len - 11);
    if (rest.len == 0 || rest.ptr[0] != '/') {
        return NULL;
    }
    pd_str path = pd_str_make(rest.ptr + 1, rest.len - 1);
    if (memchr(path.ptr, '?', path.len) || memchr(path.ptr, '#', path.len)) {
        return NULL;
    }
    pd_string decoded = {0};
    size_t start = 0;
    for (size_t i = 0; i <= path.len; i++) {
        if (i < path.len && path.ptr[i] != '/') {
            continue;
        }
        pd_string segment = {0};
        bool ok = percent_decode(pd_str_make(path.ptr + start, i - start), &segment);
        ok = ok && !(segment.len && (memchr(segment.ptr, '/', segment.len) || memchr(segment.ptr, '\\', segment.len)));
        if (!ok) {
            pd_string_free(&segment);
            pd_string_free(&decoded);
            return NULL;
        }
        if (start > 0) {
            pd_string_push(&decoded, "/", 1);
        }
        pd_string_push(&decoded, segment.ptr ? segment.ptr : "", segment.len);
        pd_string_free(&segment);
        start = i + 1;
    }
    const char *error;
    char *resolved = pd_files_resolve(root, pd_string_view(&decoded), &error);
    pd_string_free(&decoded);
    return resolved;
}

/* ---- file references ------------------------------------------------------------------- */

void pd_file_reference_free(pd_file_reference *reference) {
    free(reference->path);
    free(reference->name);
    free(reference->mime_type);
    memset(reference, 0, sizeof *reference);
}

static void lossy_c(pd_string *out, const char *text) { pd_string_push_utf8_lossy(out, (const uint8_t *)text, strlen(text)); }

/* `FileReference::of`: `mime_type` taken (NULL: by the name). */
static bool reference_of(const char *root, const char *file, char *mime_type, pd_file_reference *out,
                         const char **error) {
    memset(out, 0, sizeof *out);
    struct stat info;
    if (stat(file, &info) != 0) {
        free(mime_type);
        *error = PD_MISSING_FILE;
        return false;
    }
    out->path = relative(root, file, error);
    if (!out->path) {
        free(mime_type);
        return false;
    }
    const char *name = pd_path_file_name(file);
    pd_string text = {0};
    if (name) {
        lossy_c(&text, name);
    }
    out->name = pd_string_finish(&text);
    out->mime_type = mime_type ? mime_type : dup_c(pd_mime_for_path(file));
    out->size = S_ISREG(info.st_mode) ? (uint64_t)info.st_size : 0;
    return true;
}

static int64_t clamp_i64(uint64_t value) { return value > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)value; }

pd_wiremap pd_file_reference_map(const pd_file_reference *reference) {
    pd_wiremap map = {0};
    pd_wiremap_insert_text(&map, "path", pd_str_c(reference->path));
    pd_wiremap_insert_text(&map, "name", pd_str_c(reference->name));
    pd_wiremap_insert_text(&map, "mimeType", pd_str_c(reference->mime_type));
    pd_wiremap_insert_integer(&map, "size", clamp_i64(reference->size));
    return map;
}

pd_wiremap pd_items_map(const pd_file_reference *items, size_t count) {
    pd_string json = {0};
    pd_string_push(&json, "[", 1);
    for (size_t i = 0; i < count; i++) {
        if (i > 0) {
            pd_string_push(&json, ",", 1);
        }
        pd_json_object object = {0};
        pd_json_object_string(&object, pd_str_c("path"), pd_str_c(items[i].path));
        pd_json_object_string(&object, pd_str_c("name"), pd_str_c(items[i].name));
        pd_json_object_string(&object, pd_str_c("mimeType"), pd_str_c(items[i].mime_type));
        pd_json_object_u64(&object, pd_str_c("size"), items[i].size);
        pd_json_object_finish(&object, &json);
    }
    pd_string_push(&json, "]", 1);
    pd_wiremap map = {0};
    pd_wiremap_insert_text(&map, "items", pd_string_view(&json));
    pd_string_free(&json);
    return map;
}

static uint8_t *encode_map(pd_wiremap *map, size_t *len) {
    uint8_t *bytes = pd_wiremap_encode(map, len);
    pd_wiremap_free(map);
    return bytes;
}

static uint8_t *encode_reference(pd_file_reference *reference, size_t *len) {
    pd_wiremap map = pd_file_reference_map(reference);
    pd_file_reference_free(reference);
    return encode_map(&map, len);
}

/* ---- pickers ------------------------------------------------------------------------------ */

static bool picker_token(pd_str text, bool wildcard) {
    if (text.len == 0) {
        return false;
    }
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c && strchr("!#$&^_.+-", c)) || (wildcard && c == '*');
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool split_once(pd_str text, char separator, pd_str *left, pd_str *right) {
    const char *at = memchr(text.ptr, separator, text.len);
    if (!at) {
        return false;
    }
    *left = pd_str_make(text.ptr, (size_t)(at - text.ptr));
    *right = pd_str_make(at + 1, text.len - (size_t)(at - text.ptr) - 1);
    return true;
}

bool pd_pick_request_parse(const pd_wiremap *request, pd_pick_request *out, const char **error) {
    memset(out, 0, sizeof *out);
    int64_t bytes;
    out->maximum_bytes = DEFAULT_TRANSFER_BYTES;
    if (pd_wiremap_integer(request, "maximumBytes", &bytes)) {
        if (bytes < 1 || (uint64_t)bytes > MAX_PICK_BYTES) {
            *error = "Picker import limit must be between 1 byte and 8 GiB";
            return false;
        }
        out->maximum_bytes = (uint64_t)bytes;
    }
    pd_str mime = {"", 0}, kind, subtype;
    pd_wiremap_text(request, "mimeType", &mime);
    if (mime.len > 0 &&
        !(split_once(mime, '/', &kind, &subtype) && picker_token(kind, false) && picker_token(subtype, true))) {
        *error = "Picker MIME type is invalid";
        return false;
    }
    int64_t type = 0;
    pd_wiremap_integer(request, "type", &type);
    out->kind = type == 1 ? PD_PICK_IMAGE : type == 2 ? PD_PICK_VIDEO : type == 3 ? PD_PICK_AUDIO : type == 5 ? PD_PICK_MEDIA : PD_PICK_ANY;
    int64_t limit = DEFAULT_PICK_LIMIT;
    pd_wiremap_integer(request, "limit", &limit);
    out->limit = (size_t)(limit < 1 ? 1 : limit > MAX_PICK_LIMIT ? MAX_PICK_LIMIT : limit);
    out->mime_type = mime.len ? pd_xstrndup(mime.ptr, mime.len) : NULL;
    return true;
}

void pd_pick_request_free(pd_pick_request *request) {
    free(request->mime_type);
    request->mime_type = NULL;
}

const char **pd_pick_request_extensions(const pd_pick_request *request, size_t *count) {
    if (request->mime_type) {
        return pd_extensions_for_mime(pd_str_c(request->mime_type), count);
    }
    const char *families[2] = {NULL, NULL};
    switch (request->kind) {
    case PD_PICK_IMAGE: families[0] = "image/*"; break;
    case PD_PICK_VIDEO: families[0] = "video/*"; break;
    case PD_PICK_AUDIO: families[0] = "audio/*"; break;
    case PD_PICK_MEDIA: families[0] = "image/*"; families[1] = "video/*"; break;
    case PD_PICK_ANY: break;
    }
    const char **out = pd_xcalloc(2 * MIME_COUNT + 1, sizeof *out);
    size_t n = 0;
    for (int f = 0; f < 2 && families[f]; f++) {
        size_t k;
        const char **some = pd_extensions_for_mime(pd_str_c(families[f]), &k);
        memcpy(out + n, some, k * sizeof *some);
        n += k;
        free(some);
    }
    *count = n;
    return out;
}

uint64_t pd_pick_request_selection_bytes(const pd_pick_request *request) {
    uint64_t bytes = request->maximum_bytes;
    return bytes < MIN_SELECTION_BYTES ? MIN_SELECTION_BYTES : bytes > MAX_PICK_BYTES ? MAX_PICK_BYTES : bytes;
}

static char *exceeds_message(uint64_t maximum_bytes) {
    char text[64];
    snprintf(text, sizeof text, "Selected file exceeds %llu MiB", (unsigned long long)(maximum_bytes / MEBIBYTE));
    return dup_c(text);
}

static bool fail_text(char **error, char *text) {
    *error = text;
    return false;
}

bool pd_import_picked(const char *root_path, const char *source, uint64_t maximum_bytes, pd_file_reference *out,
                      char **error) {
    memset(out, 0, sizeof *out);
    const char *leaf = pd_path_file_name(source);
    pd_string text = {0};
    if (leaf) {
        lossy_c(&text, leaf);
    }
    char *name = text.len ? pd_string_finish(&text) : (pd_string_free(&text), dup_c("document"));
    int input = pd_open_read(source);
    struct stat info;
    if (input < 0 || fstat(input, &info) != 0 || !S_ISREG(info.st_mode)) {
        pd_close(input);
        free(name);
        return fail_text(error, dup_c(UNREADABLE_SELECTION));
    }
    if ((uint64_t)info.st_size > maximum_bytes) {
        pd_close(input);
        free(name);
        return fail_text(error, exceeds_message(maximum_bytes));
    }
    pd_string safe = {0};
    size_t offset = 0, characters = 0, length = strlen(name);
    while (offset < length && characters < 128) {
        uint32_t c = pd_utf8_next(name, length, &offset);
        char mapped = (c < 128 && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                   c == '_' || c == '.' || c == '-'))
                          ? (char)c
                          : '_';
        pd_string_push(&safe, &mapped, 1);
        characters++;
    }
    const char *message;
    char *root = canonical_root(root_path, &message);
    char *directory = root ? pd_files_resolve(root, pd_str_c(PD_IMPORTS_DIRECTORY), &message) : NULL;
    bool ok = directory != NULL;
    if (!ok) {
        *error = dup_c(message);
    } else if (!pd_create_dir_all(directory)) {
        *error = pd_errno_text();
        ok = false;
    }
    pd_staged staged = {NULL, -1};
    char *target = NULL;
    if (ok) {
        char id[37];
        pd_uuid(id);
        pd_string leafname = {0};
        pd_string_push(&leafname, id, 36);
        pd_string_push(&leafname, "-", 1);
        pd_string_push(&leafname, safe.ptr ? safe.ptr : "", safe.len);
        target = pd_path_join(directory, leafname.ptr);
        pd_string_free(&leafname);
        if (!pd_staged_create(&staged, dup_c(target))) {
            *error = pd_errno_text();
            ok = false;
        }
    }
    if (ok) {
        atomic_bool never;
        atomic_init(&never, false);
        uint64_t size = 0;
        char *io = NULL;
        pd_copy_status status = pd_copy_bounded(pd_fd_read, &input, pd_fd_write, &staged.fd, maximum_bytes, &never,
                                                NULL, NULL, &size, &io);
        free(io);
        if (status == PD_COPY_TOO_LARGE) {
            *error = exceeds_message(maximum_bytes);
            ok = false;
        } else if (status != PD_COPY_OK) {
            *error = dup_c(UNREADABLE_SELECTION);
            ok = false;
        } else {
            pd_staged_keep(&staged);
            out->path = relative(root, target, &message);
            if (!out->path) {
                *error = dup_c(message);
                ok = false;
            } else {
                out->mime_type = dup_c(pd_mime_for_name(pd_str_c(name)));
                out->name = name;
                name = NULL;
                out->size = size;
            }
        }
    }
    pd_staged_drop(&staged);
    pd_close(input);
    pd_string_free(&safe);
    free(name);
    free(root);
    free(directory);
    free(target);
    return ok;
}

bool pd_import_selection(const char *root, const char *const *sources, size_t count, const pd_pick_request *request,
                         pd_file_reference **out, size_t *out_count, char **error) {
    *out = NULL;
    *out_count = 0;
    if (count == 0) {
        return fail_text(error, dup_c("No file was selected"));
    }
    uint64_t selection = pd_pick_request_selection_bytes(request), total = 0;
    pd_file_reference *imported = pd_xcalloc(count, sizeof *imported);
    size_t n = 0;
    bool ok = true;
    for (size_t i = 0; i < count && i < request->limit; i++) {
        uint64_t remaining = selection > total ? selection - total : 0;
        if (remaining == 0) {
            char text[64];
            snprintf(text, sizeof text, "Selected files exceed %llu MiB", (unsigned long long)(selection / MEBIBYTE));
            *error = dup_c(text);
            ok = false;
            break;
        }
        uint64_t limit = request->maximum_bytes < remaining ? request->maximum_bytes : remaining;
        if (!pd_import_picked(root, sources[i], limit, &imported[n], error)) {
            ok = false;
            break;
        }
        total += imported[n++].size;
    }
    if (!ok) {
        for (size_t i = 0; i < n; i++) {
            const char *message;
            char *path = pd_files_resolve(root, pd_str_c(imported[i].path), &message);
            if (path) {
                remove(path);
                free(path);
            }
            pd_file_reference_free(&imported[i]);
        }
        free(imported);
        return false;
    }
    *out = imported;
    *out_count = n;
    return true;
}

/* ---- file operations ----------------------------------------------------------------------------- */

static char *io_message(void) { return pd_errno_text(); }

static bool normalized_asset_path(pd_str path, char **out, const char **error) {
    pd_str trimmed = pd_str_trim(path);
    char *normalized = pd_str_replace(trimmed, "\\", "/");
    size_t len = strlen(normalized);
    if (trimmed.len == 0 || normalized[0] == '/' || len > MAX_ASSET_PATH_BYTES ||
        pd_has_control(pd_str_make(normalized, len), false)) {
        free(normalized);
        *error = "Invalid bundled asset path";
        return false;
    }
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || normalized[i] == '/') {
            pd_str segment = pd_str_make(normalized + start, i - start);
            if (segment.len == 0 || pd_str_eq_c(segment, ".") || pd_str_eq_c(segment, "..")) {
                free(normalized);
                *error = "Bundled asset path escapes application bundle";
                return false;
            }
            start = i + 1;
        }
    }
    *out = normalized;
    return true;
}

typedef struct sandbox {
    char *root;
    char *assets;
    atomic_size_t references;
} sandbox;

static sandbox *sandbox_retain(sandbox *s) {
    atomic_fetch_add(&s->references, 1);
    return s;
}

static void sandbox_release(sandbox *s) {
    if (atomic_fetch_sub(&s->references, 1) == 1) {
        free(s->root);
        free(s->assets);
        free(s);
    }
}

/* An operation's outcome: bytes, or the message (malloc'd). */
typedef struct outcome {
    uint8_t *bytes;
    size_t len;
    char *error;
} outcome;

static outcome failed(char *message) {
    outcome result = {NULL, 0, message};
    return result;
}

static outcome failed_c(const char *message) { return failed(dup_c(message)); }

static outcome succeeded(uint8_t *bytes, size_t len) {
    outcome result = {bytes, len, NULL};
    return result;
}

static char *sandbox_resolve(const sandbox *s, pd_str path, char **error) {
    const char *message;
    char *resolved = pd_files_resolve(s->root, path, &message);
    if (!resolved) {
        *error = dup_c(message);
    }
    return resolved;
}

static bool sandbox_reference(const sandbox *s, const char *file, char *mime_type, pd_file_reference *out,
                              char **error) {
    const char *message;
    char *root = canonical_root(s->root, &message);
    if (!root) {
        free(mime_type);
        *error = dup_c(message);
        return false;
    }
    bool ok = reference_of(root, file, mime_type, out, &message);
    free(root);
    if (!ok) {
        *error = dup_c(message);
    }
    return ok;
}

/* `Sandbox::parent`: the parent directory, created when missing. */
static char *parent_of(const char *file, char **error) {
    char *parent = pd_path_parent(file);
    if (!parent) {
        *error = dup_c(ESCAPES_SANDBOX);
        return NULL;
    }
    if (!pd_create_dir_all(parent)) {
        free(parent);
        *error = dup_c("Unable to create destination directory");
        return NULL;
    }
    return parent;
}

static outcome op_read(const sandbox *s, pd_str path) {
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        return failed(error);
    }
    struct stat info;
    if (stat(file, &info) != 0 || !S_ISREG(info.st_mode)) {
        free(file);
        return failed_c(PD_MISSING_FILE);
    }
    if ((uint64_t)info.st_size > PD_FILES_MAX_CONTENT_BYTES) {
        free(file);
        return failed_c(BRIDGE_LIMIT);
    }
    int input = pd_open_read(file);
    free(file);
    if (input < 0) {
        return failed(io_message());
    }
    size_t cap = PD_FILES_MAX_CONTENT_BYTES + 1, len = 0;
    uint8_t *bytes = pd_xmalloc(cap);
    while (len < cap) {
        char *io = NULL;
        long count = pd_fd_read(&input, bytes + len, cap - len, &io);
        if (count < 0) {
            pd_close(input);
            free(bytes);
            return failed(io);
        }
        if (count == 0) {
            break;
        }
        len += (size_t)count;
    }
    pd_close(input);
    if (len > PD_FILES_MAX_CONTENT_BYTES) {
        free(bytes);
        return failed_c(BRIDGE_LIMIT);
    }
    pd_string data = {0};
    pd_base64_encode(&data, bytes, len);
    free(bytes);
    pd_wiremap map = {0};
    pd_wiremap_insert_text(&map, "data", pd_string_view(&data));
    pd_string_free(&data);
    size_t out_len;
    uint8_t *out = encode_map(&map, &out_len);
    return succeeded(out, out_len);
}

/* Writes `bytes` to a staged file next to `file` and publishes it. */
static outcome write_staged(const char *file, const uint8_t *bytes, size_t len) {
    char *error = NULL;
    char *parent = parent_of(file, &error);
    if (!parent) {
        return failed(error);
    }
    pd_staged staged;
    bool ok = pd_staged_create(&staged, pd_staging_path(parent, file));
    free(parent);
    if (!ok) {
        return failed(io_message());
    }
    ok = pd_fd_write(&staged.fd, bytes, len, &error);
    if (ok && !pd_fd_sync(staged.fd)) {
        error = io_message();
        ok = false;
    }
    if (ok && !pd_staged_publish(&staged, file)) {
        error = io_message();
        ok = false;
    }
    pd_staged_drop(&staged);
    return ok ? succeeded(NULL, 0) : failed(error);
}

static outcome op_write(const sandbox *s, pd_str path, pd_str data) {
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        return failed(error);
    }
    if (data.len > MAX_CONTENT_BASE64) {
        free(file);
        return failed_c(BRIDGE_LIMIT);
    }
    uint8_t *bytes;
    size_t len;
    if (!pd_base64_decode(data, &bytes, &len)) {
        free(file);
        return failed_c("Invalid file payload");
    }
    if (len > PD_FILES_MAX_CONTENT_BYTES) {
        free(file);
        free(bytes);
        return failed_c(BRIDGE_LIMIT);
    }
    outcome result = write_staged(file, bytes, len);
    free(bytes);
    free(file);
    return result;
}

static outcome op_sha256(const sandbox *s, pd_str path) {
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        return failed(error);
    }
    if (!pd_is_file(file)) {
        free(file);
        return failed_c(PD_MISSING_FILE);
    }
    int input = pd_open_read(file);
    free(file);
    if (input < 0) {
        return failed(io_message());
    }
    pd_sha256 digest;
    pd_sha256_init(&digest);
    uint8_t *buffer = pd_xmalloc(64 * 1024);
    for (;;) {
        long count = pd_fd_read(&input, buffer, 64 * 1024, &error);
        if (count < 0) {
            free(buffer);
            pd_close(input);
            return failed(error);
        }
        if (count == 0) {
            break;
        }
        pd_sha256_update(&digest, buffer, (size_t)count);
    }
    free(buffer);
    pd_close(input);
    uint8_t sum[32];
    pd_sha256_final(&digest, sum);
    pd_string hex = {0};
    pd_hex(&hex, sum, 32);
    pd_wiremap map = {0};
    pd_wiremap_insert_text(&map, "sha256", pd_string_view(&hex));
    pd_string_free(&hex);
    size_t len;
    uint8_t *out = encode_map(&map, &len);
    return succeeded(out, len);
}

static outcome reference_result(const sandbox *s, const char *file) {
    pd_file_reference reference;
    char *error = NULL;
    if (!sandbox_reference(s, file, NULL, &reference, &error)) {
        return failed(error);
    }
    size_t len;
    uint8_t *bytes = encode_reference(&reference, &len);
    return succeeded(bytes, len);
}

/* `io::copy` of `input` into the staged file, then `sync_all`; `copied` the count. */
static bool copy_into_staged(int input, pd_staged *staged, uint64_t *copied, char **error) {
    uint8_t *buffer = pd_xmalloc(64 * 1024);
    *copied = 0;
    for (;;) {
        long count = pd_fd_read(&input, buffer, 64 * 1024, error);
        if (count < 0) {
            free(buffer);
            return false;
        }
        if (count == 0) {
            break;
        }
        if (!pd_fd_write(&staged->fd, buffer, (size_t)count, error)) {
            free(buffer);
            return false;
        }
        *copied += (uint64_t)count;
    }
    free(buffer);
    if (!pd_fd_sync(staged->fd)) {
        *error = io_message();
        return false;
    }
    return true;
}

static outcome op_copy_asset(const sandbox *s, pd_str asset, pd_str path) {
    const char *message;
    char *asset_path;
    if (!normalized_asset_path(asset, &asset_path, &message)) {
        return failed_c(message);
    }
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        free(asset_path);
        return failed(error);
    }
    const char *missing = "Bundled asset does not exist";
    char *assets = pd_canonicalize(s->assets);
    char *joined = assets ? pd_path_join(assets, asset_path) : NULL;
    char *source = joined ? pd_canonicalize(joined) : NULL;
    free(joined);
    free(asset_path);
    outcome result;
    if (!source) {
        result = failed_c(missing);
    } else if (!pd_path_starts_with(source, assets)) {
        result = failed_c("Bundled asset path escapes application bundle");
    } else if (!pd_is_file(source)) {
        result = failed_c(missing);
    } else {
        char *parent = parent_of(file, &error);
        if (!parent) {
            result = failed(error);
        } else {
            char *staging = pd_staging_path(parent, file);
            pd_staged staged = {NULL, -1};
            int input = -1;
            if (!pd_staged_create(&staged, dup_c(staging))) {
                result = failed(io_message());
            } else if ((input = pd_open_read(source)) < 0) {
                result = failed_c(missing);
            } else {
                uint64_t copied;
                if (!copy_into_staged(input, &staged, &copied, &error)) {
                    result = failed(error);
                } else if (!pd_staged_publish(&staged, file)) {
                    result = failed(io_message());
                } else {
                    result = reference_result(s, file);
                }
            }
            pd_close(input);
            pd_staged_drop(&staged);
            free(staging);
            free(parent);
        }
    }
    free(source);
    free(assets);
    free(file);
    return result;
}

static outcome op_stat(const sandbox *s, pd_str path) {
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        return failed(error);
    }
    outcome result = pd_is_file(file) ? reference_result(s, file) : failed_c(PD_MISSING_FILE);
    free(file);
    return result;
}

static outcome op_exists(const sandbox *s, pd_str path) {
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        return failed(error);
    }
    pd_wiremap map = {0};
    pd_wiremap_insert_boolean(&map, "exists", pd_is_file(file));
    pd_wiremap_insert_boolean(&map, "directory", pd_is_dir(file));
    free(file);
    size_t len;
    uint8_t *bytes = encode_map(&map, &len);
    return succeeded(bytes, len);
}

typedef struct listed {
    char *path;
    char *key; /* `to_string_lossy().to_lowercase()` of the name */
    size_t order;
} listed;

static int compare_listed(const void *a, const void *b) {
    const listed *x = a, *y = b;
    int order = strcmp(x->key, y->key);
    return order ? order : (x->order < y->order ? -1 : x->order > y->order);
}

static outcome op_list(const sandbox *s, pd_str path) {
    const char *message;
    char *root = canonical_root(s->root, &message);
    if (!root) {
        return failed_c(message);
    }
    char *error = NULL;
    char *directory = pd_str_trim(path).len == 0 ? dup_c(root) : sandbox_resolve(s, path, &error);
    if (!directory) {
        free(root);
        return failed(error);
    }
#if defined(_WIN32)
    free(directory);
    free(root);
    return failed_c("Directory does not exist");
#else
    DIR *dir = opendir(directory);
    if (!dir) {
        free(directory);
        free(root);
        return failed_c("Directory does not exist");
    }
    listed *files = NULL;
    size_t n = 0, cap = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char *full = pd_path_join(directory, entry->d_name);
        if (!pd_is_file(full)) {
            free(full);
            continue;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            files = pd_xrealloc(files, cap * sizeof *files);
        }
        pd_string lossy = {0}, lower = {0};
        lossy_c(&lossy, entry->d_name);
        pd_str_to_lowercase(pd_string_view(&lossy), &lower);
        pd_string_free(&lossy);
        files[n].path = full;
        files[n].key = pd_string_finish(&lower);
        files[n].order = n;
        n++;
    }
    closedir(dir);
    free(directory);
    if (n > 1) {
        qsort(files, n, sizeof *files, compare_listed);
    }
    pd_file_reference *items = pd_xcalloc(n ? n : 1, sizeof *items);
    size_t count = 0, bytes = 2;
    outcome result = {NULL, 0, NULL};
    for (size_t i = 0; i < n && !result.error; i++) {
        if (!reference_of(root, files[i].path, NULL, &items[count], &message)) {
            result = failed_c(message);
            break;
        }
        bytes += strlen(items[count].path) + strlen(items[count].name) + strlen(items[count].mime_type) + 64;
        count++;
        if (bytes > MAX_LISTING_BYTES) {
            result = failed_c("Directory listing exceeds the one MiB bridge limit");
        }
    }
    if (!result.error) {
        pd_wiremap map = pd_items_map(items, count);
        result.bytes = encode_map(&map, &result.len);
        if (result.len > PD_MAX_WIRE_MAP_BYTES) {
            free(result.bytes);
            result = failed_c("Directory listing exceeds the one MiB bridge limit");
        }
    }
    for (size_t i = 0; i < count; i++) {
        pd_file_reference_free(&items[i]);
    }
    for (size_t i = 0; i < n; i++) {
        free(files[i].path);
        free(files[i].key);
    }
    free(items);
    free(files);
    free(root);
    return result;
#endif
}

static outcome op_delete(const sandbox *s, pd_str path) {
    char *error = NULL;
    char *file = sandbox_resolve(s, path, &error);
    if (!file) {
        return failed(error);
    }
    outcome result = !pd_is_file(file)        ? failed_c(PD_MISSING_FILE)
                     : remove(file) != 0      ? failed_c("Unable to delete file")
                                              : succeeded(NULL, 0);
    free(file);
    return result;
}

static outcome op_transfer(const sandbox *s, pd_str from, pd_str to, bool moving, bool overwrite) {
    char *error = NULL;
    char *source = sandbox_resolve(s, from, &error);
    if (!source) {
        return failed(error);
    }
    char *target = sandbox_resolve(s, to, &error);
    if (!target) {
        free(source);
        return failed(error);
    }
    outcome result = {NULL, 0, NULL};
    if (!pd_exists(source)) {
        result = failed_c("Source does not exist");
    } else if (strcmp(source, target) == 0) {
        result = failed_c("Source and destination are the same");
    } else if (!moving && !pd_is_file(source)) {
        result = failed_c("Only files can be copied");
    } else if (pd_path_starts_with(target, source)) {
        result = failed_c("Cannot move a directory inside itself");
    } else if (pd_exists(target) && !overwrite) {
        result = failed_c("Destination already exists");
    } else if (pd_exists(target) && !(pd_is_file(target) && pd_is_file(source))) {
        result = failed_c("Only files can replace an existing destination");
    }
    char *parent = NULL;
    if (!result.error) {
        parent = parent_of(target, &error);
        if (!parent) {
            result = failed(error);
        }
    }
    if (!result.error && moving) {
        if (rename(source, target) != 0) {
            result = failed(io_message());
        }
    } else if (!result.error) {
        const char *name = pd_path_file_name(target);
        pd_string leaf = {0};
        char id[37];
        pd_uuid(id);
        pd_string_push(&leaf, ".", 1);
        if (name) {
            lossy_c(&leaf, name);
        }
        pd_string_push(&leaf, ".tmp-", 5);
        pd_string_push(&leaf, id, 36);
        char *staging = pd_path_join(parent, leaf.ptr);
        pd_string_free(&leaf);
        pd_staged staged = {NULL, -1};
        uint64_t expected, copied;
        int input = -1;
        if (!pd_staged_create(&staged, dup_c(staging))) {
            result = failed(io_message());
        } else if (!pd_file_size(source, &expected) || (input = pd_open_read(source)) < 0) {
            result = failed(io_message());
        } else {
            if (!copy_into_staged(input, &staged, &copied, &error)) {
                result = failed(error);
            } else if (copied != expected) {
                result = failed_c("Source changed during copy");
            } else if (!pd_staged_publish(&staged, target)) {
                result = failed(io_message());
            }
        }
        pd_close(input);
        pd_staged_drop(&staged);
        free(staging);
    }
    if (!result.error) {
        result = reference_result(s, target);
    }
    free(parent);
    free(source);
    free(target);
    return result;
}

static outcome op_make_directory(const sandbox *s, pd_str path) {
    char *error = NULL;
    char *directory = sandbox_resolve(s, path, &error);
    if (!directory) {
        return failed(error);
    }
    outcome result;
    const char *message;
    char *root = NULL;
    if (pd_is_file(directory)) {
        result = failed_c("A file already exists at this path");
    } else if (!pd_create_dir_all(directory)) {
        result = failed_c("Unable to create directory");
    } else if (!(root = canonical_root(s->root, &message))) {
        result = failed_c(message);
    } else {
        char *wire = relative(root, directory, &message);
        if (!wire) {
            result = failed_c(message);
        } else {
            pd_wiremap map = {0};
            pd_wiremap_insert_text(&map, "path", pd_str_c(wire));
            free(wire);
            size_t len;
            uint8_t *bytes = encode_map(&map, &len);
            result = succeeded(bytes, len);
        }
    }
    free(root);
    free(directory);
    return result;
}

static outcome required(const pd_wiremap *request, const char *key, pd_str *out) {
    char *error = NULL;
    if (!pd_required_text(request, key, out, &error)) {
        return failed(error);
    }
    return succeeded(NULL, 0);
}

#define REQUIRE(key, var)                         \
    pd_str var;                                   \
    do {                                          \
        outcome missing_ = required(request, key, &var); \
        if (missing_.error) {                     \
            return missing_;                      \
        }                                         \
    } while (0)

/* `Sandbox::run`. */
static outcome sandbox_run(const sandbox *s, const char *method, const pd_wiremap *request) {
    if (strcmp(method, "read") == 0) {
        REQUIRE("path", path);
        return op_read(s, path);
    }
    if (strcmp(method, "write") == 0) {
        REQUIRE("path", path);
        REQUIRE("data", data);
        return op_write(s, path, data);
    }
    if (strcmp(method, "sha256") == 0) {
        REQUIRE("path", path);
        return op_sha256(s, path);
    }
    if (strcmp(method, "copyAsset") == 0) {
        REQUIRE("assetPath", asset);
        REQUIRE("path", path);
        return op_copy_asset(s, asset, path);
    }
    if (strcmp(method, "stat") == 0) {
        REQUIRE("path", path);
        return op_stat(s, path);
    }
    if (strcmp(method, "exists") == 0) {
        REQUIRE("path", path);
        return op_exists(s, path);
    }
    if (strcmp(method, "list") == 0) {
        REQUIRE("path", path);
        return op_list(s, path);
    }
    if (strcmp(method, "delete") == 0) {
        REQUIRE("path", path);
        return op_delete(s, path);
    }
    if (strcmp(method, "move") == 0 || strcmp(method, "copy") == 0) {
        REQUIRE("from", from);
        REQUIRE("to", to);
        bool overwrite = false;
        pd_wiremap_boolean(request, "overwrite", &overwrite);
        return op_transfer(s, from, to, strcmp(method, "move") == 0, overwrite);
    }
    if (strcmp(method, "makeDirectory") == 0) {
        REQUIRE("path", path);
        return op_make_directory(s, path);
    }
    pd_string text = {0};
    pd_string_push(&text, "Unknown files method ", 21);
    pd_string_push(&text, method, strlen(method));
    return failed(pd_string_finish(&text));
}

static void reply_outcome(pd_reply reply, outcome result) {
    if (result.error) {
        pd_reply_failure(reply, result.error);
        free(result.error);
    } else {
        pd_reply_send(reply, PD_MODULE_SUCCESS, result.bytes, result.len);
        free(result.bytes);
    }
}

/* ---- saving -------------------------------------------------------------------------------- */

bool pd_save_request(const pd_wiremap *request, char **name_out, char **title_out, uint8_t **bytes, size_t *len,
                     char **error) {
    *name_out = *title_out = NULL;
    *bytes = NULL;
    *len = 0;
    pd_str title = {"", 0};
    pd_wiremap_text(request, "title", &title);
    if (title.len > 512 || pd_has_control(title, false)) {
        return fail_text(error, dup_c("Invalid save dialog title"));
    }
    pd_str name;
    if (!pd_required_text(request, "defaultName", &name, error)) {
        return false;
    }
    if (name.len == 0 || name.len > 255 || pd_has_control(name, false) || memchr(name.ptr, '/', name.len) ||
        memchr(name.ptr, '\\', name.len)) {
        return fail_text(error, dup_c("Invalid save filename"));
    }
    pd_str encoded;
    if (!pd_required_text(request, "data", &encoded, error)) {
        return false;
    }
    if (encoded.len > MAX_CONTENT_BASE64) {
        return fail_text(error, dup_c(BRIDGE_LIMIT));
    }
    if (!pd_base64_decode(encoded, bytes, len)) {
        return fail_text(error, dup_c("Invalid file payload"));
    }
    if (*len > PD_FILES_MAX_CONTENT_BYTES) {
        free(*bytes);
        *bytes = NULL;
        *len = 0;
        return fail_text(error, dup_c(BRIDGE_LIMIT));
    }
    *name_out = pd_xstrndup(name.ptr, name.len);
    *title_out = pd_xstrndup(title.ptr, title.len);
    return true;
}

char *pd_save_selected(const char *path, const uint8_t *bytes, size_t len) {
    if (len > PD_FILES_MAX_CONTENT_BYTES) {
        return dup_c(BRIDGE_LIMIT);
    }
    struct stat info;
#if defined(_WIN32)
    if (stat(path, &info) == 0 && !S_ISREG(info.st_mode)) {
#else
    if (lstat(path, &info) == 0 && (S_ISLNK(info.st_mode) || !S_ISREG(info.st_mode))) {
#endif
        return dup_c("Selected destination is not a regular file");
    }
    char *parent = pd_path_parent(path);
    if (!parent) {
        return dup_c("Invalid save destination");
    }
    pd_staged staged;
    bool ok = pd_staged_create(&staged, pd_staging_path(parent, path));
    free(parent);
    if (!ok) {
        return io_message();
    }
    char *error = NULL;
    ok = pd_fd_write(&staged.fd, bytes, len, &error);
    if (ok && !pd_fd_sync(staged.fd)) {
        error = io_message();
        ok = false;
    }
    if (ok && !pd_staged_publish(&staged, path)) {
        error = io_message();
    }
    pd_staged_drop(&staged);
    return error;
}

/* ---- opening files --------------------------------------------------------------------------- */

typedef struct reaper {
    long pid;
} reaper;

#if !defined(_WIN32)
static void reap(void *data) {
    reaper *r = data;
    int status;
    while (waitpid((pid_t)r->pid, &status, 0) < 0 && errno == EINTR) {
    }
    free(r);
}
#endif

/* `launch`: the system's opener as a direct process launch with the path as
 * one argument; a launcher still running after two seconds is a viewer that
 * opened. */
static char *launch(const char *path) {
#if defined(_WIN32)
    (void)path;
    return dup_c(NO_APPLICATION);
#else
#if defined(__APPLE__)
    char *argv[] = {"open", (char *)path, NULL};
#else
    char *argv[] = {"xdg-open", (char *)path, NULL};
#endif
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int spawned = posix_spawnp(&pid, argv[0], &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawned != 0) {
        return dup_c(NO_APPLICATION);
    }
    uint64_t deadline = pd_monotonic_ms() + 2000;
    for (;;) {
        int status;
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) {
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? NULL : dup_c(NO_APPLICATION);
        }
        if (done < 0 && errno != EINTR) {
            return dup_c(FALLBACK);
        }
        if (pd_monotonic_ms() >= deadline) {
            reaper *r = pd_xcalloc(1, sizeof *r);
            r->pid = pid;
            if (!pd_thread_spawn("pam-files-open", reap, r)) {
                free(r);
            }
            return NULL;
        }
        pd_sleep_ms(20);
    }
#endif
}

/* ---- downloads ----------------------------------------------------------------------------------- */

typedef struct download_request {
    char *url;
    char *path;
    uint64_t maximum_bytes;
    pd_http_headers headers;
} download_request;

static void download_request_free(download_request *request) {
    free(request->url);
    free(request->path);
    pd_http_headers_free(&request->headers);
}

static bool download_headers(pd_str json, pd_http_headers *out, const char **error) {
    static const char *const UNSAFE = "Download request headers are invalid or unsafe";
    memset(out, 0, sizeof *out);
    if (pd_str_trim(json).len == 0) {
        return true;
    }
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        *error = UNSAFE;
        return false;
    }
    bool ok = true;
    if (value.kind == PD_JSON_ARRAY && value.u.array.len == 0) {
        ok = true;
    } else if (value.kind != PD_JSON_OBJECT) {
        *error = UNSAFE;
        ok = false;
    } else if (value.u.object.len > MAX_DOWNLOAD_HEADERS) {
        *error = "Downloads accept at most 32 request headers";
        ok = false;
    } else {
        for (size_t i = 0; i < value.u.object.len && ok; i++) {
            const pd_json_member *member = &value.u.object.items[i];
            pd_str name = pd_str_make(member->key, member->key_len), text;
            if (member->value.kind != PD_JSON_STRING || !pd_json_as_str(&member->value, &text)) {
                *error = UNSAFE;
                ok = false;
            } else if (!pd_header_token(name) || pd_utf8_char_count(text) > MAX_HEADER_VALUE_CHARACTERS ||
                       pd_has_control(text, true)) {
                *error = UNSAFE;
                ok = false;
            } else {
                char *lower = pd_ascii_lower(name);
                if (strcmp(lower, "connection") == 0 || strcmp(lower, "content-length") == 0 ||
                    strcmp(lower, "host") == 0 || strcmp(lower, "transfer-encoding") == 0) {
                    *error = "Download request header is not allowed";
                    ok = false;
                } else {
                    pd_http_headers_push(out, name, text);
                }
                free(lower);
            }
        }
    }
    pd_json_free(&value);
    if (!ok) {
        pd_http_headers_free(out);
    }
    return ok;
}

static bool parse_download_request(const pd_wiremap *request, download_request *out, char **error) {
    memset(out, 0, sizeof *out);
    pd_str url;
    if (!pd_required_text(request, "url", &url, error)) {
        return false;
    }
    pd_url parsed;
    bool valid = pd_parse_url(url, &parsed);
    if (!valid || strcmp(parsed.scheme, "https") != 0 || pd_utf8_char_count(url) > MAX_URL_CHARACTERS) {
        if (valid) {
            pd_url_free(&parsed);
        }
        return fail_text(error, dup_c("Download URL must be an absolute HTTPS URL"));
    }
    bool credentials = parsed.credentials;
    pd_url_free(&parsed);
    if (credentials) {
        return fail_text(error, dup_c("Download URL cannot contain credentials"));
    }
    out->maximum_bytes = DEFAULT_TRANSFER_BYTES;
    int64_t bytes;
    if (pd_wiremap_integer(request, "maximumBytes", &bytes)) {
        if (bytes < 1 || (uint64_t)bytes > MAX_DOWNLOAD_BYTES) {
            return fail_text(error, dup_c("Invalid download size limit"));
        }
        out->maximum_bytes = (uint64_t)bytes;
    }
    pd_str path;
    if (!pd_required_text(request, "path", &path, error)) {
        return false;
    }
    pd_str *parts;
    size_t count;
    const char *message;
    if (!segments(path, &parts, &count, &message)) {
        return fail_text(error, dup_c(message));
    }
    free(parts);
    pd_str headers = {"", 0};
    pd_wiremap_text(request, "headers", &headers);
    if (!download_headers(headers, &out->headers, &message)) {
        return fail_text(error, dup_c(message));
    }
    out->url = pd_xstrndup(url.ptr, url.len);
    out->path = pd_xstrndup(path.ptr, path.len);
    return true;
}

/* `response_mime` (malloc'd), NULL when implausible. */
static char *response_mime(const char *content_type) {
    if (!content_type) {
        return NULL;
    }
    const char *semicolon = strchr(content_type, ';');
    pd_str mime = pd_str_trim(pd_str_make(content_type, semicolon ? (size_t)(semicolon - content_type)
                                                                   : strlen(content_type)));
    pd_str kind, subtype;
    if (mime.len > 255 || !split_once(mime, '/', &kind, &subtype) || kind.len == 0 || subtype.len == 0) {
        return NULL;
    }
    for (size_t i = 0; i < mime.len; i++) {
        unsigned char c = (unsigned char)mime.ptr[i];
        if (c < 0x21 || c > 0x7E || c == '"') {
            return NULL;
        }
    }
    return pd_ascii_lower(mime);
}

typedef void (*download_progress)(void *context, uint64_t written, uint64_t total);

typedef struct progress_relay {
    download_progress report;
    void *context;
    uint64_t declared;
} progress_relay;

static void relay(void *context, uint64_t written) {
    progress_relay *r = context;
    if (r->report) {
        r->report(r->context, written, r->declared);
    }
}

/* `download`: the file's reference, or false with `*error` (malloc'd). */
static bool download(const pd_http *http, const sandbox *s, const download_request *request,
                     const atomic_bool *cancel, download_progress report, void *context, pd_file_reference *out,
                     char **error) {
#define CANCELLED() atomic_load_explicit(cancel, memory_order_relaxed)
    memset(out, 0, sizeof *out);
    char *target = sandbox_resolve(s, pd_str_c(request->path), error);
    if (!target) {
        return false;
    }
    if (pd_is_dir(target)) {
        free(target);
        return fail_text(error, dup_c("Only files can replace an existing destination"));
    }
    char *parent = parent_of(target, error);
    if (!parent) {
        free(target);
        return false;
    }
    pd_http_headers headers = {0};
    pd_http_headers_push(&headers, pd_str_c("Accept-Encoding"), pd_str_c("identity"));
    for (size_t i = 0; i < request->headers.len; i++) {
        pd_http_headers_push(&headers, pd_str_c(request->headers.items[i].name), pd_str_c(request->headers.items[i].value));
    }
    pam_http_request outgoing = pd_http_get(request->url);
    outgoing.headers = headers.items;
    outgoing.header_count = headers.len;
    outgoing.connect_timeout_ms = 15000;
    outgoing.read_timeout_ms = 30000;
    bool ok = false;
    pam_http_response response;
    memset(&response, 0, sizeof response);
    bool have_response = false;
    pd_staged staged = {NULL, -1};
    if (CANCELLED()) {
        *error = dup_c(DOWNLOAD_CANCELLED);
        goto done;
    }
    char *message = NULL;
    if (http->client->send(http->client, &outgoing, NULL, NULL, cancel, &response, &message) != 0) {
        if (CANCELLED()) {
            free(message);
            *error = dup_c(DOWNLOAD_CANCELLED);
        } else if (!message || !*message) {
            free(message);
            *error = dup_c("Download failed");
        } else {
            *error = message;
        }
        goto done;
    }
    have_response = true;
    if (response.status < 200 || response.status >= 300) {
        char text[64];
        snprintf(text, sizeof text, "Download failed with HTTP %u", (unsigned)response.status);
        *error = dup_c(text);
        goto done;
    }
    if (response.has_content_length && response.content_length > request->maximum_bytes) {
        *error = dup_c(DOWNLOAD_LIMIT);
        goto done;
    }
    if (!pd_staged_create(&staged, pd_staging_path(parent, target))) {
        *error = io_message();
        goto done;
    }
    pd_http_body_reader reader = {http, response.body};
    progress_relay progress = {report, context, response.has_content_length ? response.content_length : 0};
    uint64_t written = 0;
    char *io = NULL;
    switch (pd_copy_bounded(pd_http_body_reader_read, &reader, pd_fd_write, &staged.fd, request->maximum_bytes,
                            cancel, relay, &progress, &written, &io)) {
    case PD_COPY_OK: break;
    case PD_COPY_CANCELLED: *error = dup_c(DOWNLOAD_CANCELLED); goto done;
    case PD_COPY_TOO_LARGE: *error = dup_c(DOWNLOAD_LIMIT); goto done;
    case PD_COPY_IO:
        if (CANCELLED()) {
            free(io);
            *error = dup_c(DOWNLOAD_CANCELLED);
        } else {
            *error = io ? io : dup_c("");
        }
        goto done;
    }
    if (response.has_content_length && response.content_length != written) {
        *error = dup_c("Download was interrupted");
        goto done;
    }
    if (!pd_fd_sync(staged.fd)) {
        *error = io_message();
        goto done;
    }
    if (CANCELLED()) {
        *error = dup_c(DOWNLOAD_CANCELLED);
        goto done;
    }
    if (!pd_staged_publish(&staged, target)) {
        *error = io_message();
        goto done;
    }
    ok = sandbox_reference(s, target, response_mime(pd_http_response_header(&response, "content-type")), out, error);
done:
    pd_staged_drop(&staged);
    if (have_response) {
        http->response_free(&response);
    }
    pd_http_headers_free(&headers);
    free(parent);
    free(target);
    return ok;
#undef CANCELLED
}

static pd_wiremap progress_event(uint64_t written, uint64_t total) {
    pd_wiremap map = {0};
    pd_wiremap_insert_integer(&map, "state", DOWNLOAD_PROGRESS);
    pd_wiremap_insert_integer(&map, "bytesWritten", clamp_i64(written));
    pd_wiremap_insert_integer(&map, "totalBytes", clamp_i64(total));
    return map;
}

static pd_wiremap complete_event(const pd_file_reference *reference) {
    int64_t size = clamp_i64(reference->size);
    pd_wiremap map = pd_file_reference_map(reference);
    pd_wiremap_insert_integer(&map, "state", DOWNLOAD_COMPLETE);
    pd_wiremap_insert_integer(&map, "bytesWritten", size);
    pd_wiremap_insert_integer(&map, "totalBytes", size);
    return map;
}

static pd_wiremap failed_event(const char *message) {
    pd_wiremap map = {0};
    pd_wiremap_insert_integer(&map, "state", DOWNLOAD_FAILED);
    pd_wiremap_insert_integer(&map, "bytesWritten", 0);
    pd_wiremap_insert_integer(&map, "totalBytes", 0);
    pd_wiremap_insert_text(&map, "message", pd_str_c(message));
    return map;
}

static void channel_send(pd_watch_channel *channel, pd_wiremap map, bool terminal) {
    size_t len;
    uint8_t *bytes = encode_map(&map, &len);
    if (terminal) {
        pd_watch_finish(channel, bytes, len);
    } else {
        pd_watch_offer(channel, bytes, len);
    }
    free(bytes);
}

/* ---- module ------------------------------------------------------------------------------------- */

typedef struct download_task {
    int64_t id;
    pd_watch_channel *channel;
    pd_flag *cancel;
} download_task;

typedef struct files_module {
    pd_host_module base;
    sandbox *sandbox;
    pd_http http;
    pd_serial_worker *worker;
    pd_worker_pool *pool;
    download_task *downloads;
    size_t download_count, download_cap;
    int64_t next_download;
    pd_flag *stale;
    pd_file_opener opener;
} files_module;

static void task_cancel(download_task *task) {
    atomic_store_explicit(&task->cancel->value, true, memory_order_relaxed);
    pd_watch_close(task->channel);
    pd_watch_release(task->channel);
    pd_flag_release(task->cancel);
}

typedef struct serial_job {
    sandbox *sandbox;
    char *method;
    pd_wiremap request;
    pd_reply reply;
} serial_job;

static void run_serial(void *data, bool cancelled) {
    serial_job *job = data;
    if (cancelled) {
        pd_reply_drop(job->reply);
    } else {
        reply_outcome(job->reply, sandbox_run(job->sandbox, job->method, &job->request));
    }
    sandbox_release(job->sandbox);
    free(job->method);
    pd_wiremap_free(&job->request);
    free(job);
}

typedef struct open_job {
    sandbox *sandbox;
    char *path;
    pd_file_opener opener;
    pd_reply reply;
} open_job;

static void run_open(void *data) {
    open_job *job = data;
    char *error = NULL;
    char *file = sandbox_resolve(job->sandbox, pd_str_c(job->path), &error);
    if (file) {
        error = pd_is_file(file) ? job->opener(file) : dup_c(PD_MISSING_FILE);
        free(file);
    }
    if (error) {
        pd_reply_failure(job->reply, error);
        free(error);
    } else {
        pd_reply_done(job->reply);
    }
    sandbox_release(job->sandbox);
    free(job->path);
    free(job);
}

typedef struct download_job {
    pd_http http;
    sandbox *sandbox;
    download_request request;
    pd_flag *cancel;
    pd_reply reply;              /* one-shot */
    pd_watch_channel *channel;   /* streamed */
    bool has_reported;
    uint64_t reported;
} download_job;

static void report_percent(void *context, uint64_t written, uint64_t total) {
    download_job *job = context;
    uint64_t percent = 0;
    if (total != 0) {
        uint64_t scaled = written > UINT64_MAX / 100 ? UINT64_MAX : written * 100;
        percent = scaled / total;
    }
    if (!job->has_reported || job->reported != percent) {
        job->has_reported = true;
        job->reported = percent;
        channel_send(job->channel, progress_event(written, total), false);
    }
}

static void run_download(void *data, bool cancelled) {
    download_job *job = data;
    if (cancelled) {
        if (!job->channel) {
            pd_reply_drop(job->reply);
        }
    } else {
        pd_file_reference reference;
        char *error = NULL;
        bool ok = download(&job->http, job->sandbox, &job->request, &job->cancel->value,
                           job->channel ? report_percent : NULL, job, &reference, &error);
        if (job->channel) {
            channel_send(job->channel, ok ? complete_event(&reference) : failed_event(error), true);
        } else if (ok) {
            pd_wiremap map = pd_file_reference_map(&reference);
            pd_reply_map(job->reply, &map);
            pd_wiremap_free(&map);
        } else {
            pd_reply_failure(job->reply, error);
        }
        if (ok) {
            pd_file_reference_free(&reference);
        }
        free(error);
    }
    if (job->channel) {
        pd_watch_release(job->channel);
    }
    pd_flag_release(job->cancel);
    sandbox_release(job->sandbox);
    download_request_free(&job->request);
    free(job);
}

static download_task *find_download(files_module *module, int64_t id, size_t *index) {
    for (size_t i = 0; i < module->download_count; i++) {
        if (module->downloads[i].id == id) {
            *index = i;
            return &module->downloads[i];
        }
    }
    return NULL;
}

static void files_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    files_module *module = (files_module *)self;
    pd_wiremap request;
    const char *decode_error = NULL;
    if (!pd_request_map(payload, len, &request, &decode_error)) {
        pd_reply_failure(reply, decode_error);
        return;
    }
    static const char *const SERIAL[] = {"read", "write", "sha256", "copyAsset", "stat", "exists",
                                         "list", "delete", "move",   "copy",      "makeDirectory"};
    for (size_t i = 0; i < sizeof SERIAL / sizeof SERIAL[0]; i++) {
        if (pd_str_eq_c(method, SERIAL[i])) {
            serial_job *job = pd_xcalloc(1, sizeof *job);
            job->sandbox = sandbox_retain(module->sandbox);
            job->method = pd_xstrndup(method.ptr, method.len);
            job->request = request;
            job->reply = reply;
            pd_serial_worker_run(module->worker, run_serial, job);
            return;
        }
    }
    char *error = NULL;
    int64_t id;
    if (pd_str_eq_c(method, "open")) {
        pd_str path;
        if (!pd_required_text(&request, "path", &path, &error)) {
            pd_reply_failure(reply, error);
            free(error);
        } else {
            open_job *job = pd_xcalloc(1, sizeof *job);
            job->sandbox = sandbox_retain(module->sandbox);
            job->path = pd_xstrndup(path.ptr, path.len);
            job->opener = module->opener;
            job->reply = reply;
            if (!pd_thread_spawn("pam-files-open", run_open, job)) {
                /* The reply moved into the thread; a failed spawn drops it unanswered. */
                pd_reply_drop(job->reply);
                sandbox_release(job->sandbox);
                free(job->path);
                free(job);
            }
        }
    } else if (pd_str_eq_c(method, "download") || pd_str_eq_c(method, "downloadStart")) {
        bool streamed = pd_str_eq_c(method, "downloadStart");
        download_job *job = pd_xcalloc(1, sizeof *job);
        if (!parse_download_request(&request, &job->request, &error)) {
            pd_reply_failure(reply, error);
            free(error);
            download_request_free(&job->request);
            free(job);
        } else {
            job->http = module->http;
            job->sandbox = sandbox_retain(module->sandbox);
            if (streamed) {
                id = ++module->next_download;
                if (module->download_count == module->download_cap) {
                    module->download_cap = module->download_cap ? module->download_cap * 2 : 8;
                    module->downloads =
                        pd_xrealloc(module->downloads, module->download_cap * sizeof *module->downloads);
                }
                download_task *task = &module->downloads[module->download_count++];
                task->id = id;
                task->channel = pd_watch_new();
                task->cancel = pd_flag_new();
                job->channel = pd_watch_retain(task->channel);
                job->cancel = pd_flag_retain(task->cancel);
                pd_worker_pool_run(module->pool, run_download, job);
                pd_wiremap map = {0};
                pd_wiremap_insert_integer(&map, "subscription", id);
                pd_reply_map(reply, &map);
                pd_wiremap_free(&map);
            } else {
                job->cancel = pd_flag_retain(module->stale);
                job->reply = reply;
                pd_worker_pool_run(module->pool, run_download, job);
            }
        }
    } else if (pd_str_eq_c(method, "downloadNext")) {
        size_t index;
        download_task *task;
        if (!pd_wiremap_integer(&request, "subscription", &id)) {
            pd_reply_failure(reply, "File download subscription is required");
        } else if ((task = find_download(module, id, &index))) {
            pd_watch_next_reply(task->channel, reply);
        } else {
            pd_reply_failure(reply, "File download not found");
        }
    } else if (pd_str_eq_c(method, "downloadCancel")) {
        size_t index;
        download_task *task;
        if (pd_wiremap_integer(&request, "subscription", &id) && (task = find_download(module, id, &index))) {
            download_task removed = *task;
            module->downloads[index] = module->downloads[--module->download_count];
            task_cancel(&removed);
        }
        pd_reply_done(reply);
    } else if (pd_str_eq_c(method, "share")) {
        pd_reply_failure(reply, "Sharing is not available on this platform");
    } else if (pd_str_eq_c(method, "isPackageInstalled")) {
        pd_wiremap map = {0};
        pd_wiremap_insert_boolean(&map, "supported", false);
        pd_wiremap_insert_boolean(&map, "installed", false);
        pd_reply_map(reply, &map);
        pd_wiremap_free(&map);
    } else if (pd_str_eq_c(method, "importUri")) {
        pd_reply_failure(reply, "Only content URIs can be imported");
    } else if (pd_str_eq_c(method, "capture")) {
        pd_reply_failure(reply, "Camera is unavailable");
    } else {
        pd_reply_failuref(reply, "Unknown files method %.*s", (int)method.len, method.ptr);
    }
    pd_wiremap_free(&request);
}

static void files_reset(pd_host_module *self) {
    files_module *module = (files_module *)self;
    for (size_t i = 0; i < module->download_count; i++) {
        task_cancel(&module->downloads[i]);
    }
    module->download_count = 0;
    atomic_store_explicit(&module->stale->value, true, memory_order_relaxed);
    pd_flag_release(module->stale);
    module->stale = pd_flag_new();
}

static void files_free(pd_host_module *self) {
    files_module *module = (files_module *)self;
    files_reset(self);
    pd_flag_release(module->stale);
    free(module->downloads);
    pd_worker_pool_free(module->pool);
    pd_serial_worker_free(module->worker);
    sandbox_release(module->sandbox);
    free(module);
}

pd_host_module *pd_files_module_new(const char *data_directory, const char *assets_directory, pd_http http) {
    files_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = files_call;
    module->base.reset = files_reset;
    module->base.free = files_free;
    module->sandbox = pd_xcalloc(1, sizeof *module->sandbox);
    module->sandbox->root = pd_sandbox_root(data_directory);
    module->sandbox->assets = dup_c(assets_directory);
    atomic_init(&module->sandbox->references, 1);
    module->http = http;
    module->worker = pd_serial_worker_new("pam-files");
    module->pool = pd_worker_pool_new("pam-files-download", DOWNLOAD_THREADS);
    module->stale = pd_flag_new();
    module->opener = launch;
    return &module->base;
}

void pd_files_module_set_opener(pd_host_module *files, pd_file_opener opener) {
    ((files_module *)files)->opener = opener;
}

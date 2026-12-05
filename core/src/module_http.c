/* modules/http.rs: the application's network requests.
 *
 * One-shot requests (`request`, `upload`, `get`) run on a pool of four
 * threads and answer once with the whole response as text. Streamed
 * transfers (`transferStart` / `transferNext` / `transferCancel`) upload a
 * multipart form or a raw sandbox file on their own pool and report progress
 * through a watch channel. HTTPS only, unless built for development or the
 * host is the loopback; redirects are never followed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "net_internal.h"
#include "pd_thread.h"

#define MAX_REQUEST_BODY_BYTES ((size_t)1048576)
#define MAX_RESPONSE_BODY_BYTES ((uint64_t)900 * 1024)
#define MAX_HEADERS 32
#define MAX_HEADER_VALUE_BYTES 8192
#define MAX_RESPONSE_HEADERS 64
#define MAX_RESPONSE_HEADER_BYTES ((size_t)32 * 1024)
#define MAX_UPLOAD_BYTES ((uint64_t)64 * 1024 * 1024)
#define MAX_PARTS 64
#define MAX_FIELD_BYTES ((size_t)1048576)
#define MAX_MULTIPART_BYTES ((uint64_t)2 * 1024 * 1024 * 1024)
#define REQUEST_THREADS 4
#define TRANSFER_THREADS 8

#define TRANSFER_MULTIPART 1
#define TRANSFER_PROGRESS 1
#define TRANSFER_COMPLETE 2
#define TRANSFER_FAILED 3

#define DEFAULT_ACCEPT "application/json, text/plain, */*"
#define RESPONSE_LIMIT "HTTP response exceeds 900 KiB"
#define REQUEST_FAILED "HTTP request failed"
#define TRANSFER_CANCELLED "HTTP transfer cancelled"
#define OUTSIDE_SANDBOX "File is outside the private files directory or missing"
#define FILE_CHANGED "Multipart file changed during upload"

static char *dup_c(const char *text) { return pd_xstrndup(text, strlen(text)); }

/* ---- URLs ------------------------------------------------------------------------- */

typedef struct cursor {
    const char *p, *end;
} cursor;

static int hex_digit(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* core::net::parser `read_number`. */
static bool read_number(cursor *c, int radix, int max_digits, bool allow_zero_prefix, uint32_t limit, uint32_t *out) {
    cursor start = *c;
    uint32_t result = 0;
    int count = 0;
    bool leading_zero = c->p < c->end && *c->p == '0';
    while (c->p < c->end) {
        int digit = radix == 16 ? hex_digit(*c->p) : (*c->p >= '0' && *c->p <= '9' ? *c->p - '0' : -1);
        if (digit < 0) {
            break;
        }
        c->p++;
        result = result * (uint32_t)radix + (uint32_t)digit;
        if (result > limit || ++count > max_digits) {
            *c = start;
            return false;
        }
    }
    if (count == 0 || (!allow_zero_prefix && leading_zero && count > 1)) {
        *c = start;
        return false;
    }
    *out = result;
    return true;
}

static bool read_char(cursor *c, char wanted) {
    if (c->p < c->end && *c->p == wanted) {
        c->p++;
        return true;
    }
    return false;
}

static bool read_ipv4(cursor *c, uint8_t octets[4]) {
    cursor start = *c;
    for (int i = 0; i < 4; i++) {
        uint32_t value;
        if ((i > 0 && !read_char(c, '.')) || !read_number(c, 10, 3, false, 255, &value)) {
            *c = start;
            return false;
        }
        octets[i] = (uint8_t)value;
    }
    return true;
}

static size_t read_groups(cursor *c, uint16_t *groups, size_t limit, bool *ipv4) {
    *ipv4 = false;
    for (size_t i = 0; i < limit; i++) {
        if (i + 1 < limit) {
            cursor save = *c;
            uint8_t octets[4];
            if ((i == 0 || read_char(c, ':')) && read_ipv4(c, octets)) {
                groups[i] = (uint16_t)(octets[0] << 8 | octets[1]);
                groups[i + 1] = (uint16_t)(octets[2] << 8 | octets[3]);
                *ipv4 = true;
                return i + 2;
            }
            *c = save;
        }
        cursor save = *c;
        uint32_t group;
        if (!((i == 0 || read_char(c, ':')) && read_number(c, 16, 4, true, 0xFFFF, &group))) {
            *c = save;
            return i;
        }
        groups[i] = (uint16_t)group;
    }
    return limit;
}

/* `Ipv6Addr::from_str`. */
static bool parse_ipv6(pd_str text, uint16_t out[8]) {
    cursor c = {text.ptr, text.ptr + text.len};
    uint16_t head[8] = {0}, tail[7] = {0};
    bool ipv4;
    size_t head_size = read_groups(&c, head, 8, &ipv4);
    if (head_size < 8) {
        if (ipv4 || !read_char(&c, ':') || !read_char(&c, ':')) {
            return false;
        }
        size_t tail_size = read_groups(&c, tail, 8 - (head_size + 1), &ipv4);
        memcpy(head + (8 - tail_size), tail, tail_size * sizeof *tail);
    }
    if (c.p != c.end) {
        return false;
    }
    memcpy(out, head, sizeof head);
    return true;
}

static bool parse_ipv4(pd_str text, uint8_t out[4]) {
    cursor c = {text.ptr, text.ptr + text.len};
    return read_ipv4(&c, out) && c.p == c.end;
}

static bool is_alnum(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

bool pd_parse_url(pd_str url, pd_url *out) {
    memset(out, 0, sizeof *out);
    for (size_t i = 0; i < url.len; i++) {
        unsigned char b = (unsigned char)url.ptr[i];
        if (b <= ' ' || b >= 0x7f || b == '\\') {
            return false;
        }
    }
    const char *mark = NULL;
    for (size_t i = 0; i + 3 <= url.len; i++) {
        if (memcmp(url.ptr + i, "://", 3) == 0) {
            mark = url.ptr + i;
            break;
        }
    }
    if (!mark) {
        return false;
    }
    pd_str scheme = pd_str_make(url.ptr, (size_t)(mark - url.ptr));
    if (scheme.len == 0 || !((scheme.ptr[0] | 32) >= 'a' && (scheme.ptr[0] | 32) <= 'z')) {
        return false;
    }
    for (size_t i = 0; i < scheme.len; i++) {
        unsigned char b = (unsigned char)scheme.ptr[i];
        if (!is_alnum(b) && b != '+' && b != '-' && b != '.') {
            return false;
        }
    }
    pd_str rest = pd_str_make(mark + 3, url.len - scheme.len - 3);
    size_t end = 0;
    while (end < rest.len && rest.ptr[end] != '/' && rest.ptr[end] != '?' && rest.ptr[end] != '#') {
        end++;
    }
    pd_str authority = pd_str_make(rest.ptr, end), host_port = authority;
    bool credentials = false;
    for (size_t i = authority.len; i > 0; i--) {
        if (authority.ptr[i - 1] == '@') {
            credentials = true;
            host_port = pd_str_make(authority.ptr + i, authority.len - i);
            break;
        }
    }
    pd_str host, port = {NULL, 0};
    bool has_port = false, ipv6 = false;
    if (host_port.len > 0 && host_port.ptr[0] == '[') {
        const char *close = memchr(host_port.ptr + 1, ']', host_port.len - 1);
        if (!close) {
            return false;
        }
        host = pd_str_make(host_port.ptr + 1, (size_t)(close - host_port.ptr - 1));
        uint16_t groups[8];
        if (!parse_ipv6(host, groups)) {
            return false;
        }
        pd_str after = pd_str_make(close + 1, host_port.len - (size_t)(close + 1 - host_port.ptr));
        if (after.len > 0) {
            if (after.ptr[0] != ':') {
                return false;
            }
            port = pd_str_make(after.ptr + 1, after.len - 1);
            has_port = true;
        }
        ipv6 = true;
    } else {
        host = host_port;
        for (size_t i = host_port.len; i > 0; i--) {
            if (host_port.ptr[i - 1] == ':') {
                host = pd_str_make(host_port.ptr, i - 1);
                port = pd_str_make(host_port.ptr + i, host_port.len - i);
                has_port = true;
                break;
            }
        }
        if (host.len == 0) {
            return false;
        }
        for (size_t i = 0; i < host.len; i++) {
            unsigned char b = (unsigned char)host.ptr[i];
            if (!is_alnum(b) && b != '-' && b != '.' && b != '_') {
                return false;
            }
        }
    }
    uint32_t number = 0;
    if (has_port) {
        if (port.len == 0 || port.len > 5) {
            return false;
        }
        for (size_t i = 0; i < port.len; i++) {
            if (port.ptr[i] < '0' || port.ptr[i] > '9') {
                return false;
            }
            number = number * 10 + (uint32_t)(port.ptr[i] - '0');
        }
        if (number > 65535) {
            return false;
        }
    }
    out->scheme = pd_ascii_lower(scheme);
    out->host = pd_ascii_lower(host);
    out->has_port = has_port;
    out->port = (uint16_t)number;
    out->credentials = credentials;
    out->ipv6 = ipv6;
    return true;
}

void pd_url_free(pd_url *url) {
    free(url->scheme);
    free(url->host);
    memset(url, 0, sizeof *url);
}

bool pd_url_is_loopback(const pd_url *url) {
    pd_str host = pd_str_c(url->host);
    if (url->ipv6) {
        uint16_t groups[8];
        static const uint16_t ONE[8] = {0, 0, 0, 0, 0, 0, 0, 1};
        return parse_ipv6(host, groups) && memcmp(groups, ONE, sizeof ONE) == 0;
    }
    if (strcmp(url->host, "localhost") == 0) {
        return true;
    }
    if (host.len >= 10 && memcmp(host.ptr + host.len - 10, ".localhost", 10) == 0) {
        return true;
    }
    uint8_t octets[4];
    return parse_ipv4(host, octets) && octets[0] == 127;
}

char *pd_url_origin(const pd_url *url) {
    char port[8] = "";
    if (url->has_port && url->port != 443) {
        snprintf(port, sizeof port, ":%u", (unsigned)url->port);
    }
    pd_string out = {0};
    pd_string_push(&out, url->scheme, strlen(url->scheme));
    pd_string_push(&out, url->ipv6 ? "://[" : "://", url->ipv6 ? 4 : 3);
    pd_string_push(&out, url->host, strlen(url->host));
    if (url->ipv6) {
        pd_string_push(&out, "]", 1);
    }
    pd_string_push(&out, port, strlen(port));
    return pd_string_finish(&out);
}

/* `request_url`: false with the message (static). */
static bool request_url(pd_str url, bool allow_insecure, pd_url *out, const char **error) {
    if (!pd_parse_url(url, out)) {
        *error = "Invalid HTTP URL";
        return false;
    }
    bool ok = strcmp(out->scheme, "https") == 0 ||
              (strcmp(out->scheme, "http") == 0 && (allow_insecure || pd_url_is_loopback(out)));
    if (!ok) {
        *error = "HTTP requests require HTTPS";
    } else if (out->credentials) {
        *error = "Invalid HTTP URL";
        ok = false;
    }
    if (!ok) {
        pd_url_free(out);
    }
    return ok;
}

/* ---- request headers ---------------------------------------------------------------------- */

typedef enum transport { TRANSPORT_TEXT, TRANSPORT_FILE, TRANSPORT_MULTIPART } transport;

static bool frames_message(const char *name) {
    return strcmp(name, "content-length") == 0 || strcmp(name, "transfer-encoding") == 0 ||
           strcmp(name, "connection") == 0 || strcmp(name, "trailer") == 0 || strcmp(name, "upgrade") == 0;
}

static bool request_headers(pd_str json, transport kind, pd_http_headers *out, const char **error) {
    static const char *const INVALID = "Invalid HTTP header";
    memset(out, 0, sizeof *out);
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        *error = INVALID;
        return false;
    }
    bool ok = true;
    if (value.kind == PD_JSON_ARRAY && value.u.array.len == 0) {
        ok = true;
    } else if (value.kind != PD_JSON_OBJECT) {
        *error = INVALID;
        ok = false;
    } else if (value.u.object.len > MAX_HEADERS) {
        *error = "HTTP requests support at most 32 headers";
        ok = false;
    } else {
        for (size_t i = 0; i < value.u.object.len && ok; i++) {
            const pd_json_member *member = &value.u.object.items[i];
            pd_str name = pd_str_make(member->key, member->key_len), text;
            if (member->value.kind != PD_JSON_STRING || !pd_json_as_str(&member->value, &text)) {
                *error = INVALID;
                ok = false;
                break;
            }
            bool valid_name = name.len >= 1 && name.len <= 64;
            for (size_t k = 0; k < name.len && valid_name; k++) {
                valid_name = is_alnum((unsigned char)name.ptr[k]) || name.ptr[k] == '-';
            }
            if (!valid_name || pd_has_control(text, true)) {
                *error = INVALID;
                ok = false;
                break;
            }
            if (text.len > MAX_HEADER_VALUE_BYTES) {
                *error = "HTTP header value is too large";
                ok = false;
                break;
            }
            char *lower = pd_ascii_lower(name);
            if (strcmp(lower, "traceparent") == 0 || strcmp(lower, "tracestate") == 0) {
                *error = "Trace headers require an origin-scoped context";
                ok = false;
            } else if (frames_message(lower) || (kind != TRANSPORT_TEXT && strcmp(lower, "host") == 0)) {
                if (kind != TRANSPORT_TEXT) {
                    *error = "File upload headers cannot override HTTP transport fields";
                    ok = false;
                }
            } else if (kind == TRANSPORT_MULTIPART && strcmp(lower, "content-type") == 0) {
                *error = "Multipart requests own the Content-Type boundary";
                ok = false;
            } else {
                size_t kept = 0;
                for (size_t k = 0; k < out->len; k++) {
                    if (pd_str_eq_ignore_ascii_case(pd_str_c(out->items[k].name), name)) {
                        free((char *)out->items[k].name);
                        free((char *)out->items[k].value);
                    } else {
                        out->items[kept++] = out->items[k];
                    }
                }
                out->len = kept;
                pd_http_headers_push(out, name, text);
            }
            free(lower);
        }
    }
    pd_json_free(&value);
    if (!ok) {
        pd_http_headers_free(out);
    }
    return ok;
}

static bool valid_traceparent(pd_str text) {
    pd_str parts[5];
    size_t count = 0, start = 0;
    for (size_t i = 0; i <= text.len; i++) {
        if (i == text.len || text.ptr[i] == '-') {
            if (count == 5) {
                return false;
            }
            parts[count++] = pd_str_make(text.ptr + start, i - start);
            start = i + 1;
        }
    }
    if (count != 4) {
        return false;
    }
    static const size_t LENGTHS[4] = {2, 32, 16, 2};
    for (int p = 0; p < 4; p++) {
        if (parts[p].len != LENGTHS[p]) {
            return false;
        }
        bool nonzero = false;
        for (size_t i = 0; i < parts[p].len; i++) {
            char c = parts[p].ptr[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                return false;
            }
            nonzero = nonzero || c != '0';
        }
        if ((p == 1 || p == 2) && !nonzero) {
            return false;
        }
    }
    return pd_str_eq_c(parts[0], "00");
}

/* `trace_header`: pushes `traceparent` when the request carries a context. */
static bool trace_header(const pd_url *url, const pd_wiremap *request, pd_http_headers *headers, const char **error) {
    pd_str traceparent, origin;
    bool has_parent = pd_wiremap_text(request, "traceparent", &traceparent);
    bool has_origin = pd_wiremap_text(request, "traceOrigin", &origin);
    if (!has_parent && !has_origin) {
        return true;
    }
    if (!has_parent || !has_origin) {
        *error = "Incomplete HTTP trace context";
        return false;
    }
    if (!valid_traceparent(traceparent)) {
        *error = "Invalid W3C version 00 traceparent";
        return false;
    }
    char *expected = pd_url_origin(url);
    bool same = pd_str_eq_c(origin, expected);
    if (!same && url->ipv6) {
        /* The SDK wraps an already bracketed IPv6 host in a second pair. */
        char *once = pd_str_replace(pd_str_c(expected), "://[", "://[[");
        char *bracket = strchr(once, ']');
        pd_string sdk = {0};
        pd_string_push(&sdk, once, (size_t)(bracket - once));
        pd_string_push(&sdk, "]]", 2);
        pd_string_push(&sdk, bracket + 1, strlen(bracket + 1));
        same = pd_str_eq(origin, pd_string_view(&sdk));
        pd_string_free(&sdk);
        free(once);
    }
    free(expected);
    if (!(same && origin.len >= 8 && memcmp(origin.ptr, "https://", 8) == 0)) {
        *error = "Trace context origin does not match the HTTP request origin";
        return false;
    }
    pd_http_headers_push(headers, pd_str_c("traceparent"), traceparent);
    return true;
}

static uint64_t timeout_ms(const pd_wiremap *request, int64_t fallback, int64_t maximum) {
    int64_t milliseconds = fallback;
    pd_wiremap_integer(request, "timeoutMs", &milliseconds);
    return (uint64_t)(milliseconds < 1000 ? 1000 : milliseconds > maximum ? maximum : milliseconds);
}

/* ---- responses ----------------------------------------------------------------------------------- */

static char *response_headers(const pam_http_response *response) {
    pd_http_headers joined = {0};
    pd_string *values = NULL;
    for (size_t i = 0; i < response->header_count; i++) {
        char *name = pd_ascii_lower(pd_str_c(response->headers[i].name));
        size_t found = joined.len;
        for (size_t k = 0; k < joined.len; k++) {
            if (strcmp(joined.items[k].name, name) == 0) {
                found = k;
                break;
            }
        }
        if (found < joined.len) {
            pd_string_push(&values[found], ", ", 2);
            pd_string_push(&values[found], response->headers[i].value, strlen(response->headers[i].value));
        } else {
            pd_http_headers_push(&joined, pd_str_c(name), pd_str_c(""));
            values = pd_xrealloc(values, joined.cap * sizeof *values);
            memset(&values[found], 0, sizeof *values);
            pd_string_push(&values[found], response->headers[i].value, strlen(response->headers[i].value));
        }
        free(name);
    }
    pd_json_object object = {0};
    size_t bytes = 0;
    for (size_t k = 0; k < joined.len; k++) {
        bytes += strlen(joined.items[k].name) + values[k].len;
        if (bytes <= MAX_RESPONSE_HEADER_BYTES && object.len < MAX_RESPONSE_HEADERS) {
            pd_json_object_string(&object, pd_str_c(joined.items[k].name), pd_string_view(&values[k]));
        }
        pd_string_free(&values[k]);
    }
    free(values);
    pd_http_headers_free(&joined);
    pd_string out = {0};
    pd_json_object_finish(&object, &out);
    return pd_string_finish(&out);
}

static bool vec_write(void *context, const void *bytes, size_t len, char **error) {
    (void)error;
    pd_string_push(context, bytes, len);
    return true;
}

/* `response_map`: frees the response; false with `*error` (malloc'd). */
static bool response_map(const pd_http *http, pam_http_response *response, const atomic_bool *cancel,
                         pd_wiremap *out, char **error) {
    memset(out, 0, sizeof *out);
    bool ok = true;
    char *headers = NULL;
    pd_string body = {0};
    if (response->has_content_length && response->content_length > MAX_RESPONSE_BODY_BYTES) {
        *error = dup_c(RESPONSE_LIMIT);
        ok = false;
    } else {
        pd_http_body_reader reader = {http, response->body};
        uint64_t copied;
        char *io = NULL;
        switch (pd_copy_bounded(pd_http_body_reader_read, &reader, vec_write, &body, MAX_RESPONSE_BODY_BYTES, cancel,
                                NULL, NULL, &copied, &io)) {
        case PD_COPY_OK: break;
        case PD_COPY_TOO_LARGE: *error = dup_c(RESPONSE_LIMIT); ok = false; break;
        case PD_COPY_CANCELLED: *error = dup_c("HTTP request cancelled"); ok = false; break;
        case PD_COPY_IO:
            if (!io || !*io) {
                free(io);
                io = dup_c(REQUEST_FAILED);
            }
            *error = io;
            ok = false;
            break;
        }
    }
    if (ok) {
        headers = response_headers(response);
    }
    uint16_t status = response->status;
    http->response_free(response);
    if (!ok) {
        pd_string_free(&body);
        return false;
    }
    pd_string text = {0};
    pd_string_push_utf8_lossy(&text, (const uint8_t *)(body.ptr ? body.ptr : ""), body.len);
    pd_string_free(&body);
    pd_wiremap_insert_integer(out, "statusCode", status);
    pd_wiremap_insert_text(out, "body", pd_string_view(&text));
    pd_wiremap_insert_text(out, "headers", pd_str_c(headers));
    pd_string_free(&text);
    free(headers);
    size_t len;
    free(pd_wiremap_encode(out, &len));
    if (len > PD_MAX_WIRE_MAP_BYTES - 64) {
        pd_wiremap_free(out);
        *error = dup_c(RESPONSE_LIMIT);
        return false;
    }
    return true;
}

/* ---- upload sources --------------------------------------------------------------------------------- */

typedef struct snapshot {
    char *path;
    uint64_t length;
} snapshot;

static void snapshot_drop(snapshot *s) {
    if (s->path) {
        remove(s->path);
        free(s->path);
        s->path = NULL;
    }
}

static bool snapshot_create(const char *files_root, const char *cache, pd_str path, const atomic_bool *cancel,
                            snapshot *out, char **error) {
    memset(out, 0, sizeof *out);
    const char *message;
    char *source = pd_files_resolve(files_root, path, &message);
    if (!source || !pd_is_file(source)) {
        free(source);
        *error = dup_c(OUTSIDE_SANDBOX);
        return false;
    }
    int input = pd_open_read(source);
    free(source);
    struct stat info;
    if (input < 0 || fstat(input, &info) != 0) {
        pd_close(input);
        *error = dup_c(OUTSIDE_SANDBOX);
        return false;
    }
    uint64_t expected = (uint64_t)info.st_size;
    if (expected > MAX_UPLOAD_BYTES) {
        pd_close(input);
        *error = dup_c("Upload file exceeds 64 MiB");
        return false;
    }
    char id[37];
    pd_uuid(id);
    char leaf[64];
    snprintf(leaf, sizeof leaf, "pam-upload-%s.tmp", id);
    char *target = pd_path_join(cache, leaf);
    int output = pd_create_dir_all(cache) ? pd_create_new(target) : -1;
    if (output < 0) {
        free(target);
        pd_close(input);
        *error = dup_c("Private upload cache is unavailable");
        return false;
    }
    out->path = target;
    out->length = expected;
    uint64_t copied = 0;
    char *io = NULL;
    pd_copy_status status =
        pd_copy_bounded(pd_fd_read, &input, pd_fd_write, &output, expected, cancel, NULL, NULL, &copied, &io);
    pd_close(input);
    pd_close(output);
    bool ok = status == PD_COPY_OK && copied == expected;
    if (status == PD_COPY_CANCELLED) {
        *error = dup_c("HTTP upload cancelled");
    } else if (status == PD_COPY_TOO_LARGE || (status == PD_COPY_OK && copied != expected)) {
        *error = dup_c("Upload source changed during copy");
    } else if (status == PD_COPY_IO) {
        *error = io;
        io = NULL;
    }
    free(io);
    if (!ok) {
        snapshot_drop(out);
    }
    return ok;
}

/* ---- multipart bodies ----------------------------------------------------------------------------------- */

typedef struct part {
    bool file;
    char *name;
    char *value; /* field */
    size_t value_len;
    char *path, *mime_type, *filename; /* file */
} part;

static void parts_free(part *parts, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(parts[i].name);
        free(parts[i].value);
        free(parts[i].path);
        free(parts[i].mime_type);
        free(parts[i].filename);
    }
    free(parts);
}

static bool single_line(pd_str text) {
    return !memchr(text.ptr, '\r', text.len) && !memchr(text.ptr, '\n', text.len) && !memchr(text.ptr, 0, text.len);
}

static bool part_token(pd_str text) {
    if (text.len < 1 || text.len > 127) {
        return false;
    }
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        if (!is_alnum(c) && !(c && strchr("!#$&^_.+-", c))) {
            return false;
        }
    }
    return true;
}

static bool valid_part_mime(pd_str mime) {
    const char *slash = memchr(mime.ptr, '/', mime.len);
    return slash && part_token(pd_str_make(mime.ptr, (size_t)(slash - mime.ptr))) &&
           part_token(pd_str_make(slash + 1, mime.len - (size_t)(slash - mime.ptr) - 1));
}

static bool item_text(const pd_json *item, const char *key, pd_str *out) {
    const pd_json *value = pd_json_get(item, key);
    return value && value->kind == PD_JSON_STRING && pd_json_as_str(value, out);
}

static bool parse_parts(pd_str json, part **out, size_t *count, const char **error) {
    *out = NULL;
    *count = 0;
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        *error = "Multipart parts are required";
        return false;
    }
    if (value.kind != PD_JSON_ARRAY) {
        pd_json_free(&value);
        *error = "Multipart parts are required";
        return false;
    }
    size_t n = value.u.array.len;
    if (n == 0 || n > MAX_PARTS) {
        pd_json_free(&value);
        *error = n == 0 ? "Multipart requests require at least one part" : "Multipart requests support at most 64 parts";
        return false;
    }
    part *parts = pd_xcalloc(n, sizeof *parts);
    bool ok = true;
    size_t made = 0;
    for (size_t i = 0; i < n && ok; i++) {
        const pd_json *item = &value.u.array.items[i];
        pd_str name, text;
        if (!item_text(item, "name", &name) || name.len < 1 || name.len > 256 || !single_line(name)) {
            *error = "Invalid multipart field name";
            ok = false;
            break;
        }
        const pd_json *kind = pd_json_get(item, "type");
        int64_t type = 0;
        bool typed = kind && (kind->kind == PD_JSON_POSINT || kind->kind == PD_JSON_NEGINT) &&
                     pd_json_as_i64(kind, &type);
        part *p = &parts[made];
        if (typed && type == 1) {
            if (!item_text(item, "value", &text)) {
                *error = "Invalid multipart field value";
                ok = false;
            } else if (text.len > MAX_FIELD_BYTES) {
                *error = "Multipart field exceeds 1 MiB";
                ok = false;
            } else {
                p->name = pd_xstrndup(name.ptr, name.len);
                p->value = pd_xstrndup(text.ptr, text.len);
                p->value_len = text.len;
                made++;
            }
        } else if (typed && type == 2) {
            pd_str path, filename = {"", 0}, mime = {"", 0};
            if (!item_text(item, "path", &path)) {
                *error = OUTSIDE_SANDBOX;
                ok = false;
                break;
            }
            item_text(item, "filename", &filename);
            item_text(item, "mimeType", &mime);
            if (pd_str_trim(filename).len > 0 &&
                (filename.len > 255 || !single_line(filename) || memchr(filename.ptr, '/', filename.len) ||
                 memchr(filename.ptr, '\\', filename.len))) {
                *error = "Invalid multipart filename";
                ok = false;
            } else if (pd_str_trim(mime).len > 0 && !valid_part_mime(mime)) {
                *error = "Invalid multipart MIME type";
                ok = false;
            } else {
                p->file = true;
                p->name = pd_xstrndup(name.ptr, name.len);
                p->path = pd_xstrndup(path.ptr, path.len);
                p->filename = pd_xstrndup(filename.ptr, filename.len);
                p->mime_type = pd_xstrndup(mime.ptr, mime.len);
                made++;
            }
        } else {
            *error = "Unknown multipart part type";
            ok = false;
        }
    }
    pd_json_free(&value);
    if (!ok) {
        parts_free(parts, made);
        return false;
    }
    *out = parts;
    *count = made;
    return true;
}

typedef struct segment {
    bool file;
    uint8_t *bytes;
    size_t len;
    char *path;
    uint64_t length;
} segment;

typedef struct multipart {
    char *boundary;
    segment *segments;
    size_t count, cap;
    uint64_t length;
    /* the reader */
    size_t next;
    bool active, active_file;
    size_t offset;
    int fd;
    uint64_t remaining;
    pd_mutex lock;
    char *failure;
} multipart;

static void segment_push(multipart *m, segment s) {
    if (m->count == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 16;
        m->segments = pd_xrealloc(m->segments, m->cap * sizeof *m->segments);
    }
    m->length += s.file ? s.length : s.len;
    m->segments[m->count++] = s;
}

static void bytes_push(multipart *m, pd_string *text) {
    segment s = {false, (uint8_t *)pd_string_finish(text), 0, NULL, 0};
    s.len = strlen((char *)s.bytes);
    segment_push(m, s);
}

static void multipart_free(multipart *m) {
    for (size_t i = 0; i < m->count; i++) {
        free(m->segments[i].bytes);
        free(m->segments[i].path);
    }
    free(m->segments);
    free(m->boundary);
    pd_close(m->fd);
    free(m->failure);
    pd_mutex_destroy(&m->lock);
}

static void push_quoted(pd_string *out, const char *value) {
    char *quoted = pd_str_replace(pd_str_c(value), "\"", "%22");
    pd_string_push(out, quoted, strlen(quoted));
    free(quoted);
}

/* `MultipartBody::build`: takes `parts`. */
static bool multipart_build(part *parts, size_t count, const char *files_root, char *boundary, multipart *m,
                            const char **error) {
    memset(m, 0, sizeof *m);
    m->fd = -1;
    pd_mutex_init(&m->lock);
    m->boundary = boundary;
    bool ok = true;
    for (size_t i = 0; i < count && ok; i++) {
        part *p = &parts[i];
        pd_string head = {0};
        pd_string_push(&head, "--", 2);
        pd_string_push(&head, boundary, strlen(boundary));
        pd_string_push(&head, "\r\nContent-Disposition: form-data; name=\"", 40);
        push_quoted(&head, p->name);
        if (!p->file) {
            pd_string_push(&head, "\"\r\n\r\n", 5);
            bytes_push(m, &head);
            segment value = {false, (uint8_t *)p->value, p->value_len, NULL, 0};
            p->value = NULL;
            segment_push(m, value);
        } else {
            const char *message;
            char *file = pd_files_resolve(files_root, pd_str_c(p->path), &message);
            uint64_t size;
            if (!file || !pd_is_file(file)) {
                free(file);
                pd_string_free(&head);
                *error = OUTSIDE_SANDBOX;
                ok = false;
                break;
            }
            if (!pd_file_size(file, &size)) {
                free(file);
                pd_string_free(&head);
                *error = "Multipart file does not exist";
                ok = false;
                break;
            }
            char *filename;
            if (pd_str_trim(pd_str_c(p->filename)).len == 0) {
                pd_string lossy = {0};
                const char *leaf = pd_path_file_name(file);
                if (leaf) {
                    pd_string_push_utf8_lossy(&lossy, (const uint8_t *)leaf, strlen(leaf));
                }
                filename = pd_string_finish(&lossy);
            } else {
                filename = dup_c(p->filename);
            }
            size_t len = strlen(filename);
            if (len == 0 || len > 255 || !single_line(pd_str_make(filename, len))) {
                free(filename);
                free(file);
                pd_string_free(&head);
                *error = "Invalid multipart filename";
                ok = false;
                break;
            }
            const char *mime = pd_str_trim(pd_str_c(p->mime_type)).len == 0 ? pd_mime_for_path(file) : p->mime_type;
            pd_string_push(&head, "\"; filename=\"", 13);
            push_quoted(&head, filename);
            pd_string_push(&head, "\"\r\nContent-Type: ", 17);
            pd_string_push(&head, mime, strlen(mime));
            pd_string_push(&head, "\r\n\r\n", 4);
            free(filename);
            bytes_push(m, &head);
            segment body = {true, NULL, 0, file, size};
            segment_push(m, body);
        }
        pd_string crlf = {0};
        pd_string_push(&crlf, "\r\n", 2);
        bytes_push(m, &crlf);
    }
    if (ok) {
        pd_string tail = {0};
        pd_string_push(&tail, "--", 2);
        pd_string_push(&tail, boundary, strlen(boundary));
        pd_string_push(&tail, "--\r\n", 4);
        bytes_push(m, &tail);
        if (m->length > MAX_MULTIPART_BYTES) {
            *error = "Multipart body exceeds 2 GiB";
            ok = false;
        }
    }
    parts_free(parts, count);
    if (!ok) {
        multipart_free(m);
    }
    return ok;
}

static long multipart_fail(multipart *m, const char *message, char **error) {
    pd_mutex_lock(&m->lock);
    if (!m->failure) {
        m->failure = dup_c(message);
    }
    pd_mutex_unlock(&m->lock);
    *error = dup_c(message);
    return -1;
}

/* `MultipartReader::read` as a pd_read_fn. */
static long multipart_read(void *context, void *buffer, size_t capacity, char **error) {
    multipart *m = context;
    if (capacity == 0) {
        return 0;
    }
    for (;;) {
        if (!m->active) {
            if (m->next == m->count) {
                return 0;
            }
            segment *s = &m->segments[m->next++];
            m->active = true;
            m->active_file = s->file;
            m->offset = 0;
            if (s->file) {
                m->fd = pd_open_read(s->path);
                if (m->fd < 0) {
                    m->active = false;
                    return multipart_fail(m, "Multipart file does not exist", error);
                }
                m->remaining = s->length;
            }
            continue;
        }
        segment *s = &m->segments[m->next - 1];
        if (!m->active_file) {
            size_t left = s->len - m->offset;
            if (left == 0) {
                m->active = false;
                continue;
            }
            size_t n = left < capacity ? left : capacity;
            memcpy(buffer, s->bytes + m->offset, n);
            m->offset += n;
            return (long)n;
        }
        if (m->remaining == 0) {
            /* The declared length was sent: the file must end here. */
            uint8_t probe;
            long grown = pd_fd_read(&m->fd, &probe, 1, error);
            pd_close(m->fd);
            m->fd = -1;
            m->active = false;
            if (grown < 0) {
                return -1;
            }
            if (grown > 0) {
                return multipart_fail(m, FILE_CHANGED, error);
            }
            continue;
        }
        size_t wanted = m->remaining < capacity ? (size_t)m->remaining : capacity;
        long count = pd_fd_read(&m->fd, buffer, wanted, error);
        if (count < 0) {
            return -1;
        }
        if (count == 0) {
            return multipart_fail(m, FILE_CHANGED, error);
        }
        m->remaining -= (uint64_t)count;
        return count;
    }
}

/* ---- transfers -------------------------------------------------------------------------------------------- */

typedef struct throttle {
    pd_mutex lock;
    uint64_t total, step;
    bool has_reported;
    uint64_t reported;
} throttle;

static bool throttle_due(throttle *t, uint64_t sent) {
    bool due = !t->has_reported ||
               (sent != t->reported && (sent >= t->total || (sent > t->reported ? sent - t->reported : 0) >= t->step));
    if (due) {
        t->has_reported = true;
        t->reported = sent;
    }
    return due;
}

static void channel_send(pd_watch_channel *channel, pd_wiremap *map, bool terminal) {
    size_t len;
    uint8_t *bytes = pd_wiremap_encode(map, &len);
    pd_wiremap_free(map);
    if (terminal) {
        pd_watch_finish(channel, bytes, len);
    } else {
        pd_watch_offer(channel, bytes, len);
    }
    free(bytes);
}

static int64_t clamp_i64(uint64_t value) { return value > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)value; }

static void offer_progress(pd_watch_channel *channel, uint64_t sent, uint64_t total) {
    pd_wiremap map = {0};
    pd_wiremap_insert_integer(&map, "state", TRANSFER_PROGRESS);
    pd_wiremap_insert_integer(&map, "bytesSent", clamp_i64(sent));
    pd_wiremap_insert_integer(&map, "totalBytes", clamp_i64(total));
    channel_send(channel, &map, false);
}

static pd_wiremap failed_event(const char *message) {
    pd_wiremap map = {0};
    pd_wiremap_insert_integer(&map, "state", TRANSFER_FAILED);
    pd_wiremap_insert_text(&map, "message", pd_str_c(message));
    return map;
}

typedef struct shared {
    char *files_root;
    char *upload_cache;
    pd_http http;
    atomic_size_t references;
} shared;

static shared *shared_retain(shared *s) {
    atomic_fetch_add(&s->references, 1);
    return s;
}

static void shared_release(shared *s) {
    if (atomic_fetch_sub(&s->references, 1) == 1) {
        free(s->files_root);
        free(s->upload_cache);
        free(s);
    }
}

typedef struct transfer_request {
    char *method;
    char *url;
    pd_http_headers headers;
    uint64_t timeout;
    bool multipart;
    part *parts;
    size_t part_count;
    char *path;
} transfer_request;

static void transfer_request_free(transfer_request *r) {
    free(r->method);
    free(r->url);
    pd_http_headers_free(&r->headers);
    parts_free(r->parts, r->part_count);
    free(r->path);
}

typedef struct report_context {
    throttle *throttle;
    pd_watch_channel *channel;
    uint64_t total;
} report_context;

static void report(void *context, uint64_t sent, uint64_t total) {
    (void)total;
    report_context *r = context;
    pd_mutex_lock(&r->throttle->lock);
    bool due = throttle_due(r->throttle, sent);
    pd_mutex_unlock(&r->throttle->lock);
    if (due) {
        offer_progress(r->channel, sent, r->total);
    }
}

/* `Shared::transfer`: the terminal `complete` event, or false with `*error`. */
static bool run_transfer(const shared *s, transfer_request *request, pd_watch_channel *channel,
                         const atomic_bool *cancel, pd_wiremap *out, char **error) {
    if (atomic_load_explicit(cancel, memory_order_relaxed)) {
        *error = dup_c(TRANSFER_CANCELLED);
        return false;
    }
    pd_http_headers headers = {0};
    if (!pd_http_headers_has(&request->headers, "accept")) {
        pd_http_headers_push(&headers, pd_str_c("Accept"), pd_str_c(DEFAULT_ACCEPT));
    }
    for (size_t i = 0; i < request->headers.len; i++) {
        pd_http_headers_push(&headers, pd_str_c(request->headers.items[i].name), pd_str_c(request->headers.items[i].value));
    }
    pam_http_request outgoing = pd_http_get(request->url);
    multipart body;
    bool have_multipart = false;
    snapshot copy = {NULL, 0};
    uint64_t total;
    if (request->multipart) {
        char id[37];
        pd_uuid(id);
        pd_string boundary = {0};
        pd_string_push(&boundary, "pam-", 4);
        pd_string_push(&boundary, id, 36);
        const char *message;
        part *parts = request->parts;
        request->parts = NULL;
        size_t count = request->part_count;
        request->part_count = 0;
        if (!multipart_build(parts, count, s->files_root, pd_string_finish(&boundary), &body, &message)) {
            pd_http_headers_free(&headers);
            *error = dup_c(message);
            return false;
        }
        have_multipart = true;
        pd_string content_type = {0};
        pd_string_push(&content_type, "multipart/form-data; boundary=", 30);
        pd_string_push(&content_type, body.boundary, strlen(body.boundary));
        pd_http_headers_push(&headers, pd_str_c("Content-Type"), pd_string_view(&content_type));
        pd_string_free(&content_type);
        outgoing.body_kind = PAM_HTTP_BODY_STREAM;
        outgoing.read = multipart_read;
        outgoing.context = &body;
        outgoing.length = total = body.length;
    } else {
        if (!snapshot_create(s->files_root, s->upload_cache, pd_str_c(request->path), cancel, &copy, error)) {
            pd_http_headers_free(&headers);
            return false;
        }
        if (!pd_http_headers_has(&headers, "content-type")) {
            pd_http_headers_push(&headers, pd_str_c("Content-Type"), pd_str_c("application/octet-stream"));
        }
        outgoing.body_kind = PAM_HTTP_BODY_FILE;
        outgoing.path = copy.path;
        outgoing.length = total = copy.length;
    }
    outgoing.method = request->method;
    outgoing.headers = headers.items;
    outgoing.header_count = headers.len;
    outgoing.connect_timeout_ms = request->timeout < 15000 ? request->timeout : 15000;
    outgoing.read_timeout_ms = request->timeout;
    outgoing.total_timeout_ms = 0;
    outgoing.follow_redirects = false;
    offer_progress(channel, 0, total);
    throttle t = {.total = total, .step = total / 100 > 256 * 1024 ? total / 100 : 256 * 1024};
    pd_mutex_init(&t.lock);
    report_context context = {&t, channel, total};
    pam_http_response response;
    memset(&response, 0, sizeof response);
    char *message = NULL;
    int sent = s->http.client->send(s->http.client, &outgoing, report, &context, cancel, &response, &message);
    snapshot_drop(&copy);
    pd_http_headers_free(&headers);
    char *reason = NULL;
    if (have_multipart) {
        pd_mutex_lock(&body.lock);
        reason = body.failure;
        body.failure = NULL;
        pd_mutex_unlock(&body.lock);
        multipart_free(&body);
    }
    bool ok = false;
    if (sent != 0) {
        if (reason) {
            free(message);
            *error = reason;
            reason = NULL;
        } else if (!message || !*message) {
            free(message);
            *error = dup_c("HTTP transfer failed");
        } else {
            *error = message;
        }
    } else if (atomic_load_explicit(cancel, memory_order_relaxed)) {
        s->http.response_free(&response);
        *error = dup_c(TRANSFER_CANCELLED);
    } else {
        pd_mutex_lock(&t.lock);
        bool complete = t.has_reported && t.reported == total;
        pd_mutex_unlock(&t.lock);
        if (!complete) {
            offer_progress(channel, total, total);
        }
        if (response_map(&s->http, &response, cancel, out, error)) {
            pd_wiremap_insert_integer(out, "state", TRANSFER_COMPLETE);
            ok = true;
        }
    }
    free(reason);
    pd_mutex_destroy(&t.lock);
    return ok;
}

/* ---- module ------------------------------------------------------------------------------------------------- */

typedef struct one_shot {
    char *method;
    char *url;
    pd_http_headers headers;
    bool has_body;
    char *body;
    size_t body_len;
    uint64_t timeout;
    char *upload; /* sandbox-relative path, NULL unless `upload` */
} one_shot;

static void one_shot_free(one_shot *r) {
    free(r->method);
    free(r->url);
    pd_http_headers_free(&r->headers);
    free(r->body);
    free(r->upload);
}

typedef struct transfer_task {
    int64_t id;
    pd_watch_channel *channel;
    pd_flag *cancel;
} transfer_task;

typedef struct http_module {
    pd_host_module base;
    shared *shared;
    bool allow_insecure;
    pd_worker_pool *requests;
    pd_worker_pool *uploads;
    transfer_task *transfers;
    size_t transfer_count, transfer_cap;
    int64_t next_transfer;
    pd_flag *stale;
} http_module;

static bool is_method(pd_str method, const char *const *allowed) {
    for (; *allowed; allowed++) {
        if (pd_str_eq_c(method, *allowed)) {
            return true;
        }
    }
    return false;
}

static bool fail_message(char **error, const char *message) {
    *error = dup_c(message);
    return false;
}

static bool parse_one_shot(const http_module *module, pd_str method, const pd_wiremap *request, one_shot *out,
                           char **error) {
    memset(out, 0, sizeof *out);
    pd_str url, http_method, body = {"", 0};
    if (!pd_wiremap_text(request, "url", &url)) {
        return fail_message(error, "HTTP URL is required");
    }
    bool upload = pd_str_eq_c(method, "upload");
    if (pd_str_eq_c(method, "get")) {
        http_method = pd_str_c("GET");
    } else if (upload) {
        http_method = pd_str_c("PUT");
    } else if (!pd_wiremap_text(request, "method", &http_method)) {
        return fail_message(error, "HTTP method is required");
    }
    static const char *const METHODS[] = {"GET", "POST", "PUT", "PATCH", "DELETE", NULL};
    if (!is_method(http_method, METHODS)) {
        pd_string text = {0};
        pd_string_push(&text, "Unsupported HTTP method ", 24);
        pd_string_push_str(&text, http_method);
        *error = pd_string_finish(&text);
        return false;
    }
    const char *message;
    pd_url parsed;
    if (!request_url(url, module->allow_insecure, &parsed, &message)) {
        return fail_message(error, message);
    }
    bool has_body = pd_wiremap_text(request, "body", &body);
    bool ok = true;
    if (upload && has_body) {
        ok = fail_message(error, "File upload cannot include a text body");
    } else if (has_body && body.len > MAX_REQUEST_BODY_BYTES) {
        ok = fail_message(error, "HTTP request body exceeds one MiB");
    }
    pd_str headers = pd_str_c("{}");
    pd_wiremap_text(request, "headers", &headers);
    if (ok && !request_headers(headers, upload ? TRANSPORT_FILE : TRANSPORT_TEXT, &out->headers, &message)) {
        ok = fail_message(error, message);
    }
    if (ok && !pd_http_headers_has(&out->headers, "accept")) {
        pd_http_headers_insert_front(&out->headers, pd_str_c("Accept"), pd_str_c(DEFAULT_ACCEPT));
    }
    if (ok && !trace_header(&parsed, request, &out->headers, &message)) {
        ok = fail_message(error, message);
    }
    pd_str path;
    if (ok && upload && !pd_wiremap_text(request, "path", &path)) {
        ok = fail_message(error, "Upload source path is required");
    }
    pd_url_free(&parsed);
    if (!ok) {
        one_shot_free(out);
        memset(out, 0, sizeof *out);
        return false;
    }
    out->method = pd_xstrndup(http_method.ptr, http_method.len);
    out->url = pd_xstrndup(url.ptr, url.len);
    out->has_body = has_body;
    out->body = pd_xstrndup(body.ptr, body.len);
    out->body_len = body.len;
    out->timeout = timeout_ms(request, 30000, 120000);
    out->upload = upload ? pd_xstrndup(path.ptr, path.len) : NULL;
    return true;
}

static bool parse_transfer(const http_module *module, const pd_wiremap *request, transfer_request *out,
                           char **error) {
    memset(out, 0, sizeof *out);
    pd_str url, method = pd_str_c("POST");
    if (!pd_wiremap_text(request, "url", &url)) {
        return fail_message(error, "HTTP URL is required");
    }
    pd_wiremap_text(request, "method", &method);
    static const char *const METHODS[] = {"POST", "PUT", "PATCH", NULL};
    if (!is_method(method, METHODS)) {
        pd_string text = {0};
        pd_string_push(&text, "Unsupported HTTP transfer method ", 33);
        pd_string_push_str(&text, method);
        *error = pd_string_finish(&text);
        return false;
    }
    const char *message;
    pd_url parsed;
    if (!request_url(url, module->allow_insecure, &parsed, &message)) {
        return fail_message(error, message);
    }
    int64_t kind = TRANSFER_MULTIPART;
    pd_wiremap_integer(request, "kind", &kind);
    out->multipart = kind == TRANSFER_MULTIPART;
    pd_str headers = pd_str_c("{}");
    pd_wiremap_text(request, "headers", &headers);
    bool ok = true;
    if (!request_headers(headers, out->multipart ? TRANSPORT_MULTIPART : TRANSPORT_FILE, &out->headers, &message)) {
        ok = fail_message(error, message);
    } else if (!trace_header(&parsed, request, &out->headers, &message)) {
        ok = fail_message(error, message);
    } else if (out->multipart) {
        pd_str parts;
        if (!pd_wiremap_text(request, "parts", &parts)) {
            ok = fail_message(error, "Multipart parts are required");
        } else if (!parse_parts(parts, &out->parts, &out->part_count, &message)) {
            ok = fail_message(error, message);
        }
    } else {
        pd_str path;
        if (!pd_wiremap_text(request, "path", &path)) {
            ok = fail_message(error, "Upload source path is required");
        } else {
            out->path = pd_xstrndup(path.ptr, path.len);
        }
    }
    pd_url_free(&parsed);
    if (!ok) {
        transfer_request_free(out);
        memset(out, 0, sizeof *out);
        return false;
    }
    out->method = pd_xstrndup(method.ptr, method.len);
    out->url = pd_xstrndup(url.ptr, url.len);
    out->timeout = timeout_ms(request, 60000, 600000);
    return true;
}

/* `perform`: the encoded response, or false with `*error`. */
static bool perform(const shared *s, one_shot *request, const atomic_bool *cancel, uint8_t **bytes, size_t *len,
                    char **error) {
    uint64_t started = pd_monotonic_ms();
    bool uploading = request->upload != NULL;
    snapshot copy = {NULL, 0};
    if (uploading && !snapshot_create(s->files_root, s->upload_cache, pd_str_c(request->upload), cancel, &copy, error)) {
        return false;
    }
    pam_http_request outgoing = pd_http_get(request->url);
    outgoing.method = request->method;
    outgoing.headers = request->headers.items;
    outgoing.header_count = request->headers.len;
    if (uploading) {
        outgoing.body_kind = PAM_HTTP_BODY_FILE;
        outgoing.path = copy.path;
        outgoing.length = copy.length;
    } else if (request->has_body) {
        outgoing.body_kind = PAM_HTTP_BODY_BYTES;
        outgoing.bytes = request->body;
        outgoing.length = request->body_len;
    }
    outgoing.connect_timeout_ms = request->timeout < 10000 ? request->timeout : 10000;
    outgoing.read_timeout_ms = request->timeout;
    outgoing.total_timeout_ms = uploading ? request->timeout : 0;
    outgoing.follow_redirects = false;
    pam_http_response response;
    memset(&response, 0, sizeof response);
    char *message = NULL;
    bool ok = s->http.client->send(s->http.client, &outgoing, NULL, NULL, cancel, &response, &message) == 0;
    snapshot_drop(&copy);
    pd_wiremap map;
    if (ok && !response_map(&s->http, &response, cancel, &map, &message)) {
        ok = false;
    }
    if (!ok) {
        if (uploading && pd_monotonic_ms() - started >= request->timeout) {
            free(message);
            *error = dup_c("HTTP upload timed out");
        } else if (!message || !*message) {
            free(message);
            *error = dup_c(REQUEST_FAILED);
        } else {
            *error = message;
        }
        return false;
    }
    *bytes = pd_wiremap_encode(&map, len);
    pd_wiremap_free(&map);
    return true;
}

typedef struct request_job {
    shared *shared;
    one_shot request;
    pd_flag *stale;
    pd_reply reply;
} request_job;

static void run_request(void *data, bool cancelled) {
    request_job *job = data;
    if (cancelled) {
        pd_reply_drop(job->reply);
    } else {
        uint8_t *bytes = NULL;
        size_t len = 0;
        char *error = NULL;
        if (perform(job->shared, &job->request, &job->stale->value, &bytes, &len, &error)) {
            pd_reply_send(job->reply, PD_MODULE_SUCCESS, bytes, len);
        } else {
            pd_reply_failure(job->reply, error);
        }
        free(bytes);
        free(error);
    }
    shared_release(job->shared);
    one_shot_free(&job->request);
    pd_flag_release(job->stale);
    free(job);
}

typedef struct transfer_job {
    shared *shared;
    transfer_request request;
    pd_watch_channel *channel;
    pd_flag *cancel;
} transfer_job;

static void run_transfer_job(void *data, bool cancelled) {
    transfer_job *job = data;
    if (!cancelled) {
        pd_wiremap event;
        char *error = NULL;
        if (!run_transfer(job->shared, &job->request, job->channel, &job->cancel->value, &event, &error)) {
            event = failed_event(atomic_load_explicit(&job->cancel->value, memory_order_relaxed) ? TRANSFER_CANCELLED
                                                                                                 : error);
        }
        free(error);
        channel_send(job->channel, &event, true);
    }
    shared_release(job->shared);
    transfer_request_free(&job->request);
    pd_watch_release(job->channel);
    pd_flag_release(job->cancel);
    free(job);
}

static void task_cancel(transfer_task *task) {
    atomic_store_explicit(&task->cancel->value, true, memory_order_relaxed);
    pd_watch_close(task->channel);
    pd_watch_release(task->channel);
    pd_flag_release(task->cancel);
}

static transfer_task *find_transfer(http_module *module, int64_t id, size_t *index) {
    for (size_t i = 0; i < module->transfer_count; i++) {
        if (module->transfers[i].id == id) {
            *index = i;
            return &module->transfers[i];
        }
    }
    return NULL;
}

static void http_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    http_module *module = (http_module *)self;
    pd_wiremap request;
    const char *decode_error = NULL;
    if (!pd_request_map(payload, len, &request, &decode_error)) {
        pd_reply_failure(reply, decode_error);
        return;
    }
    char *error = NULL;
    int64_t id;
    size_t index;
    if (pd_str_eq_c(method, "request") || pd_str_eq_c(method, "upload") || pd_str_eq_c(method, "get")) {
        request_job *job = pd_xcalloc(1, sizeof *job);
        if (!parse_one_shot(module, method, &request, &job->request, &error)) {
            pd_reply_failure(reply, error);
            free(error);
            free(job);
        } else {
            job->shared = shared_retain(module->shared);
            job->stale = pd_flag_retain(module->stale);
            job->reply = reply;
            pd_worker_pool_run(module->requests, run_request, job);
        }
    } else if (pd_str_eq_c(method, "transferStart")) {
        transfer_job *job = pd_xcalloc(1, sizeof *job);
        if (!parse_transfer(module, &request, &job->request, &error)) {
            pd_reply_failure(reply, error);
            free(error);
            free(job);
        } else {
            id = ++module->next_transfer;
            if (module->transfer_count == module->transfer_cap) {
                module->transfer_cap = module->transfer_cap ? module->transfer_cap * 2 : 8;
                module->transfers = pd_xrealloc(module->transfers, module->transfer_cap * sizeof *module->transfers);
            }
            transfer_task *task = &module->transfers[module->transfer_count++];
            task->id = id;
            task->channel = pd_watch_new();
            task->cancel = pd_flag_new();
            job->shared = shared_retain(module->shared);
            job->channel = pd_watch_retain(task->channel);
            job->cancel = pd_flag_retain(task->cancel);
            pd_worker_pool_run(module->uploads, run_transfer_job, job);
            pd_wiremap map = {0};
            pd_wiremap_insert_integer(&map, "transfer", id);
            pd_reply_map(reply, &map);
            pd_wiremap_free(&map);
        }
    } else if (pd_str_eq_c(method, "transferNext")) {
        transfer_task *task;
        if (!pd_wiremap_integer(&request, "transfer", &id)) {
            pd_reply_failure(reply, "HTTP transfer id is required");
        } else if ((task = find_transfer(module, id, &index))) {
            pd_watch_next_reply(task->channel, reply);
        } else {
            pd_reply_failure(reply, "HTTP transfer not found");
        }
    } else if (pd_str_eq_c(method, "transferCancel")) {
        transfer_task *task;
        if (pd_wiremap_integer(&request, "transfer", &id) && (task = find_transfer(module, id, &index))) {
            transfer_task removed = *task;
            module->transfers[index] = module->transfers[--module->transfer_count];
            task_cancel(&removed);
        }
        pd_reply_done(reply);
    } else {
        pd_reply_failure(reply, "Unknown HTTP method");
    }
    pd_wiremap_free(&request);
}

static void http_reset(pd_host_module *self) {
    http_module *module = (http_module *)self;
    for (size_t i = 0; i < module->transfer_count; i++) {
        task_cancel(&module->transfers[i]);
    }
    module->transfer_count = 0;
    atomic_store_explicit(&module->stale->value, true, memory_order_relaxed);
    pd_flag_release(module->stale);
    module->stale = pd_flag_new();
}

static void http_free(pd_host_module *self) {
    http_module *module = (http_module *)self;
    http_reset(self);
    pd_flag_release(module->stale);
    free(module->transfers);
    pd_worker_pool_free(module->requests);
    pd_worker_pool_free(module->uploads);
    shared_release(module->shared);
    free(module);
}

pd_host_module *pd_http_module_new(const char *files_root, pd_http http, bool allow_insecure) {
    http_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = http_call;
    module->base.reset = http_reset;
    module->base.free = http_free;
    module->shared = pd_xcalloc(1, sizeof *module->shared);
    module->shared->files_root = dup_c(files_root);
    /* Snapshots stay next to the sandbox, inside the application's own data
     * directory; those of a run that ended abruptly are of no use. */
    char *parent = pd_path_parent(files_root);
    module->shared->upload_cache = pd_path_join(parent ? parent : files_root, "pam-upload-cache");
    free(parent);
    pd_remove_dir_all(module->shared->upload_cache);
    module->shared->http = http;
    atomic_init(&module->shared->references, 1);
    module->allow_insecure = allow_insecure;
    module->requests = pd_worker_pool_new("pam-http", REQUEST_THREADS);
    module->uploads = pd_worker_pool_new("pam-http-transfer", TRANSFER_THREADS);
    module->stale = pd_flag_new();
    return &module->base;
}

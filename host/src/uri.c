/* URIs as the `http` crate 1.x parses them (uri/mod.rs, scheme.rs,
 * authority.rs, path.rs) and redirect joins as ureq-proto 0.7 does them
 * (client/amended.rs). */
#include "uri.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MAX_LEN 65534
#define MAX_SCHEME_LEN 64

static bool scheme_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '-' ||
           c == '.' || c == '~';
}

/* URI_CHARS: 0 for a byte not allowed in a URI. */
static unsigned char uri_char(unsigned char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    switch (c) {
    case '!': case '#': case '$': case '&': case '\'': case '(': case ')': case '*': case '+': case ',':
    case '-': case '.': case '/': case ':': case ';': case '=': case '?': case '@': case '[': case ']':
    case '_': case '~':
        return c;
    default:
        return 0;
    }
}

enum { CLASS_VALID, CLASS_QUERY, CLASS_FRAGMENT, CLASS_HIGH, CLASS_INVALID };

static int path_class(unsigned char c) {
    if (c == '?') return CLASS_QUERY;
    if (c == '#') return CLASS_FRAGMENT;
    if (c == 0x21 || (c >= 0x24 && c <= 0x3B) || c == 0x3D || (c >= 0x40 && c <= 0x5F) || (c >= 0x61 && c <= 0x7A) ||
        c == 0x7C || c == 0x7E || c == '"' || c == '{' || c == '}')
        return CLASS_VALID;
    if (c >= 0x80) return CLASS_HIGH;
    return CLASS_INVALID;
}

static int query_class(unsigned char c) {
    if (c == '#') return CLASS_FRAGMENT;
    if (c == 0x21 || (c >= 0x24 && c <= 0x3B) || c == 0x3D || (c >= 0x3F && c <= 0x7E)) return CLASS_VALID;
    if (c >= 0x80) return CLASS_HIGH;
    return CLASS_INVALID;
}

/* validate_authority_bytes, its errors as Authority::parse maps them. */
static const char *authority_end(const unsigned char *s, size_t length, size_t *end) {
    if (length == 0) return "empty string";
    unsigned colons = 0;
    bool start_bracket = false, end_bracket = false, has_percent = false;
    size_t stop = length, at_sign = length;
    for (size_t i = 0; i < length; i++) {
        unsigned char b = s[i], ch = uri_char(b);
        if (ch == '/' || ch == '?' || ch == '#') {
            stop = i;
            break;
        }
        if (ch == 0) {
            if (b == '%') has_percent = true;
            else return "invalid uri character";
        } else if (ch == ':') {
            if (colons >= 8) return "invalid authority";
            colons++;
        } else if (ch == '[') {
            if (has_percent || start_bracket) return "invalid authority";
            start_bracket = true;
        } else if (ch == ']') {
            if (!start_bracket || end_bracket) return "invalid authority";
            end_bracket = true;
            colons = 0;
            has_percent = false;
        } else if (ch == '@') {
            at_sign = i;
            colons = 0;
            has_percent = false;
        }
    }
    if (start_bracket != end_bracket) return "invalid authority";
    if (colons > 1) return "invalid authority";
    if (stop > 0 && at_sign == stop - 1) return "invalid authority";
    if (has_percent) return "invalid authority";
    *end = stop;
    return NULL;
}

/* PathAndQuery::from_shared: the kept bytes (fragment cut) in *kept. */
static const char *scan_path(const unsigned char *s, size_t length, size_t *kept) {
    if (length == 0) return "empty string";
    if (length > MAX_LEN) return "uri too long";
    *kept = length;
    if (length == 1 && s[0] == '*') return NULL;
    if (s[0] != '/' && s[0] != '?' && s[0] != '#') return "path does not start with slash";
    bool high = false, query = false;
    size_t i = 0;
    for (; i < length; i++) {
        int class = path_class(s[i]);
        if (class == CLASS_QUERY) {
            query = true;
            i++;
            break;
        }
        if (class == CLASS_FRAGMENT) {
            *kept = i;
            break;
        }
        if (class == CLASS_HIGH) high = true;
        else if (class == CLASS_INVALID) return "invalid uri character";
    }
    if (query) {
        for (; i < length; i++) {
            int class = query_class(s[i]);
            if (class == CLASS_FRAGMENT) {
                *kept = i;
                break;
            }
            if (class == CLASS_HIGH) high = true;
            else if (class == CLASS_INVALID) return "invalid uri character";
        }
    }
    if (high && !pam_utf8_valid(s, *kept)) return "invalid uri character";
    return NULL;
}

static const char *parse_full(const unsigned char *s, size_t length, pam_uri *uri) {
    size_t scheme_length = 0, skip = 0;
    bool standard = false;
    if (length >= 7 && !strncasecmp((const char *)s, "http://", 7)) {
        standard = true;
        scheme_length = 4;
        skip = 7;
    } else if (length >= 8 && !strncasecmp((const char *)s, "https://", 8)) {
        standard = true;
        scheme_length = 5;
        skip = 8;
    } else if (length > 3) {
        for (size_t i = 0; i < length; i++) {
            unsigned char b = s[i];
            if (b == ':') {
                if (length < i + 3 || memcmp(s + i + 1, "//", 2) != 0) break;
                if (i > MAX_SCHEME_LEN) return "scheme too long";
                scheme_length = i;
                skip = i + 3;
                break;
            }
            if (!scheme_char(b)) break;
        }
    }
    const unsigned char *rest = s + skip;
    size_t rest_length = length - skip;
    size_t end = 0;
    const char *error = authority_end(rest, rest_length, &end);
    if (error) return error;
    if (!skip) {
        if (end != rest_length) return "invalid format";
        if (!pam_utf8_valid(rest, rest_length)) return "invalid uri character";
        uri->authority = pam_strndup((const char *)rest, rest_length);
        uri->path_and_query = pam_strdup("");
        return NULL;
    }
    if (end == 0) return "invalid format";
    size_t kept = 0;
    if (rest_length > end) {
        error = scan_path(rest + end, rest_length - end, &kept);
        if (error) return error;
    }
    if (standard) uri->scheme = pam_strdup(scheme_length == 4 ? "http" : "https");
    else uri->scheme = pam_strndup((const char *)s, scheme_length);
    uri->authority = pam_strndup((const char *)rest, end);
    uri->path_and_query = rest_length > end ? pam_strndup((const char *)rest + end, kept) : pam_strdup("/");
    return NULL;
}

const char *pam_uri_parse(const char *text, size_t length, pam_uri *uri) {
    memset(uri, 0, sizeof *uri);
    const unsigned char *s = (const unsigned char *)text;
    if (length > MAX_LEN) return "uri too long";
    if (length == 0) return "empty string";
    if (length == 1 && (s[0] == '/' || s[0] == '*')) {
        uri->path_and_query = pam_strndup(text, 1);
        return NULL;
    }
    if (length == 1) {
        size_t end = 0;
        const char *error = authority_end(s, length, &end);
        if (error) return error;
        if (end != length) return "invalid uri character";
        uri->authority = pam_strndup(text, length);
        uri->path_and_query = pam_strdup("");
        return NULL;
    }
    if (s[0] == '/') {
        size_t kept = 0;
        const char *error = scan_path(s, length, &kept);
        if (error) return error;
        uri->path_and_query = pam_strndup(text, kept);
        return NULL;
    }
    const char *error = parse_full(s, length, uri);
    if (error) pam_uri_free(uri);
    return error;
}

static size_t query_at(const char *path_and_query) {
    const char *mark = strchr(path_and_query, '?');
    return mark ? (size_t)(mark - path_and_query) : strlen(path_and_query);
}

char *pam_uri_path(const pam_uri *uri) {
    const char *pq = uri->path_and_query ? uri->path_and_query : "";
    if (!*pq && !uri->scheme) return pam_strdup(""); /* has_path */
    size_t end = query_at(pq);
    return end ? pam_strndup(pq, end) : pam_strdup("/");
}

char *pam_uri_string(const pam_uri *uri) {
    pam_buf out = {0};
    if (uri->scheme) {
        pam_buf_append(&out, uri->scheme, strlen(uri->scheme));
        pam_buf_append(&out, "://", 3);
    }
    if (uri->authority) pam_buf_append(&out, uri->authority, strlen(uri->authority));
    char *path = pam_uri_path(uri);
    pam_buf_append(&out, path, strlen(path));
    free(path);
    const char *pq = uri->path_and_query ? uri->path_and_query : "";
    size_t mark = query_at(pq);
    if (pq[mark] == '?') pam_buf_append(&out, pq + mark, strlen(pq + mark));
    pam_buf_push(&out, 0);
    return (char *)out.data;
}

char *pam_uri_host(const pam_uri *uri) {
    const char *authority = uri->authority ? uri->authority : "";
    const char *at = strrchr(authority, '@');
    const char *host = at ? at + 1 : authority;
    if (host[0] == '[') {
        const char *close = strchr(host, ']');
        return pam_strndup(host, close ? (size_t)(close - host) + 1 : strlen(host));
    }
    return pam_strndup(host, strcspn(host, ":"));
}

int pam_uri_port(const pam_uri *uri) {
    const char *colon = uri->authority ? strrchr(uri->authority, ':') : NULL;
    if (!colon) return -1;
    const char *digits = colon + 1;
    if (*digits == '+') digits++;
    if (!*digits) return -1;
    unsigned long value = 0;
    for (const char *at = digits; *at; at++) {
        if (*at < '0' || *at > '9') return -1;
        value = value * 10 + (unsigned long)(*at - '0');
        if (value > 65535) return -1;
    }
    return (int)value;
}

void pam_uri_free(pam_uri *uri) {
    free(uri->scheme);
    free(uri->authority);
    free(uri->path_and_query);
    memset(uri, 0, sizeof *uri);
}

static void copy_uri(const pam_uri *from, pam_uri *to) {
    to->scheme = from->scheme ? pam_strdup(from->scheme) : NULL;
    to->authority = from->authority ? pam_strdup(from->authority) : NULL;
    to->path_and_query = pam_strdup(from->path_and_query ? from->path_and_query : "");
}

bool pam_uri_join(const pam_uri *base, const char *location, pam_uri *next) {
    memset(next, 0, sizeof *next);
    pam_uri parsed;
    if (!pam_uri_parse(location, strlen(location), &parsed)) {
        if (parsed.scheme) {
            *next = parsed;
            return true;
        }
        pam_uri_free(&parsed);
    }
    if (!strncmp(location, "//", 2)) {
        if (!base->scheme) return false;
        char *joined = pam_format("%s:%s", base->scheme, location);
        const char *error = pam_uri_parse(joined, strlen(joined), next);
        free(joined);
        return error == NULL;
    }
    const char *source;
    char *total = NULL;
    if (location[0] == '/') {
        source = location;
    } else {
        char *base_path = pam_uri_path(base);
        /* base_path.split('/'), the last segment dropped, then each segment
         * of the location: "." skipped, ".." pops (not above the root). */
        size_t count = 1;
        for (const char *at = base_path; *at; at++) count += *at == '/';
        for (const char *at = location; *at; at++) count += *at == '/';
        const char **starts = pam_xcalloc(count + 1, sizeof *starts);
        size_t *lengths = pam_xcalloc(count + 1, sizeof *lengths);
        size_t used = 0;
        for (const char *at = base_path;;) {
            size_t length = strcspn(at, "/");
            starts[used] = at;
            lengths[used++] = length;
            if (!at[length]) break;
            at += length + 1;
        }
        if (used > 1) used--;
        bool bad = false;
        for (const char *at = location;;) {
            size_t length = strcspn(at, "/");
            if (length == 1 && at[0] == '.') {
            } else if (length == 2 && at[0] == '.' && at[1] == '.') {
                if (used == 1) {
                    bad = true;
                    break;
                }
                used--;
            } else {
                starts[used] = at;
                lengths[used++] = length;
            }
            if (!at[length]) break;
            at += length + 1;
        }
        if (!bad) {
            pam_buf joined = {0};
            for (size_t index = 0; index < used; index++) {
                if (index) pam_buf_push(&joined, '/');
                pam_buf_append(&joined, starts[index], lengths[index]);
            }
            pam_buf_push(&joined, 0);
            total = (char *)joined.data;
        }
        free(starts);
        free(lengths);
        free(base_path);
        if (bad) return false;
        source = total;
    }
    size_t kept = 0;
    const char *error = scan_path((const unsigned char *)source, strlen(source), &kept);
    if (error) {
        free(total);
        return false;
    }
    copy_uri(base, next);
    free(next->path_and_query);
    next->path_and_query = pam_strndup(source, kept);
    free(total);
    return true;
}

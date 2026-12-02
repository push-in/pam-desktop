#define _GNU_SOURCE
#include "manifest.h"

#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "paths.h"
#include "util.h"

#define MAX_MANIFEST_BYTES (1024u * 1024u)
#define MAX_URL_SCHEMES 8

bool pam_update_allow_loopback_http = false;

/* ---- characters ------------------------------------------------------------- */

uint32_t pam_utf8_next(const char *text, size_t *at) {
    const uint8_t *s = (const uint8_t *)text + *at;
    uint32_t c = s[0];
    if (c < 0x80) {
        *at += 1;
        return c;
    }
    if (c < 0xe0) {
        *at += 2;
        return (c & 0x1f) << 6 | (s[1] & 0x3f);
    }
    if (c < 0xf0) {
        *at += 3;
        return (c & 0x0f) << 12 | (uint32_t)(s[1] & 0x3f) << 6 | (s[2] & 0x3f);
    }
    *at += 4;
    return (c & 0x07) << 18 | (uint32_t)(s[1] & 0x3f) << 12 | (uint32_t)(s[2] & 0x3f) << 6 | (s[3] & 0x3f);
}

bool pam_char_is_control(uint32_t c) { return c < 0x20 || (c >= 0x7f && c <= 0x9f); }

bool pam_char_is_whitespace(uint32_t c) {
    return (c >= 0x09 && c <= 0x0d) || c == 0x20 || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_alnum(char c) { return is_alpha(c) || is_digit(c); }
static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }

static char *debug(const char *text) { return pam_debug_str(text); }

/* ---- URLs ---------------------------------------------------------------------- */

static char *lower_copy(const char *text, size_t length) {
    char *copy = pam_strndup(text, length);
    for (size_t index = 0; index < length; index++) {
        if (copy[index] >= 'A' && copy[index] <= 'Z') copy[index] = (char)(copy[index] + 32);
    }
    return copy;
}

bool pam_parse_url(const char *url, pam_url *parsed) {
    memset(parsed, 0, sizeof *parsed);
    for (const uint8_t *at = (const uint8_t *)url; *at; at++) {
        if (*at <= ' ' || *at >= 0x7f || *at == '\\') return false;
    }
    const char *separator = strstr(url, "://");
    if (!separator) return false;
    size_t scheme_length = (size_t)(separator - url);
    if (scheme_length == 0 || !is_alpha(url[0])) return false;
    for (size_t index = 0; index < scheme_length; index++) {
        char c = url[index];
        if (!is_alnum(c) && c != '+' && c != '-' && c != '.') return false;
    }
    const char *rest = separator + 3;
    size_t authority_length = strcspn(rest, "/?#");
    const char *authority = rest;
    const char *host_port = authority;
    size_t host_port_length = authority_length;
    bool credentials = false;
    for (size_t index = authority_length; index-- > 0;) {
        if (authority[index] == '@') {
            credentials = true;
            host_port = authority + index + 1;
            host_port_length = authority_length - index - 1;
            break;
        }
    }
    const char *host;
    size_t host_length;
    const char *port = NULL;
    size_t port_length = 0;
    bool ipv6 = false;
    if (host_port_length && host_port[0] == '[') {
        const char *close = memchr(host_port + 1, ']', host_port_length - 1);
        if (!close) return false;
        host = host_port + 1;
        host_length = (size_t)(close - host);
        char address[64];
        if (host_length >= sizeof address) return false;
        memcpy(address, host, host_length);
        address[host_length] = 0;
        unsigned char binary[16];
        if (inet_pton(AF_INET6, address, binary) != 1) return false;
        const char *after = close + 1;
        size_t after_length = host_port_length - (size_t)(after - host_port);
        if (after_length) {
            if (after[0] != ':') return false;
            port = after + 1;
            port_length = after_length - 1;
        }
        ipv6 = true;
    } else {
        host = host_port;
        host_length = host_port_length;
        for (size_t index = host_port_length; index-- > 0;) {
            if (host_port[index] == ':') {
                host_length = index;
                port = host_port + index + 1;
                port_length = host_port_length - index - 1;
                break;
            }
        }
    }
    if (!ipv6) {
        if (host_length == 0) return false;
        for (size_t index = 0; index < host_length; index++) {
            char c = host[index];
            if (!is_alnum(c) && c != '-' && c != '.' && c != '_') return false;
        }
    }
    if (port) {
        if (port_length == 0 || port_length > 5) return false;
        unsigned value = 0;
        for (size_t index = 0; index < port_length; index++) {
            if (!is_digit(port[index])) return false;
            value = value * 10 + (unsigned)(port[index] - '0');
        }
        if (value > 65535) return false;
        parsed->has_port = true;
        parsed->port = value;
    }
    parsed->scheme = lower_copy(url, scheme_length);
    parsed->host = lower_copy(host, host_length);
    parsed->credentials = credentials;
    parsed->ipv6 = ipv6;
    return true;
}

bool pam_url_is_loopback(const pam_url *url) {
    if (url->ipv6) {
        unsigned char binary[16];
        static const unsigned char loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        return inet_pton(AF_INET6, url->host, binary) == 1 && memcmp(binary, loopback, 16) == 0;
    }
    if (strcmp(url->host, "localhost") == 0 || pam_ends_with(url->host, ".localhost")) return true;
    unsigned char binary[4];
    return inet_pton(AF_INET, url->host, binary) == 1 && binary[0] == 127;
}

void pam_url_free(pam_url *url) {
    free(url->scheme);
    free(url->host);
    memset(url, 0, sizeof *url);
}

/* ---- validators ------------------------------------------------------------------- */

char *pam_validate_identifier(const char *identifier) {
    size_t length = strlen(identifier);
    size_t segments = 0;
    bool valid = length <= 155;
    const char *segment = identifier;
    for (const char *at = identifier; valid; at++) {
        if (*at == '.' || *at == 0) {
            segments++;
            size_t size = (size_t)(at - segment);
            if (size == 0 || !is_lower(segment[0])) valid = false;
            for (size_t index = 1; valid && index < size; index++) {
                char c = segment[index];
                if (!is_lower(c) && !is_digit(c) && c != '-') valid = false;
            }
            if (*at == 0) break;
            segment = at + 1;
        }
    }
    if (valid && segments >= 2) return NULL;
    char *quoted = debug(identifier);
    char *message = pam_format("applicationId %s must be a lowercase reverse-DNS name of at most 155 bytes whose "
                               "segments begin with a letter and contain letters, digits or dashes",
                               quoted);
    free(quoted);
    return message;
}

char *pam_validate_version(const char *version) {
    size_t length = strlen(version);
    bool valid = length >= 1 && length <= 64 && is_digit(version[0]);
    for (size_t index = 0; valid && index < length; index++) {
        char c = version[index];
        if (!is_alnum(c) && c != '.' && c != '+' && c != '-' && c != '~') valid = false;
    }
    if (valid) return NULL;
    char *quoted = debug(version);
    char *message = pam_format("version %s must begin with a number and contain at most 64 letters, numbers, dots, "
                               "pluses, dashes or tildes",
                               quoted);
    free(quoted);
    return message;
}

char *pam_validate_text(const char *value, const char *label, size_t maximum_bytes, bool allow_empty) {
    size_t length = strlen(value);
    bool blank = true, control = false;
    for (size_t at = 0; at < length;) {
        uint32_t c = pam_utf8_next(value, &at);
        if (!pam_char_is_whitespace(c)) blank = false;
        if (pam_char_is_control(c)) control = true;
    }
    if ((!allow_empty && blank) || length > maximum_bytes || control) {
        return pam_format("%s must be printable text of at most %zu bytes", label, maximum_bytes);
    }
    return NULL;
}

/* Path::new(path).components() keeping only Normal ones: whether any. */
static bool has_normal_component(const char *value, size_t length) {
    size_t at = 0;
    while (at < length) {
        while (at < length && value[at] == '/') at++;
        size_t start = at;
        while (at < length && value[at] != '/') at++;
        size_t size = at - start;
        if (size == 0) continue;
        if (size == 1 && value[start] == '.') continue;
        if (size == 2 && value[start] == '.' && value[start + 1] == '.') continue;
        return true;
    }
    return false;
}

char *pam_validate_project_path(const char *value, size_t length, const char *label) {
    bool drive = length >= 2 && is_alpha(value[0]) && value[1] == ':';
    bool upwards = false;
    size_t start = 0;
    for (size_t index = 0; index <= length; index++) {
        if (index == length || value[index] == '/' || value[index] == '\\') {
            if (index - start == 2 && value[start] == '.' && value[start + 1] == '.') upwards = true;
            start = index + 1;
        }
    }
    bool invalid = length == 0 || memchr(value, 0, length) || value[0] == '/' || value[0] == '\\' || drive ||
                   upwards || !has_normal_component(value, length);
    if (!invalid) return NULL;
    pam_buf quoted = {0};
    pam_buf_debug_str(&quoted, value, length);
    char *text = pam_buf_take_string(&quoted);
    char *message = pam_format("%s path %s must be relative and inside the project", label, text);
    free(text);
    return message;
}

char *pam_validate_lower_hex(const char *value, size_t length, const char *label) {
    bool valid = strlen(value) == length;
    for (size_t index = 0; valid && value[index]; index++) {
        if (!is_digit(value[index]) && !(value[index] >= 'a' && value[index] <= 'f')) valid = false;
    }
    if (valid) return NULL;
    return pam_format("%s must contain exactly %zu lowercase hexadecimal characters", label, length);
}

char *pam_validate_channel(const char *value, const char *label) {
    size_t length = strlen(value);
    bool valid = length >= 1 && is_alpha(value[0]) && length <= 64;
    for (size_t index = 1; valid && index < length; index++) {
        char c = value[index];
        if (!is_alnum(c) && c != '.' && c != '_' && c != '-') valid = false;
    }
    if (valid) return NULL;
    return pam_format("%s must begin with a letter and contain at most 64 letters, numbers, dots, dashes or "
                      "underscores",
                      label);
}

char *pam_validate_update_url(const char *value, const char *label) {
    bool trusted = strlen(value) <= 2048 && !strchr(value, '#');
    if (trusted) {
        pam_url url;
        trusted = pam_parse_url(value, &url);
        if (trusted) {
            trusted = !url.credentials && (strcmp(url.scheme, "https") == 0 ||
                                           (pam_update_allow_loopback_http && strcmp(url.scheme, "http") == 0 &&
                                            pam_url_is_loopback(&url)));
            pam_url_free(&url);
        }
    }
    if (trusted) return NULL;
    return pam_format("%s must be an HTTPS URL without credentials or fragment", label);
}

/* ---- the manifest ----------------------------------------------------------------- */

static char *folder_name(const char *project) {
    size_t length;
    const char *name = pam_path_file_name(project, &length);
    if (!name || !pam_utf8_valid((const uint8_t *)name, length)) return pam_strdup("app");
    return pam_strndup(name, length);
}

char *pam_manifest_read(pam_manifest *manifest, const char *project) {
    memset(manifest, 0, sizeof *manifest);
    manifest->folder = folder_name(project);
    char *path = pam_path_join(project, PAM_MANIFEST_FILE);
    struct stat status;
    if (stat(path, &status) != 0) {
        int code = errno;
        if (code == ENOENT) {
            free(path);
            return NULL;
        }
        char *reason = pam_os_error(code);
        char *message = pam_format("cannot read %s: %s", path, reason);
        free(reason);
        free(path);
        return message;
    }
    if ((uint64_t)status.st_size > MAX_MANIFEST_BYTES) {
        char *message = pam_format("%s is larger than one MiB", path);
        free(path);
        return message;
    }
    pam_buf source = {0};
    int code = pam_read_file(path, SIZE_MAX, &source);
    if (code) {
        char *reason = pam_os_error(code);
        char *message = pam_format("cannot read %s: %s", path, reason);
        free(reason);
        free(path);
        pam_buf_free(&source);
        return message;
    }
    pj_document document;
    pj_parse(source.data, source.length, &document);
    char *message = NULL;
    if (document.code != PJ_OK) {
        char *reason = pj_error_message(&document);
        message = pam_format("%s is not valid JSON: %s", path, reason);
        free(reason);
        pj_document_free(&document);
    } else if (document.root->kind != PJ_OBJECT) {
        message = pam_format("%s must contain a JSON object", path);
        pj_document_free(&document);
    } else {
        manifest->document = document;
        manifest->document.text = NULL; /* the source is freed below */
        manifest->document.length = 0;
    }
    pam_buf_free(&source);
    free(path);
    return message;
}

void pam_manifest_load(pam_manifest *manifest, const char *project) {
    char *error = pam_manifest_read(manifest, project);
    if (error) {
        free(error);
        pj_document_free(&manifest->document);
        memset(&manifest->document, 0, sizeof manifest->document);
    }
}

void pam_manifest_free(pam_manifest *manifest) {
    pj_document_free(&manifest->document);
    free(manifest->folder);
    memset(manifest, 0, sizeof *manifest);
}

const pj_value *pam_manifest_get(const pam_manifest *manifest, const char *key) {
    return pj_get(manifest->document.root, key);
}

static char *number_text(const pj_value *value) {
    pam_buf text = {0};
    if (value->kind == PJ_UINT) pj_write_u64(&text, value->u);
    else if (value->kind == PJ_INT) pj_write_i64(&text, value->i);
    else pj_write_f64(&text, value->f);
    return pam_buf_take_string(&text);
}

char *pam_manifest_text(const pam_manifest *manifest, const char *key) {
    const pj_value *value = pam_manifest_get(manifest, key);
    if (!value) return NULL;
    if (value->kind == PJ_STRING) return pam_strndup(value->string.text, value->string.length);
    if (value->kind == PJ_UINT || value->kind == PJ_INT || value->kind == PJ_FLOAT) return number_text(value);
    return NULL;
}

char *pam_manifest_application_id(const pam_manifest *manifest) {
    const pj_value *declared = pam_manifest_get(manifest, "applicationId");
    if (declared && declared->kind == PJ_STRING && strlen(declared->string.text) == declared->string.length &&
        pam_valid_application_id(declared->string.text)) {
        return pam_strdup(declared->string.text);
    }
    const char *folder = manifest->folder && *manifest->folder ? manifest->folder : "app";
    pam_buf name = {0};
    pam_buf_append_str(&name, "dev.pam.desktop.app_");
    for (size_t at = 0; folder[at];) {
        uint32_t c = pam_utf8_next(folder, &at);
        if (c < 0x80 && is_alnum((char)c)) pam_buf_push(&name, (uint8_t)(c >= 'A' && c <= 'Z' ? c + 32 : c));
        else pam_buf_push(&name, '_');
    }
    return pam_buf_take_string(&name);
}

char *pam_manifest_entry(const pam_manifest *manifest) {
    const pj_value *entry = pam_manifest_get(manifest, "entry");
    if (entry && entry->kind == PJ_STRING) {
        char *error = pam_validate_project_path(entry->string.text, entry->string.length, "entry");
        if (!error) return pam_strndup(entry->string.text, entry->string.length);
        free(error);
    }
    return pam_strdup(PAM_DEFAULT_ENTRY);
}

void pam_string_list_free(char **list) {
    if (!list) return;
    for (char **item = list; *item; item++) free(*item);
    free(list);
}

/* Manifest::string_list: NULL error and the list (NULL when absent). */
static char *string_list(const pam_manifest *manifest, const char *key, size_t limit, char ***out) {
    *out = NULL;
    const pj_value *value = pam_manifest_get(manifest, key);
    if (!value || value->kind == PJ_NULL) return NULL;
    if (value->kind != PJ_ARRAY) return pam_format("%s must be a list of strings", key);
    if (value->array.count > limit) return pam_format("%s lists more than %zu entries", key, limit);
    char **list = pam_xcalloc(value->array.count + 1, sizeof *list);
    for (size_t index = 0; index < value->array.count; index++) {
        const pj_value *item = value->array.items[index];
        if (item->kind != PJ_STRING) {
            pam_string_list_free(list);
            return pam_format("%s must be a list of strings", key);
        }
        list[index] = pam_strndup(item->string.text, item->string.length);
    }
    *out = list;
    return NULL;
}

char *pam_manifest_url_schemes(const pam_manifest *manifest, char ***schemes) {
    char **list;
    char *error = string_list(manifest, "urlSchemes", MAX_URL_SCHEMES, &list);
    if (error) {
        *schemes = NULL;
        return error;
    }
    if (!list) list = pam_xcalloc(1, sizeof *list);
    static const char *const reserved[] = {"http", "https", "file", "mailto", "javascript", "data"};
    for (size_t index = 0; list[index]; index++) {
        const char *scheme = list[index];
        size_t length = strlen(scheme);
        bool valid = length >= 2 && length <= 32 && is_lower(scheme[0]);
        for (size_t at = 1; valid && at < length; at++) {
            char c = scheme[at];
            if (!is_lower(c) && !is_digit(c) && c != '+' && c != '.' && c != '-') valid = false;
        }
        char *quoted = debug(scheme);
        if (!valid) {
            error = pam_format("urlSchemes lists %s: a scheme is a lowercase letter followed by 1 to 31 lowercase "
                               "letters, digits, +, . or -",
                               quoted);
        }
        for (size_t at = 0; !error && at < 6; at++) {
            if (strcmp(scheme, reserved[at]) == 0) error = pam_format("urlSchemes cannot claim the %s scheme", scheme);
        }
        for (size_t at = 0; !error && at < index; at++) {
            if (strcmp(scheme, list[at]) == 0) error = pam_format("urlSchemes lists %s twice", quoted);
        }
        free(quoted);
        if (error) {
            pam_string_list_free(list);
            *schemes = NULL;
            return error;
        }
    }
    *schemes = list;
    return NULL;
}

bool pam_manifest_single_instance(const pam_manifest *manifest, bool development) {
    const pj_value *value = pam_manifest_get(manifest, "singleInstance");
    if (value && value->kind == PJ_BOOL) return value->boolean;
    if (development) return false;
    char **schemes;
    char *error = pam_manifest_url_schemes(manifest, &schemes);
    if (error) {
        free(error);
        return false;
    }
    bool any = schemes[0] != NULL;
    pam_string_list_free(schemes);
    return any;
}

static float clampf(float value, float low, float high) {
    /* f32::clamp */
    if (value < low) value = low;
    if (value > high) value = high;
    return value;
}

static bool window_number(const pj_value *window, const char *key, float *out) {
    double number;
    if (!pj_as_f64(pj_get(window, key), &number)) return false;
    *out = (float)number;
    return true;
}

/* Rust's `str::parse::<f32>`: the whole text, no spaces, no hex. */
static bool parse_f32(const char *text, size_t length, float *out) {
    if (length == 0 || length > 63) return false;
    char copy[64];
    memcpy(copy, text, length);
    copy[length] = 0;
    for (size_t index = 0; index < length; index++) {
        char c = copy[index];
        if (c == 'x' || c == 'X' || c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v')
            return false;
    }
    const char *digits = copy[0] == '+' || copy[0] == '-' ? copy + 1 : copy;
    if (!strcasecmp(digits, "inf") || !strcasecmp(digits, "infinity") || !strcasecmp(digits, "nan")) {
        float special = !strcasecmp(digits, "nan") ? NAN : INFINITY;
        *out = copy[0] == '-' ? -special : special;
        return true;
    }
    if (!is_digit(digits[0]) && !(digits[0] == '.' && is_digit(digits[1]))) return false;
    char *end;
    errno = 0;
    float value = strtof(copy, &end);
    if (*end) return false;
    *out = value;
    return true;
}

pam_window_config pam_manifest_window(const pam_manifest *manifest) {
    pam_window_config config = {
        .title = NULL, .width = 960.0f, .height = 640.0f, .resizable = true, .decorated = true, .remember = true};
    const pj_value *name = pam_manifest_get(manifest, "name");
    if (name && name->kind == PJ_STRING) config.title = pam_strndup(name->string.text, name->string.length);
    const pj_value *window = pam_manifest_get(manifest, "window");
    if (window) {
        const pj_value *title = pj_get(window, "title");
        if (title && title->kind == PJ_STRING) {
            free(config.title);
            config.title = pam_strndup(title->string.text, title->string.length);
        }
        float width, height;
        if (window_number(window, "width", &width) && window_number(window, "height", &height)) {
            config.width = clampf(width, 120.0f, 16384.0f);
            config.height = clampf(height, 120.0f, 16384.0f);
        }
        if (window_number(window, "minWidth", &width) && window_number(window, "minHeight", &height)) {
            config.has_min_size = true;
            config.min_width = fmaxf(width, 1.0f);
            config.min_height = fmaxf(height, 1.0f);
        }
        const pj_value *resizable = pj_get(window, "resizable");
        if (resizable && resizable->kind == PJ_BOOL) config.resizable = resizable->boolean;
        const pj_value *remember = pj_get(window, "remember");
        if (remember && remember->kind == PJ_BOOL) config.remember = remember->boolean;
    }
    const char *size = pam_env("PAM_DESKTOP_WINDOW");
    if (size && pam_utf8_valid((const uint8_t *)size, strlen(size))) {
        const char *x = strchr(size, 'x');
        float width, height;
        if (x && parse_f32(size, (size_t)(x - size), &width) && parse_f32(x + 1, strlen(x + 1), &height)) {
            config.width = clampf(width, 120.0f, 16384.0f);
            config.height = clampf(height, 120.0f, 16384.0f);
            config.remember = false;
        }
    }
    if (!config.title) config.title = pam_strdup("PAM Desktop");
    return config;
}

void pam_update_config_free(pam_update_config *config) {
    if (!config) return;
    free(config->endpoint);
    free(config->public_key);
    free(config->channel);
    free(config);
}

/* updates.<key>: 0 absent, 1 a string, -1 the type error in *error. */
static int update_text(const pj_value *block, const char *key, const char **text, char **error) {
    const pj_value *value = pj_get(block, key);
    if (!value) return 0;
    if (value->kind != PJ_STRING) {
        *error = pam_format("updates.%s must be a string", key);
        return -1;
    }
    *text = value->string.text;
    return 1;
}

char *pam_manifest_updates(const pam_manifest *manifest, pam_update_config **config) {
    *config = NULL;
    const pj_value *value = pam_manifest_get(manifest, "updates");
    if (!value || value->kind == PJ_NULL) return NULL;
    if (value->kind != PJ_OBJECT) return pam_strdup("updates must be an object");
    /* serde_json::Map iterates its keys sorted. */
    const char *unknown = NULL;
    for (size_t index = 0; index < value->object.count; index++) {
        const char *key = value->object.members[index].key;
        if (!strcmp(key, "endpoint") || !strcmp(key, "publicKey") || !strcmp(key, "channel") || !strcmp(key, "policy"))
            continue;
        if (!unknown || strcmp(key, unknown) < 0) unknown = key;
    }
    if (unknown) return pam_format("updates.%s is not a known field", unknown);
    char *error = NULL;
    const char *endpoint = NULL, *public_key = NULL, *channel = "stable", *policy_text = NULL;
    int found = update_text(value, "endpoint", &endpoint, &error);
    if (found < 0) return error;
    if (!found) return pam_strdup("updates.endpoint is required");
    if ((error = pam_validate_update_url(endpoint, "updates.endpoint"))) return error;
    found = update_text(value, "publicKey", &public_key, &error);
    if (found < 0) return error;
    if (!found) return pam_strdup("updates.publicKey is required");
    if ((error = pam_validate_lower_hex(public_key, 64, "updates.publicKey"))) return error;
    if (update_text(value, "channel", &channel, &error) < 0) return error;
    if ((error = pam_validate_channel(channel, "updates.channel"))) return error;
    pam_update_policy policy = PAM_POLICY_MANUAL;
    found = update_text(value, "policy", &policy_text, &error);
    if (found < 0) return error;
    if (found) {
        if (!strcmp(policy_text, "manual")) policy = PAM_POLICY_MANUAL;
        else if (!strcmp(policy_text, "notify")) policy = PAM_POLICY_NOTIFY;
        else if (!strcmp(policy_text, "automatic")) policy = PAM_POLICY_AUTOMATIC;
        else return pam_strdup("updates.policy must be manual, notify or automatic");
    }
    pam_update_config *result = pam_xcalloc(1, sizeof *result);
    result->endpoint = pam_strdup(endpoint);
    result->public_key = pam_strdup(public_key);
    result->channel = pam_strdup(channel);
    result->policy = policy;
    *config = result;
    return NULL;
}

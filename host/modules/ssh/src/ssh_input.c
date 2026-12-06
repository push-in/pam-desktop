/* mod.rs `input`: validation shared by the submodules. Messages name the
 * field, never its value. */
#include "ssh_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int64_t ssh_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

char *ssh_strndup(const char *text, size_t length)
{
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    if (length)
        memcpy(copy, text, length);
    copy[length] = 0;
    return copy;
}

uint32_t ssh_utf8_next(const char *text, size_t length, size_t *at)
{
    const unsigned char *s = (const unsigned char *)text;
    size_t i = *at;
    uint32_t c = s[i];
    size_t extra = 0;
    if (c >= 0xF0) {
        c &= 0x07;
        extra = 3;
    } else if (c >= 0xE0) {
        c &= 0x0F;
        extra = 2;
    } else if (c >= 0xC0) {
        c &= 0x1F;
        extra = 1;
    }
    for (size_t k = 1; k <= extra && i + k < length; k++)
        c = (c << 6) | (s[i + k] & 0x3F);
    *at = i + 1 + extra;
    return c;
}

/* char::is_whitespace: the White_Space property */
bool ssh_char_is_whitespace(uint32_t c)
{
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F ||
           c == 0x205F || c == 0x3000;
}

/* char::is_control: general category Cc */
bool ssh_char_is_control(uint32_t c) { return c <= 0x1F || (c >= 0x7F && c <= 0x9F); }

/* String::from_utf8_lossy: every maximal invalid subpart becomes U+FFFD. */
char *ssh_utf8_lossy(const uint8_t *s, size_t n, size_t *out_length)
{
    char *out = malloc(n * 3 + 1);
    if (!out)
        return NULL;
    size_t o = 0, i = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80) {
            out[o++] = (char)c;
            i++;
            continue;
        }
        size_t need = 0;
        uint8_t lo = 0x80, hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF)
            need = 1;
        else if (c >= 0xE0 && c <= 0xEF) {
            need = 2;
            if (c == 0xE0)
                lo = 0xA0;
            else if (c == 0xED)
                hi = 0x9F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            need = 3;
            if (c == 0xF0)
                lo = 0x90;
            else if (c == 0xF4)
                hi = 0x8F;
        }
        size_t valid = 1;
        if (need) {
            /* second byte has the tightened range, the others 80..BF */
            if (i + 1 < n && s[i + 1] >= lo && s[i + 1] <= hi) {
                valid = 2;
                while (valid <= need && i + valid < n && s[i + valid] >= 0x80 && s[i + valid] <= 0xBF)
                    valid++;
            }
        }
        if (need && valid == need + 1) {
            memcpy(out + o, s + i, valid);
            o += valid;
            i += valid;
        } else {
            out[o++] = (char)0xEF;
            out[o++] = (char)0xBF;
            out[o++] = (char)0xBD;
            i += valid; /* the maximal subpart (at least one byte) */
        }
    }
    out[o] = 0;
    *out_length = o;
    return out;
}

int ssh_input_text(const pam_wiremap *data, const char *key, size_t max, const char **out,
                   size_t *length, ssh_err *err)
{
    const char *text;
    size_t n;
    *out = NULL;
    *length = 0;
    if (!pam_wiremap_text(data, key, &text, &n) || n == 0)
        return 0;
    if (n > max) {
        snprintf(err->text, sizeof(err->text), "ssh: %s is too long", key);
        return -1;
    }
    if (memchr(text, 0, n)) {
        snprintf(err->text, sizeof(err->text), "ssh: %s is invalid", key);
        return -1;
    }
    *out = text;
    *length = n;
    return 0;
}

int ssh_input_required(const pam_wiremap *data, const char *key, size_t max, const char **out,
                       size_t *length, ssh_err *err)
{
    if (ssh_input_text(data, key, max, out, length, err) < 0)
        return -1;
    if (!*out) {
        snprintf(err->text, sizeof(err->text), "ssh: %s required", key);
        return -1;
    }
    return 0;
}

int ssh_input_integer(const pam_wiremap *data, const char *key, int64_t fallback, int64_t min,
                      int64_t max, int64_t *out, ssh_err *err)
{
    if (!pam_wiremap_has(data, key)) {
        *out = fallback;
        return 0;
    }
    int64_t value;
    if (pam_wiremap_integer(data, key, &value) && value >= min && value <= max) {
        *out = value;
        return 0;
    }
    snprintf(err->text, sizeof(err->text), "ssh: %s must be between %" PRId64 " and %" PRId64, key,
             min, max);
    return -1;
}

int ssh_input_port(const pam_wiremap *data, const char *key, int64_t min, uint16_t *out, ssh_err *err)
{
    int64_t value;
    if (ssh_input_integer(data, key, -1, min, 65535, &value, err) < 0)
        return -1;
    if (value < 0 || value > 65535) {
        snprintf(err->text, sizeof(err->text), "ssh: %s required", key);
        return -1;
    }
    *out = (uint16_t)value;
    return 0;
}

int ssh_input_host(const pam_wiremap *data, const char *key, char **out, ssh_err *err)
{
    const char *host;
    size_t n;
    if (ssh_input_required(data, key, 255, &host, &n, err) < 0)
        return -1;
    if (n >= 2 && host[0] == '[' && host[n - 1] == ']') {
        host++;
        n -= 2;
    }
    bool invalid = n == 0 || n > 253 || host[0] == '-';
    for (size_t at = 0; !invalid && at < n;) {
        uint32_t c = ssh_utf8_next(host, n, &at);
        if (ssh_char_is_whitespace(c) || ssh_char_is_control(c) || c == '/' || c == '@' || c == '\\')
            invalid = true;
    }
    if (invalid) {
        snprintf(err->text, sizeof(err->text), "ssh: %s is invalid", key);
        return -1;
    }
    *out = ssh_strndup(host, n);
    if (!*out) {
        snprintf(err->text, sizeof(err->text), "ssh: out of memory");
        return -1;
    }
    return 0;
}

int ssh_input_path(const pam_wiremap *data, const char *key, const char **out, size_t *length,
                   ssh_err *err)
{
    if (ssh_input_required(data, key, SSH_MAX_PATH, out, length, err) < 0)
        return -1;
    for (size_t at = 0; at < *length;) {
        if (ssh_char_is_control(ssh_utf8_next(*out, *length, &at))) {
            snprintf(err->text, sizeof(err->text), "ssh: %s is invalid", key);
            return -1;
        }
    }
    return 0;
}

bool ssh_input_bool(const pam_wiremap *data, const char *key)
{
    bool value = false;
    return pam_wiremap_boolean(data, key, &value) && value;
}

int ssh_input_bytes(const pam_wiremap *data, const char *key, size_t max, const uint8_t **out,
                    size_t *length, ssh_err *err)
{
    if (!pam_wiremap_bytes(data, key, out, length)) {
        snprintf(err->text, sizeof(err->text), "ssh: %s required", key);
        return -1;
    }
    if (*length > max) {
        snprintf(err->text, sizeof(err->text), "ssh: %s is too large", key);
        return -1;
    }
    return 0;
}

int ssh_input_handle(const pam_wiremap *data, const char *key, const char **out, size_t *length,
                     ssh_err *err)
{
    return ssh_input_required(data, key, 64, out, length, err);
}

int ssh_input_handle_copy(const pam_wiremap *data, const char *key, char out[65], ssh_err *err)
{
    const char *text;
    size_t n;
    if (ssh_input_handle(data, key, &text, &n, err) < 0)
        return -1;
    memcpy(out, text, n);
    out[n] = 0;
    return 0;
}

/* Private helpers shared by the stage 5f modules (images, media, web views,
 * drawings): Rust `str` operations they need, reference counted byte
 * buffers and cancellation flags. */
#ifndef PD_MEDIA_UTIL_H
#define PD_MEDIA_UTIL_H

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_base.h"
#include "pd_unicode.h"
#include "pam_desktop_backend.h"

/* `str::trim_start` / `trim_end` / `trim` (Unicode White_Space). */
static inline pd_str pd_mu_trim_start(pd_str s) {
    size_t offset = 0;
    while (offset < s.len) {
        size_t next = offset;
        uint32_t c = pd_utf8_next(s.ptr, s.len, &next);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        offset = next;
    }
    return pd_str_make(s.ptr + offset, s.len - offset);
}

static inline pd_str pd_mu_trim_end(pd_str s) {
    size_t end = s.len;
    while (end > 0) {
        size_t previous = end;
        uint32_t c = pd_utf8_prev(s.ptr, &previous);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = previous;
    }
    return pd_str_make(s.ptr, end);
}

static inline pd_str pd_mu_trim(pd_str s) { return pd_mu_trim_end(pd_mu_trim_start(s)); }

static inline char pd_mu_ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* `str::to_ascii_lowercase` into a new malloc'd, NUL-terminated string. */
static inline char *pd_mu_ascii_lowercase(pd_str s) {
    char *out = pd_xmalloc(s.len + 1);
    for (size_t i = 0; i < s.len; i++) {
        out[i] = pd_mu_ascii_lower(s.ptr[i]);
    }
    out[s.len] = '\0';
    return out;
}

/* `a.eq_ignore_ascii_case(b)` over `n` bytes. */
static inline bool pd_mu_ascii_ieq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (pd_mu_ascii_lower(a[i]) != pd_mu_ascii_lower(b[i])) {
            return false;
        }
    }
    return true;
}

/* `s.get(..n).is_some_and(|p| p.eq_ignore_ascii_case(prefix))` for an ASCII prefix. */
static inline bool pd_mu_has_prefix_ci(pd_str s, const char *prefix) {
    size_t n = strlen(prefix);
    return s.len >= n && pd_mu_ascii_ieq(s.ptr, prefix, n);
}

static inline bool pd_mu_starts_with(pd_str s, const char *prefix) {
    size_t n = strlen(prefix);
    return s.len >= n && memcmp(s.ptr, prefix, n) == 0;
}

/* `memmem` for byte strings (`str::find`). */
static inline const char *pd_mu_find(pd_str haystack, const char *needle, size_t needle_len) {
    if (needle_len == 0) {
        return haystack.ptr;
    }
    for (size_t i = 0; i + needle_len <= haystack.len; i++) {
        if (memcmp(haystack.ptr + i, needle, needle_len) == 0) {
            return haystack.ptr + i;
        }
    }
    return NULL;
}

static inline bool pd_mu_contains_any(pd_str s, const char *set, size_t set_len) {
    for (size_t i = 0; i < s.len; i++) {
        if (memchr(set, s.ptr[i], set_len)) {
            return true;
        }
    }
    return false;
}

/* NUL-terminated malloc'd copy. */
static inline char *pd_mu_dup(pd_str s) { return pd_xstrndup(s.len ? s.ptr : "", s.len); }

static inline pam_desktop_str pd_mu_abi(const char *text, size_t len) {
    pam_desktop_str out = {text ? text : "", text ? len : 0};
    return out;
}

/* `format!("{value:.6}")`, independent of the C locale (the decimal
 * separator a locale puts there becomes '.'). */
static inline void pd_mu_fixed6(float value, char out[64]) {
    char raw[64];
    snprintf(raw, sizeof raw, "%.6f", (double)value);
    size_t o = 0;
    for (size_t i = 0; raw[i] && o + 1 < 64;) {
        char c = raw[i];
        if ((c >= '0' && c <= '9') || c == '-' || c == 'i' || c == 'n' || c == 'f' || c == 'a') {
            out[o++] = c;
            i++;
        } else {
            out[o++] = '.';
            while (raw[i] && !(raw[i] >= '0' && raw[i] <= '9')) {
                i++;
            }
        }
    }
    out[o] = '\0';
}

/* `Path::join` / `PathBuf::push` with `/` (an absolute `name` replaces
 * the base, as on Unix). malloc'd. */
static inline char *pd_mu_path_join(const char *base, size_t base_len, const char *name, size_t name_len) {
    if (name_len > 0 && name[0] == '/') {
        base_len = 0;
    }
    bool separator = base_len > 0 && base[base_len - 1] != '/';
    char *out = pd_xmalloc(base_len + separator + name_len + 1);
    memcpy(out, base, base_len);
    if (separator) {
        out[base_len] = '/';
    }
    memcpy(out + base_len + separator, name, name_len);
    out[base_len + separator + name_len] = '\0';
    return out;
}

static inline char *pd_mu_join_c(const char *base, const char *name) {
    return pd_mu_path_join(base ? base : "", base ? strlen(base) : 0, name, strlen(name));
}

/* `io::Error` Display for an errno: "<text> (os error <n>)", appended
 * (the C locale's text, as a Rust program that never calls setlocale). */
static inline void pd_mu_os_error(int code, pd_string *out) {
    char buffer[256];
    int n = snprintf(buffer, sizeof buffer, "%s (os error %d)", strerror(code), code);
    pd_string_push(out, buffer, n < 0 ? 0 : (size_t)n < sizeof buffer ? (size_t)n : sizeof buffer - 1);
}

/* ---- `Arc<[u8]>` as a pam_desktop_bytes owner ---------------------------- */

typedef struct pd_shared_bytes {
    atomic_size_t references;
    size_t len;
    uint8_t *data;
} pd_shared_bytes;

/* Takes `data` (malloc'd). One reference. */
static inline pd_shared_bytes *pd_shared_bytes_take(uint8_t *data, size_t len) {
    pd_shared_bytes *bytes = pd_xmalloc(sizeof *bytes);
    atomic_init(&bytes->references, 1);
    bytes->len = len;
    bytes->data = data;
    return bytes;
}

static inline pd_shared_bytes *pd_shared_bytes_retain(pd_shared_bytes *bytes) {
    atomic_fetch_add(&bytes->references, 1);
    return bytes;
}

static inline void pd_shared_bytes_release(void *owner) {
    pd_shared_bytes *bytes = owner;
    if (bytes && atomic_fetch_sub(&bytes->references, 1) == 1) {
        free(bytes->data);
        free(bytes);
    }
}

/* ---- `Arc<AtomicBool>` ---------------------------------------------------- */

typedef struct pd_cancel {
    atomic_size_t references;
    atomic_bool flag;
} pd_cancel;

static inline pd_cancel *pd_cancel_new(void) {
    pd_cancel *cancel = pd_xmalloc(sizeof *cancel);
    atomic_init(&cancel->references, 1);
    atomic_init(&cancel->flag, false);
    return cancel;
}

static inline pd_cancel *pd_cancel_retain(pd_cancel *cancel) {
    atomic_fetch_add(&cancel->references, 1);
    return cancel;
}

static inline void pd_cancel_release(pd_cancel *cancel) {
    if (cancel && atomic_fetch_sub(&cancel->references, 1) == 1) {
        free(cancel);
    }
}

static inline void pd_cancel_set(pd_cancel *cancel) { atomic_store_explicit(&cancel->flag, true, memory_order_relaxed); }
static inline bool pd_cancel_is_set(pd_cancel *cancel) {
    return atomic_load_explicit(&cancel->flag, memory_order_relaxed);
}

#endif

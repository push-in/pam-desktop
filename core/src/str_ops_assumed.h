/* ASSUMED: a verbatim copy of stage 5d's private str_ops.h, for
 * animator_assumed.c; delete at merge time. */
/* Internal: the `str` methods the stage 5d controllers parse with (trim,
 * strip_prefix, split, split_once, lines, integer `parse`), on borrowed
 * `pd_str` slices, with the Rust standard library's semantics. */
#ifndef PD_STR_OPS_H
#define PD_STR_OPS_H

#include "pd_base.h"
#include "pd_unicode.h"

static inline pd_str pdx_trim_start(pd_str s) {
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

static inline pd_str pdx_trim_end(pd_str s) {
    size_t end = s.len;
    while (end > 0) {
        size_t before = end;
        uint32_t c = pd_utf8_prev(s.ptr, &before);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = before;
    }
    return pd_str_make(s.ptr, end);
}

static inline pd_str pdx_trim(pd_str s) { return pdx_trim_end(pdx_trim_start(s)); }

static inline bool pdx_strip_prefix(pd_str s, const char *prefix, pd_str *rest) {
    size_t n = strlen(prefix);
    if (s.len < n || memcmp(s.ptr, prefix, n) != 0) {
        return false;
    }
    *rest = pd_str_make(s.ptr + n, s.len - n);
    return true;
}

static inline bool pdx_strip_suffix(pd_str s, const char *suffix, pd_str *rest) {
    size_t n = strlen(suffix);
    if (s.len < n || memcmp(s.ptr + s.len - n, suffix, n) != 0) {
        return false;
    }
    *rest = pd_str_make(s.ptr, s.len - n);
    return true;
}

/* `str::trim_start_matches(c)` for an ASCII char. */
static inline pd_str pdx_trim_start_char(pd_str s, char c) {
    size_t i = 0;
    while (i < s.len && s.ptr[i] == c) {
        i++;
    }
    return pd_str_make(s.ptr + i, s.len - i);
}

/* `str::split` on one or two ASCII separators (`b` = 0 for one). */
typedef struct pdx_split {
    pd_str rest;
    char a, b;
    bool done;
} pdx_split;

static inline pdx_split pdx_split_new(pd_str s, char a, char b) {
    pdx_split it = {s, a, b, false};
    return it;
}

static inline bool pdx_split_next(pdx_split *it, pd_str *out) {
    if (it->done) {
        return false;
    }
    for (size_t i = 0; i < it->rest.len; i++) {
        char c = it->rest.ptr[i];
        if (c == it->a || (it->b && c == it->b)) {
            *out = pd_str_make(it->rest.ptr, i);
            it->rest = pd_str_make(it->rest.ptr + i + 1, it->rest.len - i - 1);
            return true;
        }
    }
    *out = it->rest;
    it->done = true;
    return true;
}

/* `str::split_once(c)` */
static inline bool pdx_split_once(pd_str s, char c, pd_str *left, pd_str *right) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == c) {
            *left = pd_str_make(s.ptr, i);
            *right = pd_str_make(s.ptr + i + 1, s.len - i - 1);
            return true;
        }
    }
    return false;
}

/* `str::lines`: split on '\n', a trailing '\r' removed, no empty last line. */
typedef struct pdx_lines {
    pd_str rest;
} pdx_lines;

static inline bool pdx_lines_next(pdx_lines *it, pd_str *out) {
    if (it->rest.len == 0) {
        return false;
    }
    size_t i = 0;
    while (i < it->rest.len && it->rest.ptr[i] != '\n') {
        i++;
    }
    pd_str line = pd_str_make(it->rest.ptr, i);
    if (i < it->rest.len) {
        it->rest = pd_str_make(it->rest.ptr + i + 1, it->rest.len - i - 1);
    } else {
        it->rest = pd_str_make(it->rest.ptr + i, 0);
    }
    if (line.len > 0 && line.ptr[line.len - 1] == '\r') {
        line.len--;
    }
    *out = line;
    return true;
}

static inline bool pdx_parse_u32(pd_str s, uint32_t *out) {
    uint64_t v;
    if (!pd_parse_usize(s, &v) || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static inline bool pdx_parse_u16(pd_str s, uint16_t *out) {
    uint64_t v;
    if (!pd_parse_usize(s, &v) || v > UINT16_MAX) {
        return false;
    }
    *out = (uint16_t)v;
    return true;
}

static inline bool pdx_parse_u8(pd_str s, uint8_t *out) {
    uint64_t v;
    if (!pd_parse_usize(s, &v) || v > UINT8_MAX) {
        return false;
    }
    *out = (uint8_t)v;
    return true;
}

/* `f32::parse` keeping only finite values (`.ok().filter(is_finite)`). */
static inline bool pdx_parse_finite_f32(pd_str s, float *out) {
    float v;
    if (!pd_parse_f32(s, &v) || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

#endif

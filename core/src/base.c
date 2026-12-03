/* Shared helpers: allocation, strings, Rust number parsing, UTF-8. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "pd_base.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <xlocale.h>
#else
#include <pthread.h>
#endif

void *pd_xmalloc(size_t size) {
    void *pointer = malloc(size ? size : 1);
    if (pointer == NULL) {
        fputs("pam-desktop: out of memory\n", stderr);
        abort();
    }
    return pointer;
}

void *pd_xcalloc(size_t count, size_t size) {
    void *pointer = calloc(count ? count : 1, size ? size : 1);
    if (pointer == NULL) {
        fputs("pam-desktop: out of memory\n", stderr);
        abort();
    }
    return pointer;
}

void *pd_xrealloc(void *pointer, size_t size) {
    void *grown = realloc(pointer, size ? size : 1);
    if (grown == NULL) {
        fputs("pam-desktop: out of memory\n", stderr);
        abort();
    }
    return grown;
}

char *pd_xstrndup(const char *text, size_t length) {
    char *copy = pd_xmalloc(length + 1);
    if (length) {
        memcpy(copy, text, length);
    }
    copy[length] = '\0';
    return copy;
}

/* ---- strings ---------------------------------------------------------------- */

void pd_string_push(pd_string *s, const char *bytes, size_t length) {
    if (s->len + length + 1 > s->cap) {
        size_t capacity = s->cap ? s->cap * 2 : 16;
        while (capacity < s->len + length + 1) {
            capacity *= 2;
        }
        s->ptr = pd_xrealloc(s->ptr, capacity);
        s->cap = capacity;
    }
    if (length) {
        memcpy(s->ptr + s->len, bytes, length);
    }
    s->len += length;
    s->ptr[s->len] = '\0';
}

void pd_string_push_str(pd_string *s, pd_str text) { pd_string_push(s, text.ptr, text.len); }

void pd_string_push_char(pd_string *s, uint32_t code_point) {
    char buffer[4];
    size_t length = pd_utf8_encode(code_point, buffer);
    pd_string_push(s, buffer, length);
}

void pd_string_free(pd_string *s) {
    free(s->ptr);
    s->ptr = NULL;
    s->len = s->cap = 0;
}

char *pd_string_finish(pd_string *s) {
    if (s->ptr == NULL) {
        return pd_xstrndup("", 0);
    }
    char *out = s->ptr;
    s->ptr = NULL;
    s->len = s->cap = 0;
    return out;
}

/* ---- integers ----------------------------------------------------------------- */

bool pd_parse_usize(pd_str text, uint64_t *out) {
    size_t i = 0;
    if (text.len == 0) {
        return false;
    }
    if (text.ptr[0] == '+') {
        i = 1;
        if (text.len == 1) {
            return false;
        }
    }
    uint64_t value = 0;
    for (; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        uint64_t digit = (uint64_t)(c - '0');
        if (value > (UINT64_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    *out = value;
    return true;
}

bool pd_parse_i64(pd_str text, int64_t *out) {
    size_t i = 0;
    bool negative = false;
    if (text.len == 0) {
        return false;
    }
    if (text.ptr[0] == '+' || text.ptr[0] == '-') {
        negative = text.ptr[0] == '-';
        i = 1;
        if (text.len == 1) {
            return false;
        }
    }
    /* Accumulate negatively so that i64::MIN parses. */
    int64_t value = 0;
    for (; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        int64_t digit = c - '0';
        if (negative) {
            if (value < (INT64_MIN + digit) / 10) {
                return false;
            }
            value = value * 10 - digit;
        } else {
            if (value > (INT64_MAX - digit) / 10) {
                return false;
            }
            value = value * 10 + digit;
        }
    }
    *out = value;
    return true;
}

/* ---- floats ----------------------------------------------------------------- */

#if defined(_WIN32)
static _locale_t c_numeric_locale;
static INIT_ONCE c_locale_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_c_locale(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once;
    (void)parameter;
    (void)context;
    c_numeric_locale = _create_locale(LC_NUMERIC, "C");
    return TRUE;
}
static double c_strtod(const char *text) {
    InitOnceExecuteOnce(&c_locale_once, init_c_locale, NULL, NULL);
    return _strtod_l(text, NULL, c_numeric_locale);
}
static float c_strtof(const char *text) {
    InitOnceExecuteOnce(&c_locale_once, init_c_locale, NULL, NULL);
    return _strtof_l(text, NULL, c_numeric_locale);
}
#else
static locale_t c_numeric_locale;
static pthread_once_t c_locale_once = PTHREAD_ONCE_INIT;
static void init_c_locale(void) { c_numeric_locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0); }
static double c_strtod(const char *text) {
    pthread_once(&c_locale_once, init_c_locale);
    return strtod_l(text, NULL, c_numeric_locale);
}
static float c_strtof(const char *text) {
    pthread_once(&c_locale_once, init_c_locale);
    return strtof_l(text, NULL, c_numeric_locale);
}
#endif

static bool ascii_ieq(const char *text, size_t length, const char *word) {
    size_t n = strlen(word);
    if (length != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != word[i]) {
            return false;
        }
    }
    return true;
}

/* 0 invalid, 1 finite decimal (copied to `buffer`), 2 infinity, 3 NaN. */
static int classify_float(pd_str text, bool *negative, char *buffer, size_t capacity, bool *heap,
                          char **heap_buffer) {
    size_t i = 0;
    *negative = false;
    *heap = false;
    if (text.len == 0) {
        return 0;
    }
    if (text.ptr[0] == '+' || text.ptr[0] == '-') {
        *negative = text.ptr[0] == '-';
        i = 1;
    }
    const char *rest = text.ptr + i;
    size_t rest_length = text.len - i;
    if (ascii_ieq(rest, rest_length, "inf") || ascii_ieq(rest, rest_length, "infinity")) {
        return 2;
    }
    if (ascii_ieq(rest, rest_length, "nan")) {
        return 3;
    }
    size_t j = 0, digits = 0;
    while (j < rest_length && rest[j] >= '0' && rest[j] <= '9') {
        j++;
        digits++;
    }
    if (j < rest_length && rest[j] == '.') {
        j++;
        while (j < rest_length && rest[j] >= '0' && rest[j] <= '9') {
            j++;
            digits++;
        }
    }
    if (digits == 0) {
        return 0;
    }
    if (j < rest_length && (rest[j] == 'e' || rest[j] == 'E')) {
        j++;
        if (j < rest_length && (rest[j] == '+' || rest[j] == '-')) {
            j++;
        }
        size_t exponent_digits = 0;
        while (j < rest_length && rest[j] >= '0' && rest[j] <= '9') {
            j++;
            exponent_digits++;
        }
        if (exponent_digits == 0) {
            return 0;
        }
    }
    if (j != rest_length) {
        return 0;
    }
    char *target = buffer;
    if (rest_length + 1 > capacity) {
        target = pd_xmalloc(rest_length + 1);
        *heap = true;
        *heap_buffer = target;
    }
    memcpy(target, rest, rest_length);
    target[rest_length] = '\0';
    return 1;
}

bool pd_parse_f32(pd_str text, float *out) {
    char buffer[128];
    bool negative, heap;
    char *heap_buffer = NULL;
    int kind = classify_float(text, &negative, buffer, sizeof buffer, &heap, &heap_buffer);
    float value;
    switch (kind) {
    case 1:
        value = c_strtof(heap ? heap_buffer : buffer);
        if (heap) {
            free(heap_buffer);
        }
        break;
    case 2: value = INFINITY; break;
    case 3: value = NAN; break;
    default: return false;
    }
    *out = negative ? -value : value;
    return true;
}

bool pd_parse_f64(pd_str text, double *out) {
    char buffer[128];
    bool negative, heap;
    char *heap_buffer = NULL;
    int kind = classify_float(text, &negative, buffer, sizeof buffer, &heap, &heap_buffer);
    double value;
    switch (kind) {
    case 1:
        value = c_strtod(heap ? heap_buffer : buffer);
        if (heap) {
            free(heap_buffer);
        }
        break;
    case 2: value = (double)INFINITY; break;
    case 3: value = (double)NAN; break;
    default: return false;
    }
    *out = negative ? -value : value;
    return true;
}

/* ---- UTF-8 --------------------------------------------------------------------- */

uint32_t pd_utf8_next(const char *text, size_t length, size_t *offset) {
    const unsigned char *s = (const unsigned char *)text;
    size_t i = *offset;
    uint32_t c = s[i];
    if (c < 0x80) {
        *offset = i + 1;
        return c;
    }
    if (c < 0xE0 && i + 1 < length) {
        *offset = i + 2;
        return ((c & 0x1F) << 6) | (s[i + 1] & 0x3F);
    }
    if (c < 0xF0 && i + 2 < length) {
        *offset = i + 3;
        return ((c & 0x0F) << 12) | ((uint32_t)(s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
    }
    if (i + 3 < length) {
        *offset = i + 4;
        return ((c & 0x07) << 18) | ((uint32_t)(s[i + 1] & 0x3F) << 12) |
               ((uint32_t)(s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
    }
    *offset = length;
    return 0xFFFD;
}

uint32_t pd_utf8_prev(const char *text, size_t *end) {
    const unsigned char *s = (const unsigned char *)text;
    size_t start = *end;
    do {
        start--;
    } while (start > 0 && (s[start] & 0xC0) == 0x80);
    size_t offset = start;
    uint32_t c = pd_utf8_next(text, *end, &offset);
    *end = start;
    return c;
}

size_t pd_utf8_encode(uint32_t c, char out[4]) {
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

bool pd_utf8_valid(const char *text, size_t length) {
    const unsigned char *s = (const unsigned char *)text;
    size_t i = 0;
    while (i < length) {
        /* ASCII runs eight bytes at a time. */
        while (i + 8 <= length) {
            uint64_t word;
            memcpy(&word, s + i, 8);
            if (word & 0x8080808080808080ULL) {
                break;
            }
            i += 8;
        }
        if (i >= length) {
            break;
        }
        unsigned char c = s[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t need;
        uint32_t minimum, value;
        if (c >= 0xC2 && c <= 0xDF) {
            need = 1;
            minimum = 0x80;
            value = c & 0x1F;
        } else if (c >= 0xE0 && c <= 0xEF) {
            need = 2;
            minimum = 0x800;
            value = c & 0x0F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            need = 3;
            minimum = 0x10000;
            value = c & 0x07;
        } else {
            return false;
        }
        if (length - i <= need) {
            return false;
        }
        for (size_t k = 1; k <= need; k++) {
            if ((s[i + k] & 0xC0) != 0x80) {
                return false;
            }
            value = (value << 6) | (s[i + k] & 0x3F);
        }
        if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
            return false;
        }
        i += need + 1;
    }
    return true;
}

size_t pd_utf8_char_count(pd_str text) {
    size_t count = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (((unsigned char)text.ptr[i] & 0xC0) != 0x80) {
            count++;
        }
    }
    return count;
}

/* The value syntax of `.pdt` lines (trace/codec.rs). */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_trace.h"

/* ---- writer ---------------------------------------------------------------------- */

void pdt_writer_init(pdt_writer *w, const char *head) {
    memset(w, 0, sizeof *w);
    pd_string_push(&w->text, head, strlen(head));
}

void pdt_writer_free(pdt_writer *w) { pd_string_free(&w->text); }

static void space(pdt_writer *w) {
    if (w->text.len > 0) {
        char last = w->text.ptr[w->text.len - 1];
        if (last != '{' && last != '[') {
            pd_string_push(&w->text, " ", 1);
        }
    }
}

void pdt_atom(pdt_writer *w, const char *atom) {
    space(w);
    pd_string_push(&w->text, atom, strlen(atom));
}

void pdt_open(pdt_writer *w, char bracket) {
    space(w);
    pd_string_push(&w->text, &bracket, 1);
}

void pdt_close(pdt_writer *w, char bracket) { pd_string_push(&w->text, &bracket, 1); }

static void push_hex_byte(pd_string *out, const char *prefix, uint8_t byte) {
    static const char digits[] = "0123456789abcdef";
    char buffer[2] = {digits[byte >> 4], digits[byte & 15]};
    pd_string_push(out, prefix, strlen(prefix));
    pd_string_push(out, buffer, 2);
}

/* Rust `str::from_utf8` validation of one sequence at `i`: the width of a
 * valid sequence, or 0 with `*error_len` the invalid prefix (0 = cut short
 * by the end of input, Rust's `error_len() == None`). */
static size_t utf8_sequence(const uint8_t *bytes, size_t len, size_t i, size_t *error_len) {
    uint8_t first = bytes[i];
    if (first < 0x80) {
        return 1;
    }
    size_t width = 0;
    if (first >= 0xC2 && first <= 0xDF) {
        width = 2;
    } else if (first >= 0xE0 && first <= 0xEF) {
        width = 3;
    } else if (first >= 0xF0 && first <= 0xF4) {
        width = 4;
    } else {
        *error_len = 1;
        return 0;
    }
    for (size_t k = 1; k < width; k++) {
        if (i + k >= len) {
            *error_len = 0;
            return 0;
        }
        uint8_t b = bytes[i + k];
        uint8_t lo = 0x80, hi = 0xBF;
        if (k == 1) {
            if (first == 0xE0) {
                lo = 0xA0;
            } else if (first == 0xED) {
                hi = 0x9F;
            } else if (first == 0xF0) {
                lo = 0x90;
            } else if (first == 0xF4) {
                hi = 0x8F;
            }
        }
        if (b < lo || b > hi) {
            *error_len = k;
            return 0;
        }
    }
    return width;
}

void pdt_string(pdt_writer *w, const char *text, size_t len) {
    const uint8_t *bytes = (const uint8_t *)text;
    pd_string *out = &w->text;
    space(w);
    pd_string_push(out, "\"", 1);
    size_t i = 0;
    while (i < len) {
        size_t error_len = 0;
        size_t width = utf8_sequence(bytes, len, i, &error_len);
        if (width == 0) {
            size_t bad = error_len ? error_len : len - i;
            for (size_t k = 0; k < bad; k++) {
                push_hex_byte(out, "\\x", bytes[i + k]);
            }
            i += bad;
            continue;
        }
        if (width == 1) {
            uint8_t c = bytes[i];
            switch (c) {
            case '"':
                pd_string_push(out, "\\\"", 2);
                break;
            case '\\':
                pd_string_push(out, "\\\\", 2);
                break;
            case '\n':
                pd_string_push(out, "\\n", 2);
                break;
            case '\t':
                pd_string_push(out, "\\t", 2);
                break;
            case '\r':
                pd_string_push(out, "\\r", 2);
                break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    push_hex_byte(out, "\\x", c);
                } else {
                    pd_string_push(out, (const char *)&bytes[i], 1);
                }
            }
        } else {
            pd_string_push(out, (const char *)&bytes[i], width);
        }
        i += width;
    }
    pd_string_push(out, "\"", 1);
}

void pdt_hex(pdt_writer *w, const uint8_t *bytes, size_t len) {
    static const char digits[] = "0123456789abcdef";
    space(w);
    pd_string *out = &w->text;
    if (out->len + 2 * len + 2 > out->cap) {
        size_t capacity = out->len + 2 * len + 2;
        out->ptr = pd_xrealloc(out->ptr, capacity);
        out->cap = capacity;
    }
    out->ptr[out->len++] = 'x';
    for (size_t i = 0; i < len; i++) {
        out->ptr[out->len++] = digits[bytes[i] >> 4];
        out->ptr[out->len++] = digits[bytes[i] & 15];
    }
    out->ptr[out->len] = '\0';
}

/* Fixed-width lowercase hex and decimal without snprintf: these run for
 * every number of a trace line. */
static void hex_fixed(char *out, uint64_t value, int digits) {
    static const char hex[] = "0123456789abcdef";
    for (int i = digits - 1; i >= 0; i--) {
        out[i] = hex[value & 15];
        value >>= 4;
    }
}

static char *decimal_u64(char *end, uint64_t value) {
    *--end = '\0';
    do {
        *--end = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    return end;
}

void pdt_u64(pdt_writer *w, uint64_t value) {
    char buffer[24];
    pdt_atom(w, decimal_u64(buffer + sizeof buffer, value));
}

void pdt_i64(pdt_writer *w, int64_t value) {
    char buffer[24];
    if (value >= 0) {
        pdt_atom(w, decimal_u64(buffer + sizeof buffer, (uint64_t)value));
        return;
    }
    char *start = decimal_u64(buffer + sizeof buffer, (uint64_t)0 - (uint64_t)value);
    *--start = '-';
    pdt_atom(w, start);
}

void pdt_bool(pdt_writer *w, bool value) { pdt_atom(w, value ? "1" : "0"); }

void pdt_f32(pdt_writer *w, float value) {
    char buffer[10];
    buffer[0] = '#';
    hex_fixed(buffer + 1, pd_f32_bits(value), 8);
    buffer[9] = '\0';
    pdt_atom(w, buffer);
}

void pdt_f64(pdt_writer *w, double value) {
    char buffer[19];
    buffer[0] = buffer[1] = '#';
    hex_fixed(buffer + 2, pd_f64_bits(value), 16);
    buffer[18] = '\0';
    pdt_atom(w, buffer);
}

void pdt_color(pdt_writer *w, pam_desktop_color color) {
    char buffer[10];
    buffer[0] = '%';
    hex_fixed(buffer + 1, ((uint64_t)color.r << 24) | ((uint64_t)color.g << 16) | ((uint64_t)color.b << 8) | color.a, 8);
    buffer[9] = '\0';
    pdt_atom(w, buffer);
}

/* ---- reader ---------------------------------------------------------------------- */

static void push_token(pdt_reader *r, uint8_t kind, char bracket, char *text, size_t len) {
    pdt_token token = {kind, bracket, text, len};
    PD_VEC_PUSH(r->tokens, r->count, r->cap, token);
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool pdt_reader_init(pdt_reader *r, const char *text, size_t len) {
    memset(r, 0, sizeof *r);
    size_t i = 0;
    while (i < len) {
        char c = text[i];
        if (c == ' ') {
            i++;
        } else if (c == '{' || c == '[') {
            push_token(r, 0, c, NULL, 0);
            i++;
        } else if (c == '}' || c == ']') {
            push_token(r, 1, c, NULL, 0);
            i++;
        } else if (c == '"') {
            i++;
            pd_string value = {0};
            pd_string_push(&value, "", 0);
            for (;;) {
                if (i >= len) {
                    snprintf(r->error, sizeof r->error, "unterminated string");
                    pd_string_free(&value);
                    return false;
                }
                char byte = text[i++];
                if (byte == '"') {
                    break;
                }
                if (byte != '\\') {
                    pd_string_push(&value, &byte, 1);
                    continue;
                }
                if (i >= len) {
                    snprintf(r->error, sizeof r->error, "bad escape");
                    pd_string_free(&value);
                    return false;
                }
                char escape = text[i++];
                char out;
                switch (escape) {
                case '"':
                    out = '"';
                    break;
                case '\\':
                    out = '\\';
                    break;
                case 'n':
                    out = '\n';
                    break;
                case 't':
                    out = '\t';
                    break;
                case 'r':
                    out = '\r';
                    break;
                case 'x': {
                    int high = i + 2 <= len ? hex_value(text[i]) : -1;
                    int low = i + 2 <= len ? hex_value(text[i + 1]) : -1;
                    if (high < 0 || low < 0) {
                        snprintf(r->error, sizeof r->error, "bad \\x escape");
                        pd_string_free(&value);
                        return false;
                    }
                    out = (char)(high * 16 + low);
                    i += 2;
                    break;
                }
                default:
                    snprintf(r->error, sizeof r->error, "bad escape \\%c", escape);
                    pd_string_free(&value);
                    return false;
                }
                pd_string_push(&value, &out, 1);
            }
            size_t value_len = value.len;
            push_token(r, 3, 0, pd_string_finish(&value), value_len);
        } else {
            size_t start = i;
            while (i < len && text[i] != ' ' && text[i] != '{' && text[i] != '}' && text[i] != '[' &&
                   text[i] != ']') {
                i++;
            }
            push_token(r, 2, 0, pd_xstrndup(text + start, i - start), i - start);
        }
    }
    return true;
}

void pdt_reader_free(pdt_reader *r) {
    for (size_t i = 0; i < r->count; i++) {
        free(r->tokens[i].text);
    }
    free(r->tokens);
    memset(r, 0, sizeof *r);
}

static const char *token_name(const pdt_token *t) {
    switch (t->kind) {
    case 0:
        return t->bracket == '{' ? "Open('{')" : "Open('[')";
    case 1:
        return t->bracket == '}' ? "Close('}')" : "Close(']')";
    case 2:
        return "Atom";
    default:
        return "Str";
    }
}

static const pdt_token *next_token(pdt_reader *r) {
    if (r->at >= r->count) {
        snprintf(r->error, sizeof r->error, "unexpected end of line");
        return NULL;
    }
    return &r->tokens[r->at++];
}

bool pdt_r_at_end(const pdt_reader *r) { return r->at >= r->count; }

bool pdt_r_at_close(const pdt_reader *r) { return r->at < r->count && r->tokens[r->at].kind == 1; }

bool pdt_r_peek_none(const pdt_reader *r) {
    return r->at < r->count && r->tokens[r->at].kind == 2 && strcmp(r->tokens[r->at].text, "-") == 0;
}

const char *pdt_r_peek_atom(const pdt_reader *r) {
    return r->at < r->count && r->tokens[r->at].kind == 2 ? r->tokens[r->at].text : NULL;
}

bool pdt_r_atom(pdt_reader *r, pd_str *out) {
    const pdt_token *t = next_token(r);
    if (!t) {
        return false;
    }
    if (t->kind != 2) {
        snprintf(r->error, sizeof r->error, "expected an atom, found %s", token_name(t));
        return false;
    }
    *out = pd_str_make(t->text, t->len);
    return true;
}

bool pdt_r_string(pdt_reader *r, pd_str *out) {
    const pdt_token *t = next_token(r);
    if (!t) {
        return false;
    }
    if (t->kind != 3) {
        snprintf(r->error, sizeof r->error, "expected a string, found %s", token_name(t));
        return false;
    }
    *out = pd_str_make(t->text, t->len);
    return true;
}

bool pdt_r_open(pdt_reader *r, char bracket) {
    const pdt_token *t = next_token(r);
    if (!t) {
        return false;
    }
    if (t->kind != 0 || t->bracket != bracket) {
        snprintf(r->error, sizeof r->error, "expected %c, found %s", bracket, token_name(t));
        return false;
    }
    return true;
}

bool pdt_r_close(pdt_reader *r, char bracket) {
    const pdt_token *t = next_token(r);
    if (!t) {
        return false;
    }
    if (t->kind != 1 || t->bracket != bracket) {
        snprintf(r->error, sizeof r->error, "expected %c, found %s", bracket, token_name(t));
        return false;
    }
    return true;
}

bool pdt_r_hex(pdt_reader *r, uint8_t **out, size_t *len) {
    pd_str atom;
    *out = NULL;
    *len = 0;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (atom.len == 0 || atom.ptr[0] != 'x') {
        snprintf(r->error, sizeof r->error, "expected hex bytes");
        return false;
    }
    size_t digits = atom.len - 1;
    if (digits % 2 != 0) {
        snprintf(r->error, sizeof r->error, "odd hex length");
        return false;
    }
    uint8_t *bytes = digits ? pd_xmalloc(digits / 2) : NULL;
    for (size_t i = 0; i < digits / 2; i++) {
        int high = hex_value(atom.ptr[1 + 2 * i]);
        int low = hex_value(atom.ptr[2 + 2 * i]);
        if (high < 0 || low < 0) {
            free(bytes);
            snprintf(r->error, sizeof r->error, "invalid digit found in string");
            return false;
        }
        bytes[i] = (uint8_t)(high * 16 + low);
    }
    *out = bytes;
    *len = digits / 2;
    return true;
}

/* Rust `u64::from_str`: optional `+`, decimal digits, no overflow. */
static bool parse_unsigned(pd_str atom, uint64_t limit, uint64_t *out) {
    size_t i = 0;
    if (atom.len > 0 && atom.ptr[0] == '+') {
        i = 1;
    }
    if (i >= atom.len) {
        return false;
    }
    uint64_t value = 0;
    for (; i < atom.len; i++) {
        char c = atom.ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        uint64_t digit = (uint64_t)(c - '0');
        if (value > (limit - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    *out = value;
    return true;
}

bool pdt_r_u64(pdt_reader *r, uint64_t *out) {
    pd_str atom;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (!parse_unsigned(atom, UINT64_MAX, out)) {
        snprintf(r->error, sizeof r->error, "bad u64 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    return true;
}

bool pdt_r_u32(pdt_reader *r, uint32_t *out) {
    pd_str atom;
    uint64_t value;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (!parse_unsigned(atom, UINT32_MAX, &value)) {
        snprintf(r->error, sizeof r->error, "bad u32 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    *out = (uint32_t)value;
    return true;
}

bool pdt_r_u16(pdt_reader *r, uint16_t *out) {
    pd_str atom;
    uint64_t value;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (!parse_unsigned(atom, UINT16_MAX, &value)) {
        snprintf(r->error, sizeof r->error, "bad u16 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    *out = (uint16_t)value;
    return true;
}

bool pdt_r_u8(pdt_reader *r, uint8_t *out) {
    pd_str atom;
    uint64_t value;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (!parse_unsigned(atom, UINT8_MAX, &value)) {
        snprintf(r->error, sizeof r->error, "bad u8 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    *out = (uint8_t)value;
    return true;
}

bool pdt_r_i32(pdt_reader *r, int32_t *out) {
    pd_str atom;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    bool negative = atom.len > 0 && atom.ptr[0] == '-';
    pd_str digits = negative ? pd_str_make(atom.ptr + 1, atom.len - 1) : atom;
    if (negative && digits.len > 0 && digits.ptr[0] == '+') {
        digits.len = 0;
    }
    uint64_t value;
    if (!parse_unsigned(digits, negative ? (uint64_t)INT32_MAX + 1 : (uint64_t)INT32_MAX, &value)) {
        snprintf(r->error, sizeof r->error, "bad i32 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    *out = negative ? (int32_t)(-(int64_t)value) : (int32_t)value;
    return true;
}

bool pdt_r_bool(pdt_reader *r, bool *out) {
    pd_str atom;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (pd_str_eq_c(atom, "1")) {
        *out = true;
    } else if (pd_str_eq_c(atom, "0")) {
        *out = false;
    } else {
        snprintf(r->error, sizeof r->error, "bad bool %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    return true;
}

static bool parse_hex_digits(const char *digits, size_t count, uint64_t *out) {
    uint64_t value = 0;
    for (size_t i = 0; i < count; i++) {
        int v = hex_value(digits[i]);
        if (v < 0) {
            return false;
        }
        value = value * 16 + (uint64_t)v;
    }
    *out = value;
    return true;
}

bool pdt_r_f32(pdt_reader *r, float *out) {
    pd_str atom;
    uint64_t bits;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (atom.len != 9 || atom.ptr[0] != '#' || !parse_hex_digits(atom.ptr + 1, 8, &bits)) {
        snprintf(r->error, sizeof r->error, "bad f32 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    *out = pd_f32_from_bits((uint32_t)bits);
    return true;
}

bool pdt_r_f64(pdt_reader *r, double *out) {
    pd_str atom;
    uint64_t bits;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (atom.len != 18 || atom.ptr[0] != '#' || atom.ptr[1] != '#' || !parse_hex_digits(atom.ptr + 2, 16, &bits)) {
        snprintf(r->error, sizeof r->error, "bad f64 %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    *out = pd_f64_from_bits(bits);
    return true;
}

bool pdt_r_color(pdt_reader *r, pam_desktop_color *out) {
    pd_str atom;
    uint64_t value;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    if (atom.len != 9 || atom.ptr[0] != '%' || !parse_hex_digits(atom.ptr + 1, 8, &value)) {
        snprintf(r->error, sizeof r->error, "bad color %.*s", (int)atom.len, atom.ptr);
        return false;
    }
    out->r = (uint8_t)(value >> 24);
    out->g = (uint8_t)(value >> 16);
    out->b = (uint8_t)(value >> 8);
    out->a = (uint8_t)value;
    return true;
}

bool pdt_r_none(pdt_reader *r, bool *some) {
    if (pdt_r_peek_none(r)) {
        r->at++;
        *some = false;
    } else {
        *some = true;
    }
    return true;
}

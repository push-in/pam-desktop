#include "json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json_pow10.inc"

void pam_ryu_d2d(uint64_t bits, uint64_t *mantissa, int32_t *exponent);

/* ---- parser --------------------------------------------------------------- */

typedef struct parser {
    const uint8_t *s;
    size_t length;
    size_t index;
    int remaining_depth;
    pj_code code;
    size_t line, column;
    size_t error_index;
    pam_buf scratch;
    const pj_guide *guide; /* NULL: a plain Value parse */
} parser;

static void position_of(const uint8_t *s, size_t index, size_t *line, size_t *column) {
    size_t start_of_line = 0, lines = 1;
    for (size_t at = 0; at < index; at++) {
        if (s[at] == '\n') {
            start_of_line = at + 1;
            lines++;
        }
    }
    *line = lines;
    *column = index - start_of_line;
}

static bool fail_at(parser *p, pj_code code, size_t index) {
    if (p->code == PJ_OK) {
        p->code = code;
        p->error_index = index;
        position_of(p->s, index, &p->line, &p->column);
    }
    return false;
}

/* serde_json's `error`: the position of what was consumed. */
static bool fail(parser *p, pj_code code) { return fail_at(p, code, p->index); }

/* serde_json's `peek_error`: one past the peeked byte. */
static bool fail_peek(parser *p, pj_code code) {
    return fail_at(p, code, p->index + 1 < p->length ? p->index + 1 : p->length);
}

static int peek(parser *p) { return p->index < p->length ? p->s[p->index] : -1; }

static int whitespace(parser *p) {
    for (;;) {
        int c = peek(p);
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
            p->index++;
            continue;
        }
        return c;
    }
}

static pj_value *new_value(pj_kind kind, size_t start) {
    pj_value *value = pam_xcalloc(1, sizeof *value);
    value->kind = kind;
    value->complete = true;
    value->start = start;
    return value;
}

static bool parse_ident(parser *p, const char *rest) {
    for (; *rest; rest++) {
        if (p->index >= p->length) return fail(p, PJ_EOF_VALUE);
        uint8_t next = p->s[p->index++];
        if (next != (uint8_t)*rest) return fail(p, PJ_EXPECTED_IDENT);
    }
    return true;
}

/* ---- numbers (serde_json without float_roundtrip) ------------------------ */

typedef struct number {
    pj_kind kind;
    uint64_t u;
    int64_t i;
    double f;
} number;

static bool f64_from_parts(parser *p, bool positive, uint64_t significand, int32_t exponent, double *out) {
    double f = (double)significand;
    for (;;) {
        bool in_table = exponent != INT32_MIN && (exponent < 0 ? -exponent : exponent) < 309;
        if (in_table) {
            double power = POW10[exponent < 0 ? -exponent : exponent];
            if (exponent >= 0) {
                f *= power;
                if (isinf(f)) return fail(p, PJ_NUMBER_OUT_OF_RANGE);
            } else {
                f /= power;
            }
            break;
        }
        if (f == 0.0) break;
        if (exponent >= 0) return fail(p, PJ_NUMBER_OUT_OF_RANGE);
        f /= 1e308;
        exponent += 308;
    }
    *out = positive ? f : -f;
    return true;
}

static bool overflows_u64(uint64_t a, uint64_t digit) {
    return a >= UINT64_MAX / 10 && (a > UINT64_MAX / 10 || digit > UINT64_MAX % 10);
}

static bool overflows_i32(int32_t a, int32_t digit) {
    return a >= INT32_MAX / 10 && (a > INT32_MAX / 10 || digit > INT32_MAX % 10);
}

static bool parse_exponent(parser *p, bool positive, uint64_t significand, int32_t starting, double *out) {
    p->index++; /* e or E */
    bool positive_exp = true;
    int c = peek(p);
    if (c == '+') {
        p->index++;
    } else if (c == '-') {
        p->index++;
        positive_exp = false;
    }
    if (p->index >= p->length) return fail(p, PJ_EOF_VALUE);
    uint8_t next = p->s[p->index++];
    if (next < '0' || next > '9') return fail(p, PJ_INVALID_NUMBER);
    int32_t exp = next - '0';
    for (;;) {
        c = peek(p);
        if (c < '0' || c > '9') break;
        p->index++;
        int32_t digit = c - '0';
        if (overflows_i32(exp, digit)) {
            if (significand != 0 && positive_exp) return fail(p, PJ_NUMBER_OUT_OF_RANGE);
            while ((c = peek(p)) >= '0' && c <= '9') p->index++;
            *out = positive ? 0.0 : -0.0;
            return true;
        }
        exp = exp * 10 + digit;
    }
    int64_t final = positive_exp ? (int64_t)starting + exp : (int64_t)starting - exp;
    if (final > INT32_MAX) final = INT32_MAX;
    if (final < INT32_MIN) final = INT32_MIN;
    return f64_from_parts(p, positive, significand, (int32_t)final, out);
}

static bool parse_decimal(parser *p, bool positive, uint64_t significand, int32_t before, double *out) {
    p->index++; /* . */
    int32_t after = 0;
    for (;;) {
        int c = peek(p);
        if (c < '0' || c > '9') break;
        uint64_t digit = (uint64_t)(c - '0');
        if (overflows_u64(significand, digit)) {
            /* serde_json ignores the digits that no longer fit. */
            while ((c = peek(p)) >= '0' && c <= '9') p->index++;
            c = peek(p);
            if (c == 'e' || c == 'E') return parse_exponent(p, positive, significand, before + after, out);
            return f64_from_parts(p, positive, significand, before + after, out);
        }
        p->index++;
        significand = significand * 10 + digit;
        after--;
    }
    if (after == 0) {
        if (p->index < p->length) return fail_peek(p, PJ_INVALID_NUMBER);
        return fail_peek(p, PJ_EOF_VALUE);
    }
    int c = peek(p);
    if (c == 'e' || c == 'E') return parse_exponent(p, positive, significand, before + after, out);
    return f64_from_parts(p, positive, significand, before + after, out);
}

static bool parse_long_integer(parser *p, bool positive, uint64_t significand, double *out) {
    int32_t exponent = 0;
    for (;;) {
        int c = peek(p);
        if (c >= '0' && c <= '9') {
            p->index++;
            exponent++;
        } else if (c == '.') {
            return parse_decimal(p, positive, significand, exponent, out);
        } else if (c == 'e' || c == 'E') {
            return parse_exponent(p, positive, significand, exponent, out);
        } else {
            return f64_from_parts(p, positive, significand, exponent, out);
        }
    }
}

static bool parse_number_rest(parser *p, bool positive, uint64_t significand, number *out) {
    int c = peek(p);
    if (c == '.') {
        out->kind = PJ_FLOAT;
        return parse_decimal(p, positive, significand, 0, &out->f);
    }
    if (c == 'e' || c == 'E') {
        out->kind = PJ_FLOAT;
        return parse_exponent(p, positive, significand, 0, &out->f);
    }
    if (positive) {
        out->kind = PJ_UINT;
        out->u = significand;
        return true;
    }
    int64_t negated = (int64_t)(0 - significand);
    if (negated >= 0) {
        out->kind = PJ_FLOAT;
        out->f = -(double)significand;
    } else {
        out->kind = PJ_INT;
        out->i = negated;
    }
    return true;
}

static bool parse_integer(parser *p, bool positive, number *out) {
    if (p->index >= p->length) return fail(p, PJ_EOF_VALUE);
    uint8_t next = p->s[p->index++];
    if (next == '0') {
        int c = peek(p);
        if (c >= '0' && c <= '9') return fail_peek(p, PJ_INVALID_NUMBER);
        return parse_number_rest(p, positive, 0, out);
    }
    if (next < '1' || next > '9') return fail(p, PJ_INVALID_NUMBER);
    uint64_t significand = next - '0';
    for (;;) {
        int c = peek(p);
        if (c < '0' || c > '9') return parse_number_rest(p, positive, significand, out);
        uint64_t digit = (uint64_t)(c - '0');
        if (overflows_u64(significand, digit)) {
            out->kind = PJ_FLOAT;
            return parse_long_integer(p, positive, significand, &out->f);
        }
        p->index++;
        significand = significand * 10 + digit;
    }
}

/* ---- strings --------------------------------------------------------------- */

static void push_codepoint(pam_buf *buffer, uint32_t c) {
    if (c < 0x80) {
        pam_buf_push(buffer, (uint8_t)c);
    } else if (c < 0x800) {
        pam_buf_push(buffer, (uint8_t)(0xc0 | c >> 6));
        pam_buf_push(buffer, (uint8_t)(0x80 | (c & 0x3f)));
    } else if (c < 0x10000) {
        pam_buf_push(buffer, (uint8_t)(0xe0 | c >> 12));
        pam_buf_push(buffer, (uint8_t)(0x80 | (c >> 6 & 0x3f)));
        pam_buf_push(buffer, (uint8_t)(0x80 | (c & 0x3f)));
    } else {
        pam_buf_push(buffer, (uint8_t)(0xf0 | c >> 18));
        pam_buf_push(buffer, (uint8_t)(0x80 | (c >> 12 & 0x3f)));
        pam_buf_push(buffer, (uint8_t)(0x80 | (c >> 6 & 0x3f)));
        pam_buf_push(buffer, (uint8_t)(0x80 | (c & 0x3f)));
    }
}

static int hex_value(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_hex_escape(parser *p, uint32_t *out) {
    if (p->length - p->index < 4) {
        p->index = p->length;
        return fail(p, PJ_EOF_STRING);
    }
    uint32_t value = 0;
    bool valid = true;
    for (int at = 0; at < 4; at++) {
        int digit = hex_value(p->s[p->index + (size_t)at]);
        if (digit < 0) valid = false;
        value = value << 4 | (uint32_t)(digit < 0 ? 0 : digit);
    }
    p->index += 4;
    if (!valid) return fail(p, PJ_INVALID_ESCAPE);
    *out = value;
    return true;
}

static bool parse_unicode_escape(parser *p) {
    uint32_t n;
    if (!decode_hex_escape(p, &n)) return false;
    if (n >= 0xdc00 && n <= 0xdfff) return fail(p, PJ_LONE_SURROGATE);
    if (n < 0xd800 || n > 0xdbff) {
        push_codepoint(&p->scratch, n);
        return true;
    }
    if (p->index >= p->length) return fail(p, PJ_EOF_STRING);
    if (p->s[p->index] != '\\') {
        p->index++;
        return fail(p, PJ_UNEXPECTED_END_OF_HEX_ESCAPE);
    }
    p->index++;
    if (p->index >= p->length) return fail(p, PJ_EOF_STRING);
    if (p->s[p->index] != 'u') {
        p->index++;
        return fail(p, PJ_UNEXPECTED_END_OF_HEX_ESCAPE);
    }
    p->index++;
    uint32_t n2;
    if (!decode_hex_escape(p, &n2)) return false;
    if (n2 < 0xdc00 || n2 > 0xdfff) return fail(p, PJ_LONE_SURROGATE);
    push_codepoint(&p->scratch, (((n - 0xd800) << 10) | (n2 - 0xdc00)) + 0x10000);
    return true;
}

static bool parse_escape(parser *p) {
    if (p->index >= p->length) return fail(p, PJ_EOF_STRING);
    uint8_t c = p->s[p->index++];
    switch (c) {
    case '"': pam_buf_push(&p->scratch, '"'); return true;
    case '\\': pam_buf_push(&p->scratch, '\\'); return true;
    case '/': pam_buf_push(&p->scratch, '/'); return true;
    case 'b': pam_buf_push(&p->scratch, 8); return true;
    case 'f': pam_buf_push(&p->scratch, 12); return true;
    case 'n': pam_buf_push(&p->scratch, '\n'); return true;
    case 'r': pam_buf_push(&p->scratch, '\r'); return true;
    case 't': pam_buf_push(&p->scratch, '\t'); return true;
    case 'u': return parse_unicode_escape(p);
    default: return fail(p, PJ_INVALID_ESCAPE);
    }
}

/* Length of the longest valid UTF-8 prefix (`Utf8Error::valid_up_to`). */
static size_t valid_up_to(const uint8_t *text, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        size_t step = 0;
        uint8_t first = text[offset];
        if (first < 0x80) {
            step = 1;
        } else {
            size_t count = (first & 0xe0) == 0xc0 ? 2 : (first & 0xf0) == 0xe0 ? 3 : (first & 0xf8) == 0xf0 ? 4 : 0;
            if (count && offset + count <= length && pam_utf8_valid(text + offset, count)) step = count;
        }
        if (!step) return offset;
        offset += step;
    }
    return length;
}

/* After the opening quote; the decoded text is left in p->scratch. */
static bool parse_string(parser *p) {
    p->scratch.length = 0;
    size_t start = p->index;
    for (;;) {
        while (p->index < p->length) {
            uint8_t c = p->s[p->index];
            if (c == '"' || c == '\\' || c < 0x20) break;
            p->index++;
        }
        if (p->index == p->length) return fail(p, PJ_EOF_STRING);
        uint8_t c = p->s[p->index];
        if (c == '"') {
            pam_buf_append(&p->scratch, p->s + start, p->index - start);
            p->index++;
            size_t valid = valid_up_to(p->scratch.data, p->scratch.length);
            if (valid != p->scratch.length) {
                size_t line, column;
                position_of(p->s, p->index, &line, &column);
                size_t back = p->scratch.length - valid;
                if (p->code == PJ_OK) {
                    p->code = PJ_INVALID_UNICODE;
                    p->error_index = p->index;
                    p->line = line;
                    p->column = column > back ? column - back : 0;
                }
                return false;
            }
            return true;
        }
        if (c == '\\') {
            pam_buf_append(&p->scratch, p->s + start, p->index - start);
            p->index++;
            if (!parse_escape(p)) return false;
            start = p->index;
            continue;
        }
        p->index++;
        return fail(p, PJ_CONTROL_CHARACTER);
    }
}

/* ---- values ---------------------------------------------------------------- */

static bool parse_value(parser *p, pj_value **out, const void *at);

/* ---- serde_json's ignore_value, ignore_str and ignore_integer ---------------- */

static bool ignore_str(parser *p) {
    for (;;) {
        while (p->index < p->length) {
            uint8_t c = p->s[p->index];
            if (c == '"' || c == '\\' || c < 0x20) break;
            p->index++;
        }
        if (p->index == p->length) return fail(p, PJ_EOF_STRING);
        uint8_t c = p->s[p->index];
        if (c == '"') {
            p->index++;
            return true;
        }
        if (c == '\\') {
            p->index++;
            if (p->index >= p->length) return fail(p, PJ_EOF_STRING);
            uint8_t escape = p->s[p->index++];
            if (escape == 'u') {
                uint32_t ignored;
                if (!decode_hex_escape(p, &ignored)) return false;
            } else if (!strchr("\"\\/bfnrt", escape) || escape == 0) {
                return fail(p, PJ_INVALID_ESCAPE);
            }
            continue;
        }
        return fail(p, PJ_CONTROL_CHARACTER);
    }
}

static int next_or_null(parser *p) { return p->index < p->length ? p->s[p->index++] : 0; }
static int peek_or_null(parser *p) { return p->index < p->length ? p->s[p->index] : 0; }

static bool ignore_exponent(parser *p) {
    p->index++;
    int c = peek_or_null(p);
    if (c == '+' || c == '-') p->index++;
    c = next_or_null(p);
    if (c < '0' || c > '9') return fail(p, PJ_INVALID_NUMBER);
    while ((c = peek_or_null(p)) >= '0' && c <= '9') p->index++;
    return true;
}

static bool ignore_decimal(parser *p) {
    p->index++;
    bool digit = false;
    int c;
    while ((c = peek_or_null(p)) >= '0' && c <= '9') p->index++, digit = true;
    if (!digit) return fail_peek(p, PJ_INVALID_NUMBER);
    c = peek_or_null(p);
    return c == 'e' || c == 'E' ? ignore_exponent(p) : true;
}

static bool ignore_integer(parser *p) {
    int c = next_or_null(p);
    if (c == '0') {
        c = peek_or_null(p);
        if (c >= '0' && c <= '9') return fail_peek(p, PJ_INVALID_NUMBER);
    } else if (c >= '1' && c <= '9') {
        while ((c = peek_or_null(p)) >= '0' && c <= '9') p->index++;
    } else {
        return fail(p, PJ_INVALID_NUMBER);
    }
    c = peek_or_null(p);
    if (c == '.') return ignore_decimal(p);
    if (c == 'e' || c == 'E') return ignore_exponent(p);
    return true;
}

/* Iterative, like serde_json: any depth. */
static bool ignore_value(parser *p) {
    pam_buf frames = {0};
    int enclosing = 0;
    bool ok = false;
    for (;;) {
        int c = whitespace(p);
        if (c < 0) {
            fail_peek(p, PJ_EOF_VALUE);
            break;
        }
        int frame = 0;
        bool step = true;
        switch (c) {
        case 'n': p->index++; step = parse_ident(p, "ull"); break;
        case 't': p->index++; step = parse_ident(p, "rue"); break;
        case 'f': p->index++; step = parse_ident(p, "alse"); break;
        case '-': p->index++; step = ignore_integer(p); break;
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9': step = ignore_integer(p); break;
        case '"': p->index++; step = ignore_str(p); break;
        case '[':
        case '{':
            if (enclosing) pam_buf_push(&frames, (uint8_t)enclosing), enclosing = 0;
            p->index++;
            frame = c;
            break;
        default: step = fail_peek(p, PJ_EXPECTED_VALUE);
        }
        if (!step) break;
        bool accept_comma;
        if (frame) {
            accept_comma = false;
        } else if (enclosing) {
            frame = enclosing, enclosing = 0, accept_comma = true;
        } else if (frames.length) {
            frame = frames.data[--frames.length], accept_comma = true;
        } else {
            ok = true;
            break;
        }
        bool finished = false, failed = false;
        for (;;) {
            int d = whitespace(p);
            if (d == ',' && accept_comma) {
                p->index++;
                break;
            }
            if (!((d == ']' && frame == '[') || (d == '}' && frame == '{'))) {
                if (d < 0) {
                    failed = !fail_peek(p, frame == '[' ? PJ_EOF_LIST : PJ_EOF_OBJECT);
                } else if (accept_comma) {
                    failed = !fail_peek(p, frame == '[' ? PJ_EXPECTED_LIST_COMMA_OR_END : PJ_EXPECTED_OBJECT_COMMA_OR_END);
                } else {
                    break;
                }
                break;
            }
            p->index++;
            if (!frames.length) {
                finished = true;
                break;
            }
            frame = frames.data[--frames.length];
            accept_comma = true;
        }
        if (failed) break;
        if (finished) {
            ok = true;
            break;
        }
        if (frame == '{') {
            int d = whitespace(p);
            if (d != '"') {
                fail_peek(p, d < 0 ? PJ_EOF_OBJECT : PJ_KEY_MUST_BE_STRING);
                break;
            }
            p->index++;
            if (!ignore_str(p)) break;
            d = whitespace(p);
            if (d != ':') {
                fail_peek(p, d < 0 ? PJ_EOF_OBJECT : PJ_EXPECTED_COLON);
                break;
            }
            p->index++;
        }
        enclosing = frame;
    }
    pam_buf_free(&frames);
    return ok;
}

/* A value serde_json would skip: a placeholder of its kind and extent. */
static bool skip_value(parser *p, pj_value **out) {
    int c = whitespace(p);
    size_t start = p->index;
    bool ok = ignore_value(p);
    if (c < 0) return false;
    *out = new_value(c == '[' ? PJ_ARRAY : c == '{' ? PJ_OBJECT : PJ_NULL, start);
    (*out)->skipped = true;
    (*out)->complete = ok;
    (*out)->end = p->index;
    return ok;
}

static bool parse_array(parser *p, pj_value *array, const void *at) {
    bool first = true;
    for (;;) {
        int c = whitespace(p);
        if (c < 0) return fail_peek(p, PJ_EOF_LIST);
        if (c == ']') break;
        if (first) {
            first = false;
        } else if (c == ',') {
            p->index++;
            c = whitespace(p);
            if (c == ']') return fail_peek(p, PJ_TRAILING_COMMA);
            if (c < 0) return fail_peek(p, PJ_EOF_VALUE);
        } else {
            return fail_peek(p, PJ_EXPECTED_LIST_COMMA_OR_END);
        }
        pj_value *item = NULL;
        const void *inner = p->guide ? p->guide->element(p->guide, at, array->array.count) : NULL;
        bool ok = parse_value(p, &item, inner);
        if (item) pj_array_push(array, item);
        if (!ok) return false;
    }
    /* end_seq */
    int c = whitespace(p);
    if (c == ']') {
        p->index++;
        return true;
    }
    return fail_peek(p, PJ_EOF_LIST);
}

static bool parse_object(parser *p, pj_value *object, const void *at) {
    bool first = true;
    for (;;) {
        int c = whitespace(p);
        if (c < 0) return fail_peek(p, PJ_EOF_OBJECT);
        if (c == '}') break;
        if (first) {
            first = false;
            if (c != '"') return fail_peek(p, PJ_KEY_MUST_BE_STRING);
        } else if (c == ',') {
            p->index++;
            c = whitespace(p);
            if (c == '}') return fail_peek(p, PJ_TRAILING_COMMA);
            if (c < 0) return fail_peek(p, PJ_EOF_VALUE);
            if (c != '"') return fail_peek(p, PJ_KEY_MUST_BE_STRING);
        } else {
            return fail_peek(p, PJ_EXPECTED_OBJECT_COMMA_OR_END);
        }
        p->index++; /* opening quote */
        if (!parse_string(p)) return false;
        pj_object_push(object, "", NULL);
        pj_member *member = &object->object.members[object->object.count - 1];
        free(member->key);
        member->key = pam_strndup((const char *)p->scratch.data, p->scratch.length);
        member->key_length = p->scratch.length;
        member->key_end = p->index;
        /* parse_object_colon */
        c = whitespace(p);
        if (c == ':') {
            p->index++;
        } else if (c < 0) {
            return fail_peek(p, PJ_EOF_OBJECT);
        } else {
            return fail_peek(p, PJ_EXPECTED_COLON);
        }
        pj_value *value = NULL;
        const void *inner = p->guide ? p->guide->member(p->guide, at, member->key, member->key_length) : NULL;
        bool ok = parse_value(p, &value, inner);
        member->value = value;
        if (!ok) return false;
    }
    int c = whitespace(p);
    if (c == '}') {
        p->index++;
        return true;
    }
    return fail_peek(p, PJ_EOF_OBJECT);
}

static bool parse_value(parser *p, pj_value **out, const void *at) {
    if (p->guide && !at) return skip_value(p, out);
    int c = whitespace(p);
    if (c < 0) return fail_peek(p, PJ_EOF_VALUE);
    size_t start = p->index;
    switch (c) {
    case 'n':
        p->index++;
        if (!parse_ident(p, "ull")) return false;
        *out = new_value(PJ_NULL, start);
        break;
    case 't':
    case 'f': {
        p->index++;
        if (!parse_ident(p, c == 't' ? "rue" : "alse")) return false;
        *out = new_value(PJ_BOOL, start);
        (*out)->boolean = c == 't';
        break;
    }
    case '-':
    case '0': case '1': case '2': case '3': case '4':
    case '5': case '6': case '7': case '8': case '9': {
        bool positive = c != '-';
        if (!positive) p->index++;
        number n = {0};
        if (!parse_integer(p, positive, &n)) return false;
        *out = new_value(n.kind, start);
        if (n.kind == PJ_UINT) (*out)->u = n.u;
        else if (n.kind == PJ_INT) (*out)->i = n.i;
        else (*out)->f = n.f;
        break;
    }
    case '"':
        p->index++;
        if (!parse_string(p)) return false;
        *out = new_value(PJ_STRING, start);
        (*out)->string.text = pam_strndup((const char *)p->scratch.data, p->scratch.length);
        (*out)->string.length = p->scratch.length;
        break;
    case '[':
    case '{': {
        if (--p->remaining_depth == 0) return fail_peek(p, PJ_RECURSION_LIMIT);
        p->index++;
        pj_value *container = new_value(c == '[' ? PJ_ARRAY : PJ_OBJECT, start);
        *out = container;
        bool ok = c == '[' ? parse_array(p, container, at) : parse_object(p, container, at);
        p->remaining_depth++;
        if (!ok) {
            container->complete = false;
            container->end = p->index;
            return false;
        }
        break;
    }
    default:
        return fail_peek(p, PJ_EXPECTED_VALUE);
    }
    (*out)->end = p->index;
    return true;
}

void pj_parse(const uint8_t *text, size_t length, pj_document *document) {
    pj_parse_guided(text, length, document, NULL, NULL);
}

void pj_parse_guided(const uint8_t *text, size_t length, pj_document *document, const pj_guide *guide,
                     const void *root_at) {
    parser p = {.s = text, .length = length, .remaining_depth = 128, .guide = guide};
    memset(document, 0, sizeof *document);
    document->text = text;
    document->length = length;
    pj_value *root = NULL;
    if (parse_value(&p, &root, root_at)) {
        if (whitespace(&p) >= 0) fail_peek(&p, PJ_TRAILING_CHARACTERS);
    }
    pam_buf_free(&p.scratch);
    document->root = root;
    document->code = p.code;
    document->line = p.line;
    document->column = p.column;
    document->error_offset = p.code ? p.error_index : length;
}

void pj_document_free(pj_document *document) {
    pj_free(document->root);
    document->root = NULL;
}

const char *pj_code_text(pj_code code) {
    switch (code) {
    case PJ_OK: return "ok";
    case PJ_EOF_LIST: return "EOF while parsing a list";
    case PJ_EOF_OBJECT: return "EOF while parsing an object";
    case PJ_EOF_STRING: return "EOF while parsing a string";
    case PJ_EOF_VALUE: return "EOF while parsing a value";
    case PJ_EXPECTED_COLON: return "expected `:`";
    case PJ_EXPECTED_LIST_COMMA_OR_END: return "expected `,` or `]`";
    case PJ_EXPECTED_OBJECT_COMMA_OR_END: return "expected `,` or `}`";
    case PJ_EXPECTED_IDENT: return "expected ident";
    case PJ_EXPECTED_VALUE: return "expected value";
    case PJ_INVALID_ESCAPE: return "invalid escape";
    case PJ_INVALID_NUMBER: return "invalid number";
    case PJ_NUMBER_OUT_OF_RANGE: return "number out of range";
    case PJ_INVALID_UNICODE: return "invalid unicode code point";
    case PJ_CONTROL_CHARACTER: return "control character (\\u0000-\\u001F) found while parsing a string";
    case PJ_KEY_MUST_BE_STRING: return "key must be a string";
    case PJ_LONE_SURROGATE: return "lone leading surrogate in hex escape";
    case PJ_TRAILING_COMMA: return "trailing comma";
    case PJ_TRAILING_CHARACTERS: return "trailing characters";
    case PJ_UNEXPECTED_END_OF_HEX_ESCAPE: return "unexpected end of hex escape";
    case PJ_RECURSION_LIMIT: return "recursion limit exceeded";
    }
    return "error";
}

char *pj_error_message(const pj_document *document) {
    return pam_format("%s at line %zu column %zu", pj_code_text(document->code), document->line, document->column);
}

void pj_position(const pj_document *document, size_t offset, size_t *line, size_t *column) {
    position_of(document->text, offset, line, column);
}

/* ---- access and building ---------------------------------------------------- */

const pj_value *pj_get(const pj_value *object, const char *key) {
    if (!object || object->kind != PJ_OBJECT) return NULL;
    size_t length = strlen(key);
    for (size_t index = object->object.count; index-- > 0;) {
        const pj_member *member = &object->object.members[index];
        if (member->key_length == length && memcmp(member->key, key, length) == 0) return member->value;
    }
    return NULL;
}

const char *pj_string(const pj_value *value) {
    return value && value->kind == PJ_STRING ? value->string.text : NULL;
}

bool pj_as_u64(const pj_value *value, uint64_t *output) {
    if (!value) return false;
    if (value->kind == PJ_UINT) {
        *output = value->u;
        return true;
    }
    return false;
}

bool pj_as_i64(const pj_value *value, int64_t *output) {
    if (!value) return false;
    if (value->kind == PJ_UINT && value->u <= INT64_MAX) {
        *output = (int64_t)value->u;
        return true;
    }
    if (value->kind == PJ_INT) {
        *output = value->i;
        return true;
    }
    return false;
}

bool pj_as_f64(const pj_value *value, double *output) {
    if (!value) return false;
    switch (value->kind) {
    case PJ_UINT: *output = (double)value->u; return true;
    case PJ_INT: *output = (double)value->i; return true;
    case PJ_FLOAT: *output = value->f; return true;
    default: return false;
    }
}

pj_value *pj_new(pj_kind kind) { return new_value(kind, 0); }

pj_value *pj_new_string(const char *text, size_t length) {
    pj_value *value = new_value(PJ_STRING, 0);
    value->string.text = pam_strndup(text, length);
    value->string.length = length;
    return value;
}

pj_value *pj_new_u64(uint64_t integer) {
    pj_value *value = new_value(PJ_UINT, 0);
    value->u = integer;
    return value;
}

pj_value *pj_new_bool(bool flag) {
    pj_value *value = new_value(PJ_BOOL, 0);
    value->boolean = flag;
    return value;
}

void pj_array_push(pj_value *array, pj_value *item) {
    array->array.items = pam_xrealloc(array->array.items, (array->array.count + 1) * sizeof *array->array.items);
    array->array.items[array->array.count++] = item;
}

void pj_object_push(pj_value *object, const char *key, pj_value *value) {
    object->object.members =
        pam_xrealloc(object->object.members, (object->object.count + 1) * sizeof *object->object.members);
    pj_member *member = &object->object.members[object->object.count++];
    member->key = pam_strdup(key);
    member->key_length = strlen(key);
    member->key_end = 0;
    member->value = value;
}

void pj_free(pj_value *value) {
    if (!value) return;
    switch (value->kind) {
    case PJ_STRING: free(value->string.text); break;
    case PJ_ARRAY:
        for (size_t index = 0; index < value->array.count; index++) pj_free(value->array.items[index]);
        free(value->array.items);
        break;
    case PJ_OBJECT:
        for (size_t index = 0; index < value->object.count; index++) {
            free(value->object.members[index].key);
            pj_free(value->object.members[index].value);
        }
        free(value->object.members);
        break;
    default: break;
    }
    free(value);
}

/* ---- writing ----------------------------------------------------------------- */

void pj_write_string(pam_buf *output, const char *text, size_t length) {
    static const char digits[] = "0123456789abcdef";
    pam_buf_push(output, '"');
    size_t start = 0;
    for (size_t index = 0; index < length; index++) {
        uint8_t c = (uint8_t)text[index];
        const char *escape = NULL;
        char unicode[7];
        if (c == '"') escape = "\\\"";
        else if (c == '\\') escape = "\\\\";
        else if (c == '\b') escape = "\\b";
        else if (c == '\f') escape = "\\f";
        else if (c == '\n') escape = "\\n";
        else if (c == '\r') escape = "\\r";
        else if (c == '\t') escape = "\\t";
        else if (c < 0x20) {
            unicode[0] = '\\', unicode[1] = 'u', unicode[2] = '0', unicode[3] = '0';
            unicode[4] = digits[c >> 4], unicode[5] = digits[c & 15], unicode[6] = 0;
            escape = unicode;
        }
        if (escape) {
            pam_buf_append(output, text + start, index - start);
            pam_buf_append_str(output, escape);
            start = index + 1;
        }
    }
    pam_buf_append(output, text + start, length - start);
    pam_buf_push(output, '"');
}

void pj_shortest(double value, uint64_t *mantissa, int32_t *exponent) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    pam_ryu_d2d(bits, mantissa, exponent);
}

/* zmij's `format_finite` layout: fixed notation for decimal exponents
 * -5..=15 (integers keep ".0"), otherwise "d.ddde±N". */
void pj_write_f64(pam_buf *output, double value) {
    if (signbit(value)) pam_buf_push(output, '-');
    if (value == 0.0) {
        pam_buf_append_str(output, "0.0");
        return;
    }
    uint64_t mantissa;
    int32_t exponent;
    pj_shortest(fabs(value), &mantissa, &exponent);
    char digits[24];
    int length = snprintf(digits, sizeof digits, "%llu", (unsigned long long)mantissa);
    int dec_exp = exponent + length - 1; /* exponent of the leading digit */
    if (dec_exp >= -5 && dec_exp <= 15) {
        if (length - 1 <= dec_exp) {
            pam_buf_append(output, digits, (size_t)length);
            for (int zero = length; zero <= dec_exp; zero++) pam_buf_push(output, '0');
            pam_buf_append_str(output, ".0");
        } else if (dec_exp >= 0) {
            pam_buf_append(output, digits, (size_t)dec_exp + 1);
            pam_buf_push(output, '.');
            pam_buf_append(output, digits + dec_exp + 1, (size_t)(length - dec_exp - 1));
        } else {
            pam_buf_append_str(output, "0.");
            for (int zero = 0; zero < -dec_exp - 1; zero++) pam_buf_push(output, '0');
            pam_buf_append(output, digits, (size_t)length);
        }
        return;
    }
    pam_buf_push(output, (uint8_t)digits[0]);
    if (length > 1) {
        pam_buf_push(output, '.');
        pam_buf_append(output, digits + 1, (size_t)length - 1);
    }
    pam_buf_printf(output, "e%c%d", dec_exp >= 0 ? '+' : '-', dec_exp >= 0 ? dec_exp : -dec_exp);
}

void pj_write_u64(pam_buf *output, uint64_t value) { pam_buf_printf(output, "%llu", (unsigned long long)value); }

void pj_write_i64(pam_buf *output, int64_t value) { pam_buf_printf(output, "%lld", (long long)value); }

static int compare_keys(const pj_member *left, const pj_member *right) {
    size_t shorter = left->key_length < right->key_length ? left->key_length : right->key_length;
    int order = memcmp(left->key, right->key, shorter);
    if (order) return order;
    return left->key_length < right->key_length ? -1 : left->key_length > right->key_length;
}

/* The members in serde_json::Map order: sorted, the last of repeated keys. */
static size_t sorted_members(const pj_value *object, const pj_member ***out) {
    size_t count = object->object.count;
    const pj_member **members = pam_xmalloc((count ? count : 1) * sizeof *members);
    size_t kept = 0;
    for (size_t index = 0; index < count; index++) {
        const pj_member *member = &object->object.members[index];
        bool replaced = false;
        for (size_t at = 0; at < kept; at++) {
            if (compare_keys(members[at], member) == 0) {
                members[at] = member;
                replaced = true;
                break;
            }
        }
        if (!replaced) members[kept++] = member;
    }
    /* insertion sort: maps here are small */
    for (size_t index = 1; index < kept; index++) {
        const pj_member *current = members[index];
        size_t at = index;
        while (at > 0 && compare_keys(members[at - 1], current) > 0) {
            members[at] = members[at - 1];
            at--;
        }
        members[at] = current;
    }
    *out = members;
    return kept;
}

static void indent(pam_buf *output, int depth) {
    for (int level = 0; level < depth; level++) pam_buf_append_str(output, "  ");
}

static void write_value(pam_buf *output, const pj_value *value, bool sort_keys, int pretty, int depth) {
    switch (value->kind) {
    case PJ_NULL: pam_buf_append_str(output, "null"); break;
    case PJ_BOOL: pam_buf_append_str(output, value->boolean ? "true" : "false"); break;
    case PJ_UINT: pj_write_u64(output, value->u); break;
    case PJ_INT: pj_write_i64(output, value->i); break;
    case PJ_FLOAT:
        if (isfinite(value->f)) pj_write_f64(output, value->f);
        else pam_buf_append_str(output, "null");
        break;
    case PJ_STRING: pj_write_string(output, value->string.text, value->string.length); break;
    case PJ_ARRAY:
        pam_buf_push(output, '[');
        for (size_t index = 0; index < value->array.count; index++) {
            if (index) pam_buf_push(output, ',');
            if (pretty) {
                pam_buf_push(output, '\n');
                indent(output, depth + 1);
            }
            write_value(output, value->array.items[index], sort_keys, pretty, depth + 1);
        }
        if (pretty && value->array.count) {
            pam_buf_push(output, '\n');
            indent(output, depth);
        }
        pam_buf_push(output, ']');
        break;
    case PJ_OBJECT: {
        const pj_member **members = NULL;
        size_t count;
        if (sort_keys) {
            count = sorted_members(value, &members);
        } else {
            count = value->object.count;
            members = pam_xmalloc((count ? count : 1) * sizeof *members);
            for (size_t index = 0; index < count; index++) members[index] = &value->object.members[index];
        }
        pam_buf_push(output, '{');
        for (size_t index = 0; index < count; index++) {
            if (index) pam_buf_push(output, ',');
            if (pretty) {
                pam_buf_push(output, '\n');
                indent(output, depth + 1);
            }
            pj_write_string(output, members[index]->key, members[index]->key_length);
            pam_buf_append_str(output, pretty ? ": " : ":");
            write_value(output, members[index]->value, sort_keys, pretty, depth + 1);
        }
        if (pretty && count) {
            pam_buf_push(output, '\n');
            indent(output, depth);
        }
        pam_buf_push(output, '}');
        free(members);
        break;
    }
    }
}

void pj_write(pam_buf *output, const pj_value *value, bool sort_keys) { write_value(output, value, sort_keys, 0, 0); }

void pj_write_pretty(pam_buf *output, const pj_value *value, bool sort_keys) {
    write_value(output, value, sort_keys, 1, 0);
}

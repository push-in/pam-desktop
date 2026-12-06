/* JSON with serde_json's semantics (de.rs, read.rs of serde_json 1.0.154,
 * default features). */
#include "pd_json.h"

#include <stdlib.h>

static const double POW10[309] = {
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9,
    1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19,
    1e20, 1e21, 1e22, 1e23, 1e24, 1e25, 1e26, 1e27, 1e28, 1e29,
    1e30, 1e31, 1e32, 1e33, 1e34, 1e35, 1e36, 1e37, 1e38, 1e39,
    1e40, 1e41, 1e42, 1e43, 1e44, 1e45, 1e46, 1e47, 1e48, 1e49,
    1e50, 1e51, 1e52, 1e53, 1e54, 1e55, 1e56, 1e57, 1e58, 1e59,
    1e60, 1e61, 1e62, 1e63, 1e64, 1e65, 1e66, 1e67, 1e68, 1e69,
    1e70, 1e71, 1e72, 1e73, 1e74, 1e75, 1e76, 1e77, 1e78, 1e79,
    1e80, 1e81, 1e82, 1e83, 1e84, 1e85, 1e86, 1e87, 1e88, 1e89,
    1e90, 1e91, 1e92, 1e93, 1e94, 1e95, 1e96, 1e97, 1e98, 1e99,
    1e100, 1e101, 1e102, 1e103, 1e104, 1e105, 1e106, 1e107, 1e108, 1e109,
    1e110, 1e111, 1e112, 1e113, 1e114, 1e115, 1e116, 1e117, 1e118, 1e119,
    1e120, 1e121, 1e122, 1e123, 1e124, 1e125, 1e126, 1e127, 1e128, 1e129,
    1e130, 1e131, 1e132, 1e133, 1e134, 1e135, 1e136, 1e137, 1e138, 1e139,
    1e140, 1e141, 1e142, 1e143, 1e144, 1e145, 1e146, 1e147, 1e148, 1e149,
    1e150, 1e151, 1e152, 1e153, 1e154, 1e155, 1e156, 1e157, 1e158, 1e159,
    1e160, 1e161, 1e162, 1e163, 1e164, 1e165, 1e166, 1e167, 1e168, 1e169,
    1e170, 1e171, 1e172, 1e173, 1e174, 1e175, 1e176, 1e177, 1e178, 1e179,
    1e180, 1e181, 1e182, 1e183, 1e184, 1e185, 1e186, 1e187, 1e188, 1e189,
    1e190, 1e191, 1e192, 1e193, 1e194, 1e195, 1e196, 1e197, 1e198, 1e199,
    1e200, 1e201, 1e202, 1e203, 1e204, 1e205, 1e206, 1e207, 1e208, 1e209,
    1e210, 1e211, 1e212, 1e213, 1e214, 1e215, 1e216, 1e217, 1e218, 1e219,
    1e220, 1e221, 1e222, 1e223, 1e224, 1e225, 1e226, 1e227, 1e228, 1e229,
    1e230, 1e231, 1e232, 1e233, 1e234, 1e235, 1e236, 1e237, 1e238, 1e239,
    1e240, 1e241, 1e242, 1e243, 1e244, 1e245, 1e246, 1e247, 1e248, 1e249,
    1e250, 1e251, 1e252, 1e253, 1e254, 1e255, 1e256, 1e257, 1e258, 1e259,
    1e260, 1e261, 1e262, 1e263, 1e264, 1e265, 1e266, 1e267, 1e268, 1e269,
    1e270, 1e271, 1e272, 1e273, 1e274, 1e275, 1e276, 1e277, 1e278, 1e279,
    1e280, 1e281, 1e282, 1e283, 1e284, 1e285, 1e286, 1e287, 1e288, 1e289,
    1e290, 1e291, 1e292, 1e293, 1e294, 1e295, 1e296, 1e297, 1e298, 1e299,
    1e300, 1e301, 1e302, 1e303, 1e304, 1e305, 1e306, 1e307, 1e308,
};

typedef struct parser {
    const unsigned char *s;
    size_t len;
    size_t pos;
    int remaining_depth;
} parser;

static int peek(parser *p) { return p->pos < p->len ? p->s[p->pos] : -1; }
static int peek_or_null(parser *p) { return p->pos < p->len ? p->s[p->pos] : 0; }

static int parse_whitespace(parser *p) {
    while (p->pos < p->len) {
        unsigned char c = p->s[p->pos];
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
            p->pos++;
        } else {
            return c;
        }
    }
    return -1;
}

/* overflow!(a * 10 + b, c) */
static bool overflow_u64(uint64_t a, uint64_t b) {
    const uint64_t c = UINT64_MAX;
    return a >= c / 10 && (a > c / 10 || b > c % 10);
}
static bool overflow_i32(int32_t a, int32_t b) {
    const int32_t c = INT32_MAX;
    return a >= c / 10 && (a > c / 10 || b > c % 10);
}

static bool f64_from_parts(bool positive, uint64_t significand, int32_t exponent, double *out) {
    double f = (double)significand;
    for (;;) {
        uint32_t index = exponent < 0 ? (uint32_t)0 - (uint32_t)exponent : (uint32_t)exponent;
        if (index < 309) {
            double pow = POW10[index];
            if (exponent >= 0) {
                f *= pow;
                if (isinf(f)) {
                    return false;
                }
            } else {
                f /= pow;
            }
            break;
        }
        if (f == 0.0) {
            break;
        }
        if (exponent >= 0) {
            return false;
        }
        f /= 1e308;
        exponent += 308;
    }
    *out = positive ? f : -f;
    return true;
}

static bool parse_exponent(parser *p, bool positive, uint64_t significand, int32_t starting_exp, double *out) {
    p->pos++; /* e / E */
    bool positive_exp = true;
    int c = peek_or_null(p);
    if (c == '+') {
        p->pos++;
    } else if (c == '-') {
        p->pos++;
        positive_exp = false;
    }
    if (p->pos >= p->len) {
        return false;
    }
    c = p->s[p->pos++];
    if (c < '0' || c > '9') {
        return false;
    }
    int32_t exp = c - '0';
    for (;;) {
        c = peek_or_null(p);
        if (c < '0' || c > '9') {
            break;
        }
        p->pos++;
        int32_t digit = c - '0';
        if (overflow_i32(exp, digit)) {
            /* parse_exponent_overflow */
            bool zero_significand = significand == 0;
            if (!zero_significand && positive_exp) {
                return false;
            }
            while ((c = peek_or_null(p)) >= '0' && c <= '9') {
                p->pos++;
            }
            *out = positive ? 0.0 : -0.0;
            return true;
        }
        exp = exp * 10 + digit;
    }
    int32_t final_exp;
    if (positive_exp) {
        final_exp = (starting_exp > 0 && exp > INT32_MAX - starting_exp) ? INT32_MAX : starting_exp + exp;
    } else {
        final_exp = (starting_exp < 0 && -exp < INT32_MIN - starting_exp) ? INT32_MIN : starting_exp - exp;
    }
    return f64_from_parts(positive, significand, final_exp, out);
}

static bool parse_decimal(parser *p, bool positive, uint64_t significand, int32_t exponent_before, double *out) {
    p->pos++; /* '.' */
    int32_t exponent_after = 0;
    int c;
    while ((c = peek_or_null(p)) >= '0' && c <= '9') {
        uint64_t digit = (uint64_t)(c - '0');
        if (overflow_u64(significand, digit)) {
            /* parse_decimal_overflow: ignore every further digit. */
            int32_t exponent = exponent_before + exponent_after;
            while ((c = peek_or_null(p)) >= '0' && c <= '9') {
                p->pos++;
            }
            c = peek_or_null(p);
            if (c == 'e' || c == 'E') {
                return parse_exponent(p, positive, significand, exponent, out);
            }
            return f64_from_parts(positive, significand, exponent, out);
        }
        p->pos++;
        significand = significand * 10 + digit;
        exponent_after -= 1;
    }
    if (exponent_after == 0) {
        return false;
    }
    int32_t exponent = exponent_before + exponent_after;
    c = peek_or_null(p);
    if (c == 'e' || c == 'E') {
        return parse_exponent(p, positive, significand, exponent, out);
    }
    return f64_from_parts(positive, significand, exponent, out);
}

static bool parse_long_integer(parser *p, bool positive, uint64_t significand, double *out) {
    int32_t exponent = 0;
    for (;;) {
        int c = peek_or_null(p);
        if (c >= '0' && c <= '9') {
            p->pos++;
            exponent += 1;
        } else if (c == '.') {
            return parse_decimal(p, positive, significand, exponent, out);
        } else if (c == 'e' || c == 'E') {
            return parse_exponent(p, positive, significand, exponent, out);
        } else {
            return f64_from_parts(positive, significand, exponent, out);
        }
    }
}

static bool parse_number_tail(parser *p, bool positive, uint64_t significand, pd_json *out) {
    int c = peek_or_null(p);
    if (c == '.' || c == 'e' || c == 'E') {
        double value;
        bool ok = c == '.' ? parse_decimal(p, positive, significand, 0, &value)
                           : parse_exponent(p, positive, significand, 0, &value);
        if (!ok) {
            return false;
        }
        out->kind = PD_JSON_FLOAT;
        out->u.number = value;
        return true;
    }
    if (positive) {
        out->kind = PD_JSON_POSINT;
        out->u.posint = significand;
    } else {
        int64_t neg = (int64_t)(0 - significand);
        if (neg >= 0) {
            out->kind = PD_JSON_FLOAT;
            out->u.number = -(double)significand;
        } else {
            out->kind = PD_JSON_NEGINT;
            out->u.negint = neg;
        }
    }
    return true;
}

static bool parse_integer(parser *p, bool positive, pd_json *out) {
    if (p->pos >= p->len) {
        return false;
    }
    int c = p->s[p->pos++];
    if (c == '0') {
        int next = peek_or_null(p);
        if (next >= '0' && next <= '9') {
            return false;
        }
        return parse_number_tail(p, positive, 0, out);
    }
    if (c >= '1' && c <= '9') {
        uint64_t significand = (uint64_t)(c - '0');
        for (;;) {
            int d = peek_or_null(p);
            if (d >= '0' && d <= '9') {
                uint64_t digit = (uint64_t)(d - '0');
                if (overflow_u64(significand, digit)) {
                    double value;
                    if (!parse_long_integer(p, positive, significand, &value)) {
                        return false;
                    }
                    out->kind = PD_JSON_FLOAT;
                    out->u.number = value;
                    return true;
                }
                p->pos++;
                significand = significand * 10 + digit;
            } else {
                return parse_number_tail(p, positive, significand, out);
            }
        }
    }
    return false;
}

static int hex_value(int c) {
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

static bool decode_hex_escape(parser *p, uint32_t *out) {
    if (p->len - p->pos < 4) {
        return false;
    }
    uint32_t n = 0;
    for (int i = 0; i < 4; i++) {
        int v = hex_value(p->s[p->pos + (size_t)i]);
        if (v < 0) {
            return false;
        }
        n = (n << 4) | (uint32_t)v;
    }
    p->pos += 4;
    *out = n;
    return true;
}

static bool parse_string(parser *p, pd_string *out) {
    /* The opening quote was consumed. */
    for (;;) {
        if (p->pos >= p->len) {
            return false;
        }
        unsigned char c = p->s[p->pos];
        if (c == '"') {
            p->pos++;
            return true;
        }
        if (c < 0x20) {
            return false;
        }
        if (c != '\\') {
            size_t start = p->pos;
            while (p->pos < p->len && p->s[p->pos] != '"' && p->s[p->pos] != '\\' && p->s[p->pos] >= 0x20) {
                p->pos++;
            }
            pd_string_push(out, (const char *)p->s + start, p->pos - start);
            continue;
        }
        p->pos++;
        if (p->pos >= p->len) {
            return false;
        }
        unsigned char e = p->s[p->pos++];
        switch (e) {
        case '"': pd_string_push(out, "\"", 1); break;
        case '\\': pd_string_push(out, "\\", 1); break;
        case '/': pd_string_push(out, "/", 1); break;
        case 'b': pd_string_push(out, "\b", 1); break;
        case 'f': pd_string_push(out, "\f", 1); break;
        case 'n': pd_string_push(out, "\n", 1); break;
        case 'r': pd_string_push(out, "\r", 1); break;
        case 't': pd_string_push(out, "\t", 1); break;
        case 'u': {
            uint32_t n;
            if (!decode_hex_escape(p, &n)) {
                return false;
            }
            if (n >= 0xDC00 && n <= 0xDFFF) {
                return false;
            }
            if (n < 0xD800 || n > 0xDBFF) {
                pd_string_push_char(out, n);
                break;
            }
            if (peek(p) != '\\') {
                return false;
            }
            p->pos++;
            if (peek(p) != 'u') {
                return false;
            }
            p->pos++;
            uint32_t n2;
            if (!decode_hex_escape(p, &n2)) {
                return false;
            }
            if (n2 < 0xDC00 || n2 > 0xDFFF) {
                return false;
            }
            pd_string_push_char(out, (((n - 0xD800) << 10) | (n2 - 0xDC00)) + 0x10000);
            break;
        }
        default: return false;
        }
    }
}

static bool parse_value(parser *p, pd_json *out);

static int compare_keys(const char *a, size_t alen, const char *b, size_t blen) {
    size_t n = alen < blen ? alen : blen;
    int c = n ? memcmp(a, b, n) : 0;
    if (c != 0) {
        return c;
    }
    return alen < blen ? -1 : alen > blen ? 1 : 0;
}

static void object_insert(pd_json *object, size_t *cap, char *key, size_t key_len, pd_json value) {
    size_t low = 0, high = object->u.object.len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int c = compare_keys(object->u.object.items[mid].key, object->u.object.items[mid].key_len, key, key_len);
        if (c == 0) {
            free(key);
            pd_json_free(&object->u.object.items[mid].value);
            object->u.object.items[mid].value = value;
            return;
        }
        if (c < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    if (object->u.object.len == *cap) {
        *cap = *cap ? *cap * 2 : 4;
        object->u.object.items = pd_xrealloc(object->u.object.items, sizeof(pd_json_member) * *cap);
    }
    memmove(&object->u.object.items[low + 1], &object->u.object.items[low],
            sizeof(pd_json_member) * (object->u.object.len - low));
    object->u.object.items[low].key = key;
    object->u.object.items[low].key_len = key_len;
    object->u.object.items[low].value = value;
    object->u.object.len++;
}

static bool parse_array(parser *p, pd_json *out) {
    out->kind = PD_JSON_ARRAY;
    out->u.array.items = NULL;
    out->u.array.len = 0;
    size_t cap = 0;
    bool first = true;
    for (;;) {
        int c = parse_whitespace(p);
        if (c < 0) {
            return false;
        }
        if (c == ']') {
            p->pos++;
            return true;
        }
        if (!first) {
            if (c != ',') {
                return false;
            }
            p->pos++;
            c = parse_whitespace(p);
            if (c < 0 || c == ']') {
                return false;
            }
        }
        first = false;
        pd_json element;
        if (!parse_value(p, &element)) {
            pd_json_free(&element); /* a partial container */
            return false;
        }
        PD_VEC_PUSH(out->u.array.items, out->u.array.len, cap, element);
    }
}

static bool parse_object(parser *p, pd_json *out) {
    out->kind = PD_JSON_OBJECT;
    out->u.object.items = NULL;
    out->u.object.len = 0;
    size_t cap = 0;
    bool first = true;
    for (;;) {
        int c = parse_whitespace(p);
        if (c < 0) {
            return false;
        }
        if (c == '}') {
            p->pos++;
            return true;
        }
        if (!first) {
            if (c != ',') {
                return false;
            }
            p->pos++;
            c = parse_whitespace(p);
            if (c < 0 || c == '}') {
                return false;
            }
        }
        first = false;
        if (c != '"') {
            return false;
        }
        p->pos++;
        pd_string key = {NULL, 0, 0};
        if (!parse_string(p, &key)) {
            pd_string_free(&key);
            return false;
        }
        c = parse_whitespace(p);
        if (c != ':') {
            pd_string_free(&key);
            return false;
        }
        p->pos++;
        pd_json value;
        if (!parse_value(p, &value)) {
            pd_json_free(&value); /* a partial container */
            pd_string_free(&key);
            return false;
        }
        size_t key_len = key.len;
        object_insert(out, &cap, pd_string_finish(&key), key_len, value);
    }
}

static bool parse_ident(parser *p, const char *rest) {
    size_t n = strlen(rest);
    if (p->len - p->pos < n || memcmp(p->s + p->pos, rest, n) != 0) {
        return false;
    }
    p->pos += n;
    return true;
}

static bool parse_value(parser *p, pd_json *out) {
    memset(out, 0, sizeof *out);
    int c = parse_whitespace(p);
    if (c < 0) {
        return false;
    }
    switch (c) {
    case 'n':
        p->pos++;
        out->kind = PD_JSON_NULL;
        return parse_ident(p, "ull");
    case 't':
        p->pos++;
        out->kind = PD_JSON_BOOL;
        out->u.boolean = true;
        return parse_ident(p, "rue");
    case 'f':
        p->pos++;
        out->kind = PD_JSON_BOOL;
        out->u.boolean = false;
        return parse_ident(p, "alse");
    case '-':
        p->pos++;
        return parse_integer(p, false, out);
    case '"': {
        p->pos++;
        pd_string text = {NULL, 0, 0};
        if (!parse_string(p, &text)) {
            pd_string_free(&text);
            return false;
        }
        out->kind = PD_JSON_STRING;
        out->u.string.len = text.len;
        out->u.string.ptr = pd_string_finish(&text);
        return true;
    }
    case '[':
    case '{': {
        p->remaining_depth -= 1;
        if (p->remaining_depth == 0) {
            return false;
        }
        p->pos++;
        bool ok = c == '[' ? parse_array(p, out) : parse_object(p, out);
        p->remaining_depth += 1;
        return ok;
    }
    default:
        if (c >= '0' && c <= '9') {
            return parse_integer(p, true, out);
        }
        return false;
    }
}

bool pd_json_parse(pd_str text, pd_json *out) {
    memset(out, 0, sizeof *out);
    if (!pd_utf8_valid(text.ptr, text.len)) {
        return false;
    }
    parser p = {(const unsigned char *)text.ptr, text.len, 0, 128};
    if (!parse_value(&p, out) || parse_whitespace(&p) >= 0) {
        pd_json_free(out);
        memset(out, 0, sizeof *out);
        return false;
    }
    return true;
}

void pd_json_free(pd_json *value) {
    switch (value->kind) {
    case PD_JSON_STRING: free(value->u.string.ptr); break;
    case PD_JSON_ARRAY:
        for (size_t i = 0; i < value->u.array.len; i++) {
            pd_json_free(&value->u.array.items[i]);
        }
        free(value->u.array.items);
        break;
    case PD_JSON_OBJECT:
        for (size_t i = 0; i < value->u.object.len; i++) {
            free(value->u.object.items[i].key);
            pd_json_free(&value->u.object.items[i].value);
        }
        free(value->u.object.items);
        break;
    default: break;
    }
    value->kind = PD_JSON_NULL;
}

bool pd_json_as_f64(const pd_json *value, double *out) {
    if (value == NULL) {
        return false;
    }
    switch (value->kind) {
    case PD_JSON_POSINT: *out = (double)value->u.posint; return true;
    case PD_JSON_NEGINT: *out = (double)value->u.negint; return true;
    case PD_JSON_FLOAT: *out = value->u.number; return true;
    default: return false;
    }
}

bool pd_json_as_i64(const pd_json *value, int64_t *out) {
    if (value == NULL) {
        return false;
    }
    if (value->kind == PD_JSON_POSINT && value->u.posint <= (uint64_t)INT64_MAX) {
        *out = (int64_t)value->u.posint;
        return true;
    }
    if (value->kind == PD_JSON_NEGINT) {
        *out = value->u.negint;
        return true;
    }
    return false;
}

bool pd_json_as_str(const pd_json *value, pd_str *out) {
    if (value == NULL || value->kind != PD_JSON_STRING) {
        return false;
    }
    *out = pd_str_make(value->u.string.ptr, value->u.string.len);
    return true;
}

const pd_json *pd_json_get(const pd_json *value, const char *key) {
    if (value == NULL || value->kind != PD_JSON_OBJECT) {
        return NULL;
    }
    size_t key_len = strlen(key);
    size_t low = 0, high = value->u.object.len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int c = compare_keys(value->u.object.items[mid].key, value->u.object.items[mid].key_len, key, key_len);
        if (c == 0) {
            return &value->u.object.items[mid].value;
        }
        if (c < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return NULL;
}

const pd_json *pd_json_at(const pd_json *value, size_t index) {
    if (value == NULL || value->kind != PD_JSON_ARRAY || index >= value->u.array.len) {
        return NULL;
    }
    return &value->u.array.items[index];
}

size_t pd_json_len(const pd_json *value) {
    if (value == NULL) {
        return 0;
    }
    if (value->kind == PD_JSON_ARRAY) {
        return value->u.array.len;
    }
    if (value->kind == PD_JSON_OBJECT) {
        return value->u.object.len;
    }
    return 0;
}

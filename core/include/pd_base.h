/* PAM Desktop render core (portable C11): shared helpers.
 *
 * The core is a port of the Rust crate `pam-desktop-ui`. Function and type
 * names follow the Rust ones with a `pd_` prefix (`Rect::union` is
 * `pd_rect_union`). Floating point code must be compiled with
 * `-ffp-contract=off -fno-fast-math` so that every f32 operation rounds like
 * Rust's. Allocation failure aborts, as it does in Rust. */
#ifndef PD_BASE_H
#define PD_BASE_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- memory ------------------------------------------------------------- */

void *pd_xmalloc(size_t size);
void *pd_xcalloc(size_t count, size_t size);
void *pd_xrealloc(void *pointer, size_t size);
char *pd_xstrndup(const char *text, size_t length);

/* Growable array: `T *items; size_t len, cap;` members named by the caller. */
#define PD_VEC_PUSH(items, len, cap, value)                                            \
    do {                                                                               \
        if ((len) == (cap)) {                                                          \
            (cap) = (cap) ? (cap) * 2 : 4;                                             \
            (items) = pd_xrealloc((items), sizeof(*(items)) * (cap));                  \
        }                                                                              \
        (items)[(len)++] = (value);                                                    \
    } while (0)

#define PD_VEC_RESERVE(items, len, cap, additional)                                    \
    do {                                                                               \
        if ((len) + (additional) > (cap)) {                                            \
            (cap) = (len) + (additional);                                              \
            (items) = pd_xrealloc((items), sizeof(*(items)) * (cap));                  \
        }                                                                              \
    } while (0)

/* ---- borrowed UTF-8 text (Rust `&str`) ------------------------------------ */

typedef struct pd_str {
    const char *ptr;
    size_t len;
} pd_str;

static inline pd_str pd_str_make(const char *ptr, size_t len) {
    pd_str s = {ptr, len};
    return s;
}
static inline pd_str pd_str_c(const char *text) {
    pd_str s = {text, text ? strlen(text) : 0};
    return s;
}
static inline bool pd_str_eq(pd_str a, pd_str b) {
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}
static inline bool pd_str_eq_c(pd_str a, const char *b) { return pd_str_eq(a, pd_str_c(b)); }

/* Owned growable UTF-8 buffer (Rust `String`); `ptr` is NUL terminated when non-NULL. */
typedef struct pd_string {
    char *ptr;
    size_t len;
    size_t cap;
} pd_string;

void pd_string_push(pd_string *s, const char *bytes, size_t length);
void pd_string_push_str(pd_string *s, pd_str text);
void pd_string_push_char(pd_string *s, uint32_t code_point);
void pd_string_free(pd_string *s);
static inline pd_str pd_string_view(const pd_string *s) { return pd_str_make(s->ptr ? s->ptr : "", s->len); }
/* Moves the buffer out as a NUL terminated heap string (never NULL). */
char *pd_string_finish(pd_string *s);

/* ---- floats: Rust semantics ------------------------------------------------ */

/* `f32::max` / `f32::min` as rustc lowers them: on x86 `maxss` with a NaN
 * check on the second operand (equal values, ±0 included, give `b`); on
 * aarch64 `fmaxnm`/`fminnm`. */
static inline float pd_maxf(float a, float b) {
#if defined(__aarch64__) || defined(_M_ARM64)
    return fmaxf(a, b);
#else
    return (a > b || isnan(b)) ? a : b;
#endif
}
static inline float pd_minf(float a, float b) {
#if defined(__aarch64__) || defined(_M_ARM64)
    return fminf(a, b);
#else
    return (a < b || isnan(b)) ? a : b;
#endif
}
static inline double pd_max(double a, double b) {
#if defined(__aarch64__) || defined(_M_ARM64)
    return fmax(a, b);
#else
    return (a > b || isnan(b)) ? a : b;
#endif
}
/* `f32::clamp` (NaN stays NaN). */
static inline float pd_clampf(float value, float minimum, float maximum) {
    if (value < minimum) {
        value = minimum;
    }
    if (value > maximum) {
        value = maximum;
    }
    return value;
}
static inline float pd_absf(float value) { return fabsf(value); }
/* `f32::round`: half away from zero. */
static inline float pd_roundf(float value) { return roundf(value); }

static inline uint32_t pd_f32_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    return bits;
}
static inline float pd_f32_from_bits(uint32_t bits) {
    float value;
    memcpy(&value, &bits, 4);
    return value;
}
static inline uint64_t pd_f64_bits(double value) {
    uint64_t bits;
    memcpy(&bits, &value, 8);
    return bits;
}
static inline double pd_f64_from_bits(uint64_t bits) {
    double value;
    memcpy(&value, &bits, 8);
    return value;
}

/* `f32::total_cmp` */
static inline int pd_f32_total_cmp(float a, float b) {
    int32_t left = (int32_t)pd_f32_bits(a);
    int32_t right = (int32_t)pd_f32_bits(b);
    left ^= (int32_t)(((uint32_t)(left >> 31)) >> 1);
    right ^= (int32_t)(((uint32_t)(right >> 31)) >> 1);
    return left < right ? -1 : left > right ? 1 : 0;
}

/* Saturating `as` casts (NaN is 0). */
static inline uint8_t pd_f32_as_u8(float value) {
    if (isnan(value) || value <= 0.0f) {
        return 0;
    }
    if (value >= 255.0f) {
        return 255;
    }
    return (uint8_t)value;
}
static inline uint32_t pd_f32_as_u32(float value) {
    if (isnan(value) || value <= 0.0f) {
        return 0;
    }
    if (value >= 4294967296.0f) {
        return UINT32_MAX;
    }
    return (uint32_t)value;
}
static inline int64_t pd_f64_as_i64(double value) {
    if (isnan(value)) {
        return 0;
    }
    if (value <= -9223372036854775808.0) {
        return INT64_MIN;
    }
    if (value >= 9223372036854775808.0) {
        return INT64_MAX;
    }
    return (int64_t)value;
}
static inline int64_t pd_f32_as_i64(float value) { return pd_f64_as_i64((double)value); }

/* `f32::to_radians` */
#define PD_RADS_PER_DEG_F32 (3.14159265358979323846f / 180.0f)
static inline float pd_to_radians(float degrees) { return degrees * PD_RADS_PER_DEG_F32; }

/* ---- Rust `FromStr` for numbers ------------------------------------------- */

/* `usize::from_str` (64-bit usize): optional `+`, digits, no overflow. */
bool pd_parse_usize(pd_str text, uint64_t *out);
/* `i64::from_str`: optional sign, digits, no overflow. */
bool pd_parse_i64(pd_str text, int64_t *out);
/* `f32::from_str` / `f64::from_str`: Rust's grammar (`inf`, `infinity`,
 * `nan` in any case, decimal with optional exponent), correctly rounded,
 * independent of the C locale. */
bool pd_parse_f32(pd_str text, float *out);
bool pd_parse_f64(pd_str text, double *out);

/* ---- UTF-8 ----------------------------------------------------------------- */

/* Decodes one scalar from valid UTF-8 at `*offset` and advances it. */
uint32_t pd_utf8_next(const char *text, size_t length, size_t *offset);
/* Decodes the scalar that ends at `*end` (exclusive) and moves `*end` back. */
uint32_t pd_utf8_prev(const char *text, size_t *end);
size_t pd_utf8_encode(uint32_t code_point, char out[4]);
bool pd_utf8_valid(const char *text, size_t length);
size_t pd_utf8_char_count(pd_str text);

#ifdef __cplusplus
}
#endif

#endif

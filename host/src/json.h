/* JSON as serde_json reads and writes it.
 *
 * The parser accepts exactly what `serde_json::from_slice`/`from_str`
 * accept, keeps numbers as serde_json does (u64, i64 or f64 with its fast,
 * not correctly rounded float parser) and words errors like serde_json,
 * "<reason> at line L column C". It keeps the members of an object in
 * document order (duplicates included) with their byte offsets, so typed
 * decoders (`json_struct.c`) can report serde's data errors at the
 * position serde_json would.
 *
 * The writer reproduces serde_json's compact and pretty output: strings
 * escaped like serde_json, floats in zmij's shortest form ("1.0",
 * "1e+21"), and maps (`serde_json::Value::Object`) in key order. */
#ifndef PAM_HOST_JSON_H
#define PAM_HOST_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"

typedef enum pj_kind {
    PJ_NULL,
    PJ_BOOL,
    PJ_UINT,  /* non-negative integer that fits u64 */
    PJ_INT,   /* negative integer that fits i64 */
    PJ_FLOAT, /* anything else that is a number */
    PJ_STRING,
    PJ_ARRAY,
    PJ_OBJECT,
} pj_kind;

typedef struct pj_value pj_value;

typedef struct pj_member {
    char *key; /* NUL-terminated; may contain NUL when escaped as \u0000 */
    size_t key_length;
    size_t key_end; /* offset just after the key's closing quote */
    pj_value *value; /* NULL when parsing stopped before the value */
} pj_member;

struct pj_value {
    pj_kind kind;
    /* False for a container whose parsing stopped at a syntax error. */
    bool complete;
    /* Read past the way serde's ignore_value does (guided parse): only its
     * kind (array, object or, for scalars, null), extent and completeness
     * are known. */
    bool skipped;
    size_t start; /* offset of the first byte */
    size_t end;   /* offset just after the value */
    union {
        bool boolean;
        uint64_t u;
        int64_t i;
        double f;
        struct {
            char *text; /* NUL-terminated */
            size_t length;
        } string;
        struct {
            pj_value **items;
            size_t count;
        } array;
        struct {
            pj_member *members;
            size_t count;
        } object;
    };
};

/* The serde_json error codes this parser can raise. */
typedef enum pj_code {
    PJ_OK = 0,
    PJ_EOF_LIST,
    PJ_EOF_OBJECT,
    PJ_EOF_STRING,
    PJ_EOF_VALUE,
    PJ_EXPECTED_COLON,
    PJ_EXPECTED_LIST_COMMA_OR_END,
    PJ_EXPECTED_OBJECT_COMMA_OR_END,
    PJ_EXPECTED_IDENT,
    PJ_EXPECTED_VALUE,
    PJ_INVALID_ESCAPE,
    PJ_INVALID_NUMBER,
    PJ_NUMBER_OUT_OF_RANGE,
    PJ_INVALID_UNICODE,
    PJ_CONTROL_CHARACTER,
    PJ_KEY_MUST_BE_STRING,
    PJ_LONE_SURROGATE,
    PJ_TRAILING_COMMA,
    PJ_TRAILING_CHARACTERS,
    PJ_UNEXPECTED_END_OF_HEX_ESCAPE,
    PJ_RECURSION_LIMIT,
} pj_code;

typedef struct pj_document {
    pj_value *root; /* NULL when nothing could be parsed; partial on error */
    pj_code code;   /* PJ_OK when the whole text is one valid value */
    size_t line, column;
    size_t error_offset; /* byte offset serde_json reports, for ordering */
    const uint8_t *text;
    size_t length;
} pj_document;

/* Parses like `serde_json::from_slice` (or `from_str` for valid UTF-8,
 * which behaves the same). Free with pj_document_free. */
void pj_parse(const uint8_t *text, size_t length, pj_document *document);

/* What a typed deserializer reads at each position (`serde::Deserialize`
 * for a struct): positions are opaque handles; NULL means serde_json skips
 * the value with ignore_value (unknown fields, the inside of a value of the
 * wrong type), which has no depth limit and checks less than a parse. */
typedef struct pj_guide pj_guide;
struct pj_guide {
    const void *(*member)(const pj_guide *guide, const void *at, const char *key, size_t length);
    const void *(*element)(const pj_guide *guide, const void *at, size_t index);
};
void pj_parse_guided(const uint8_t *text, size_t length, pj_document *document, const pj_guide *guide,
                     const void *root);
void pj_document_free(pj_document *document);
/* "<reason> at line L column C" of a failed parse. */
char *pj_error_message(const pj_document *document);
/* The serde_json position of `offset` in the document. */
void pj_position(const pj_document *document, size_t offset, size_t *line, size_t *column);
const char *pj_code_text(pj_code code);

/* The value of `key` (the last one when repeated, like serde_json's map). */
const pj_value *pj_get(const pj_value *object, const char *key);
const char *pj_string(const pj_value *value); /* NULL unless a string */
bool pj_as_u64(const pj_value *value, uint64_t *output);
bool pj_as_i64(const pj_value *value, int64_t *output);
bool pj_as_f64(const pj_value *value, double *output);

/* Builders, for values the host writes. */
pj_value *pj_new(pj_kind kind);
pj_value *pj_new_string(const char *text, size_t length);
pj_value *pj_new_u64(uint64_t value);
pj_value *pj_new_bool(bool value);
void pj_array_push(pj_value *array, pj_value *item);
/* Appends a member (no de-duplication: callers write struct fields). */
void pj_object_push(pj_value *object, const char *key, pj_value *value);
void pj_free(pj_value *value);

/* ---- writing ------------------------------------------------------------ */

/* A JSON string literal as serde_json writes it. */
void pj_write_string(pam_buf *output, const char *text, size_t length);
/* A finite float as serde_json writes it (zmij): "1.0", "0.1", "1e+21". */
void pj_write_f64(pam_buf *output, double value);
void pj_write_u64(pam_buf *output, uint64_t value);
void pj_write_i64(pam_buf *output, int64_t value);
/* Compact output. `sort_keys`: objects as serde_json::Map (sorted keys, the
 * last of repeated keys); otherwise members in the order they are held
 * (serialized structs). */
void pj_write(pam_buf *output, const pj_value *value, bool sort_keys);
/* `serde_json::to_vec_pretty` (two spaces, ": "). */
void pj_write_pretty(pam_buf *output, const pj_value *value, bool sort_keys);

/* Rust's shortest float digits: the decimal significand and exponent of a
 * finite non-zero `value` (as Ryu's d2d). */
void pj_shortest(double value, uint64_t *mantissa, int32_t *exponent);

#endif

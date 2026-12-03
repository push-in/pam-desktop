/* JSON values with serde_json's semantics (`serde_json::from_str::<Value>`,
 * default features): the same accepted language (recursion limit 128, no
 * trailing commas, paired surrogate escapes), the same numbers (u64, negative
 * i64, or f64 built like serde_json without `float_roundtrip`), objects with
 * keys in byte order and the last duplicate winning. */
#ifndef PD_JSON_H
#define PD_JSON_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pd_json_kind {
    PD_JSON_NULL = 0,
    PD_JSON_BOOL,
    PD_JSON_POSINT, /* u64 */
    PD_JSON_NEGINT, /* i64 < 0 */
    PD_JSON_FLOAT,  /* finite f64 */
    PD_JSON_STRING,
    PD_JSON_ARRAY,
    PD_JSON_OBJECT
} pd_json_kind;

typedef struct pd_json pd_json;
typedef struct pd_json_member pd_json_member;

struct pd_json {
    pd_json_kind kind;
    union {
        bool boolean;
        uint64_t posint;
        int64_t negint;
        double number;
        struct {
            char *ptr; /* NUL terminated */
            size_t len;
        } string;
        struct {
            pd_json *items;
            size_t len;
        } array;
        struct {
            pd_json_member *items; /* sorted by key bytes, unique */
            size_t len;
        } object;
    } u;
};

struct pd_json_member {
    char *key;
    size_t key_len;
    pd_json value;
};

/* Returns false (and a NULL value) when serde_json would fail. */
bool pd_json_parse(pd_str text, pd_json *out);
void pd_json_free(pd_json *value);

/* `Value::as_f64` / `as_i64` / `as_str` / `as_array` / `as_object`. */
bool pd_json_as_f64(const pd_json *value, double *out);
bool pd_json_as_i64(const pd_json *value, int64_t *out);
bool pd_json_as_str(const pd_json *value, pd_str *out);
static inline bool pd_json_is_array(const pd_json *value) { return value && value->kind == PD_JSON_ARRAY; }
static inline bool pd_json_is_object(const pd_json *value) { return value && value->kind == PD_JSON_OBJECT; }
/* `Value::get(&str)`: NULL unless an object with that key. */
const pd_json *pd_json_get(const pd_json *value, const char *key);
/* `Value::get(usize)`: NULL unless an array long enough. */
const pd_json *pd_json_at(const pd_json *value, size_t index);
size_t pd_json_len(const pd_json *value); /* array or object length, else 0 */

#ifdef __cplusplus
}
#endif

#endif

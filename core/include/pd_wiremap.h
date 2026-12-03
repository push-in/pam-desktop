/* WireMap: the bounded key/value envelope of event payloads and native module
 * calls (wiremap.rs). Keys are portable ASCII identifiers kept in ascending
 * byte order.
 *
 *   u16 count · ( u16 key length · key · u8 tag · value )*
 *   tag 1 = string (u32 length + UTF-8)   tag 2 = i64   tag 3 = f64
 *   tag 4 = bool (u8)                     tag 5 = opaque bytes (u32 length) */
#ifndef PD_WIREMAP_H
#define PD_WIREMAP_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PD_MAX_WIRE_MAP_BYTES ((size_t)1024 * 1024)

typedef enum pd_wire_tag {
    PD_WIRE_TEXT = 1,
    PD_WIRE_INTEGER = 2,
    PD_WIRE_FLOAT = 3,
    PD_WIRE_BOOLEAN = 4,
    PD_WIRE_BYTES = 5
} pd_wire_tag;

typedef struct pd_wire_value {
    uint8_t tag;
    bool boolean;
    int64_t integer;
    double number;
    uint8_t *data; /* TEXT, BYTES: owned */
    size_t length;
} pd_wire_value;

typedef struct pd_wire_entry {
    char *key; /* NUL terminated */
    size_t key_len;
    pd_wire_value value;
} pd_wire_entry;

typedef struct pd_wiremap {
    pd_wire_entry *entries;
    size_t len;
    size_t cap;
} pd_wiremap;

typedef enum pd_wiremap_error {
    PD_WIREMAP_OK = 0,
    PD_WIREMAP_TRUNCATED,
    PD_WIREMAP_INVALID_KEY,
    PD_WIREMAP_DUPLICATE_KEY,
    PD_WIREMAP_INVALID_VALUE,
    PD_WIREMAP_TRAILING_BYTES,
    PD_WIREMAP_TOO_LARGE
} pd_wiremap_error;

/* Rust Display text of the error. */
const char *pd_wiremap_error_text(pd_wiremap_error error);

void pd_wiremap_free(pd_wiremap *map);
bool pd_wiremap_equal(const pd_wiremap *left, const pd_wiremap *right);

/* Inserts (replacing). Invalid keys are dropped; non-finite floats become 0.0. */
void pd_wiremap_insert_text(pd_wiremap *map, const char *key, pd_str text);
void pd_wiremap_insert_integer(pd_wiremap *map, const char *key, int64_t value);
void pd_wiremap_insert_float(pd_wiremap *map, const char *key, double value);
void pd_wiremap_insert_boolean(pd_wiremap *map, const char *key, bool value);
void pd_wiremap_insert_bytes(pd_wiremap *map, const char *key, const uint8_t *data, size_t length);

const pd_wire_value *pd_wiremap_get(const pd_wiremap *map, const char *key);
bool pd_wiremap_text(const pd_wiremap *map, const char *key, pd_str *out);
bool pd_wiremap_integer(const pd_wiremap *map, const char *key, int64_t *out);
bool pd_wiremap_number(const pd_wiremap *map, const char *key, double *out);
bool pd_wiremap_boolean(const pd_wiremap *map, const char *key, bool *out);
bool pd_wiremap_bytes(const pd_wiremap *map, const char *key, const uint8_t **data, size_t *length);

/* Encoded bytes in a malloc block (free with free()). */
uint8_t *pd_wiremap_encode(const pd_wiremap *map, size_t *length);
pd_wiremap_error pd_wiremap_decode(const uint8_t *payload, size_t length, pd_wiremap *out);

/* Packed string list: `u32 count · (u32 length · UTF-8)*`. Items are
 * NUL-terminated malloc strings; free with pd_string_list_free. */
typedef struct pd_string_list {
    pd_str *items;
    size_t len;
} pd_string_list;

bool pd_decode_string_list(const uint8_t *payload, size_t length, pd_string_list *out);
void pd_string_list_free(pd_string_list *list);
uint8_t *pd_encode_string_list(const pd_str *items, size_t count, size_t *length);

#ifdef __cplusplus
}
#endif

#endif

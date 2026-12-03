/* WireMap: the key/value envelope of module calls and events.
 *
 *   u16 count · ( u16 key length · key · u8 tag · value )*
 *   tag 1 = string (u32 length + UTF-8)   tag 2 = i64   tag 3 = f64
 *   tag 4 = bool (u8)                     tag 5 = opaque bytes (u32 length)
 *
 * ASSUMED INTERFACE. Stage 5a owns the C WireMap of the render core
 * (`crates/pam-desktop-ui/src/wiremap.rs`). The host modules need one now,
 * so this is a byte-exact port of that file under the names below; at merge
 * time it is replaced by (or renamed to) stage 5a's API. */
#ifndef PAM_HOST_WIREMAP_ASSUMED_H
#define PAM_HOST_WIREMAP_ASSUMED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"

#define PAM_WIREMAP_MAX_BYTES (1024u * 1024u)

typedef enum pam_wire_tag {
    PAM_WIRE_TEXT = 1,
    PAM_WIRE_INTEGER = 2,
    PAM_WIRE_FLOAT = 3,
    PAM_WIRE_BOOLEAN = 4,
    PAM_WIRE_BYTES = 5,
} pam_wire_tag;

typedef struct pam_wire_entry {
    char *key;
    pam_wire_tag tag;
    union {
        struct {
            char *data; /* NUL-terminated copy; may hold NUL bytes */
            size_t length;
        } text; /* PAM_WIRE_TEXT and PAM_WIRE_BYTES */
        int64_t integer;
        double number;
        bool boolean;
    };
} pam_wire_entry;

/* Entries in ascending byte order of their keys, keys unique. */
typedef struct pam_wiremap {
    pam_wire_entry *entries;
    size_t count;
} pam_wiremap;

typedef enum pam_wiremap_error {
    PAM_WIREMAP_OK = 0,
    PAM_WIREMAP_TRUNCATED,
    PAM_WIREMAP_INVALID_KEY,
    PAM_WIREMAP_DUPLICATE_KEY,
    PAM_WIREMAP_INVALID_VALUE,
    PAM_WIREMAP_TRAILING_BYTES,
    PAM_WIREMAP_TOO_LARGE,
} pam_wiremap_error;

const char *pam_wiremap_error_text(pam_wiremap_error error);
pam_wiremap_error pam_wiremap_decode(const uint8_t *payload, size_t length, pam_wiremap *map);
/* `request_map`: an empty payload is an empty map. */
pam_wiremap_error pam_wiremap_request(const uint8_t *payload, size_t length, pam_wiremap *map);
void pam_wiremap_encode(const pam_wiremap *map, pam_buf *output);
void pam_wiremap_free(pam_wiremap *map);

/* Inserts or replaces. Invalid keys are dropped; non-finite floats become 0. */
void pam_wiremap_set_text(pam_wiremap *map, const char *key, const char *text, size_t length);
void pam_wiremap_set_str(pam_wiremap *map, const char *key, const char *text);
void pam_wiremap_set_bytes(pam_wiremap *map, const char *key, const void *bytes, size_t length);
void pam_wiremap_set_integer(pam_wiremap *map, const char *key, int64_t value);
void pam_wiremap_set_float(pam_wiremap *map, const char *key, double value);
void pam_wiremap_set_boolean(pam_wiremap *map, const char *key, bool value);

const pam_wire_entry *pam_wiremap_get(const pam_wiremap *map, const char *key);
/* WireMap::text: only tag 1. */
const char *pam_wiremap_text(const pam_wiremap *map, const char *key, size_t *length);
/* WireMap::integer: i64, f64 (truncated), bool. */
bool pam_wiremap_integer(const pam_wiremap *map, const char *key, int64_t *output);
/* WireMap::boolean: bool or i64 != 0. */
bool pam_wiremap_boolean(const pam_wiremap *map, const char *key, bool *output);

#endif

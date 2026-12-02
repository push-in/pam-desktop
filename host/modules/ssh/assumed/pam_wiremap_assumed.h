/* ASSUMED interface (stage 5a owns the C WireMap: crates/pam-desktop-ui/src/
 * wiremap.rs). Written against the Rust API so the ssh module compiles before
 * stage 5a lands; the lead maps these names onto the real header at merge.
 *
 * Semantics follow wiremap.rs exactly:
 *   - keys are kept in ascending byte order (BTreeMap) and encoded that way;
 *   - text()    answers only Text values;
 *   - integer() answers Integer, Float (Rust `as i64`: saturating, NaN -> 0)
 *               and Boolean (0/1);
 *   - boolean() answers Boolean and Integer (!= 0);
 *   - bytes()   answers Bytes and Text (its UTF-8 bytes);
 *   - insert replaces an existing key; invalid keys are dropped.
 */
#ifndef PAM_WIREMAP_ASSUMED_H
#define PAM_WIREMAP_ASSUMED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAM_WIRE_MAP_MAX_BYTES (1024u * 1024u)

typedef struct pam_wiremap pam_wiremap;

pam_wiremap *pam_wiremap_new(void);
void pam_wiremap_free(pam_wiremap *map);

/* NULL on failure; *error then names the reason with the Display text of
 * WireMapError ("wire map is truncated", ...), or "out of memory". */
pam_wiremap *pam_wiremap_decode(const uint8_t *payload, size_t length,
                                const char **error);
/* malloc'd encoding; NULL only when out of memory. */
uint8_t *pam_wiremap_encode(const pam_wiremap *map, size_t *length);

bool pam_wiremap_has(const pam_wiremap *map, const char *key);
bool pam_wiremap_text(const pam_wiremap *map, const char *key,
                      const char **text, size_t *length);
bool pam_wiremap_integer(const pam_wiremap *map, const char *key, int64_t *value);
bool pam_wiremap_boolean(const pam_wiremap *map, const char *key, bool *value);
bool pam_wiremap_bytes(const pam_wiremap *map, const char *key,
                       const uint8_t **bytes, size_t *length);

/* false when out of memory (or the key is not a portable identifier). */
bool pam_wiremap_insert_text(pam_wiremap *map, const char *key,
                             const char *text, size_t length);
bool pam_wiremap_insert_integer(pam_wiremap *map, const char *key, int64_t value);
bool pam_wiremap_insert_boolean(pam_wiremap *map, const char *key, bool value);
bool pam_wiremap_insert_bytes(pam_wiremap *map, const char *key,
                              const uint8_t *bytes, size_t length);

#ifdef __cplusplus
}
#endif
#endif

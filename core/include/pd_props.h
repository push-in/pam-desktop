/* Typed access to the property bag of a wire node (props.rs). */
#ifndef PD_PROPS_H
#define PD_PROPS_H

#include "pam_desktop_engine.h"
#include "pam_native_protocol.h"
#include "pd_keys.h"
#include "pd_base.h"
#include "pd_color.h"
#include "pd_geometry.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Rust `PropValue` semantics over `pam_value`. */
bool pd_value_equal(const pam_value *left, const pam_value *right);
/* Deep copy (payload in a malloc block, `owned = 1`). */
pam_value pd_value_clone(const pam_value *value);
void pd_value_release(pam_value *value);
static inline pam_value pd_value_integer(int64_t value) {
    pam_value v;
    memset(&v, 0, sizeof v);
    v.tag = PAM_VALUE_INTEGER;
    v.u.integer = value;
    return v;
}
static inline pam_value pd_value_float(double value) {
    pam_value v;
    memset(&v, 0, sizeof v);
    v.tag = PAM_VALUE_FLOAT;
    v.u.number = value;
    return v;
}
static inline pam_value pd_value_boolean(bool value) {
    pam_value v;
    memset(&v, 0, sizeof v);
    v.tag = PAM_VALUE_BOOLEAN;
    v.boolean = value ? 1 : 0;
    return v;
}
/* Borrowed string value (not owned). */
static inline pam_value pd_value_string(pd_str text) {
    pam_value v;
    memset(&v, 0, sizeof v);
    v.tag = PAM_VALUE_STRING;
    v.length = (uint32_t)text.len;
    v.u.bytes = (const uint8_t *)text.ptr;
    return v;
}
/* `PropValue::as_number` */
bool pd_value_as_number(const pam_value *value, float *out);

/* `BTreeMap<PropKey, PropValue>`: properties sorted by key, owned values. */
typedef struct pd_propmap {
    pam_property *items;
    size_t len;
    size_t cap;
} pd_propmap;

void pd_propmap_free(pd_propmap *map);
pd_propmap pd_propmap_clone(const pd_propmap *map);
bool pd_propmap_equal(const pd_propmap *left, const pd_propmap *right);
const pam_value *pd_propmap_get(const pd_propmap *map, uint16_t key);
/* Inserts a copy of `value`; returns true when the key was new. */
bool pd_propmap_insert(pd_propmap *map, uint16_t key, const pam_value *value);
/* Inserts `value`, taking ownership of its payload. */
void pd_propmap_insert_owned(pd_propmap *map, uint16_t key, pam_value value);
/* Removes a key; returns true when it was present. */
bool pd_propmap_remove(pd_propmap *map, uint16_t key);
static inline bool pd_propmap_contains(const pd_propmap *map, uint16_t key) {
    return pd_propmap_get(map, key) != NULL;
}
static inline bool pd_propmap_is_empty(const pd_propmap *map) { return map->len == 0; }
/* Builds a map from a node's sorted property list (values copied). */
pd_propmap pd_propmap_from_properties(const pam_property *properties, size_t count);

/* Read-only view with the coercions every host applies. Overlays are
 * checked first to last; the first layer that has the key wins. */
typedef struct pd_props {
    const pd_propmap *base;
    const pd_propmap *overlays[3];
} pd_props;

static inline pd_props pd_props_new(const pd_propmap *base) {
    pd_props p = {base, {NULL, NULL, NULL}};
    return p;
}
static inline pd_props pd_props_with_overlays(const pd_propmap *base, const pd_propmap *o0,
                                              const pd_propmap *o1, const pd_propmap *o2) {
    pd_props p = {base, {o0, o1, o2}};
    return p;
}

const pam_value *pd_props_raw(pd_props props, uint16_t key);
static inline bool pd_props_has(pd_props props, uint16_t key) { return pd_props_raw(props, key) != NULL; }
bool pd_props_number(pd_props props, uint16_t key, float *out);
float pd_props_number_or(pd_props props, uint16_t key, float fallback);
bool pd_props_integer(pd_props props, uint16_t key, int64_t *out);
int64_t pd_props_integer_or(pd_props props, uint16_t key, int64_t fallback);
bool pd_props_flag(pd_props props, uint16_t key, bool *out);
bool pd_props_flag_or(pd_props props, uint16_t key, bool fallback);
bool pd_props_text(pd_props props, uint16_t key, pd_str *out);
pd_str pd_props_text_or_empty(pd_props props, uint16_t key);
bool pd_props_bytes(pd_props props, uint16_t key, const uint8_t **data, size_t *length);
bool pd_props_color(pd_props props, uint16_t key, pd_color *out);
pd_insets pd_props_padding(pd_props props);

#ifdef __cplusplus
}
#endif

#endif

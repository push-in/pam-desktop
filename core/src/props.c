/* Typed access to the property bag of a wire node (props.rs). */
#include "pd_props.h"

#include <stdlib.h>

bool pd_value_equal(const pam_value *left, const pam_value *right) {
    if (left->tag != right->tag) {
        return false;
    }
    switch (left->tag) {
    case PAM_VALUE_STRING:
    case PAM_VALUE_BYTES:
        return left->length == right->length &&
               (left->length == 0 || memcmp(left->u.bytes, right->u.bytes, left->length) == 0);
    case PAM_VALUE_INTEGER: return left->u.integer == right->u.integer;
    case PAM_VALUE_FLOAT: return left->u.number == right->u.number;
    case PAM_VALUE_BOOLEAN: return left->boolean == right->boolean;
    default: return false;
    }
}

pam_value pd_value_clone(const pam_value *value) {
    pam_value out = *value;
    out.owned = 0;
    if ((value->tag == PAM_VALUE_STRING || value->tag == PAM_VALUE_BYTES) && value->length > 0) {
        uint8_t *copy = pd_xmalloc(value->length);
        memcpy(copy, value->u.bytes, value->length);
        out.u.bytes = copy;
        out.owned = 1;
    }
    return out;
}

void pd_value_release(pam_value *value) {
    if (value->owned) {
        free((void *)value->u.bytes);
        value->owned = 0;
        value->u.bytes = NULL;
        value->length = 0;
    }
}

bool pd_value_as_number(const pam_value *value, float *out) {
    if (value->tag == PAM_VALUE_INTEGER) {
        *out = (float)value->u.integer;
        return true;
    }
    if (value->tag == PAM_VALUE_FLOAT) {
        *out = (float)value->u.number;
        return true;
    }
    return false;
}

/* ---- map --------------------------------------------------------------------- */

static size_t position(const pd_propmap *map, uint16_t key, bool *found) {
    size_t low = 0, high = map->len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        uint16_t probe = map->items[mid].key;
        if (probe == key) {
            *found = true;
            return mid;
        }
        if (probe < key) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = false;
    return low;
}

void pd_propmap_free(pd_propmap *map) {
    for (size_t i = 0; i < map->len; i++) {
        pd_value_release(&map->items[i].value);
    }
    free(map->items);
    map->items = NULL;
    map->len = map->cap = 0;
}

pd_propmap pd_propmap_clone(const pd_propmap *map) {
    pd_propmap out = {NULL, 0, 0};
    if (map->len) {
        out.items = pd_xmalloc(sizeof(pam_property) * map->len);
        out.cap = map->len;
        for (size_t i = 0; i < map->len; i++) {
            out.items[i].key = map->items[i].key;
            out.items[i].value = pd_value_clone(&map->items[i].value);
        }
        out.len = map->len;
    }
    return out;
}

bool pd_propmap_equal(const pd_propmap *left, const pd_propmap *right) {
    if (left->len != right->len) {
        return false;
    }
    for (size_t i = 0; i < left->len; i++) {
        if (left->items[i].key != right->items[i].key ||
            !pd_value_equal(&left->items[i].value, &right->items[i].value)) {
            return false;
        }
    }
    return true;
}

const pam_value *pd_propmap_get(const pd_propmap *map, uint16_t key) {
    if (map == NULL) {
        return NULL;
    }
    bool found;
    size_t at = position(map, key, &found);
    return found ? &map->items[at].value : NULL;
}

void pd_propmap_insert_owned(pd_propmap *map, uint16_t key, pam_value value) {
    bool found;
    size_t at = position(map, key, &found);
    if (found) {
        pd_value_release(&map->items[at].value);
        map->items[at].value = value;
        return;
    }
    if (map->len == map->cap) {
        map->cap = map->cap ? map->cap * 2 : 8;
        map->items = pd_xrealloc(map->items, sizeof(pam_property) * map->cap);
    }
    memmove(&map->items[at + 1], &map->items[at], sizeof(pam_property) * (map->len - at));
    map->items[at].key = key;
    map->items[at].value = value;
    map->len++;
}

bool pd_propmap_insert(pd_propmap *map, uint16_t key, const pam_value *value) {
    bool existed = pd_propmap_contains(map, key);
    pd_propmap_insert_owned(map, key, pd_value_clone(value));
    return !existed;
}

bool pd_propmap_remove(pd_propmap *map, uint16_t key) {
    bool found;
    size_t at = position(map, key, &found);
    if (!found) {
        return false;
    }
    pd_value_release(&map->items[at].value);
    memmove(&map->items[at], &map->items[at + 1], sizeof(pam_property) * (map->len - at - 1));
    map->len--;
    return true;
}

pd_propmap pd_propmap_from_properties(const pam_property *properties, size_t count) {
    pd_propmap out = {NULL, 0, 0};
    for (size_t i = 0; i < count; i++) {
        pd_propmap_insert(&out, properties[i].key, &properties[i].value);
    }
    return out;
}

/* ---- view ---------------------------------------------------------------------- */

const pam_value *pd_props_raw(pd_props props, uint16_t key) {
    for (int i = 0; i < 3; i++) {
        if (props.overlays[i]) {
            const pam_value *value = pd_propmap_get(props.overlays[i], key);
            if (value) {
                return value;
            }
        }
    }
    return pd_propmap_get(props.base, key);
}

bool pd_props_number(pd_props props, uint16_t key, float *out) {
    const pam_value *value = pd_props_raw(props, key);
    if (value == NULL) {
        return false;
    }
    if (value->tag == PAM_VALUE_INTEGER) {
        *out = (float)value->u.integer;
        return true;
    }
    if (value->tag == PAM_VALUE_FLOAT && isfinite(value->u.number)) {
        *out = (float)value->u.number;
        return true;
    }
    return false;
}

float pd_props_number_or(pd_props props, uint16_t key, float fallback) {
    float value;
    return pd_props_number(props, key, &value) ? value : fallback;
}

bool pd_props_integer(pd_props props, uint16_t key, int64_t *out) {
    const pam_value *value = pd_props_raw(props, key);
    if (value == NULL) {
        return false;
    }
    switch (value->tag) {
    case PAM_VALUE_INTEGER: *out = value->u.integer; return true;
    case PAM_VALUE_FLOAT:
        if (!isfinite(value->u.number)) {
            return false;
        }
        *out = pd_f64_as_i64(value->u.number);
        return true;
    case PAM_VALUE_BOOLEAN: *out = value->boolean ? 1 : 0; return true;
    default: return false;
    }
}

int64_t pd_props_integer_or(pd_props props, uint16_t key, int64_t fallback) {
    int64_t value;
    return pd_props_integer(props, key, &value) ? value : fallback;
}

bool pd_props_flag(pd_props props, uint16_t key, bool *out) {
    const pam_value *value = pd_props_raw(props, key);
    if (value == NULL) {
        return false;
    }
    if (value->tag == PAM_VALUE_BOOLEAN) {
        *out = value->boolean != 0;
        return true;
    }
    if (value->tag == PAM_VALUE_INTEGER) {
        *out = value->u.integer != 0;
        return true;
    }
    return false;
}

bool pd_props_flag_or(pd_props props, uint16_t key, bool fallback) {
    bool value;
    return pd_props_flag(props, key, &value) ? value : fallback;
}

bool pd_props_text(pd_props props, uint16_t key, pd_str *out) {
    const pam_value *value = pd_props_raw(props, key);
    if (value == NULL || value->tag != PAM_VALUE_STRING) {
        return false;
    }
    *out = pd_str_make(value->length ? (const char *)value->u.bytes : "", value->length);
    return true;
}

pd_str pd_props_text_or_empty(pd_props props, uint16_t key) {
    pd_str text;
    return pd_props_text(props, key, &text) ? text : pd_str_make("", 0);
}

bool pd_props_bytes(pd_props props, uint16_t key, const uint8_t **data, size_t *length) {
    const pam_value *value = pd_props_raw(props, key);
    if (value == NULL || (value->tag != PAM_VALUE_BYTES && value->tag != PAM_VALUE_STRING)) {
        return false;
    }
    *data = value->length ? value->u.bytes : (const uint8_t *)"";
    *length = value->length;
    return true;
}

bool pd_props_color(pd_props props, uint16_t key, pd_color *out) {
    const pam_value *value = pd_props_raw(props, key);
    if (value == NULL || value->tag != PAM_VALUE_INTEGER) {
        return false;
    }
    *out = pd_color_from_wire(value->u.integer);
    return true;
}

pd_insets pd_props_padding(pd_props props) {
    float all = pd_props_number_or(props, PD_KEY_PADDING, 0.0f);
    float horizontal = pd_props_number_or(props, PD_KEY_PADDING_HORIZONTAL, all);
    float vertical = pd_props_number_or(props, PD_KEY_PADDING_VERTICAL, all);
    return pd_insets_new(pd_maxf(pd_props_number_or(props, PD_KEY_PADDING_LEFT, horizontal), 0.0f),
                         pd_maxf(pd_props_number_or(props, PD_KEY_PADDING_TOP, vertical), 0.0f),
                         pd_maxf(pd_props_number_or(props, PD_KEY_PADDING_RIGHT, horizontal), 0.0f),
                         pd_maxf(pd_props_number_or(props, PD_KEY_PADDING_BOTTOM, vertical), 0.0f));
}

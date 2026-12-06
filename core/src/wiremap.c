/* WireMap envelope (wiremap.rs). */
#include "pd_wiremap.h"

#include <stdlib.h>

const char *pd_wiremap_error_text(pd_wiremap_error error) {
    switch (error) {
    case PD_WIREMAP_TRUNCATED: return "wire map is truncated";
    case PD_WIREMAP_INVALID_KEY: return "wire map contains an invalid key";
    case PD_WIREMAP_DUPLICATE_KEY: return "wire map contains a duplicate key";
    case PD_WIREMAP_INVALID_VALUE: return "wire map contains an invalid value";
    case PD_WIREMAP_TRAILING_BYTES: return "wire map contains trailing bytes";
    case PD_WIREMAP_TOO_LARGE: return "wire map exceeds one mebibyte";
    default: return "";
    }
}

static bool valid_key(const char *key, size_t length) {
    if (length == 0 || length > 255) {
        return false;
    }
    unsigned char first = (unsigned char)key[0];
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)key[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

static void value_free(pd_wire_value *value) {
    free(value->data);
    value->data = NULL;
    value->length = 0;
}

void pd_wiremap_free(pd_wiremap *map) {
    for (size_t i = 0; i < map->len; i++) {
        free(map->entries[i].key);
        value_free(&map->entries[i].value);
    }
    free(map->entries);
    map->entries = NULL;
    map->len = map->cap = 0;
}

static bool value_equal(const pd_wire_value *a, const pd_wire_value *b) {
    if (a->tag != b->tag) {
        return false;
    }
    switch (a->tag) {
    case PD_WIRE_TEXT:
    case PD_WIRE_BYTES:
        return a->length == b->length && (a->length == 0 || memcmp(a->data, b->data, a->length) == 0);
    case PD_WIRE_INTEGER: return a->integer == b->integer;
    case PD_WIRE_FLOAT: return a->number == b->number;
    case PD_WIRE_BOOLEAN: return a->boolean == b->boolean;
    default: return false;
    }
}

bool pd_wiremap_equal(const pd_wiremap *left, const pd_wiremap *right) {
    if (left->len != right->len) {
        return false;
    }
    for (size_t i = 0; i < left->len; i++) {
        const pd_wire_entry *a = &left->entries[i], *b = &right->entries[i];
        if (a->key_len != b->key_len || memcmp(a->key, b->key, a->key_len) != 0 || !value_equal(&a->value, &b->value)) {
            return false;
        }
    }
    return true;
}

static int compare_key(const char *a, size_t alen, const char *b, size_t blen) {
    size_t n = alen < blen ? alen : blen;
    int c = n ? memcmp(a, b, n) : 0;
    if (c) {
        return c;
    }
    return alen < blen ? -1 : alen > blen ? 1 : 0;
}

static size_t find(const pd_wiremap *map, const char *key, size_t key_len, bool *found) {
    size_t low = 0, high = map->len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int c = compare_key(map->entries[mid].key, map->entries[mid].key_len, key, key_len);
        if (c == 0) {
            *found = true;
            return mid;
        }
        if (c < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = false;
    return low;
}

/* Inserts `value` (owned); returns false when the key already existed (the
 * old value is replaced). */
static bool put(pd_wiremap *map, const char *key, size_t key_len, pd_wire_value value) {
    bool found;
    size_t at = find(map, key, key_len, &found);
    if (found) {
        value_free(&map->entries[at].value);
        map->entries[at].value = value;
        return false;
    }
    if (map->len == map->cap) {
        map->cap = map->cap ? map->cap * 2 : 8;
        map->entries = pd_xrealloc(map->entries, sizeof(pd_wire_entry) * map->cap);
    }
    memmove(&map->entries[at + 1], &map->entries[at], sizeof(pd_wire_entry) * (map->len - at));
    map->entries[at].key = pd_xstrndup(key, key_len);
    map->entries[at].key_len = key_len;
    map->entries[at].value = value;
    map->len++;
    return true;
}

static void insert(pd_wiremap *map, const char *key, pd_wire_value value) {
    size_t key_len = strlen(key);
    if (!valid_key(key, key_len)) {
        value_free(&value);
        return;
    }
    if (value.tag == PD_WIRE_FLOAT && !isfinite(value.number)) {
        value.number = 0.0;
    }
    put(map, key, key_len, value);
}

static uint8_t *copy_bytes(const void *data, size_t length) {
    uint8_t *copy = pd_xmalloc(length + 1);
    if (length) {
        memcpy(copy, data, length);
    }
    copy[length] = 0;
    return copy;
}

void pd_wiremap_insert_text(pd_wiremap *map, const char *key, pd_str text) {
    pd_wire_value value = {PD_WIRE_TEXT, false, 0, 0.0, copy_bytes(text.ptr, text.len), text.len};
    insert(map, key, value);
}

void pd_wiremap_insert_integer(pd_wiremap *map, const char *key, int64_t integer) {
    pd_wire_value value = {PD_WIRE_INTEGER, false, integer, 0.0, NULL, 0};
    insert(map, key, value);
}

void pd_wiremap_insert_float(pd_wiremap *map, const char *key, double number) {
    pd_wire_value value = {PD_WIRE_FLOAT, false, 0, number, NULL, 0};
    insert(map, key, value);
}

void pd_wiremap_insert_boolean(pd_wiremap *map, const char *key, bool flag) {
    pd_wire_value value = {PD_WIRE_BOOLEAN, flag, 0, 0.0, NULL, 0};
    insert(map, key, value);
}

void pd_wiremap_insert_bytes(pd_wiremap *map, const char *key, const uint8_t *data, size_t length) {
    pd_wire_value value = {PD_WIRE_BYTES, false, 0, 0.0, copy_bytes(data, length), length};
    insert(map, key, value);
}

const pd_wire_value *pd_wiremap_get(const pd_wiremap *map, const char *key) {
    bool found;
    size_t at = find(map, key, strlen(key), &found);
    return found ? &map->entries[at].value : NULL;
}

bool pd_wiremap_text(const pd_wiremap *map, const char *key, pd_str *out) {
    const pd_wire_value *value = pd_wiremap_get(map, key);
    if (value == NULL || value->tag != PD_WIRE_TEXT) {
        return false;
    }
    *out = pd_str_make((const char *)value->data, value->length);
    return true;
}

bool pd_wiremap_integer(const pd_wiremap *map, const char *key, int64_t *out) {
    const pd_wire_value *value = pd_wiremap_get(map, key);
    if (value == NULL) {
        return false;
    }
    switch (value->tag) {
    case PD_WIRE_INTEGER: *out = value->integer; return true;
    case PD_WIRE_FLOAT: *out = pd_f64_as_i64(value->number); return true;
    case PD_WIRE_BOOLEAN: *out = value->boolean ? 1 : 0; return true;
    default: return false;
    }
}

bool pd_wiremap_number(const pd_wiremap *map, const char *key, double *out) {
    const pd_wire_value *value = pd_wiremap_get(map, key);
    if (value == NULL) {
        return false;
    }
    if (value->tag == PD_WIRE_INTEGER) {
        *out = (double)value->integer;
        return true;
    }
    if (value->tag == PD_WIRE_FLOAT) {
        *out = value->number;
        return true;
    }
    return false;
}

bool pd_wiremap_boolean(const pd_wiremap *map, const char *key, bool *out) {
    const pd_wire_value *value = pd_wiremap_get(map, key);
    if (value == NULL) {
        return false;
    }
    if (value->tag == PD_WIRE_BOOLEAN) {
        *out = value->boolean;
        return true;
    }
    if (value->tag == PD_WIRE_INTEGER) {
        *out = value->integer != 0;
        return true;
    }
    return false;
}

bool pd_wiremap_bytes(const pd_wiremap *map, const char *key, const uint8_t **data, size_t *length) {
    const pd_wire_value *value = pd_wiremap_get(map, key);
    if (value == NULL || (value->tag != PD_WIRE_BYTES && value->tag != PD_WIRE_TEXT)) {
        return false;
    }
    *data = value->data;
    *length = value->length;
    return true;
}

/* ---- encoding ---------------------------------------------------------------------- */

typedef struct buffer {
    uint8_t *data;
    size_t len, cap;
} buffer;

static void put_bytes(buffer *b, const void *bytes, size_t length) {
    if (b->len + length > b->cap) {
        size_t capacity = b->cap ? b->cap * 2 : 64;
        while (capacity < b->len + length) {
            capacity *= 2;
        }
        b->data = pd_xrealloc(b->data, capacity);
        b->cap = capacity;
    }
    if (length) {
        memcpy(b->data + b->len, bytes, length);
    }
    b->len += length;
}

static void put_u8(buffer *b, uint8_t v) { put_bytes(b, &v, 1); }
static void put_u16(buffer *b, uint16_t v) {
    uint8_t out[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    put_bytes(b, out, 2);
}
static void put_u32(buffer *b, uint32_t v) {
    uint8_t out[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    put_bytes(b, out, 4);
}
static void put_u64(buffer *b, uint64_t v) {
    uint8_t out[8];
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(v >> (8 * i));
    }
    put_bytes(b, out, 8);
}

uint8_t *pd_wiremap_encode(const pd_wiremap *map, size_t *length) {
    buffer b = {NULL, 0, 0};
    put_bytes(&b, NULL, 0);
    size_t count = map->len > UINT16_MAX ? UINT16_MAX : map->len;
    put_u16(&b, (uint16_t)count);
    for (size_t i = 0; i < count; i++) {
        const pd_wire_entry *entry = &map->entries[i];
        put_u16(&b, (uint16_t)entry->key_len);
        put_bytes(&b, entry->key, entry->key_len);
        const pd_wire_value *value = &entry->value;
        switch (value->tag) {
        case PD_WIRE_TEXT:
            put_u8(&b, 1);
            put_u32(&b, (uint32_t)value->length);
            put_bytes(&b, value->data, value->length);
            break;
        case PD_WIRE_INTEGER:
            put_u8(&b, 2);
            put_u64(&b, (uint64_t)value->integer);
            break;
        case PD_WIRE_FLOAT:
            put_u8(&b, 3);
            put_u64(&b, pd_f64_bits(value->number));
            break;
        case PD_WIRE_BOOLEAN:
            put_u8(&b, 4);
            put_u8(&b, value->boolean ? 1 : 0);
            break;
        default:
            put_u8(&b, 5);
            put_u32(&b, (uint32_t)value->length);
            put_bytes(&b, value->data, value->length);
            break;
        }
    }
    *length = b.len;
    if (b.data == NULL) {
        b.data = pd_xmalloc(1);
    }
    return b.data;
}

typedef struct reader {
    const uint8_t *bytes;
    size_t len;
    size_t offset;
} reader;

static bool take(reader *r, size_t length, const uint8_t **out) {
    if (length > r->len - r->offset) {
        return false;
    }
    *out = r->bytes + r->offset;
    r->offset += length;
    return true;
}

static bool read_u8(reader *r, uint8_t *out) {
    const uint8_t *p;
    if (!take(r, 1, &p)) {
        return false;
    }
    *out = p[0];
    return true;
}

static bool read_u16(reader *r, uint16_t *out) {
    const uint8_t *p;
    if (!take(r, 2, &p)) {
        return false;
    }
    *out = (uint16_t)(p[0] | (p[1] << 8));
    return true;
}

static bool read_u32(reader *r, uint32_t *out) {
    const uint8_t *p;
    if (!take(r, 4, &p)) {
        return false;
    }
    *out = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return true;
}

static bool read_u64(reader *r, uint64_t *out) {
    const uint8_t *p;
    if (!take(r, 8, &p)) {
        return false;
    }
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) {
        v = (v << 8) | p[i];
    }
    *out = v;
    return true;
}

pd_wiremap_error pd_wiremap_decode(const uint8_t *payload, size_t length, pd_wiremap *out) {
    memset(out, 0, sizeof *out);
    if (length > PD_MAX_WIRE_MAP_BYTES) {
        return PD_WIREMAP_TOO_LARGE;
    }
    reader r = {payload, length, 0};
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_error error = PD_WIREMAP_OK;
    uint16_t count;
    if (!read_u16(&r, &count)) {
        return PD_WIREMAP_TRUNCATED;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint16_t key_length;
        const uint8_t *key;
        if (!read_u16(&r, &key_length) || !take(&r, key_length, &key)) {
            error = PD_WIREMAP_TRUNCATED;
            goto fail;
        }
        if (!pd_utf8_valid((const char *)key, key_length) || !valid_key((const char *)key, key_length)) {
            error = PD_WIREMAP_INVALID_KEY;
            goto fail;
        }
        uint8_t tag;
        if (!read_u8(&r, &tag)) {
            error = PD_WIREMAP_TRUNCATED;
            goto fail;
        }
        pd_wire_value value = {0, false, 0, 0.0, NULL, 0};
        value.tag = tag;
        switch (tag) {
        case 1:
        case 5: {
            uint32_t n;
            const uint8_t *data;
            if (!read_u32(&r, &n) || !take(&r, n, &data)) {
                error = PD_WIREMAP_TRUNCATED;
                goto fail;
            }
            if (tag == 1 && !pd_utf8_valid((const char *)data, n)) {
                error = PD_WIREMAP_INVALID_VALUE;
                goto fail;
            }
            value.data = copy_bytes(data, n);
            value.length = n;
            break;
        }
        case 2: {
            uint64_t v;
            if (!read_u64(&r, &v)) {
                error = PD_WIREMAP_TRUNCATED;
                goto fail;
            }
            value.integer = (int64_t)v;
            break;
        }
        case 3: {
            uint64_t v;
            if (!read_u64(&r, &v)) {
                error = PD_WIREMAP_TRUNCATED;
                goto fail;
            }
            value.number = pd_f64_from_bits(v);
            if (!isfinite(value.number)) {
                error = PD_WIREMAP_INVALID_VALUE;
                goto fail;
            }
            break;
        }
        case 4: {
            uint8_t flag;
            if (!read_u8(&r, &flag)) {
                error = PD_WIREMAP_TRUNCATED;
                goto fail;
            }
            if (flag > 1) {
                error = PD_WIREMAP_INVALID_VALUE;
                goto fail;
            }
            value.boolean = flag == 1;
            break;
        }
        default: error = PD_WIREMAP_INVALID_VALUE; goto fail;
        }
        if (!put(&map, (const char *)key, key_length, value)) {
            error = PD_WIREMAP_DUPLICATE_KEY;
            goto fail;
        }
    }
    if (r.offset != length) {
        error = PD_WIREMAP_TRAILING_BYTES;
        goto fail;
    }
    *out = map;
    return PD_WIREMAP_OK;
fail:
    pd_wiremap_free(&map);
    return error;
}

bool pd_decode_string_list(const uint8_t *payload, size_t length, pd_string_list *out) {
    out->items = NULL;
    out->len = 0;
    reader r = {payload, length, 0};
    uint32_t count;
    if (!read_u32(&r, &count) || count > 100000) {
        return false;
    }
    size_t cap = 0;
    pd_string_list list = {NULL, 0};
    for (uint32_t i = 0; i < count; i++) {
        uint32_t n;
        const uint8_t *data;
        if (!read_u32(&r, &n) || !take(&r, n, &data) || !pd_utf8_valid((const char *)data, n)) {
            pd_string_list_free(&list);
            return false;
        }
        pd_str item = pd_str_make(pd_xstrndup((const char *)data, n), n);
        PD_VEC_PUSH(list.items, list.len, cap, item);
    }
    if (r.offset != length) {
        pd_string_list_free(&list);
        return false;
    }
    *out = list;
    return true;
}

void pd_string_list_free(pd_string_list *list) {
    for (size_t i = 0; i < list->len; i++) {
        free((void *)list->items[i].ptr);
    }
    free(list->items);
    list->items = NULL;
    list->len = 0;
}

uint8_t *pd_encode_string_list(const pd_str *items, size_t count, size_t *length) {
    buffer b = {NULL, 0, 0};
    put_u32(&b, (uint32_t)count);
    for (size_t i = 0; i < count; i++) {
        put_u32(&b, (uint32_t)items[i].len);
        put_bytes(&b, items[i].ptr, items[i].len);
    }
    *length = b.len;
    return b.data;
}

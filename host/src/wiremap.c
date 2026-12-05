#include "wiremap_assumed.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

const char *pam_wiremap_error_text(pam_wiremap_error error) {
    switch (error) {
    case PAM_WIREMAP_OK: return "ok";
    case PAM_WIREMAP_TRUNCATED: return "wire map is truncated";
    case PAM_WIREMAP_INVALID_KEY: return "wire map contains an invalid key";
    case PAM_WIREMAP_DUPLICATE_KEY: return "wire map contains a duplicate key";
    case PAM_WIREMAP_INVALID_VALUE: return "wire map contains an invalid value";
    case PAM_WIREMAP_TRAILING_BYTES: return "wire map contains trailing bytes";
    case PAM_WIREMAP_TOO_LARGE: return "wire map exceeds one mebibyte";
    }
    return "wire map error";
}

static bool valid_key(const char *key, size_t length) {
    if (length == 0 || length > 255) return false;
    uint8_t first = (uint8_t)key[0];
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) return false;
    for (size_t index = 0; index < length; index++) {
        uint8_t c = (uint8_t)key[index];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

static int compare_key(const char *left, const char *right) { return strcmp(left, right); }

/* Index of `key`, or where it would be inserted (negative: -(index+1)). */
static long find(const pam_wiremap *map, const char *key) {
    size_t low = 0, high = map->count;
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = compare_key(map->entries[middle].key, key);
        if (order == 0) return (long)middle;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return -(long)low - 1;
}

static void clear_entry(pam_wire_entry *entry) {
    if (entry->tag == PAM_WIRE_TEXT || entry->tag == PAM_WIRE_BYTES) free(entry->text.data);
}

static pam_wire_entry *slot(pam_wiremap *map, const char *key) {
    long at = find(map, key);
    if (at >= 0) {
        clear_entry(&map->entries[at]);
        return &map->entries[at];
    }
    size_t index = (size_t)(-at - 1);
    map->entries = pam_xrealloc(map->entries, (map->count + 1) * sizeof *map->entries);
    memmove(&map->entries[index + 1], &map->entries[index], (map->count - index) * sizeof *map->entries);
    map->count++;
    pam_wire_entry *entry = &map->entries[index];
    memset(entry, 0, sizeof *entry);
    entry->key = pam_strdup(key);
    return entry;
}

void pam_wiremap_set_text(pam_wiremap *map, const char *key, const char *text, size_t length) {
    if (!valid_key(key, strlen(key))) return;
    pam_wire_entry *entry = slot(map, key);
    entry->tag = PAM_WIRE_TEXT;
    entry->text.data = pam_strndup(text, length);
    entry->text.length = length;
}

void pam_wiremap_set_str(pam_wiremap *map, const char *key, const char *text) {
    pam_wiremap_set_text(map, key, text, strlen(text));
}

void pam_wiremap_set_bytes(pam_wiremap *map, const char *key, const void *bytes, size_t length) {
    if (!valid_key(key, strlen(key))) return;
    pam_wire_entry *entry = slot(map, key);
    entry->tag = PAM_WIRE_BYTES;
    entry->text.data = pam_strndup(bytes, length);
    entry->text.length = length;
}

void pam_wiremap_set_integer(pam_wiremap *map, const char *key, int64_t value) {
    if (!valid_key(key, strlen(key))) return;
    pam_wire_entry *entry = slot(map, key);
    entry->tag = PAM_WIRE_INTEGER;
    entry->integer = value;
}

void pam_wiremap_set_float(pam_wiremap *map, const char *key, double value) {
    if (!valid_key(key, strlen(key))) return;
    pam_wire_entry *entry = slot(map, key);
    entry->tag = PAM_WIRE_FLOAT;
    entry->number = isfinite(value) ? value : 0.0;
}

void pam_wiremap_set_boolean(pam_wiremap *map, const char *key, bool value) {
    if (!valid_key(key, strlen(key))) return;
    pam_wire_entry *entry = slot(map, key);
    entry->tag = PAM_WIRE_BOOLEAN;
    entry->boolean = value;
}

void pam_wiremap_free(pam_wiremap *map) {
    for (size_t index = 0; index < map->count; index++) {
        clear_entry(&map->entries[index]);
        free(map->entries[index].key);
    }
    free(map->entries);
    map->entries = NULL;
    map->count = 0;
}

static void put16(pam_buf *output, uint16_t value) {
    uint8_t bytes[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
    pam_buf_append(output, bytes, 2);
}

static void put32(pam_buf *output, uint32_t value) {
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    pam_buf_append(output, bytes, 4);
}

static void put64(pam_buf *output, uint64_t value) {
    uint8_t bytes[8];
    for (int index = 0; index < 8; index++) bytes[index] = (uint8_t)(value >> (8 * index));
    pam_buf_append(output, bytes, 8);
}

void pam_wiremap_encode(const pam_wiremap *map, pam_buf *output) {
    uint16_t count = map->count > 0xffff ? 0xffff : (uint16_t)map->count;
    put16(output, count);
    for (size_t index = 0; index < count; index++) {
        const pam_wire_entry *entry = &map->entries[index];
        size_t key_length = strlen(entry->key);
        put16(output, (uint16_t)key_length);
        pam_buf_append(output, entry->key, key_length);
        pam_buf_push(output, (uint8_t)entry->tag);
        switch (entry->tag) {
        case PAM_WIRE_TEXT:
        case PAM_WIRE_BYTES:
            put32(output, (uint32_t)entry->text.length);
            pam_buf_append(output, entry->text.data, entry->text.length);
            break;
        case PAM_WIRE_INTEGER: put64(output, (uint64_t)entry->integer); break;
        case PAM_WIRE_FLOAT: {
            uint64_t bits;
            memcpy(&bits, &entry->number, sizeof bits);
            put64(output, bits);
            break;
        }
        case PAM_WIRE_BOOLEAN: pam_buf_push(output, entry->boolean ? 1 : 0); break;
        }
    }
}

typedef struct reader {
    const uint8_t *bytes;
    size_t length, offset;
} reader;

static bool take(reader *r, size_t count, const uint8_t **out) {
    if (count > r->length - r->offset) return false;
    *out = r->bytes + r->offset;
    r->offset += count;
    return true;
}

static bool get_u64(reader *r, size_t width, uint64_t *out) {
    const uint8_t *bytes;
    if (!take(r, width, &bytes)) return false;
    uint64_t value = 0;
    for (size_t index = 0; index < width; index++) value |= (uint64_t)bytes[index] << (8 * index);
    *out = value;
    return true;
}

pam_wiremap_error pam_wiremap_decode(const uint8_t *payload, size_t length, pam_wiremap *map) {
    memset(map, 0, sizeof *map);
    if (length > PAM_WIREMAP_MAX_BYTES) return PAM_WIREMAP_TOO_LARGE;
    reader r = {payload, length, 0};
    uint64_t count;
    pam_wiremap_error error = PAM_WIREMAP_OK;
    if (!get_u64(&r, 2, &count)) return PAM_WIREMAP_TRUNCATED;
    for (uint64_t item = 0; item < count; item++) {
        uint64_t key_length;
        const uint8_t *key_bytes;
        if (!get_u64(&r, 2, &key_length) || !take(&r, (size_t)key_length, &key_bytes)) {
            error = PAM_WIREMAP_TRUNCATED;
            break;
        }
        if (!pam_utf8_valid(key_bytes, (size_t)key_length) || !valid_key((const char *)key_bytes, (size_t)key_length)) {
            error = PAM_WIREMAP_INVALID_KEY;
            break;
        }
        char *key = pam_strndup((const char *)key_bytes, (size_t)key_length);
        const uint8_t *tag_byte;
        if (!take(&r, 1, &tag_byte)) {
            free(key);
            error = PAM_WIREMAP_TRUNCATED;
            break;
        }
        pam_wire_entry entry = {0};
        entry.tag = (pam_wire_tag)*tag_byte;
        uint64_t value;
        const uint8_t *data;
        switch (*tag_byte) {
        case 1:
        case 5:
            if (!get_u64(&r, 4, &value) || !take(&r, (size_t)value, &data)) {
                error = PAM_WIREMAP_TRUNCATED;
                break;
            }
            if (*tag_byte == 1 && !pam_utf8_valid(data, (size_t)value)) {
                error = PAM_WIREMAP_INVALID_VALUE;
                break;
            }
            entry.text.data = pam_strndup((const char *)data, (size_t)value);
            entry.text.length = (size_t)value;
            break;
        case 2:
            if (!get_u64(&r, 8, &value)) error = PAM_WIREMAP_TRUNCATED;
            else entry.integer = (int64_t)value;
            break;
        case 3:
            if (!get_u64(&r, 8, &value)) {
                error = PAM_WIREMAP_TRUNCATED;
            } else {
                memcpy(&entry.number, &value, sizeof value);
                if (!isfinite(entry.number)) error = PAM_WIREMAP_INVALID_VALUE;
            }
            break;
        case 4:
            if (!take(&r, 1, &data)) error = PAM_WIREMAP_TRUNCATED;
            else if (*data > 1) error = PAM_WIREMAP_INVALID_VALUE;
            else entry.boolean = *data == 1;
            break;
        default: error = PAM_WIREMAP_INVALID_VALUE; break;
        }
        if (error) {
            free(key);
            break;
        }
        if (find(map, key) >= 0) {
            free(key);
            clear_entry(&entry);
            error = PAM_WIREMAP_DUPLICATE_KEY;
            break;
        }
        pam_wire_entry *target = slot(map, key);
        free(key);
        char *stored_key = target->key;
        *target = entry;
        target->key = stored_key;
    }
    if (!error && r.offset != length) error = PAM_WIREMAP_TRAILING_BYTES;
    if (error) pam_wiremap_free(map);
    return error;
}

pam_wiremap_error pam_wiremap_request(const uint8_t *payload, size_t length, pam_wiremap *map) {
    if (length == 0) {
        memset(map, 0, sizeof *map);
        return PAM_WIREMAP_OK;
    }
    return pam_wiremap_decode(payload, length, map);
}

const pam_wire_entry *pam_wiremap_get(const pam_wiremap *map, const char *key) {
    long at = find(map, key);
    return at >= 0 ? &map->entries[at] : NULL;
}

const char *pam_wiremap_text(const pam_wiremap *map, const char *key, size_t *length) {
    const pam_wire_entry *entry = pam_wiremap_get(map, key);
    if (!entry || entry->tag != PAM_WIRE_TEXT) return NULL;
    if (length) *length = entry->text.length;
    return entry->text.data;
}

bool pam_wiremap_integer(const pam_wiremap *map, const char *key, int64_t *output) {
    const pam_wire_entry *entry = pam_wiremap_get(map, key);
    if (!entry) return false;
    switch (entry->tag) {
    case PAM_WIRE_INTEGER: *output = entry->integer; return true;
    case PAM_WIRE_FLOAT: {
        /* Rust's saturating `as i64`. */
        double value = entry->number;
        *output = isnan(value) ? 0 : value >= 9223372036854775807.0 ? INT64_MAX
                                    : value <= -9223372036854775808.0 ? INT64_MIN
                                                                       : (int64_t)value;
        return true;
    }
    case PAM_WIRE_BOOLEAN: *output = entry->boolean; return true;
    default: return false;
    }
}

bool pam_wiremap_boolean(const pam_wiremap *map, const char *key, bool *output) {
    const pam_wire_entry *entry = pam_wiremap_get(map, key);
    if (!entry) return false;
    if (entry->tag == PAM_WIRE_BOOLEAN) {
        *output = entry->boolean;
        return true;
    }
    if (entry->tag == PAM_WIRE_INTEGER) {
        *output = entry->integer != 0;
        return true;
    }
    return false;
}

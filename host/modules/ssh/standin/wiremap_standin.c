/* Stand-in for stage 5a's C WireMap (see assumed/pam_wiremap_assumed.h): a
 * port of crates/pam-desktop-ui/src/wiremap.rs, used only to build and test
 * the ssh module before the real one lands. */
#include "pam_wiremap_assumed.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { TEXT = 1, INTEGER = 2, FLOAT = 3, BOOLEAN = 4, BYTES = 5 };

typedef struct {
    char *key;
    int tag;
    int64_t integer;
    double number;
    bool flag;
    uint8_t *data; /* text or bytes */
    size_t length;
} entry;

struct pam_wiremap {
    entry *entries;
    size_t count, capacity;
};

static bool valid_key(const char *key, size_t length)
{
    if (length == 0 || length > 255)
        return false;
    unsigned char first = (unsigned char)key[0];
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z')))
        return false;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)key[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    return true;
}

pam_wiremap *pam_wiremap_new(void) { return calloc(1, sizeof(pam_wiremap)); }

static void clear_entry(entry *e)
{
    free(e->key);
    free(e->data);
}

void pam_wiremap_free(pam_wiremap *map)
{
    if (!map)
        return;
    for (size_t i = 0; i < map->count; i++)
        clear_entry(&map->entries[i]);
    free(map->entries);
    free(map);
}

static int compare(const char *a, const char *b) { return strcmp(a, b); }

/* index of key, or -(insertion point) - 1 */
static long find(const pam_wiremap *map, const char *key)
{
    size_t lo = 0, hi = map->count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = compare(map->entries[mid].key, key);
        if (c == 0)
            return (long)mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return -(long)lo - 1;
}

static const entry *get(const pam_wiremap *map, const char *key)
{
    long at = find(map, key);
    return at >= 0 ? &map->entries[at] : NULL;
}

/* takes ownership of e's buffers; replaces existing */
static bool put(pam_wiremap *map, entry e)
{
    long at = find(map, e.key);
    if (at >= 0) {
        clear_entry(&map->entries[at]);
        map->entries[at] = e;
        return true;
    }
    size_t index = (size_t)(-(at + 1));
    if (map->count == map->capacity) {
        size_t capacity = map->capacity ? map->capacity * 2 : 8;
        entry *grown = realloc(map->entries, capacity * sizeof(entry));
        if (!grown) {
            clear_entry(&e);
            return false;
        }
        map->entries = grown;
        map->capacity = capacity;
    }
    memmove(&map->entries[index + 1], &map->entries[index], (map->count - index) * sizeof(entry));
    map->entries[index] = e;
    map->count++;
    return true;
}

static bool start(entry *e, const char *key, int tag)
{
    size_t length = strlen(key);
    memset(e, 0, sizeof(*e));
    if (!valid_key(key, length))
        return false;
    e->key = malloc(length + 1);
    if (!e->key)
        return false;
    memcpy(e->key, key, length + 1);
    e->tag = tag;
    return true;
}

static bool with_data(pam_wiremap *map, const char *key, int tag, const void *data, size_t length)
{
    entry e;
    if (!start(&e, key, tag))
        return false;
    e.data = malloc(length ? length : 1);
    if (!e.data) {
        free(e.key);
        return false;
    }
    if (length)
        memcpy(e.data, data, length);
    e.length = length;
    return put(map, e);
}

bool pam_wiremap_insert_text(pam_wiremap *map, const char *key, const char *text, size_t length)
{
    return with_data(map, key, TEXT, text, length);
}

bool pam_wiremap_insert_bytes(pam_wiremap *map, const char *key, const uint8_t *bytes, size_t length)
{
    return with_data(map, key, BYTES, bytes, length);
}

bool pam_wiremap_insert_integer(pam_wiremap *map, const char *key, int64_t value)
{
    entry e;
    if (!start(&e, key, INTEGER))
        return false;
    e.integer = value;
    return put(map, e);
}

bool pam_wiremap_insert_boolean(pam_wiremap *map, const char *key, bool value)
{
    entry e;
    if (!start(&e, key, BOOLEAN))
        return false;
    e.flag = value;
    return put(map, e);
}

/* test support: floats */
bool pam_wiremap_insert_float(pam_wiremap *map, const char *key, double value);
bool pam_wiremap_insert_float(pam_wiremap *map, const char *key, double value)
{
    entry e;
    if (!start(&e, key, FLOAT))
        return false;
    e.number = isfinite(value) ? value : 0.0;
    return put(map, e);
}

bool pam_wiremap_has(const pam_wiremap *map, const char *key) { return get(map, key) != NULL; }

bool pam_wiremap_text(const pam_wiremap *map, const char *key, const char **text, size_t *length)
{
    const entry *e = get(map, key);
    if (!e || e->tag != TEXT)
        return false;
    *text = (const char *)e->data;
    *length = e->length;
    return true;
}

static int64_t saturate(double value)
{
    if (isnan(value))
        return 0;
    if (value >= 9223372036854775807.0)
        return INT64_MAX;
    if (value <= -9223372036854775808.0)
        return INT64_MIN;
    return (int64_t)value;
}

bool pam_wiremap_integer(const pam_wiremap *map, const char *key, int64_t *value)
{
    const entry *e = get(map, key);
    if (!e)
        return false;
    switch (e->tag) {
    case INTEGER: *value = e->integer; return true;
    case FLOAT: *value = saturate(e->number); return true;
    case BOOLEAN: *value = e->flag ? 1 : 0; return true;
    default: return false;
    }
}

bool pam_wiremap_boolean(const pam_wiremap *map, const char *key, bool *value)
{
    const entry *e = get(map, key);
    if (!e)
        return false;
    if (e->tag == BOOLEAN) {
        *value = e->flag;
        return true;
    }
    if (e->tag == INTEGER) {
        *value = e->integer != 0;
        return true;
    }
    return false;
}

bool pam_wiremap_bytes(const pam_wiremap *map, const char *key, const uint8_t **bytes, size_t *length)
{
    const entry *e = get(map, key);
    if (!e || (e->tag != BYTES && e->tag != TEXT))
        return false;
    *bytes = e->data;
    *length = e->length;
    return true;
}

typedef struct {
    uint8_t *data;
    size_t length, capacity;
    bool failed;
} buffer;

static void append(buffer *b, const void *data, size_t length)
{
    if (b->failed)
        return;
    if (b->length + length > b->capacity) {
        size_t capacity = b->capacity ? b->capacity : 64;
        while (capacity < b->length + length)
            capacity *= 2;
        uint8_t *grown = realloc(b->data, capacity);
        if (!grown) {
            b->failed = true;
            return;
        }
        b->data = grown;
        b->capacity = capacity;
    }
    memcpy(b->data + b->length, data, length);
    b->length += length;
}

static void le(buffer *b, uint64_t value, int bytes)
{
    uint8_t out[8];
    for (int i = 0; i < bytes; i++)
        out[i] = (uint8_t)(value >> (8 * i));
    append(b, out, (size_t)bytes);
}

uint8_t *pam_wiremap_encode(const pam_wiremap *map, size_t *length)
{
    buffer b = {0};
    size_t count = map->count > 65535 ? 65535 : map->count;
    le(&b, count, 2);
    for (size_t i = 0; i < count; i++) {
        const entry *e = &map->entries[i];
        size_t key_length = strlen(e->key);
        le(&b, key_length, 2);
        append(&b, e->key, key_length);
        uint8_t tag = (uint8_t)e->tag;
        append(&b, &tag, 1);
        switch (e->tag) {
        case TEXT:
        case BYTES:
            le(&b, (uint32_t)e->length, 4);
            append(&b, e->data, e->length);
            break;
        case INTEGER: le(&b, (uint64_t)e->integer, 8); break;
        case FLOAT: {
            uint64_t bits;
            memcpy(&bits, &e->number, 8);
            le(&b, bits, 8);
            break;
        }
        case BOOLEAN: {
            uint8_t flag = e->flag ? 1 : 0;
            append(&b, &flag, 1);
            break;
        }
        }
    }
    if (b.failed) {
        free(b.data);
        return NULL;
    }
    if (!b.data)
        b.data = malloc(1);
    *length = b.length;
    return b.data;
}

typedef struct {
    const uint8_t *bytes;
    size_t length, offset;
} reader;

static const uint8_t *take(reader *r, size_t n)
{
    if (n > r->length - r->offset)
        return NULL;
    const uint8_t *at = r->bytes + r->offset;
    r->offset += n;
    return at;
}

static bool utf8_valid(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        size_t extra;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
        else return false;
        if (i + extra >= n)
            return false;
        for (size_t k = 1; k <= extra; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += extra + 1;
    }
    return true;
}

pam_wiremap *pam_wiremap_decode(const uint8_t *payload, size_t length, const char **error)
{
    static const char *truncated = "wire map is truncated";
    if (length > PAM_WIRE_MAP_MAX_BYTES) {
        *error = "wire map exceeds one mebibyte";
        return NULL;
    }
    reader r = {payload, length, 0};
    pam_wiremap *map = pam_wiremap_new();
    if (!map) {
        *error = "out of memory";
        return NULL;
    }
    const uint8_t *p = take(&r, 2);
    if (!p) {
        *error = truncated;
        goto fail;
    }
    size_t count = (size_t)p[0] | ((size_t)p[1] << 8);
    for (size_t i = 0; i < count; i++) {
        if (!(p = take(&r, 2))) { *error = truncated; goto fail; }
        size_t key_length = (size_t)p[0] | ((size_t)p[1] << 8);
        const uint8_t *key = take(&r, key_length);
        if (!key) { *error = truncated; goto fail; }
        if (!utf8_valid(key, key_length) || !valid_key((const char *)key, key_length)) {
            *error = "wire map contains an invalid key";
            goto fail;
        }
        char name[256];
        memcpy(name, key, key_length);
        name[key_length] = 0;
        if (!(p = take(&r, 1))) { *error = truncated; goto fail; }
        uint8_t tag = p[0];
        entry e;
        bool ok = true;
        switch (tag) {
        case TEXT:
        case BYTES: {
            if (!(p = take(&r, 4))) { *error = truncated; goto fail; }
            size_t n = (size_t)p[0] | ((size_t)p[1] << 8) | ((size_t)p[2] << 16) | ((size_t)p[3] << 24);
            const uint8_t *data = take(&r, n);
            if (!data) { *error = truncated; goto fail; }
            if (tag == TEXT && !utf8_valid(data, n)) {
                *error = "wire map contains an invalid value";
                goto fail;
            }
            if (get(map, name)) { *error = "wire map contains a duplicate key"; goto fail; }
            ok = with_data(map, name, tag, data, n);
            break;
        }
        case INTEGER:
        case FLOAT: {
            if (!(p = take(&r, 8))) { *error = truncated; goto fail; }
            uint64_t bits = 0;
            for (int k = 7; k >= 0; k--)
                bits = (bits << 8) | p[k];
            if (get(map, name)) { *error = "wire map contains a duplicate key"; goto fail; }
            if (!start(&e, name, tag)) { ok = false; break; }
            if (tag == INTEGER)
                e.integer = (int64_t)bits;
            else {
                memcpy(&e.number, &bits, 8);
                if (!isfinite(e.number)) {
                    free(e.key);
                    *error = "wire map contains an invalid value";
                    goto fail;
                }
            }
            ok = put(map, e);
            break;
        }
        case BOOLEAN: {
            if (!(p = take(&r, 1))) { *error = truncated; goto fail; }
            if (p[0] > 1) { *error = "wire map contains an invalid value"; goto fail; }
            if (get(map, name)) { *error = "wire map contains a duplicate key"; goto fail; }
            ok = pam_wiremap_insert_boolean(map, name, p[0] == 1);
            break;
        }
        default:
            *error = "wire map contains an invalid value";
            goto fail;
        }
        if (!ok) {
            *error = "out of memory";
            goto fail;
        }
    }
    if (r.offset != length) {
        *error = "wire map contains trailing bytes";
        goto fail;
    }
    return map;
fail:
    pam_wiremap_free(map);
    return NULL;
}

/* SipHash-1-3 as Rust's DefaultHasher, and hashbrown's RawTable layout for
 * IdMap (see pd_hash.h). */
#include "pd_hash.h"

#include <stdlib.h>

/* ---- SipHash-1-3 ------------------------------------------------------------------ */

static inline uint64_t rotl(uint64_t x, int b) { return (x << b) | (x >> (64 - b)); }

#define SIPROUND(v0, v1, v2, v3)                                                                   \
    do {                                                                                           \
        v0 += v1;                                                                                  \
        v1 = rotl(v1, 13);                                                                         \
        v1 ^= v0;                                                                                  \
        v0 = rotl(v0, 32);                                                                         \
        v2 += v3;                                                                                  \
        v3 = rotl(v3, 16);                                                                         \
        v3 ^= v2;                                                                                  \
        v0 += v3;                                                                                  \
        v3 = rotl(v3, 21);                                                                         \
        v3 ^= v0;                                                                                  \
        v2 += v1;                                                                                  \
        v1 = rotl(v1, 17);                                                                         \
        v1 ^= v2;                                                                                  \
        v2 = rotl(v2, 32);                                                                         \
    } while (0)

void pd_sip13_init(pd_sip13 *h) {
    h->v0 = 0x736f6d6570736575ULL;
    h->v1 = 0x646f72616e646f6dULL;
    h->v2 = 0x6c7967656e657261ULL;
    h->v3 = 0x7465646279746573ULL;
    h->tail = 0;
    h->ntail = 0;
    h->length = 0;
}

static void compress(pd_sip13 *h, uint64_t m) {
    h->v3 ^= m;
    SIPROUND(h->v0, h->v1, h->v2, h->v3);
    h->v0 ^= m;
}

void pd_sip13_write(pd_sip13 *h, const void *bytes, size_t length) {
    const uint8_t *p = bytes;
    h->length += length;
    for (size_t i = 0; i < length; i++) {
        h->tail |= (uint64_t)p[i] << (8 * h->ntail);
        h->ntail++;
        if (h->ntail == 8) {
            compress(h, h->tail);
            h->tail = 0;
            h->ntail = 0;
        }
    }
}

uint64_t pd_sip13_finish(const pd_sip13 *h) {
    uint64_t v0 = h->v0, v1 = h->v1, v2 = h->v2, v3 = h->v3;
    uint64_t b = (((uint64_t)h->length & 0xff) << 56) | h->tail;
    v3 ^= b;
    SIPROUND(v0, v1, v2, v3);
    v0 ^= b;
    v2 ^= 0xff;
    SIPROUND(v0, v1, v2, v3);
    SIPROUND(v0, v1, v2, v3);
    SIPROUND(v0, v1, v2, v3);
    return v0 ^ v1 ^ v2 ^ v3;
}

void pd_hash_u16(pd_sip13 *h, uint16_t v) {
    uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    pd_sip13_write(h, b, 2);
}

void pd_hash_u32(pd_sip13 *h, uint32_t v) {
    uint8_t b[4];
    for (int i = 0; i < 4; i++) {
        b[i] = (uint8_t)(v >> (8 * i));
    }
    pd_sip13_write(h, b, 4);
}

void pd_hash_u64(pd_sip13 *h, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) {
        b[i] = (uint8_t)(v >> (8 * i));
    }
    pd_sip13_write(h, b, 8);
}

void pd_hash_str(pd_sip13 *h, pd_str text) {
    pd_sip13_write(h, text.ptr, text.len);
    pd_hash_u8(h, 0xff);
}

/* ---- IdMap (hashbrown RawTable) ---------------------------------------------------- */

#define W PD_GROUP_WIDTH
#define EMPTY 0xFF
#define DELETED 0x80

static const uint8_t EMPTY_GROUP[W] = {
    EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
#if W == 16
    EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY, EMPTY,
#endif
};

/* `IdHasher::write_u64`: the id folded, never hashed again. */
static inline uint64_t id_hash(uint64_t key) { return key ^ (key >> 32); }
static inline uint8_t tag_of(uint64_t hash) { return (uint8_t)((hash >> 57) & 0x7f); }
static inline bool is_full(uint8_t ctrl) { return (ctrl & 0x80) == 0; }

static inline const uint8_t *ctrl_at(const pd_idmap *map, size_t index) {
    return map->ctrl ? map->ctrl + index : EMPTY_GROUP;
}

/* Bit masks over one group, bit i = byte i (SSE2 on x86_64, as hashbrown). */
#if W == 16 && defined(__SSE2__)
#include <emmintrin.h>
static inline uint32_t match_tag(const uint8_t *group, uint8_t tag) {
    __m128i g = _mm_loadu_si128((const __m128i *)(const void *)group);
    return (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(g, _mm_set1_epi8((char)tag)));
}
static inline uint32_t match_empty_or_deleted(const uint8_t *group) {
    return (uint32_t)_mm_movemask_epi8(_mm_loadu_si128((const __m128i *)(const void *)group));
}
#else
static inline uint32_t match_tag(const uint8_t *group, uint8_t tag) {
    uint32_t mask = 0;
    for (int i = 0; i < W; i++) {
        if (group[i] == tag) {
            mask |= 1u << i;
        }
    }
    return mask;
}
static inline uint32_t match_empty_or_deleted(const uint8_t *group) {
    uint32_t mask = 0;
    for (int i = 0; i < W; i++) {
        if (group[i] & 0x80) {
            mask |= 1u << i;
        }
    }
    return mask;
}
#endif
static inline uint32_t match_empty(const uint8_t *group) { return match_tag(group, EMPTY); }
#if defined(__GNUC__) || defined(__clang__)
static inline int lowest_bit(uint32_t mask) { return __builtin_ctz(mask); }
static inline int trailing_zeros(uint32_t mask) { return mask ? __builtin_ctz(mask) : W; }
static inline int leading_zeros(uint32_t mask) { return mask ? __builtin_clz(mask) - (32 - W) : W; }
#else
static int lowest_bit(uint32_t mask) {
    int i = 0;
    while (!(mask & 1u)) {
        mask >>= 1;
        i++;
    }
    return i;
}
static int trailing_zeros(uint32_t mask) { return mask ? lowest_bit(mask) : W; }
static int leading_zeros(uint32_t mask) {
    int n = 0;
    for (int i = W - 1; i >= 0 && !(mask & (1u << i)); i--) {
        n++;
    }
    return n;
}
#endif

static size_t bucket_mask_to_capacity(size_t bucket_mask) {
    return bucket_mask < 8 ? bucket_mask : ((bucket_mask + 1) / 8) * 7;
}

static size_t capacity_to_buckets(size_t cap) {
    if (cap < 15) {
        /* hashbrown's minimum for elements larger than 3 bytes. */
        size_t min_cap = 3;
        if (cap < min_cap) {
            cap = min_cap;
        }
        return cap < 4 ? 4 : cap < 8 ? 8 : 16;
    }
    size_t adjusted = cap * 8 / 7;
    size_t buckets = 1;
    while (buckets < adjusted) {
        buckets <<= 1;
    }
    return buckets;
}

static void set_ctrl(pd_idmap *map, size_t index, uint8_t ctrl) {
    size_t index2 = ((index - W) & map->bucket_mask) + W;
    map->ctrl[index] = ctrl;
    map->ctrl[index2] = ctrl;
}

static inline uint8_t *value_at(const pd_idmap *map, size_t index) { return map->values + index * map->value_size; }

static inline void copy_value(void *to, const void *from, size_t size) {
    if (size && to && from) {
        memcpy(to, from, size);
    }
}

void pd_idmap_init(pd_idmap *map, size_t value_size) {
    memset(map, 0, sizeof *map);
    map->value_size = value_size;
}

void pd_idmap_free(pd_idmap *map) {
    free(map->ctrl);
    free(map->keys);
    free(map->values);
    size_t value_size = map->value_size;
    pd_idmap_init(map, value_size);
}

static bool find(const pd_idmap *map, uint64_t key, size_t *out) {
    if (map->items == 0) {
        return false;
    }
    uint64_t hash = id_hash(key);
    uint8_t tag = tag_of(hash);
    size_t pos = (size_t)hash & map->bucket_mask, stride = 0;
    for (;;) {
        const uint8_t *group = ctrl_at(map, pos);
        uint32_t matches = match_tag(group, tag);
        while (matches) {
            int bit = lowest_bit(matches);
            matches &= matches - 1;
            size_t index = (pos + (size_t)bit) & map->bucket_mask;
            if (map->keys[index] == key) {
                *out = index;
                return true;
            }
        }
        if (match_empty(group)) {
            return false;
        }
        stride += W;
        pos = (pos + stride) & map->bucket_mask;
    }
}

static size_t fix_insert_index(const pd_idmap *map, size_t index) {
    if (is_full(map->ctrl[index])) {
        index = (size_t)lowest_bit(match_empty_or_deleted(map->ctrl));
    }
    return index;
}

static size_t find_insert_index(const pd_idmap *map, uint64_t hash) {
    size_t pos = (size_t)hash & map->bucket_mask, stride = 0;
    for (;;) {
        uint32_t mask = match_empty_or_deleted(ctrl_at(map, pos));
        if (mask) {
            return fix_insert_index(map, (pos + (size_t)lowest_bit(mask)) & map->bucket_mask);
        }
        stride += W;
        pos = (pos + stride) & map->bucket_mask;
    }
}

static void allocate(pd_idmap *map, size_t buckets) {
    map->ctrl = pd_xmalloc(buckets + W);
    memset(map->ctrl, EMPTY, buckets + W);
    map->keys = pd_xcalloc(buckets, sizeof(uint64_t));
    map->values = pd_xcalloc(buckets, map->value_size ? map->value_size : 1);
    map->bucket_mask = buckets - 1;
    map->growth_left = bucket_mask_to_capacity(map->bucket_mask);
    map->items = 0;
}

static void resize(pd_idmap *map, size_t capacity) {
    pd_idmap grown;
    pd_idmap_init(&grown, map->value_size);
    allocate(&grown, capacity_to_buckets(capacity));
    if (map->ctrl) {
        for (size_t i = 0; i <= map->bucket_mask; i++) {
            if (!is_full(map->ctrl[i])) {
                continue;
            }
            uint64_t hash = id_hash(map->keys[i]);
            size_t index = find_insert_index(&grown, hash);
            set_ctrl(&grown, index, tag_of(hash));
            grown.keys[index] = map->keys[i];
            copy_value(value_at(&grown, index), value_at(map, i), map->value_size);
        }
    }
    grown.growth_left -= map->items;
    grown.items = map->items;
    free(map->ctrl);
    free(map->keys);
    free(map->values);
    *map = grown;
}

static bool in_same_group(const pd_idmap *map, size_t i, size_t new_i, uint64_t hash) {
    size_t probe = (size_t)hash & map->bucket_mask;
    return ((i - probe) & map->bucket_mask) / W == ((new_i - probe) & map->bucket_mask) / W;
}

static void swap_bucket(pd_idmap *map, size_t a, size_t b, uint8_t *scratch) {
    uint64_t key = map->keys[a];
    map->keys[a] = map->keys[b];
    map->keys[b] = key;
    copy_value(scratch, value_at(map, a), map->value_size);
    copy_value(value_at(map, a), value_at(map, b), map->value_size);
    copy_value(value_at(map, b), scratch, map->value_size);
}

static void rehash_in_place(pd_idmap *map) {
    size_t buckets = map->bucket_mask + 1;
    /* Full becomes DELETED, EMPTY/DELETED become EMPTY (aligned groups). */
    for (size_t i = 0; i < buckets; i += W) {
        for (size_t k = 0; k < W; k++) {
            map->ctrl[i + k] = (map->ctrl[i + k] & 0x80) ? EMPTY : DELETED;
        }
    }
    if (buckets < W) {
        memmove(map->ctrl + W, map->ctrl, buckets);
    } else {
        memmove(map->ctrl + buckets, map->ctrl, W);
    }
    uint8_t *scratch = pd_xmalloc(map->value_size ? map->value_size : 1);
    for (size_t i = 0; i < buckets; i++) {
        if (map->ctrl[i] != DELETED) {
            continue;
        }
        for (;;) {
            uint64_t hash = id_hash(map->keys[i]);
            size_t new_i = find_insert_index(map, hash);
            if (in_same_group(map, i, new_i, hash)) {
                set_ctrl(map, i, tag_of(hash));
                break;
            }
            uint8_t previous = map->ctrl[new_i];
            set_ctrl(map, new_i, tag_of(hash));
            if (previous == EMPTY) {
                set_ctrl(map, i, EMPTY);
                map->keys[new_i] = map->keys[i];
                copy_value(value_at(map, new_i), value_at(map, i), map->value_size);
                break;
            }
            swap_bucket(map, i, new_i, scratch);
        }
    }
    free(scratch);
    map->growth_left = bucket_mask_to_capacity(map->bucket_mask) - map->items;
}

static void reserve_one(pd_idmap *map) {
    if (1 <= map->growth_left) {
        return;
    }
    size_t new_items = map->items + 1;
    size_t full_capacity = bucket_mask_to_capacity(map->bucket_mask);
    if (new_items <= full_capacity / 2) {
        rehash_in_place(map);
    } else {
        resize(map, new_items > full_capacity + 1 ? new_items : full_capacity + 1);
    }
}

void *pd_idmap_get(const pd_idmap *map, uint64_t key) {
    size_t index;
    return find(map, key, &index) ? value_at(map, index) : NULL;
}

bool pd_idmap_insert(pd_idmap *map, uint64_t key, const void *value, void *previous) {
    /* find_or_find_insert_index: reserve first, even for an existing key. */
    reserve_one(map);
    uint64_t hash = id_hash(key);
    uint8_t tag = tag_of(hash);
    size_t pos = (size_t)hash & map->bucket_mask, stride = 0;
    bool have_insert = false;
    size_t insert_index = 0;
    for (;;) {
        const uint8_t *group = ctrl_at(map, pos);
        uint32_t matches = match_tag(group, tag);
        while (matches) {
            int bit = lowest_bit(matches);
            matches &= matches - 1;
            size_t index = (pos + (size_t)bit) & map->bucket_mask;
            if (map->keys[index] == key) {
                if (previous) {
                    copy_value(previous, value_at(map, index), map->value_size);
                }
                copy_value(value_at(map, index), value, map->value_size);
                return true;
            }
        }
        if (!have_insert) {
            uint32_t mask = match_empty_or_deleted(group);
            if (mask) {
                have_insert = true;
                insert_index = (pos + (size_t)lowest_bit(mask)) & map->bucket_mask;
            }
        }
        if (have_insert && match_empty(group)) {
            insert_index = fix_insert_index(map, insert_index);
            break;
        }
        stride += W;
        pos = (pos + stride) & map->bucket_mask;
    }
    uint8_t old = map->ctrl[insert_index];
    map->growth_left -= (old & 0x01) ? 1 : 0;
    set_ctrl(map, insert_index, tag);
    map->items++;
    map->keys[insert_index] = key;
    copy_value(value_at(map, insert_index), value, map->value_size);
    return false;
}

void *pd_idmap_entry(pd_idmap *map, uint64_t key, bool *inserted) {
    size_t index;
    if (find(map, key, &index)) {
        *inserted = false;
        return value_at(map, index);
    }
    reserve_one(map);
    uint64_t hash = id_hash(key);
    index = find_insert_index(map, hash);
    uint8_t old = map->ctrl[index];
    set_ctrl(map, index, tag_of(hash));
    map->growth_left -= (old & 0x01) ? 1 : 0;
    map->items++;
    map->keys[index] = key;
    if (map->value_size) {
        memset(value_at(map, index), 0, map->value_size);
    }
    *inserted = true;
    return value_at(map, index);
}

bool pd_idmap_remove(pd_idmap *map, uint64_t key, void *out) {
    size_t index;
    if (!find(map, key, &index)) {
        return false;
    }
    if (out) {
        copy_value(out, value_at(map, index), map->value_size);
    }
    size_t index_before = (index - W) & map->bucket_mask;
    uint32_t empty_before = match_empty(map->ctrl + index_before);
    uint32_t empty_after = match_empty(map->ctrl + index);
    uint8_t ctrl;
    if (leading_zeros(empty_before) + trailing_zeros(empty_after) >= W) {
        ctrl = DELETED;
    } else {
        map->growth_left += 1;
        ctrl = EMPTY;
    }
    set_ctrl(map, index, ctrl);
    map->items--;
    return true;
}

void pd_idmap_clear(pd_idmap *map) {
    if (map->items == 0) {
        return; /* hashbrown keeps an empty table as is (tombstones included) */
    }
    memset(map->ctrl, EMPTY, map->bucket_mask + 1 + W);
    map->items = 0;
    map->growth_left = bucket_mask_to_capacity(map->bucket_mask);
}

bool pd_idmap_next(const pd_idmap *map, size_t *position, uint64_t *key, void **value) {
    if (map->ctrl == NULL) {
        return false;
    }
    while (*position <= map->bucket_mask) {
        size_t index = (*position)++;
        if (is_full(map->ctrl[index])) {
            if (key) {
                *key = map->keys[index];
            }
            if (value) {
                *value = value_at(map, index);
            }
            return true;
        }
    }
    return false;
}

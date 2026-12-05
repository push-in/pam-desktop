/* Hashing with the Rust standard library's results.
 *
 * `pd_sip13` is `std::collections::hash_map::DefaultHasher::new()`
 * (SipHash-1-3, zero keys) fed the byte stream Rust's `Hash` impls write:
 * integers as native-endian bytes (little endian on every supported target),
 * `usize`/`isize` and enum discriminants as 8 bytes, `str` as its bytes and
 * 0xFF, slices with a `usize` length prefix.
 *
 * `pd_idmap` reproduces `std::collections::HashMap<u64, V,
 * BuildHasherDefault<IdHasher>>` (hashbrown 0.17.1, the version of the Rust
 * toolchain this was ported from) bucket for bucket, so iterating it yields
 * the same order as Rust: probing, growth, tombstones and in-place rehashing
 * follow hashbrown's RawTable. */
#ifndef PD_HASH_H
#define PD_HASH_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_sip13 {
    uint64_t v0, v1, v2, v3;
    uint64_t tail;
    size_t ntail;
    size_t length;
} pd_sip13;

void pd_sip13_init(pd_sip13 *h);
void pd_sip13_write(pd_sip13 *h, const void *bytes, size_t length);
uint64_t pd_sip13_finish(const pd_sip13 *h);

static inline void pd_hash_u8(pd_sip13 *h, uint8_t v) { pd_sip13_write(h, &v, 1); }
static inline void pd_hash_bool(pd_sip13 *h, bool v) { pd_hash_u8(h, v ? 1 : 0); }
void pd_hash_u16(pd_sip13 *h, uint16_t v);
void pd_hash_u32(pd_sip13 *h, uint32_t v);
void pd_hash_u64(pd_sip13 *h, uint64_t v);
static inline void pd_hash_usize(pd_sip13 *h, uint64_t v) { pd_hash_u64(h, v); }
/* A fieldless enum's discriminant (isize). */
static inline void pd_hash_discriminant(pd_sip13 *h, int64_t v) { pd_hash_u64(h, (uint64_t)v); }
void pd_hash_str(pd_sip13 *h, pd_str text);

/* ---- IdMap ----------------------------------------------------------------- */

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define PD_GROUP_WIDTH 16
#else
#define PD_GROUP_WIDTH 8 /* NEON on aarch64, the generic group elsewhere */
#endif

typedef struct pd_idmap {
    uint8_t *ctrl;      /* buckets + PD_GROUP_WIDTH control bytes; NULL = empty singleton */
    uint64_t *keys;     /* per bucket */
    uint8_t *values;    /* per bucket, value_size bytes each */
    size_t bucket_mask; /* buckets - 1 (0 for the singleton) */
    size_t growth_left;
    size_t items;
    size_t value_size;
} pd_idmap;

/* The value storage moves when the map grows: pointers returned by get/insert
 * are valid until the next insertion. */
void pd_idmap_init(pd_idmap *map, size_t value_size);
void pd_idmap_free(pd_idmap *map);
static inline size_t pd_idmap_len(const pd_idmap *map) { return map->items; }
void *pd_idmap_get(const pd_idmap *map, uint64_t key);
static inline bool pd_idmap_contains(const pd_idmap *map, uint64_t key) { return pd_idmap_get(map, key) != NULL; }
/* `HashMap::insert`: copies `value` in; when the key exists the old value is
 * copied to `previous` (if not NULL) and true is returned. */
bool pd_idmap_insert(pd_idmap *map, uint64_t key, const void *value, void *previous);
/* `HashMap::entry(key).or_insert_with(..)`: the slot for `key`; a new slot is
 * zero filled and `*inserted` set. */
void *pd_idmap_entry(pd_idmap *map, uint64_t key, bool *inserted);
/* `HashMap::remove`: copies the value out (if `out`); false when absent. */
bool pd_idmap_remove(pd_idmap *map, uint64_t key, void *out);
/* `HashMap::clear`: keeps the buckets (values are not dropped: caller's job). */
void pd_idmap_clear(pd_idmap *map);

/* Iteration in bucket order (the order of `HashMap::iter`). Start with
 * `position = 0`; returns false at the end. */
bool pd_idmap_next(const pd_idmap *map, size_t *position, uint64_t *key, void **value);

#ifdef __cplusplus
}
#endif

#endif

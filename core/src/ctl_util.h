/* Internal helpers shared by the stage 5d controllers (interaction, gestures,
 * scrolling, motion): id lists with `Vec<NodeId>` semantics, payload
 * encoding and the integer `clamp` of the Rust code. */
#ifndef PD_CTL_UTIL_H
#define PD_CTL_UTIL_H

#include <stdlib.h>

#include "pd_context_assumed.h"
#include "pd_scene.h"
#include "pd_wiremap.h"

static inline bool pdx_ids_contains(const pd_id_vec *v, pd_node_id id) {
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] == id) {
            return true;
        }
    }
    return false;
}

static inline void pdx_ids_push(pd_id_vec *v, pd_node_id id) { PD_VEC_PUSH(v->items, v->len, v->cap, id); }

/* `retain(|x| *x != id)` */
static inline void pdx_ids_remove(pd_id_vec *v, pd_node_id id) {
    size_t kept = 0;
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] != id) {
            v->items[kept++] = v->items[i];
        }
    }
    v->len = kept;
}

static inline void pdx_ids_free(pd_id_vec *v) {
    free(v->items);
    memset(v, 0, sizeof *v);
}

static inline bool pdx_ids_eq(const pd_id_vec *a, const pd_id_vec *b) {
    return a->len == b->len && (a->len == 0 || memcmp(a->items, b->items, a->len * sizeof *a->items) == 0);
}

static inline int64_t pdx_clamp_i64(int64_t value, int64_t minimum, int64_t maximum) {
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

/* `f64::max` / `f64::min` as rustc lowers them (see pd_maxf). */
static inline double pdx_max64(double a, double b) { return pd_max(a, b); }
static inline double pdx_min64(double a, double b) {
#if defined(__aarch64__) || defined(_M_ARM64)
    return fmin(a, b);
#else
    return (a < b || isnan(b)) ? a : b;
#endif
}

/* `f32::signum` */
static inline float pdx_signum(float value) {
    if (isnan(value)) {
        return value;
    }
    return signbit(value) ? -1.0f : 1.0f;
}

/* Encodes `map` (then frees it) and emits it. */
static inline void pdx_emit_map(pd_ctx *ctx, pd_node_id node, uint16_t kind, pd_wiremap *map) {
    size_t len;
    uint8_t *bytes = pd_wiremap_encode(map, &len);
    pd_ctx_emit(ctx, node, kind, bytes, len);
    free(bytes);
    pd_wiremap_free(map);
}

static inline bool pdx_emit_map_if(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t kind, pd_wiremap *map) {
    size_t len;
    uint8_t *bytes = pd_wiremap_encode(map, &len);
    bool handled = pd_ctx_emit_if(ctx, node, marker, kind, bytes, len);
    free(bytes);
    pd_wiremap_free(map);
    return handled;
}

static inline bool pdx_node_handles(const pd_scene *scene, pd_node_id id, uint16_t key) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    return node && pd_scene_node_handles(node, key);
}

/* Owned payload bytes (`Vec<u8>`). */
typedef struct pdx_bytes {
    uint8_t *ptr;
    size_t len;
} pdx_bytes;

static inline pdx_bytes pdx_encode(pd_wiremap *map) {
    pdx_bytes b;
    b.ptr = pd_wiremap_encode(map, &b.len);
    pd_wiremap_free(map);
    return b;
}

static inline void pdx_bytes_free(pdx_bytes *b) {
    free(b->ptr);
    b->ptr = NULL;
    b->len = 0;
}

#endif

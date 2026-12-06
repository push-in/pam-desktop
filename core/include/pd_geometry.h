/* Points, rectangles and 2D affine transforms in logical units (geometry.rs). */
#ifndef PD_GEOMETRY_H
#define PD_GEOMETRY_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_point {
    float x, y;
} pd_point;

typedef struct pd_size {
    float width, height;
} pd_size;

typedef struct pd_rect {
    float x, y, width, height;
} pd_rect;

/* left, top, right, bottom */
typedef struct pd_insets {
    float left, top, right, bottom;
} pd_insets;

/* `[a c tx; b d ty]`, applied to column vectors. */
typedef struct pd_affine {
    float a, b, c, d, tx, ty;
} pd_affine;

#define PD_POINT_ZERO ((pd_point){0.0f, 0.0f})
#define PD_SIZE_ZERO ((pd_size){0.0f, 0.0f})
#define PD_RECT_ZERO ((pd_rect){0.0f, 0.0f, 0.0f, 0.0f})
#define PD_INSETS_ZERO ((pd_insets){0.0f, 0.0f, 0.0f, 0.0f})
#define PD_AFFINE_IDENTITY ((pd_affine){1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f})

static inline pd_point pd_point_new(float x, float y) {
    pd_point p = {x, y};
    return p;
}
static inline pd_size pd_size_new(float width, float height) {
    pd_size s = {width, height};
    return s;
}
static inline pd_rect pd_rect_new(float x, float y, float width, float height) {
    pd_rect r = {x, y, width, height};
    return r;
}
static inline pd_insets pd_insets_new(float left, float top, float right, float bottom) {
    pd_insets i = {left, top, right, bottom};
    return i;
}

/* PartialEq (f32 ==) */
static inline bool pd_point_eq(pd_point p, pd_point q) { return p.x == q.x && p.y == q.y; }
static inline bool pd_size_eq(pd_size p, pd_size q) { return p.width == q.width && p.height == q.height; }
static inline bool pd_rect_eq(pd_rect p, pd_rect q) {
    return p.x == q.x && p.y == q.y && p.width == q.width && p.height == q.height;
}
static inline bool pd_insets_eq(pd_insets p, pd_insets q) {
    return p.left == q.left && p.top == q.top && p.right == q.right && p.bottom == q.bottom;
}
static inline bool pd_affine_eq(pd_affine p, pd_affine q) {
    return p.a == q.a && p.b == q.b && p.c == q.c && p.d == q.d && p.tx == q.tx && p.ty == q.ty;
}

pd_point pd_point_offset(pd_point p, float dx, float dy);
float pd_point_distance(pd_point p, pd_point q);

bool pd_size_is_empty(pd_size s);

pd_rect pd_rect_from_size(pd_size s);
static inline pd_point pd_rect_origin(pd_rect r) { return pd_point_new(r.x, r.y); }
static inline pd_size pd_rect_size(pd_rect r) { return pd_size_new(r.width, r.height); }
float pd_rect_right(pd_rect r);
float pd_rect_bottom(pd_rect r);
pd_point pd_rect_center(pd_rect r);
bool pd_rect_is_empty(pd_rect r);
bool pd_rect_contains(pd_rect r, pd_point p);
pd_rect pd_rect_translate(pd_rect r, float dx, float dy);
pd_rect pd_rect_outset(pd_rect r, float amount);
pd_rect pd_rect_outset_by(pd_rect r, pd_insets insets);
pd_rect pd_rect_inset_by(pd_rect r, pd_insets insets);
/* Returns false (None) when the rectangles do not overlap. */
bool pd_rect_intersect(pd_rect r, pd_rect other, pd_rect *out);
bool pd_rect_intersects(pd_rect r, pd_rect other);
pd_rect pd_rect_union(pd_rect r, pd_rect other);
pd_rect pd_rect_snapped(pd_rect r, float scale);

static inline pd_insets pd_insets_all(float value) { return pd_insets_new(value, value, value, value); }
bool pd_insets_is_zero(pd_insets i);
float pd_insets_horizontal(pd_insets i);
float pd_insets_vertical(pd_insets i);

pd_affine pd_affine_translation(float tx, float ty);
pd_affine pd_affine_scaling(float sx, float sy);
pd_affine pd_affine_rotation(float degrees);
bool pd_affine_is_identity(const pd_affine *t);
bool pd_affine_is_translation(const pd_affine *t);
pd_affine pd_affine_then(const pd_affine *t, const pd_affine *next);
pd_affine pd_affine_around(const pd_affine *t, pd_point origin);
pd_point pd_affine_apply(const pd_affine *t, pd_point p);
float pd_affine_determinant(const pd_affine *t);
bool pd_affine_invert(const pd_affine *t, pd_affine *out);
pd_rect pd_affine_bounds(const pd_affine *t, pd_rect r);

#ifdef __cplusplus
}
#endif

#endif

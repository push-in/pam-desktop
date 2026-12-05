/* Points, rectangles and 2D affine transforms (geometry.rs). */
#include "pd_geometry.h"

#include <float.h>

pd_point pd_point_offset(pd_point p, float dx, float dy) { return pd_point_new(p.x + dx, p.y + dy); }

float pd_point_distance(pd_point p, pd_point q) { return hypotf(p.x - q.x, p.y - q.y); }

bool pd_size_is_empty(pd_size s) { return s.width <= 0.0f || s.height <= 0.0f; }

pd_rect pd_rect_from_size(pd_size s) { return pd_rect_new(0.0f, 0.0f, s.width, s.height); }

float pd_rect_right(pd_rect r) { return r.x + r.width; }

float pd_rect_bottom(pd_rect r) { return r.y + r.height; }

pd_point pd_rect_center(pd_rect r) { return pd_point_new(r.x + r.width / 2.0f, r.y + r.height / 2.0f); }

bool pd_rect_is_empty(pd_rect r) { return r.width <= 0.0f || r.height <= 0.0f; }

bool pd_rect_contains(pd_rect r, pd_point p) {
    return p.x >= r.x && p.y >= r.y && p.x < pd_rect_right(r) && p.y < pd_rect_bottom(r);
}

pd_rect pd_rect_translate(pd_rect r, float dx, float dy) {
    return pd_rect_new(r.x + dx, r.y + dy, r.width, r.height);
}

pd_rect pd_rect_outset(pd_rect r, float amount) {
    return pd_rect_new(r.x - amount, r.y - amount, pd_maxf(r.width + amount * 2.0f, 0.0f),
                       pd_maxf(r.height + amount * 2.0f, 0.0f));
}

pd_rect pd_rect_outset_by(pd_rect r, pd_insets i) {
    return pd_rect_new(r.x - i.left, r.y - i.top, pd_maxf(r.width + i.left + i.right, 0.0f),
                       pd_maxf(r.height + i.top + i.bottom, 0.0f));
}

pd_rect pd_rect_inset_by(pd_rect r, pd_insets i) {
    return pd_rect_outset_by(r, pd_insets_new(-i.left, -i.top, -i.right, -i.bottom));
}

bool pd_rect_intersect(pd_rect r, pd_rect other, pd_rect *out) {
    float x = pd_maxf(r.x, other.x);
    float y = pd_maxf(r.y, other.y);
    float right = pd_minf(pd_rect_right(r), pd_rect_right(other));
    float bottom = pd_minf(pd_rect_bottom(r), pd_rect_bottom(other));
    if (right > x && bottom > y) {
        if (out) {
            *out = pd_rect_new(x, y, right - x, bottom - y);
        }
        return true;
    }
    return false;
}

bool pd_rect_intersects(pd_rect r, pd_rect other) { return pd_rect_intersect(r, other, NULL); }

pd_rect pd_rect_union(pd_rect r, pd_rect other) {
    if (pd_rect_is_empty(r)) {
        return other;
    }
    if (pd_rect_is_empty(other)) {
        return r;
    }
    float x = pd_minf(r.x, other.x);
    float y = pd_minf(r.y, other.y);
    return pd_rect_new(x, y, pd_maxf(pd_rect_right(r), pd_rect_right(other)) - x,
                       pd_maxf(pd_rect_bottom(r), pd_rect_bottom(other)) - y);
}

static float snap(float value, float scale) { return pd_roundf(value * scale) / scale; }

pd_rect pd_rect_snapped(pd_rect r, float scale) {
    if (!(isfinite(scale) && scale > 0.0f)) {
        scale = 1.0f;
    }
    float x = snap(r.x, scale);
    float y = snap(r.y, scale);
    return pd_rect_new(x, y, pd_maxf(snap(pd_rect_right(r), scale) - x, 0.0f),
                       pd_maxf(snap(pd_rect_bottom(r), scale) - y, 0.0f));
}

bool pd_insets_is_zero(pd_insets i) {
    return i.left == 0.0f && i.top == 0.0f && i.right == 0.0f && i.bottom == 0.0f;
}

float pd_insets_horizontal(pd_insets i) { return i.left + i.right; }

float pd_insets_vertical(pd_insets i) { return i.top + i.bottom; }

pd_affine pd_affine_translation(float tx, float ty) {
    pd_affine t = {1.0f, 0.0f, 0.0f, 1.0f, tx, ty};
    return t;
}

pd_affine pd_affine_scaling(float sx, float sy) {
    pd_affine t = {sx, 0.0f, 0.0f, sy, 0.0f, 0.0f};
    return t;
}

pd_affine pd_affine_rotation(float degrees) {
    float radians = pd_to_radians(degrees);
    float s = sinf(radians), c = cosf(radians);
    pd_affine t = {c, s, -s, c, 0.0f, 0.0f};
    return t;
}

bool pd_affine_is_identity(const pd_affine *t) { return pd_affine_eq(*t, PD_AFFINE_IDENTITY); }

bool pd_affine_is_translation(const pd_affine *t) {
    return t->a == 1.0f && t->b == 0.0f && t->c == 0.0f && t->d == 1.0f;
}

pd_affine pd_affine_then(const pd_affine *s, const pd_affine *n) {
    pd_affine out;
    out.a = n->a * s->a + n->c * s->b;
    out.b = n->b * s->a + n->d * s->b;
    out.c = n->a * s->c + n->c * s->d;
    out.d = n->b * s->c + n->d * s->d;
    out.tx = n->a * s->tx + n->c * s->ty + n->tx;
    out.ty = n->b * s->tx + n->d * s->ty + n->ty;
    return out;
}

pd_affine pd_affine_around(const pd_affine *t, pd_point origin) {
    pd_affine to = pd_affine_translation(-origin.x, -origin.y);
    pd_affine back = pd_affine_translation(origin.x, origin.y);
    pd_affine first = pd_affine_then(&to, t);
    return pd_affine_then(&first, &back);
}

pd_point pd_affine_apply(const pd_affine *t, pd_point p) {
    return pd_point_new(t->a * p.x + t->c * p.y + t->tx, t->b * p.x + t->d * p.y + t->ty);
}

float pd_affine_determinant(const pd_affine *t) { return t->a * t->d - t->b * t->c; }

bool pd_affine_invert(const pd_affine *t, pd_affine *out) {
    float det = pd_affine_determinant(t);
    if (!isfinite(det) || pd_absf(det) < 1e-9f) {
        return false;
    }
    float a = t->d / det;
    float b = -t->b / det;
    float c = -t->c / det;
    float d = t->a / det;
    out->a = a;
    out->b = b;
    out->c = c;
    out->d = d;
    out->tx = -(a * t->tx + c * t->ty);
    out->ty = -(b * t->tx + d * t->ty);
    return true;
}

pd_rect pd_affine_bounds(const pd_affine *t, pd_rect r) {
    pd_point corners[4] = {
        pd_affine_apply(t, pd_point_new(r.x, r.y)),
        pd_affine_apply(t, pd_point_new(pd_rect_right(r), r.y)),
        pd_affine_apply(t, pd_point_new(pd_rect_right(r), pd_rect_bottom(r))),
        pd_affine_apply(t, pd_point_new(r.x, pd_rect_bottom(r))),
    };
    float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
    for (int i = 0; i < 4; i++) {
        min_x = pd_minf(min_x, corners[i].x);
        min_y = pd_minf(min_y, corners[i].y);
        max_x = pd_maxf(max_x, corners[i].x);
        max_y = pd_maxf(max_y, corners[i].y);
    }
    return pd_rect_new(min_x, min_y, max_x - min_x, max_y - min_y);
}

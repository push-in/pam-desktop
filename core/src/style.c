/* Box decoration resolved from node properties (style.rs). */
#include "pd_style.h"

#include <float.h>
#include <stdlib.h>

#include "pd_json.h"
#include "pd_unicode.h"

#define SQRT_2_F32 1.41421356237309504880f

/* ---- radii ------------------------------------------------------------------- */

bool pd_radii_eq(pd_radii a, pd_radii b) {
    return a.top_left == b.top_left && a.top_right == b.top_right && a.bottom_right == b.bottom_right &&
           a.bottom_left == b.bottom_left;
}

bool pd_radii_is_zero(pd_radii r) { return pd_radii_eq(r, PD_RADII_ZERO); }

bool pd_radii_is_uniform(pd_radii r) {
    return r.top_left == r.top_right && r.top_right == r.bottom_right && r.bottom_right == r.bottom_left;
}

void pd_radii_as_array(pd_radii r, float out[4]) {
    out[0] = r.top_left;
    out[1] = r.top_right;
    out[2] = r.bottom_right;
    out[3] = r.bottom_left;
}

static void clamp_limit(float *factor, float extent, float sum) {
    if (sum > extent && sum > 0.0f) {
        *factor = pd_minf(*factor, extent / sum);
    }
}

pd_radii pd_radii_clamped(pd_radii r, pd_size size) {
    float factor = 1.0f;
    clamp_limit(&factor, size.width, r.top_left + r.top_right);
    clamp_limit(&factor, size.width, r.bottom_left + r.bottom_right);
    clamp_limit(&factor, size.height, r.top_left + r.bottom_left);
    clamp_limit(&factor, size.height, r.top_right + r.bottom_right);
    factor = pd_maxf(factor, 0.0f);
    pd_radii out = {r.top_left * factor, r.top_right * factor, r.bottom_right * factor, r.bottom_left * factor};
    return out;
}

static float grow(float radius, float amount) {
    if (radius <= 0.0f && amount > 0.0f) {
        return 0.0f;
    }
    return pd_maxf(radius + amount, 0.0f);
}

pd_radii pd_radii_outset(pd_radii r, float amount) {
    pd_radii out = {grow(r.top_left, amount), grow(r.top_right, amount), grow(r.bottom_right, amount),
                    grow(r.bottom_left, amount)};
    return out;
}

/* ---- border ------------------------------------------------------------------- */

bool pd_border_eq(const pd_border *a, const pd_border *b) {
    for (int i = 0; i < 4; i++) {
        if (a->widths[i] != b->widths[i] || !pd_color_eq(a->colors[i], b->colors[i])) {
            return false;
        }
    }
    return a->style == b->style;
}

bool pd_border_is_visible(const pd_border *border) {
    for (int i = 0; i < 4; i++) {
        if (border->widths[i] > 0.0f && !pd_color_is_transparent(border->colors[i])) {
            return true;
        }
    }
    return false;
}

bool pd_border_is_uniform(const pd_border *border) {
    for (int i = 0; i < 4; i++) {
        if (border->widths[i] != border->widths[0]) {
            return false;
        }
    }
    for (int i = 0; i < 4; i++) {
        if (!pd_color_eq(border->colors[i], border->colors[0])) {
            return false;
        }
    }
    return true;
}

bool pd_border_has_width(const pd_border *border) {
    for (int i = 0; i < 4; i++) {
        if (border->widths[i] > 0.0f) {
            return true;
        }
    }
    return false;
}

/* ---- gradients ------------------------------------------------------------------- */

static bool extent_eq(const pd_radial_extent *a, const pd_radial_extent *b) {
    if (a->kind != b->kind) {
        return false;
    }
    if (a->kind != PD_EXTENT_EXPLICIT) {
        return true;
    }
    return a->horizontal == b->horizontal && a->horizontal_fraction == b->horizontal_fraction &&
           a->vertical == b->vertical && a->vertical_fraction == b->vertical_fraction;
}

static bool shape_eq(const pd_gradient_shape *a, const pd_gradient_shape *b) {
    if (a->kind != b->kind) {
        return false;
    }
    switch (a->kind) {
    case PD_GRADIENT_LINEAR: return a->angle == b->angle;
    case PD_GRADIENT_LINEAR_POINTS: return pd_point_eq(a->start, b->start) && pd_point_eq(a->end, b->end);
    case PD_GRADIENT_RADIAL:
        return pd_point_eq(a->center, b->center) && a->circle == b->circle && extent_eq(&a->extent, &b->extent);
    case PD_GRADIENT_CONIC: return pd_point_eq(a->center, b->center) && a->angle == b->angle;
    }
    return false;
}

bool pd_gradient_eq(const pd_gradient *a, const pd_gradient *b) {
    if (!shape_eq(&a->shape, &b->shape) || a->stop_count != b->stop_count || a->repeating != b->repeating) {
        return false;
    }
    for (size_t i = 0; i < a->stop_count; i++) {
        if (!pd_color_eq(a->stops[i].color, b->stops[i].color) || a->stops[i].offset != b->stops[i].offset) {
            return false;
        }
    }
    return true;
}

pd_gradient pd_gradient_clone(const pd_gradient *gradient) {
    pd_gradient out = *gradient;
    out.stops = NULL;
    if (gradient->stop_count) {
        out.stops = pd_xmalloc(sizeof(pd_gradient_stop) * gradient->stop_count);
        memcpy(out.stops, gradient->stops, sizeof(pd_gradient_stop) * gradient->stop_count);
    }
    return out;
}

void pd_gradient_free(pd_gradient *gradient) {
    free(gradient->stops);
    gradient->stops = NULL;
    gradient->stop_count = 0;
}

bool pd_gradient_line(const pd_gradient *gradient, pd_size size, pd_point *start, pd_point *end) {
    switch (gradient->shape.kind) {
    case PD_GRADIENT_LINEAR: {
        float radians = pd_to_radians(gradient->shape.angle);
        float s = sinf(radians), c = cosf(radians);
        float half = pd_absf(size.width * s) / 2.0f + pd_absf(size.height * c) / 2.0f;
        pd_point center = pd_point_new(size.width / 2.0f, size.height / 2.0f);
        *start = pd_point_new(center.x - s * half, center.y + c * half);
        *end = pd_point_new(center.x + s * half, center.y - c * half);
        return true;
    }
    case PD_GRADIENT_LINEAR_POINTS:
        *start = pd_point_new(gradient->shape.start.x * size.width, gradient->shape.start.y * size.height);
        *end = pd_point_new(gradient->shape.end.x * size.width, gradient->shape.end.y * size.height);
        return true;
    default: return false;
    }
}

bool pd_gradient_radii(const pd_gradient *gradient, pd_size size, float *out_horizontal, float *out_vertical) {
    if (gradient->shape.kind != PD_GRADIENT_RADIAL) {
        return false;
    }
    const pd_gradient_shape *shape = &gradient->shape;
    float cx = shape->center.x * size.width, cy = shape->center.y * size.height;
    float left = pd_absf(cx), right = pd_absf(size.width - cx);
    float top = pd_absf(cy), bottom = pd_absf(size.height - cy);
    float near_x = pd_minf(left, right), far_x = pd_maxf(left, right);
    float near_y = pd_minf(top, bottom), far_y = pd_maxf(top, bottom);
    float horizontal, vertical;
    if (shape->extent.kind == PD_EXTENT_EXPLICIT) {
        float x = shape->extent.horizontal_fraction ? shape->extent.horizontal * size.width : shape->extent.horizontal;
        horizontal = x;
        if (shape->circle) {
            vertical = x;
        } else {
            vertical = shape->extent.vertical_fraction ? shape->extent.vertical * size.height : shape->extent.vertical;
        }
    } else if (shape->circle) {
        switch (shape->extent.kind) {
        case PD_EXTENT_CLOSEST_SIDE: horizontal = vertical = pd_minf(near_x, near_y); break;
        case PD_EXTENT_FARTHEST_SIDE: horizontal = vertical = pd_maxf(far_x, far_y); break;
        case PD_EXTENT_CLOSEST_CORNER: horizontal = vertical = hypotf(near_x, near_y); break;
        default: horizontal = vertical = hypotf(far_x, far_y); break;
        }
    } else {
        switch (shape->extent.kind) {
        case PD_EXTENT_CLOSEST_SIDE:
            horizontal = near_x;
            vertical = near_y;
            break;
        case PD_EXTENT_FARTHEST_SIDE:
            horizontal = far_x;
            vertical = far_y;
            break;
        case PD_EXTENT_CLOSEST_CORNER:
            horizontal = near_x * SQRT_2_F32;
            vertical = near_y * SQRT_2_F32;
            break;
        default:
            horizontal = far_x * SQRT_2_F32;
            vertical = far_y * SQRT_2_F32;
            break;
        }
    }
    *out_horizontal = pd_maxf(horizontal, 1.0f);
    *out_vertical = pd_maxf(vertical, 1.0f);
    return true;
}

pd_color pd_gradient_color_at(const pd_gradient *gradient, float offset) {
    if (gradient->stop_count == 0) {
        return PD_COLOR_TRANSPARENT;
    }
    const pd_gradient_stop *stops = gradient->stops;
    if (offset <= stops[0].offset) {
        return stops[0].color;
    }
    for (size_t i = 0; i + 1 < gradient->stop_count; i++) {
        if (offset <= stops[i + 1].offset) {
            float span = stops[i + 1].offset - stops[i].offset;
            float t = span > 0.0f ? (offset - stops[i].offset) / span : 1.0f;
            return pd_color_lerp(stops[i].color, stops[i + 1].color, t);
        }
    }
    return stops[gradient->stop_count - 1].color;
}

/* ---- shadows ------------------------------------------------------------------- */

bool pd_shadow_eq(const pd_shadow *a, const pd_shadow *b) {
    return pd_point_eq(a->offset, b->offset) && a->blur == b->blur && a->spread == b->spread &&
           pd_color_eq(a->color, b->color) && a->inset == b->inset;
}

pd_rect pd_shadow_bounds(const pd_shadow *shadow, pd_rect rect) {
    return pd_rect_outset(pd_rect_translate(rect, shadow->offset.x, shadow->offset.y),
                          pd_maxf(shadow->spread, 0.0f) + shadow->blur * 2.0f);
}

bool pd_backdrop_box_eq(const pd_backdrop_box *a, const pd_backdrop_box *b) {
    if (!pd_rect_eq(a->rect, b->rect) || !pd_radii_eq(a->radii, b->radii) || a->has_shadow != b->has_shadow ||
        (a->has_shadow && !pd_shadow_eq(&a->shadow, &b->shadow)) || !pd_opt_color_eq(a->fill, b->fill) ||
        a->has_clip != b->has_clip || (a->has_clip && !pd_rect_eq(a->clip, b->clip))) {
        return false;
    }
    return true;
}

/* ---- decoration ------------------------------------------------------------------- */

void pd_decoration_init(pd_decoration *d) {
    memset(d, 0, sizeof *d);
    d->background = PD_COLOR_TRANSPARENT;
    d->border.style = PD_BORDER_SOLID;
}

void pd_decoration_free(pd_decoration *d) {
    for (size_t i = 0; i < d->gradient_count; i++) {
        pd_gradient_free(&d->gradients[i]);
    }
    free(d->gradients);
    if (d->has_border_gradient) {
        pd_gradient_free(&d->border_gradient);
    }
    free(d->shadows);
    free(d->backdrop_boxes);
    pd_decoration_init(d);
}

pd_decoration pd_decoration_clone(const pd_decoration *d) {
    pd_decoration out = *d;
    out.gradients = NULL;
    if (d->gradient_count) {
        out.gradients = pd_xmalloc(sizeof(pd_gradient) * d->gradient_count);
        for (size_t i = 0; i < d->gradient_count; i++) {
            out.gradients[i] = pd_gradient_clone(&d->gradients[i]);
        }
    }
    if (d->has_border_gradient) {
        out.border_gradient = pd_gradient_clone(&d->border_gradient);
    }
    out.shadows = NULL;
    if (d->shadow_count) {
        out.shadows = pd_xmalloc(sizeof(pd_shadow) * d->shadow_count);
        memcpy(out.shadows, d->shadows, sizeof(pd_shadow) * d->shadow_count);
    }
    out.backdrop_boxes = NULL;
    if (d->backdrop_box_count) {
        out.backdrop_boxes = pd_xmalloc(sizeof(pd_backdrop_box) * d->backdrop_box_count);
        memcpy(out.backdrop_boxes, d->backdrop_boxes, sizeof(pd_backdrop_box) * d->backdrop_box_count);
    }
    return out;
}

void pd_decoration_set_backdrop_boxes(pd_decoration *d, const pd_backdrop_box *boxes, size_t count) {
    free(d->backdrop_boxes);
    d->backdrop_boxes = NULL;
    d->backdrop_box_count = count;
    if (count) {
        d->backdrop_boxes = pd_xmalloc(sizeof(pd_backdrop_box) * count);
        memcpy(d->backdrop_boxes, boxes, sizeof(pd_backdrop_box) * count);
    }
}

bool pd_decoration_eq(const pd_decoration *a, const pd_decoration *b) {
    if (!pd_color_eq(a->background, b->background) || a->gradient_count != b->gradient_count) {
        return false;
    }
    for (size_t i = 0; i < a->gradient_count; i++) {
        if (!pd_gradient_eq(&a->gradients[i], &b->gradients[i])) {
            return false;
        }
    }
    if (!pd_radii_eq(a->radii, b->radii) || !pd_border_eq(&a->border, &b->border) ||
        a->has_border_gradient != b->has_border_gradient ||
        (a->has_border_gradient && !pd_gradient_eq(&a->border_gradient, &b->border_gradient)) ||
        a->shadow_count != b->shadow_count) {
        return false;
    }
    for (size_t i = 0; i < a->shadow_count; i++) {
        if (!pd_shadow_eq(&a->shadows[i], &b->shadows[i])) {
            return false;
        }
    }
    if (a->clip != b->clip || a->blur != b->blur || a->has_color_matrix != b->has_color_matrix) {
        return false;
    }
    if (a->has_color_matrix) {
        for (int i = 0; i < 20; i++) {
            if (a->color_matrix[i] != b->color_matrix[i]) {
                return false;
            }
        }
    }
    if (a->backdrop_blur != b->backdrop_blur || a->backdrop_box_count != b->backdrop_box_count) {
        return false;
    }
    for (size_t i = 0; i < a->backdrop_box_count; i++) {
        if (!pd_backdrop_box_eq(&a->backdrop_boxes[i], &b->backdrop_boxes[i])) {
            return false;
        }
    }
    return a->fill_composited == b->fill_composited;
}

bool pd_decoration_is_plain(const pd_decoration *d) {
    return pd_color_is_transparent(d->background) && d->gradient_count == 0 && !pd_border_is_visible(&d->border) &&
           d->shadow_count == 0 && !d->clip && d->blur <= 0.0f && !d->has_color_matrix && d->backdrop_blur <= 0.0f;
}

bool pd_decoration_has_outer_shadow(const pd_decoration *d) {
    for (size_t i = 0; i < d->shadow_count; i++) {
        if (!d->shadows[i].inset && !pd_color_is_transparent(d->shadows[i].color)) {
            return true;
        }
    }
    return false;
}

pd_rect pd_decoration_overflow_bounds(const pd_decoration *d, pd_rect rect) {
    pd_rect bounds = rect;
    for (size_t i = 0; i < d->shadow_count; i++) {
        if (!d->shadows[i].inset) {
            bounds = pd_rect_union(bounds, pd_shadow_bounds(&d->shadows[i], rect));
        }
    }
    return bounds;
}

static float radius_or(pd_props props, uint16_t key, float uniform) {
    return pd_maxf(pd_props_number_or(props, key, uniform), 0.0f);
}

static pd_color color_or(pd_props props, uint16_t key, pd_color fallback) {
    pd_color color;
    return pd_props_color(props, key, &color) ? color : fallback;
}

static bool elevation_shadow(float elevation, pd_shadow *out) {
    if (!(elevation > 0.0f)) {
        return false;
    }
    out->offset = pd_point_new(0.0f, pd_maxf(elevation * 0.45f, 1.0f));
    out->blur = pd_maxf(elevation * 0.72f, 1.0f) * 2.0f;
    out->spread = 0.0f;
    out->color = pd_color_with_alpha(PD_COLOR_BLACK, pd_minf(0.10f + elevation * 0.008f, 0.24f));
    out->inset = false;
    return true;
}

pd_decoration pd_decoration_resolve(uint8_t kind, pd_props props) {
    pd_decoration d;
    pd_decoration_init(&d);
    float uniform_radius = pd_maxf(pd_props_number_or(props, PD_KEY_BORDER_RADIUS, 0.0f), 0.0f);
    d.radii.top_left = radius_or(props, PD_KEY_BORDER_TOP_LEFT_RADIUS, uniform_radius);
    d.radii.top_right = radius_or(props, PD_KEY_BORDER_TOP_RIGHT_RADIUS, uniform_radius);
    d.radii.bottom_right = radius_or(props, PD_KEY_BORDER_BOTTOM_RIGHT_RADIUS, uniform_radius);
    d.radii.bottom_left = radius_or(props, PD_KEY_BORDER_BOTTOM_LEFT_RADIUS, uniform_radius);

    float uniform_width = pd_props_number_or(props, PD_KEY_BORDER_WIDTH, 0.0f);
    pd_color base_color = color_or(props, PD_KEY_BORDER_COLOR, PD_COLOR_TRANSPARENT);
    d.border.widths[0] = pd_maxf(pd_props_number_or(props, PD_KEY_BORDER_LEFT_WIDTH, uniform_width), 0.0f);
    d.border.widths[1] = pd_maxf(pd_props_number_or(props, PD_KEY_BORDER_TOP_WIDTH, uniform_width), 0.0f);
    d.border.widths[2] = pd_maxf(pd_props_number_or(props, PD_KEY_BORDER_RIGHT_WIDTH, uniform_width), 0.0f);
    d.border.widths[3] = pd_maxf(pd_props_number_or(props, PD_KEY_BORDER_BOTTOM_WIDTH, uniform_width), 0.0f);
    d.border.colors[0] = color_or(props, PD_KEY_BORDER_LEFT_COLOR, base_color);
    d.border.colors[1] = color_or(props, PD_KEY_BORDER_TOP_COLOR, base_color);
    d.border.colors[2] = color_or(props, PD_KEY_BORDER_RIGHT_COLOR, base_color);
    d.border.colors[3] = color_or(props, PD_KEY_BORDER_BOTTOM_COLOR, base_color);
    int64_t style;
    d.border.style = PD_BORDER_SOLID;
    if (pd_props_integer(props, PD_KEY_BORDER_STYLE, &style)) {
        if (style == 2) {
            d.border.style = PD_BORDER_DASHED;
        } else if (style == 3) {
            d.border.style = PD_BORDER_DOTTED;
        }
    }

    bool image_host = kind == PD_KIND_IMAGE || kind == PD_KIND_IMAGE_BACKGROUND || kind == PD_KIND_DRAWING_CANVAS;
    if (!image_host) {
        d.gradients = pd_parse_gradients(pd_props_text_or_empty(props, PD_KEY_BACKGROUND_GRADIENT), &d.gradient_count);
    }
    if (!image_host && pd_border_has_width(&d.border)) {
        size_t count = 0;
        pd_gradient *list = pd_parse_gradients(pd_props_text_or_empty(props, PD_KEY_BORDER_GRADIENT), &count);
        if (count > 0) {
            d.has_border_gradient = true;
            d.border_gradient = list[0];
            for (size_t i = 1; i < count; i++) {
                pd_gradient_free(&list[i]);
            }
        }
        free(list);
    }

    pd_str list;
    pd_color shadow_color;
    if (pd_props_text(props, PD_KEY_BOX_SHADOWS, &list) && list.len > 0) {
        d.shadows = pd_parse_shadows(list, &d.shadow_count);
    } else if (pd_props_color(props, PD_KEY_SHADOW_COLOR, &shadow_color)) {
        d.shadows = pd_xmalloc(sizeof(pd_shadow));
        d.shadow_count = 1;
        d.shadows[0].offset = pd_point_new(pd_props_number_or(props, PD_KEY_SHADOW_OFFSET_X, 0.0f),
                                           pd_props_number_or(props, PD_KEY_SHADOW_OFFSET_Y, 0.0f));
        d.shadows[0].blur = pd_maxf(pd_props_number_or(props, PD_KEY_SHADOW_BLUR_RADIUS, 0.0f), 0.0f);
        d.shadows[0].spread = pd_props_number_or(props, PD_KEY_SHADOW_SPREAD_RADIUS, 0.0f);
        d.shadows[0].color = shadow_color;
        d.shadows[0].inset = false;
    } else {
        pd_shadow shadow;
        if (elevation_shadow(pd_props_number_or(props, PD_KEY_ELEVATION, 0.0f), &shadow)) {
            d.shadows = pd_xmalloc(sizeof(pd_shadow));
            d.shadows[0] = shadow;
            d.shadow_count = 1;
        }
    }

    d.background = color_or(props, PD_KEY_BACKGROUND_COLOR, PD_COLOR_TRANSPARENT);
    int64_t overflow;
    d.clip = (pd_props_integer(props, PD_KEY_OVERFLOW, &overflow) && overflow == 2) ||
             ((kind == PD_KIND_IMAGE || kind == PD_KIND_MEDIA || kind == PD_KIND_WEB_VIEW) &&
              !pd_radii_is_zero(d.radii));
    d.blur = pd_maxf(pd_props_number_or(props, PD_KEY_BLUR_RADIUS, 0.0f), 0.0f);
    d.has_color_matrix =
        pd_parse_color_matrix(pd_props_text_or_empty(props, PD_KEY_FILTER_COLOR_MATRIX), d.color_matrix);
    if (!d.has_color_matrix) {
        memset(d.color_matrix, 0, sizeof d.color_matrix);
    }
    /* A Modal's backdropBlurRadius frosts its backdrop, not the modal box. */
    d.backdrop_blur =
        kind == PD_KIND_MODAL ? 0.0f : pd_maxf(pd_props_number_or(props, PD_KEY_BACKDROP_BLUR_RADIUS, 0.0f), 0.0f);
    d.fill_composited = false;
    return d;
}

/* ---- parsers ------------------------------------------------------------------- */

static float json_number_f32(const pd_json *value, float fallback) {
    double number;
    return pd_json_as_f64(value, &number) ? (float)number : fallback;
}

/* `v.as_i64().or_else(|| v.as_f64().map(|v| v as i64))` */
static bool json_color(const pd_json *value, int64_t *out) {
    if (pd_json_as_i64(value, out)) {
        return true;
    }
    double number;
    if (pd_json_as_f64(value, &number)) {
        *out = pd_f64_as_i64(number);
        return true;
    }
    return false;
}

pd_shadow *pd_parse_shadows(pd_str wire, size_t *count) {
    *count = 0;
    pd_json root;
    if (!pd_json_parse(wire, &root)) {
        return NULL;
    }
    pd_shadow *shadows = NULL;
    size_t cap = 0;
    if (root.kind == PD_JSON_ARRAY) {
        for (size_t i = 0; i < root.u.array.len; i++) {
            const pd_json *item = &root.u.array.items[i];
            if (item->kind != PD_JSON_ARRAY || item->u.array.len < 5) {
                continue;
            }
            int64_t color;
            if (!json_color(pd_json_at(item, 4), &color)) {
                continue;
            }
            pd_shadow shadow;
            shadow.offset = pd_point_new(json_number_f32(pd_json_at(item, 0), 0.0f),
                                         json_number_f32(pd_json_at(item, 1), 0.0f));
            shadow.blur = pd_maxf(json_number_f32(pd_json_at(item, 2), 0.0f), 0.0f);
            shadow.spread = json_number_f32(pd_json_at(item, 3), 0.0f);
            shadow.color = pd_color_from_wire(color);
            int64_t inset;
            shadow.inset = pd_json_as_i64(pd_json_at(item, 5), &inset) && inset == 1;
            PD_VEC_PUSH(shadows, *count, cap, shadow);
        }
    }
    pd_json_free(&root);
    return shadows;
}

#define GRADIENT_RADIAL 2
#define GRADIENT_CONIC 3
#define MODE_ANGLE 1
#define MODE_CORNER 2
#define MODE_POINTS 3

static bool layer_integer(const pd_json *layer, const char *key, int64_t *out) {
    return pd_json_as_i64(pd_json_get(layer, key), out);
}

static bool layer_number(const pd_json *layer, const char *key, float *out) {
    double value;
    if (!pd_json_as_f64(pd_json_get(layer, key), &value)) {
        return false;
    }
    *out = (float)value;
    return true;
}

static float center_axis(const pd_json *layer, size_t index) {
    const pd_json *pair = pd_json_at(pd_json_get(layer, "c"), index);
    if (!pd_json_is_array(pair)) {
        pair = NULL;
    }
    float value = json_number_f32(pair ? pd_json_at(pair, 0) : NULL, 0.5f);
    int64_t unit = 1;
    if (pair) {
        int64_t parsed;
        if (pd_json_as_i64(pd_json_at(pair, 1), &parsed)) {
            unit = parsed;
        }
    }
    return unit == 2 ? value / 100.0f : value;
}

static void explicit_radius(const pd_json *layer, const char *key, float *value, bool *fraction) {
    const pd_json *pair = pd_json_get(layer, key);
    if (!pd_json_is_array(pair)) {
        pair = NULL;
    }
    *value = json_number_f32(pair ? pd_json_at(pair, 0) : NULL, 0.5f);
    int64_t unit = 1;
    if (pair) {
        int64_t parsed;
        if (pd_json_as_i64(pd_json_at(pair, 1), &parsed)) {
            unit = parsed;
        }
    }
    *fraction = unit == 1;
}

static bool parse_gradient(const pd_json *layer, pd_gradient *out) {
    const pd_json *raw_stops = pd_json_get(layer, "s");
    if (!pd_json_is_array(raw_stops) || raw_stops->u.array.len == 0) {
        return false;
    }
    size_t count = raw_stops->u.array.len;
    pd_color *colors = pd_xmalloc(sizeof(pd_color) * count);
    bool *has = pd_xmalloc(sizeof(bool) * count);
    float *positions = pd_xmalloc(sizeof(float) * count);
    for (size_t i = 0; i < count; i++) {
        const pd_json *stop = &raw_stops->u.array.items[i];
        int64_t color;
        if (stop->kind != PD_JSON_ARRAY || !json_color(pd_json_at(stop, 0), &color)) {
            free(colors);
            free(has);
            free(positions);
            return false;
        }
        colors[i] = pd_color_from_wire(color);
        int64_t unit = 0;
        int64_t parsed;
        if (pd_json_as_i64(pd_json_at(stop, 2), &parsed)) {
            unit = parsed;
        }
        double position;
        bool has_position = pd_json_as_f64(pd_json_at(stop, 1), &position);
        if (unit == 0 || !has_position) {
            has[i] = false;
            positions[i] = 0.0f;
        } else if (unit == 2) {
            has[i] = true;
            positions[i] = (float)position / 100.0f;
        } else {
            has[i] = true;
            positions[i] = (float)position;
        }
    }
    if (!has[0]) {
        has[0] = true;
        positions[0] = 0.0f;
    }
    if (!has[count - 1]) {
        has[count - 1] = true;
        positions[count - 1] = 1.0f;
    }
    size_t index = 0;
    while (index < count) {
        if (has[index]) {
            index++;
            continue;
        }
        size_t start = index - 1;
        size_t end = index;
        while (!has[end]) {
            end++;
        }
        float from = positions[start];
        float to = positions[end];
        for (size_t step = index; step < end; step++) {
            positions[step] = from + (to - from) * (float)(step - start) / (float)(end - start);
            has[step] = true;
        }
        index = end;
    }
    out->stops = pd_xmalloc(sizeof(pd_gradient_stop) * count);
    out->stop_count = count;
    float last = -FLT_MAX;
    for (size_t i = 0; i < count; i++) {
        float offset = pd_maxf(positions[i], last);
        last = offset;
        out->stops[i].color = colors[i];
        out->stops[i].offset = offset;
    }
    free(colors);
    free(has);
    free(positions);

    memset(&out->shape, 0, sizeof out->shape);
    int64_t type = 1, value;
    if (layer_integer(layer, "t", &value)) {
        type = value;
    }
    if (type == GRADIENT_RADIAL) {
        out->shape.kind = PD_GRADIENT_RADIAL;
        out->shape.center = pd_point_new(center_axis(layer, 0), center_axis(layer, 1));
        out->shape.circle = layer_integer(layer, "e", &value) && value == 0;
        int64_t z = 0;
        bool has_z = layer_integer(layer, "z", &z);
        out->shape.extent.kind = PD_EXTENT_FARTHEST_CORNER;
        if (has_z) {
            switch (z) {
            case 1: out->shape.extent.kind = PD_EXTENT_CLOSEST_SIDE; break;
            case 2: out->shape.extent.kind = PD_EXTENT_CLOSEST_CORNER; break;
            case 3: out->shape.extent.kind = PD_EXTENT_FARTHEST_SIDE; break;
            case 5:
                out->shape.extent.kind = PD_EXTENT_EXPLICIT;
                explicit_radius(layer, "w", &out->shape.extent.horizontal, &out->shape.extent.horizontal_fraction);
                explicit_radius(layer, "h", &out->shape.extent.vertical, &out->shape.extent.vertical_fraction);
                break;
            default: break;
            }
        }
    } else if (type == GRADIENT_CONIC) {
        out->shape.kind = PD_GRADIENT_CONIC;
        out->shape.center = pd_point_new(center_axis(layer, 0), center_axis(layer, 1));
        float angle = 0.0f;
        layer_number(layer, "a", &angle);
        out->shape.angle = angle;
    } else {
        int64_t mode = MODE_ANGLE;
        if (layer_integer(layer, "m", &value)) {
            mode = value;
        }
        if (mode == MODE_POINTS) {
            const pd_json *points = pd_json_get(layer, "p");
            if (!pd_json_is_array(points)) {
                points = NULL;
            }
            float p[4];
            for (size_t i = 0; i < 4; i++) {
                p[i] = json_number_f32(points ? pd_json_at(points, i) : NULL, 0.0f);
            }
            out->shape.kind = PD_GRADIENT_LINEAR_POINTS;
            out->shape.start = pd_point_new(p[0], p[1]);
            out->shape.end = pd_point_new(p[2], p[3]);
        } else if (mode == MODE_CORNER) {
            float x = 0.0f, y = 0.0f;
            layer_number(layer, "x", &x);
            layer_number(layer, "y", &y);
            pd_point start = pd_point_new(x > 0.0f ? 0.0f : x < 0.0f ? 1.0f : 0.5f,
                                          y > 0.0f ? 0.0f : y < 0.0f ? 1.0f : 0.5f);
            out->shape.kind = PD_GRADIENT_LINEAR_POINTS;
            out->shape.start = start;
            out->shape.end = pd_point_new(1.0f - start.x, 1.0f - start.y);
        } else {
            float angle = 180.0f;
            layer_number(layer, "a", &angle);
            out->shape.kind = PD_GRADIENT_LINEAR;
            out->shape.angle = angle;
        }
    }
    out->repeating = layer_integer(layer, "r", &value) && value == 1;
    return true;
}

pd_gradient *pd_parse_gradients(pd_str wire, size_t *count) {
    *count = 0;
    if (wire.len == 0) {
        return NULL;
    }
    pd_json root;
    if (!pd_json_parse(wire, &root)) {
        return NULL;
    }
    pd_gradient *gradients = NULL;
    size_t cap = 0;
    if (root.kind == PD_JSON_ARRAY) {
        for (size_t i = 0; i < root.u.array.len; i++) {
            pd_gradient gradient;
            if (parse_gradient(&root.u.array.items[i], &gradient)) {
                PD_VEC_PUSH(gradients, *count, cap, gradient);
            }
        }
    }
    pd_json_free(&root);
    return gradients;
}

bool pd_parse_color_matrix(pd_str wire, float out[20]) {
    if (wire.len == 0) {
        return false;
    }
    float matrix[20] = {0};
    size_t count = 0;
    size_t offset = 0, field_start = 0;
    while (true) {
        size_t here = offset;
        bool at_end = offset >= wire.len;
        bool separator = false;
        if (!at_end) {
            uint32_t c = pd_utf8_next(wire.ptr, wire.len, &offset);
            separator = c == ',' || c == '[' || c == ']' || pd_char_is_whitespace(c);
        }
        if (at_end || separator) {
            pd_str field = pd_str_make(wire.ptr + field_start, here - field_start);
            field_start = offset;
            if (field.len > 0) {
                if (count == 20) {
                    return false;
                }
                float value;
                if (!pd_parse_f32(field, &value) || !isfinite(value)) {
                    return false;
                }
                matrix[count++] = value;
            }
            if (at_end) {
                break;
            }
        }
    }
    if (count != 20) {
        return false;
    }
    memcpy(out, matrix, sizeof matrix);
    return true;
}

/* ---- transforms ------------------------------------------------------------------- */

pd_affine pd_resolve_transform(pd_props props, pd_size size) {
    float translate_x = pd_props_number_or(props, PD_KEY_TRANSLATION_X, 0.0f) +
                        pd_props_number_or(props, PD_KEY_TRANSLATION_X_PERCENT, 0.0f) / 100.0f * size.width;
    float translate_y = pd_props_number_or(props, PD_KEY_TRANSLATION_Y, 0.0f) +
                        pd_props_number_or(props, PD_KEY_TRANSLATION_Y_PERCENT, 0.0f) / 100.0f * size.height;
    float scale_x = pd_props_number_or(props, PD_KEY_SCALE_X, 1.0f);
    float scale_y = pd_props_number_or(props, PD_KEY_SCALE_Y, 1.0f);
    float rotation = pd_props_number_or(props, PD_KEY_ROTATION, 0.0f);
    return pd_compose_transform(translate_x, translate_y, scale_x, scale_y, rotation, pd_transform_origin(props, size));
}

pd_point pd_transform_origin(pd_props props, pd_size size) {
    return pd_point_new(pd_props_number_or(props, PD_KEY_TRANSFORM_ORIGIN_X, 50.0f) / 100.0f * size.width,
                        pd_props_number_or(props, PD_KEY_TRANSFORM_ORIGIN_Y, 50.0f) / 100.0f * size.height);
}

pd_affine pd_compose_transform(float translate_x, float translate_y, float scale_x, float scale_y, float rotation,
                               pd_point origin) {
    pd_affine transform = PD_AFFINE_IDENTITY;
    if (scale_x != 1.0f || scale_y != 1.0f) {
        pd_affine scaling = pd_affine_scaling(scale_x, scale_y);
        transform = pd_affine_then(&transform, &scaling);
    }
    if (rotation != 0.0f) {
        pd_affine rotating = pd_affine_rotation(rotation);
        transform = pd_affine_then(&transform, &rotating);
    }
    if (!pd_affine_is_identity(&transform)) {
        transform = pd_affine_around(&transform, origin);
    }
    if (translate_x != 0.0f || translate_y != 0.0f) {
        pd_affine translation = pd_affine_translation(translate_x, translate_y);
        transform = pd_affine_then(&transform, &translation);
    }
    return transform;
}

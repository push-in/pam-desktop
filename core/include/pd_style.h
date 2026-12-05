/* Box decoration resolved from node properties (style.rs): everything a
 * backend paints for a view besides its text and image. */
#ifndef PD_STYLE_H
#define PD_STYLE_H

#include "pd_base.h"
#include "pd_color.h"
#include "pd_geometry.h"
#include "pd_props.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Corner radii: top-left, top-right, bottom-right, bottom-left. */
typedef struct pd_radii {
    float top_left, top_right, bottom_right, bottom_left;
} pd_radii;

#define PD_RADII_ZERO ((pd_radii){0.0f, 0.0f, 0.0f, 0.0f})

static inline pd_radii pd_radii_all(float radius) {
    pd_radii r = {radius, radius, radius, radius};
    return r;
}
bool pd_radii_eq(pd_radii a, pd_radii b);
bool pd_radii_is_zero(pd_radii r);
bool pd_radii_is_uniform(pd_radii r);
void pd_radii_as_array(pd_radii r, float out[4]);
pd_radii pd_radii_clamped(pd_radii r, pd_size size);
pd_radii pd_radii_outset(pd_radii r, float amount);

typedef enum pd_border_style { PD_BORDER_SOLID = 0, PD_BORDER_DASHED, PD_BORDER_DOTTED } pd_border_style;

/* Edges in the wire order: left, top, right, bottom. */
typedef struct pd_border {
    float widths[4];
    pd_color colors[4];
    pd_border_style style;
} pd_border;

bool pd_border_eq(const pd_border *a, const pd_border *b);
bool pd_border_is_visible(const pd_border *border);
bool pd_border_is_uniform(const pd_border *border);
bool pd_border_has_width(const pd_border *border);

typedef struct pd_gradient_stop {
    pd_color color;
    float offset; /* 0..=1 along the gradient line */
} pd_gradient_stop;

typedef enum pd_gradient_shape_kind {
    PD_GRADIENT_LINEAR = 0,      /* angle */
    PD_GRADIENT_LINEAR_POINTS,   /* start, end (fractions of the box) */
    PD_GRADIENT_RADIAL,          /* center, circle, extent */
    PD_GRADIENT_CONIC            /* center, angle */
} pd_gradient_shape_kind;

typedef enum pd_radial_extent_kind {
    PD_EXTENT_CLOSEST_SIDE = 0,
    PD_EXTENT_CLOSEST_CORNER,
    PD_EXTENT_FARTHEST_SIDE,
    PD_EXTENT_FARTHEST_CORNER,
    PD_EXTENT_EXPLICIT /* (value, is_fraction) per axis */
} pd_radial_extent_kind;

typedef struct pd_radial_extent {
    pd_radial_extent_kind kind;
    float horizontal;
    bool horizontal_fraction;
    float vertical;
    bool vertical_fraction;
} pd_radial_extent;

typedef struct pd_gradient_shape {
    pd_gradient_shape_kind kind;
    float angle;     /* LINEAR, CONIC */
    pd_point start;  /* LINEAR_POINTS */
    pd_point end;    /* LINEAR_POINTS */
    pd_point center; /* RADIAL, CONIC */
    bool circle;     /* RADIAL */
    pd_radial_extent extent; /* RADIAL */
} pd_gradient_shape;

typedef struct pd_gradient {
    pd_gradient_shape shape;
    pd_gradient_stop *stops;
    size_t stop_count;
    bool repeating;
} pd_gradient;

bool pd_gradient_eq(const pd_gradient *a, const pd_gradient *b);
pd_gradient pd_gradient_clone(const pd_gradient *gradient);
void pd_gradient_free(pd_gradient *gradient);
/* Start and end of a linear gradient line for a box of `size`; false when not linear. */
bool pd_gradient_line(const pd_gradient *gradient, pd_size size, pd_point *start, pd_point *end);
/* Radii of a radial gradient's ending shape; false when not radial. */
bool pd_gradient_radii(const pd_gradient *gradient, pd_size size, float *horizontal, float *vertical);
pd_color pd_gradient_color_at(const pd_gradient *gradient, float offset);

typedef struct pd_shadow {
    pd_point offset;
    float blur;
    float spread;
    pd_color color;
    bool inset;
} pd_shadow;

bool pd_shadow_eq(const pd_shadow *a, const pd_shadow *b);
pd_rect pd_shadow_bounds(const pd_shadow *shadow, pd_rect rect);

/* A box painted right over a backdrop (presenter::modal). */
typedef struct pd_backdrop_box {
    pd_rect rect;
    pd_radii radii;
    bool has_shadow;
    pd_shadow shadow;
    pd_opt_color fill;
    bool has_clip;
    pd_rect clip;
} pd_backdrop_box;

bool pd_backdrop_box_eq(const pd_backdrop_box *a, const pd_backdrop_box *b);

typedef struct pd_decoration {
    pd_color background;
    /* Painted over `background`, last layer first (CSS order: first is topmost). */
    pd_gradient *gradients;
    size_t gradient_count;
    pd_radii radii;
    pd_border border;
    bool has_border_gradient;
    pd_gradient border_gradient;
    pd_shadow *shadows;
    size_t shadow_count;
    bool clip;
    float blur;
    bool has_color_matrix;
    float color_matrix[20];
    float backdrop_blur;
    pd_backdrop_box *backdrop_boxes;
    size_t backdrop_box_count;
    bool fill_composited;
} pd_decoration;

/* `Decoration::default()` */
void pd_decoration_init(pd_decoration *decoration);
void pd_decoration_free(pd_decoration *decoration);
pd_decoration pd_decoration_clone(const pd_decoration *decoration);
bool pd_decoration_eq(const pd_decoration *a, const pd_decoration *b);
void pd_decoration_set_backdrop_boxes(pd_decoration *decoration, const pd_backdrop_box *boxes, size_t count);
bool pd_decoration_is_plain(const pd_decoration *decoration);
bool pd_decoration_has_outer_shadow(const pd_decoration *decoration);
pd_rect pd_decoration_overflow_bounds(const pd_decoration *decoration, pd_rect rect);
pd_decoration pd_decoration_resolve(uint8_t kind, pd_props props);

/* `[[x, y, blur, spread, argb, inset], …]`; the caller frees with free(). */
pd_shadow *pd_parse_shadows(pd_str wire, size_t *count);
/* The compiler's gradient list; free each with pd_gradient_free, then free(). */
pd_gradient *pd_parse_gradients(pd_str wire, size_t *count);
/* 20 comma or space separated decimals. */
bool pd_parse_color_matrix(pd_str wire, float out[20]);

/* Compositing state that changes during animations. */
typedef struct pd_layer_state {
    float opacity;
    pd_affine transform; /* around the view's own origin */
    bool visible;
} pd_layer_state;

static inline pd_layer_state pd_layer_state_default(void) {
    pd_layer_state s = {1.0f, {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}, true};
    return s;
}
static inline bool pd_layer_state_eq(pd_layer_state a, pd_layer_state b) {
    return a.opacity == b.opacity && pd_affine_eq(a.transform, b.transform) && a.visible == b.visible;
}

pd_affine pd_resolve_transform(pd_props props, pd_size size);
pd_point pd_transform_origin(pd_props props, pd_size size);
pd_affine pd_compose_transform(float translate_x, float translate_y, float scale_x, float scale_y, float rotation,
                               pd_point origin);

#ifdef __cplusplus
}
#endif

#endif

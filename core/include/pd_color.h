/* sRGB colors (color.rs). The wire carries colors as `0xAARRGGBB` integers. */
#ifndef PD_COLOR_H
#define PD_COLOR_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_color {
    uint8_t r, g, b, a;
} pd_color;

#define PD_COLOR_TRANSPARENT ((pd_color){0, 0, 0, 0})
#define PD_COLOR_BLACK ((pd_color){0, 0, 0, 255})
#define PD_COLOR_WHITE ((pd_color){255, 255, 255, 255})

static inline pd_color pd_color_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    pd_color c = {r, g, b, a};
    return c;
}
static inline pd_color pd_color_from_argb(uint32_t argb) {
    pd_color c = {(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, (uint8_t)(argb >> 24)};
    return c;
}
/* Wire integers are signed 64-bit; only the low 32 bits carry the color. */
static inline pd_color pd_color_from_wire(int64_t value) { return pd_color_from_argb((uint32_t)value); }
static inline uint32_t pd_color_to_argb(pd_color c) {
    return ((uint32_t)c.a << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.b;
}
static inline bool pd_color_eq(pd_color x, pd_color y) {
    return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a;
}
static inline bool pd_color_is_transparent(pd_color c) { return c.a == 0; }
static inline bool pd_color_is_opaque(pd_color c) { return c.a == 255; }

pd_color pd_color_with_alpha(pd_color c, float alpha);
/* Non-premultiplied components in 0..=1. */
void pd_color_to_f32(pd_color c, float out[4]);
pd_color pd_color_lerp(pd_color from, pd_color to, float t);
float pd_color_luminance(pd_color c);

/* Rust `Option<Color>` */
typedef struct pd_opt_color {
    bool some;
    pd_color value;
} pd_opt_color;

static inline pd_opt_color pd_opt_color_some(pd_color c) {
    pd_opt_color o = {true, c};
    return o;
}
static inline bool pd_opt_color_eq(pd_opt_color x, pd_opt_color y) {
    return x.some == y.some && (!x.some || pd_color_eq(x.value, y.value));
}

#ifdef __cplusplus
}
#endif

#endif

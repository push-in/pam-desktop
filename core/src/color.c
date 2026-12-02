/* sRGB colors (color.rs). */
#include "pd_color.h"

#include <float.h>

pd_color pd_color_with_alpha(pd_color c, float alpha) {
    c.a = pd_f32_as_u8(pd_roundf((float)c.a * pd_clampf(alpha, 0.0f, 1.0f)));
    return c;
}

void pd_color_to_f32(pd_color c, float out[4]) {
    out[0] = (float)c.r / 255.0f;
    out[1] = (float)c.g / 255.0f;
    out[2] = (float)c.b / 255.0f;
    out[3] = (float)c.a / 255.0f;
}

static uint8_t lerp_channel(float c0, float c1, float a0, float a1, float t, float alpha) {
    float value = (c0 * a0 + (c1 * a1 - c0 * a0) * t) / alpha;
    return pd_f32_as_u8(pd_roundf(pd_clampf(value, 0.0f, 1.0f) * 255.0f));
}

pd_color pd_color_lerp(pd_color from, pd_color to, float t) {
    t = pd_clampf(t, 0.0f, 1.0f);
    /* Interpolate premultiplied so fading to transparent never darkens. */
    float x[4], y[4];
    pd_color_to_f32(from, x);
    pd_color_to_f32(to, y);
    float alpha = x[3] + (y[3] - x[3]) * t;
    if (alpha <= FLT_EPSILON) {
        return PD_COLOR_TRANSPARENT;
    }
    pd_color out;
    out.r = lerp_channel(x[0], y[0], x[3], y[3], t, alpha);
    out.g = lerp_channel(x[1], y[1], x[3], y[3], t, alpha);
    out.b = lerp_channel(x[2], y[2], x[3], y[3], t, alpha);
    out.a = pd_f32_as_u8(pd_roundf(alpha * 255.0f));
    return out;
}

float pd_color_luminance(pd_color c) {
    float v[4];
    pd_color_to_f32(c, v);
    return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
}

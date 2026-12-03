/* Chromium's `backdrop-filter: blur()` and translucent fills on 8-bit
 * pixels, for backends that composite a backdrop on the CPU (backdrop.rs).
 * The pixel work is pam_desktop_pixels (stage 2, pixels/). */
#ifndef PD_BACKDROP_H
#define PD_BACKDROP_H

#include "pd_base.h"
#include "pd_color.h"
#include "pd_style.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `skia_over(source, under)`: Skia's 8-bit blend of a translucent color over
 * another, opaque result. */
pd_color pd_backdrop_skia_over(pd_color source, pd_color under);

/* `box_sizes(sigma)`: the box sizes of Skia's blur into `out`; returns how
 * many (0 below one pixel, else 3). */
size_t pd_backdrop_box_sizes(float sigma, size_t out[3]);

/* `composite(pixels, width, height, stride, sigma, fill, boxes, scale)`:
 * `pixels` holds `length` bytes of opaque RGBA (`stride` bytes per row),
 * `fill` NULL for None, the boxes in logical units (x `scale`). Returns
 * false only when memory ran out (Rust aborts there). */
bool pd_backdrop_composite(uint8_t *pixels, size_t length, size_t width, size_t height, size_t stride, float sigma,
                           const pd_color *fill, const pd_backdrop_box *boxes, size_t box_count, float scale);

/* `backdrop_fill(decoration)`: the plain translucent background of a
 * backdrop-filter box; false for None. */
bool pd_backdrop_fill(const pd_decoration *decoration, pd_color *fill);

#ifdef __cplusplus
}
#endif

#endif

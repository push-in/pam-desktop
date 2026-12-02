/*
 * pam_desktop_pixels.h: Chromium's (Skia's) 8-bit CPU compositing of a
 * `backdrop-filter: blur()` box, its translucent fill and the box shadows
 * painted over it. A C11 port of `crates/pam-desktop-pixels/src/lib.rs`,
 * byte-identical to it (integer arithmetic, plus f32/f64 geometry that
 * rounds like Rust: build with -ffp-contract=off -fno-fast-math).
 *
 * See the Rust crate for the model (Electron 37 measurements): three-box
 * blur `d = floor(sigma * 3 * sqrt(2 pi) / 4 + 1/2)`, x then y, each rounded
 * to 8 bits, transparent edges; every blend is
 * `source premultiplied + floor(dst * (256 - alpha) / 256)`.
 */
#ifndef PAM_DESKTOP_PIXELS_H
#define PAM_DESKTOP_PIXELS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An outer `box-shadow`, in device pixels (`BoxShadow`). */
typedef struct pam_desktop_pixels_box_shadow {
    float offset[2];
    /* CSS blur radius (twice the deviation). */
    float blur;
    float spread;
    /* In the pixels' channel order, alpha last. */
    uint8_t color[4];
} pam_desktop_pixels_box_shadow;

/* A box painted right over the backdrop (`PaintedBox`), device pixels
 * relative to the image. */
typedef struct pam_desktop_pixels_painted_box {
    /* Left, top, right, bottom. */
    float rect[4];
    /* Top left, top right, bottom right, bottom left. */
    float radii[4];
    uint8_t has_shadow;
    uint8_t has_fill;
    uint8_t has_clip;
    uint8_t reserved;
    pam_desktop_pixels_box_shadow shadow;
    /* Translucent background, in the pixels' channel order, alpha last. */
    uint8_t fill[4];
    /* What the fill is cut to (left, top, right, bottom). */
    float clip[4];
} pam_desktop_pixels_painted_box;

/* A premultiplied channel `source` with `alpha` over the channel `under`. */
uint8_t pam_desktop_pixels_over_channel(uint32_t source, uint32_t alpha, uint8_t under);

/* Box sizes of Skia's blur for `sigma` (pixels) into `out`; answers how
 * many (0 below one pixel, else 3). */
size_t pam_desktop_pixels_box_sizes(float sigma, size_t out[3]);

/* How far a Skia blur of `sigma` spreads past the blurred shape, in pixels. */
size_t pam_desktop_pixels_blur_reach(float sigma);

/* `filter: blur(sigma)` of the antialiased rounded rectangle `rect` (left,
 * top, right, bottom; radii TL, TR, BR, BL) in the straight RGBA `color` on
 * a transparent `width` x `height` image. Writes premultiplied RGBA,
 * `width * 4` bytes per row, into `out` (`width * height * 4` bytes).
 * Answers 0, or -1 when memory ran out (`out` is then unspecified). */
int pam_desktop_pixels_blurred_box(size_t width, size_t height, const float rect[4],
                                   const float radii[4], const uint8_t color[4], float sigma,
                                   uint8_t *out);

/* `backdrop-filter: blur(sigma)`, an optional translucent RGBA `fill` (NULL
 * for none) and the `boxes` painted over it, applied in place to opaque
 * 4-byte pixels (`length` bytes, `stride` bytes per row). Does nothing when
 * the buffer is too small. Answers 0, or -1 when memory ran out. */
int pam_desktop_pixels_composite(uint8_t *pixels, size_t length, size_t width, size_t height,
                                 size_t stride, float sigma, const uint8_t *fill,
                                 const pam_desktop_pixels_painted_box *boxes, size_t box_count);

#ifdef __cplusplus
}
#endif

#endif /* PAM_DESKTOP_PIXELS_H */

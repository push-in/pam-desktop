/* backdrop.rs: the core side of the CPU backdrop compositing, over the
 * stage 2 pixels library. */
#include "pd_backdrop.h"

#include <stdlib.h>

#include "pam_desktop_pixels.h"

pd_color pd_backdrop_skia_over(pd_color source, pd_color under) {
    uint32_t alpha = source.a;
#define CHANNEL(s, d) pam_desktop_pixels_over_channel(((uint32_t)(s) * alpha + 127) / 255, alpha, (d))
    pd_color out = {CHANNEL(source.r, under.r), CHANNEL(source.g, under.g), CHANNEL(source.b, under.b), 255};
#undef CHANNEL
    return out;
}

size_t pd_backdrop_box_sizes(float sigma, size_t out[3]) { return pam_desktop_pixels_box_sizes(sigma, out); }

static void rgba(pd_color color, uint8_t out[4]) {
    out[0] = color.r;
    out[1] = color.g;
    out[2] = color.b;
    out[3] = color.a;
}

bool pd_backdrop_composite(uint8_t *pixels, size_t length, size_t width, size_t height, size_t stride, float sigma,
                           const pd_color *fill, const pd_backdrop_box *boxes, size_t box_count, float scale) {
    pam_desktop_pixels_painted_box *painted = pd_xcalloc(box_count ? box_count : 1, sizeof *painted);
    for (size_t i = 0; i < box_count; i++) {
        const pd_backdrop_box *b = &boxes[i];
        pam_desktop_pixels_painted_box *p = &painted[i];
        p->rect[0] = b->rect.x * scale;
        p->rect[1] = b->rect.y * scale;
        p->rect[2] = pd_rect_right(b->rect) * scale;
        p->rect[3] = pd_rect_bottom(b->rect) * scale;
        p->radii[0] = b->radii.top_left * scale;
        p->radii[1] = b->radii.top_right * scale;
        p->radii[2] = b->radii.bottom_right * scale;
        p->radii[3] = b->radii.bottom_left * scale;
        if (b->has_shadow && !b->shadow.inset) {
            p->has_shadow = 1;
            p->shadow.offset[0] = b->shadow.offset.x * scale;
            p->shadow.offset[1] = b->shadow.offset.y * scale;
            p->shadow.blur = b->shadow.blur * scale;
            p->shadow.spread = b->shadow.spread * scale;
            rgba(b->shadow.color, p->shadow.color);
        }
        if (b->fill.some) {
            p->has_fill = 1;
            rgba(b->fill.value, p->fill);
        }
        if (b->has_clip) {
            p->has_clip = 1;
            p->clip[0] = b->clip.x * scale;
            p->clip[1] = b->clip.y * scale;
            p->clip[2] = pd_rect_right(b->clip) * scale;
            p->clip[3] = pd_rect_bottom(b->clip) * scale;
        }
    }
    uint8_t color[4];
    if (fill) {
        rgba(*fill, color);
    }
    int status = pam_desktop_pixels_composite(pixels, length, width, height, stride, sigma, fill ? color : NULL,
                                              painted, box_count);
    free(painted);
    return status == 0;
}

bool pd_backdrop_fill(const pd_decoration *decoration, pd_color *fill) {
    pd_color background = decoration->background;
    if (decoration->backdrop_blur > 0.0f && background.a > 0 && background.a < 255 &&
        decoration->gradient_count == 0) {
        *fill = background;
        return true;
    }
    return false;
}

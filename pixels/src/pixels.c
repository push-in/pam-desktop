/*
 * Chromium's 8-bit CPU compositing of backdrop blurs, fills and box shadows.
 * A line-for-line port of crates/pam-desktop-pixels/src/lib.rs; the function
 * names are the Rust ones. Float-to-integer conversions saturate like Rust's
 * `as` (NaN to 0) and unsigned arithmetic wraps like a Rust release build.
 */
#include "pam_desktop_pixels.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define PI_F64 3.14159265358979323846264338327950288

/* ---- Rust `as` conversions (saturating, NaN to 0) ---------------------- */

static uint8_t f32_as_u8(float value) {
    if (!(value > 0.0f)) {
        return 0;
    }
    if (value >= 255.0f) {
        return 255;
    }
    return (uint8_t)value;
}

static uint32_t f32_as_u32(float value) {
    if (!(value > 0.0f)) {
        return 0;
    }
    if (value >= 4294967296.0f) {
        return UINT32_MAX;
    }
    return (uint32_t)value;
}

static size_t f32_as_usize(float value) {
    if (!(value > 0.0f)) {
        return 0;
    }
    if ((double)value >= ldexp(1.0, (int)(sizeof(size_t) * 8))) {
        return SIZE_MAX;
    }
    return (size_t)value;
}

static size_t f64_as_usize(double value) {
    if (!(value > 0.0)) {
        return 0;
    }
    if (value >= ldexp(1.0, (int)(sizeof(size_t) * 8))) {
        return SIZE_MAX;
    }
    return (size_t)value;
}

static int64_t f32_as_i64(float value) {
    if (value != value) {
        return 0;
    }
    if (value >= 9223372036854775808.0f) {
        return INT64_MAX;
    }
    if (value <= -9223372036854775808.0f) {
        return INT64_MIN;
    }
    return (int64_t)value;
}

/* Rust's `f32::min`/`max` (IEEE minNum/maxNum: a NaN operand loses). */
static float min_f32(float a, float b) {
    return fminf(a, b);
}

static float max_f32(float a, float b) {
    return fmaxf(a, b);
}

/* Rust's `f32::clamp` (NaN stays NaN). */
static float clamp_f32(float value, float low, float high) {
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

/* ---- public helpers ---------------------------------------------------- */

uint8_t pam_desktop_pixels_over_channel(uint32_t source, uint32_t alpha, uint8_t under) {
    uint32_t value = source + (((uint32_t)under * (256u - alpha)) >> 8);
    return (uint8_t)(value < 255u ? value : 255u);
}

size_t pam_desktop_pixels_box_sizes(float sigma, size_t out[3]) {
    double d = floor((double)sigma * 3.0 * sqrt(2.0 * PI_F64) / 4.0 + 0.5);
    if (d != d || d < 2.0) {
        return 0;
    }
    size_t size = f64_as_usize(d);
    out[0] = size;
    out[1] = size;
    out[2] = size % 2 == 1 ? size : size + 1;
    return 3;
}

size_t pam_desktop_pixels_blur_reach(float sigma) {
    size_t boxes[3];
    size_t count = pam_desktop_pixels_box_sizes(sigma, boxes);
    size_t reach = 0;
    for (size_t i = 0; i < count; i++) {
        reach += boxes[i] / 2 + 1;
    }
    return reach;
}

/* ---- blur -------------------------------------------------------------- */

typedef struct blur_scratch {
    uint32_t *line;
    uint32_t *next;
    size_t capacity; /* in lanes */
} blur_scratch;

static void scratch_free(blur_scratch *scratch) {
    free(scratch->line);
    free(scratch->next);
    scratch->line = NULL;
    scratch->next = NULL;
}

/* Blurs one line of `length` pixels of `lanes` bytes (`step` bytes apart
 * from `start`) into `out` (transparent beyond both ends): the boxes as
 * successive running sums, rounded once. */
static inline void blur_line(const uint8_t *source, size_t start, size_t step, size_t length,
                             const size_t *boxes, size_t box_count, blur_scratch *scratch,
                             uint8_t *out, size_t lanes) {
    size_t total = 0;
    uint32_t divisor = 1;
    for (size_t b = 0; b < box_count; b++) {
        total += boxes[b];
        divisor *= (uint32_t)boxes[b];
    }
    size_t radius = (total - box_count) / 2;
    uint32_t *line = scratch->line;
    uint32_t *next = scratch->next;
    size_t line_length = length + 2 * radius;
    memset(line, 0, radius * lanes * sizeof(uint32_t));
    for (size_t i = 0; i < length; i++) {
        size_t at = start + i * step;
        for (size_t lane = 0; lane < lanes; lane++) {
            line[(radius + i) * lanes + lane] = source[at + lane];
        }
    }
    memset(line + (radius + length) * lanes, 0, radius * lanes * sizeof(uint32_t));
    /* Each box ("valid" convolution) shortens the line by its size minus one. */
    for (size_t b = 0; b < box_count; b++) {
        size_t size = boxes[b];
        uint32_t sum[4] = {0, 0, 0, 0};
        for (size_t i = 0; i < size; i++) {
            for (size_t lane = 0; lane < lanes; lane++) {
                sum[lane] += line[i * lanes + lane];
            }
        }
        size_t written = 0;
        for (size_t lane = 0; lane < lanes; lane++) {
            next[lane] = sum[lane];
        }
        written++;
        for (size_t i = size; i < line_length; i++) {
            for (size_t lane = 0; lane < lanes; lane++) {
                sum[lane] = sum[lane] + line[i * lanes + lane] - line[(i - size) * lanes + lane];
                next[written * lanes + lane] = sum[lane];
            }
            written++;
        }
        uint32_t *swap = line;
        line = next;
        next = swap;
        line_length = written;
    }
    size_t count = length < line_length ? length : line_length;
    for (size_t i = 0; i < count; i++) {
        for (size_t lane = 0; lane < lanes; lane++) {
            out[i * lanes + lane] = (uint8_t)((line[i * lanes + lane] + divisor / 2) / divisor);
        }
    }
    scratch->line = line;
    scratch->next = next;
}

static bool scratch_reserve(blur_scratch *scratch, size_t lanes_needed) {
    if (scratch->capacity >= lanes_needed) {
        return true;
    }
    uint32_t *line = realloc(scratch->line, lanes_needed * sizeof(uint32_t));
    if (line == NULL) {
        return false;
    }
    scratch->line = line;
    uint32_t *next = realloc(scratch->next, lanes_needed * sizeof(uint32_t));
    if (next == NULL) {
        return false;
    }
    scratch->next = next;
    scratch->capacity = lanes_needed;
    return true;
}

/* Separable blur of a `width` x `height` image of `lanes`-byte pixels
 * (`stride` bytes per row): x pass, then y pass, each rounded. Answers a
 * new `width * height * lanes` buffer, or NULL when memory ran out. */
static uint8_t *blur_image(const uint8_t *pixels, size_t width, size_t height, size_t stride,
                           const size_t *boxes, size_t box_count, size_t lanes) {
    size_t total = 0;
    for (size_t b = 0; b < box_count; b++) {
        total += boxes[b];
    }
    size_t radius = (total - box_count) / 2;
    size_t longest = width > height ? width : height;
    blur_scratch scratch = {NULL, NULL, 0};
    uint8_t *columns = malloc(width * height * lanes);
    uint8_t *row = malloc(longest * lanes);
    uint8_t *blurred = malloc(width * height * lanes);
    if (columns == NULL || row == NULL || blurred == NULL ||
        !scratch_reserve(&scratch, (longest + 2 * radius) * lanes)) {
        free(columns);
        free(row);
        free(blurred);
        scratch_free(&scratch);
        return NULL;
    }
    /* The x pass, stored column by column so the y pass reads lines. */
    for (size_t y = 0; y < height; y++) {
        blur_line(pixels, y * stride, lanes, width, boxes, box_count, &scratch, row, lanes);
        for (size_t x = 0; x < width; x++) {
            memcpy(columns + (x * height + y) * lanes, row + x * lanes, lanes);
        }
    }
    for (size_t x = 0; x < width; x++) {
        blur_line(columns, x * height * lanes, lanes, height, boxes, box_count, &scratch, row,
                  lanes);
        for (size_t y = 0; y < height; y++) {
            memcpy(blurred + (y * width + x) * lanes, row + y * lanes, lanes);
        }
    }
    free(columns);
    free(row);
    scratch_free(&scratch);
    return blurred;
}

/* ---- coverage ---------------------------------------------------------- */

static float span(float from, float to, float start) {
    return clamp_f32(min_f32(to, start + 1.0f) - max_f32(from, start), 0.0f, 1.0f);
}

/* The corner circle (center and radius) a point falls in, if any. */
static bool corner(float px, float py, const float rect[4], const float radii[4], float *cx,
                   float *cy, float *r) {
    float left = rect[0], top = rect[1], right = rect[2], bottom = rect[3];
    if (px < left + max_f32(radii[0], radii[3]) && py < top + radii[0]) {
        *cx = left + radii[0];
        *cy = top + radii[0];
        *r = radii[0];
    } else if (px > right - radii[1] && py < top + radii[1]) {
        *cx = right - radii[1];
        *cy = top + radii[1];
        *r = radii[1];
    } else if (px > right - radii[2] && py > bottom - radii[2]) {
        *cx = right - radii[2];
        *cy = bottom - radii[2];
        *r = radii[2];
    } else if (px < left + radii[3] && py > bottom - radii[3]) {
        *cx = left + radii[3];
        *cy = bottom - radii[3];
        *r = radii[3];
    } else {
        return false;
    }
    return *r > 0.0f;
}

/* Coverage (0..=255) of the pixel at (`x`, `y`) by a rounded rectangle. */
static uint8_t rrect_coverage(float x, float y, const float rect[4], const float radii[4]) {
    float left = rect[0], top = rect[1], right = rect[2], bottom = rect[3];
    float straight = span(left, right, x) * span(top, bottom, y);
    if (straight <= 0.0f) {
        return 0;
    }
    float cx, cy, r;
    bool near_corner = corner(x, y, rect, radii, &cx, &cy, &r) ||
                       corner(x + 1.0f, y, rect, radii, &cx, &cy, &r) ||
                       corner(x, y + 1.0f, rect, radii, &cx, &cy, &r) ||
                       corner(x + 1.0f, y + 1.0f, rect, radii, &cx, &cy, &r);
    if (!near_corner) {
        return f32_as_u8(straight * 255.0f + 0.5f);
    }
    /* Corners: 4x4 samples. */
    int inside = 0;
    for (int sy = 0; sy < 4; sy++) {
        for (int sx = 0; sx < 4; sx++) {
            float px = x + ((float)sx + 0.5f) / 4.0f;
            float py = y + ((float)sy + 0.5f) / 4.0f;
            if (px < left || px > right || py < top || py > bottom) {
                continue;
            }
            if (corner(px, py, rect, radii, &cx, &cy, &r)) {
                float dx = px - cx;
                float dy = py - cy;
                if (dx * dx + dy * dy > r * r) {
                    continue;
                }
            }
            inside++;
        }
    }
    return f32_as_u8((float)inside / 16.0f * 255.0f + 0.5f);
}

/* ---- blurred box ------------------------------------------------------- */

int pam_desktop_pixels_blurred_box(size_t width, size_t height, const float rect[4],
                                   const float radii[4], const uint8_t color[4], float sigma,
                                   uint8_t *out) {
    size_t length = width * height * 4;
    if (length > 0) {
        memset(out, 0, length);
    }
    for (size_t y = 0; y < height; y++) {
        for (size_t x = 0; x < width; x++) {
            uint32_t coverage = rrect_coverage((float)x, (float)y, rect, radii);
            if (coverage == 0) {
                continue;
            }
            uint32_t alpha = ((uint32_t)color[3] * coverage + 127) / 255;
            size_t at = (y * width + x) * 4;
            for (size_t channel = 0; channel < 3; channel++) {
                out[at + channel] = (uint8_t)(((uint32_t)color[channel] * alpha + 127) / 255);
            }
            out[at + 3] = (uint8_t)alpha;
        }
    }
    size_t kernel[3];
    size_t kernel_count = pam_desktop_pixels_box_sizes(sigma, kernel);
    if (kernel_count == 0 || width == 0 || height == 0) {
        return 0;
    }
    uint8_t *blurred = blur_image(out, width, height, width * 4, kernel, kernel_count, 4);
    if (blurred == NULL) {
        return -1;
    }
    memcpy(out, blurred, length);
    free(blurred);
    return 0;
}

/* ---- composite --------------------------------------------------------- */

/* The 8-bit alpha (paint alpha included) of an outer `box-shadow` of
 * `owner` over a `width` x `height` image, written into `alpha`. */
static int shadow_alpha(size_t width, size_t height, const pam_desktop_pixels_painted_box *owner,
                        const pam_desktop_pixels_box_shadow *shadow, uint8_t *alpha) {
    float spread = shadow->spread;
    float rect[4] = {
        owner->rect[0] + shadow->offset[0] - spread,
        owner->rect[1] + shadow->offset[1] - spread,
        owner->rect[2] + shadow->offset[0] + spread,
        owner->rect[3] + shadow->offset[1] + spread,
    };
    float radii[4];
    for (int i = 0; i < 4; i++) {
        float r = owner->radii[i];
        radii[i] = r > 0.0f ? max_f32(r + spread, 0.0f) : 0.0f;
    }
    size_t boxes[3];
    size_t box_count = pam_desktop_pixels_box_sizes(shadow->blur / 2.0f, boxes);
    size_t box_total = 0;
    for (size_t b = 0; b < box_count; b++) {
        box_total += boxes[b];
    }
    float reach = (float)box_total / 2.0f + 2.0f;
    /* The mask covers the whole blurred shadow, also beyond the image. */
    int64_t x0 = f32_as_i64(floorf(rect[0] - reach));
    int64_t y0 = f32_as_i64(floorf(rect[1] - reach));
    int64_t x1 = f32_as_i64(ceilf(rect[2] + reach));
    int64_t y1 = f32_as_i64(ceilf(rect[3] + reach));
    memset(alpha, 0, width * height);
    if (x1 <= x0 || y1 <= y0 || x1 < 0 || y1 < 0 || x0 > (int64_t)width ||
        y0 > (int64_t)height) {
        return 0;
    }
    size_t mw = (size_t)(x1 - x0);
    size_t mh = (size_t)(y1 - y0);
    uint8_t *mask = malloc(mw * mh);
    if (mask == NULL) {
        return -1;
    }
    for (size_t my = 0; my < mh; my++) {
        for (size_t mx = 0; mx < mw; mx++) {
            mask[my * mw + mx] = rrect_coverage((float)(x0 + (int64_t)mx),
                                                (float)(y0 + (int64_t)my), rect, radii);
        }
    }
    uint8_t *blurred = mask;
    if (box_count > 0) {
        blurred = blur_image(mask, mw, mh, mw, boxes, box_count, 1);
        free(mask);
        if (blurred == NULL) {
            return -1;
        }
    }
    uint32_t paint = shadow->color[3];
    for (size_t y = 0; y < height; y++) {
        int64_t my = (int64_t)y - y0;
        if (my < 0 || my >= (int64_t)mh) {
            continue;
        }
        for (size_t x = 0; x < width; x++) {
            int64_t mx = (int64_t)x - x0;
            if (mx < 0 || mx >= (int64_t)mw) {
                continue;
            }
            uint32_t coverage = blurred[(size_t)my * mw + (size_t)mx];
            alpha[y * width + x] = (uint8_t)((paint * (coverage + 1)) >> 8);
        }
    }
    free(blurred);
    /* Outer shadows are not painted under their box. */
    const float *inside = owner->rect;
    size_t ys = f32_as_usize(max_f32(floorf(inside[1]), 0.0f));
    size_t ye = f32_as_usize(max_f32(min_f32(ceilf(inside[3]), (float)height), 0.0f));
    size_t xs = f32_as_usize(max_f32(floorf(inside[0]), 0.0f));
    size_t xe = f32_as_usize(max_f32(min_f32(ceilf(inside[2]), (float)width), 0.0f));
    for (size_t y = ys; y < ye; y++) {
        for (size_t x = xs; x < xe; x++) {
            uint32_t covered = rrect_coverage((float)x, (float)y, inside, owner->radii);
            size_t at = y * width + x;
            alpha[at] = (uint8_t)(((uint32_t)alpha[at] * (255 - covered) + 127) / 255);
        }
    }
    return 0;
}

typedef struct shadow_field {
    uint8_t *alpha;
    const uint8_t *color;
} shadow_field;

/* The backdrop's layer (its fill, then the shadows over it) over the
 * blurred backdrop. */
static void mask_layer(uint8_t *pixels, size_t width, size_t height, size_t stride,
                       const uint8_t *fill, const shadow_field *shadows, size_t shadow_count) {
    uint32_t fill_rgb[3] = {0, 0, 0};
    uint32_t fill_alpha = 0;
    if (fill != NULL) {
        fill_alpha = fill[3];
        for (size_t channel = 0; channel < 3; channel++) {
            fill_rgb[channel] = ((uint32_t)fill[channel] * fill_alpha + 127) / 255;
        }
    }
    for (size_t y = 0; y < height; y++) {
        for (size_t x = 0; x < width; x++) {
            uint32_t rgb[3] = {fill_rgb[0], fill_rgb[1], fill_rgb[2]};
            uint32_t alpha = fill_alpha;
            for (size_t s = 0; s < shadow_count; s++) {
                uint32_t shade = shadows[s].alpha[y * width + x];
                if (shade == 0) {
                    continue;
                }
                const uint8_t *color = shadows[s].color;
                for (size_t channel = 0; channel < 3; channel++) {
                    uint32_t source = ((uint32_t)color[channel] * shade + 127) / 255;
                    rgb[channel] = source + ((rgb[channel] * (256 - shade)) >> 8);
                }
                alpha = shade + ((alpha * (256 - shade)) >> 8);
            }
            if (alpha == 0) {
                continue;
            }
            size_t at = y * stride + x * 4;
            uint32_t capped = alpha < 255 ? alpha : 255;
            for (size_t channel = 0; channel < 3; channel++) {
                pixels[at + channel] =
                    pam_desktop_pixels_over_channel(rgb[channel], capped, pixels[at + channel]);
            }
            pixels[at + 3] = 255;
        }
    }
}

typedef struct filled_box {
    const pam_desktop_pixels_painted_box *owner;
    size_t area[4]; /* x0, y0, x1, y1 */
} filled_box;

/* The boxes' translucent backgrounds as one layer, then that layer over the
 * pixels. */
static int box_fills(uint8_t *pixels, size_t width, size_t height, size_t stride,
                     const pam_desktop_pixels_painted_box *boxes, size_t box_count) {
    if (box_count == 0) {
        return 0;
    }
    filled_box *filled = malloc(box_count * sizeof(filled_box));
    if (filled == NULL) {
        return -1;
    }
    size_t filled_count = 0;
    for (size_t i = 0; i < box_count; i++) {
        const pam_desktop_pixels_painted_box *owner = &boxes[i];
        if (!owner->has_fill || owner->fill[3] == 0) {
            continue;
        }
        float left = owner->rect[0], top = owner->rect[1];
        float right = owner->rect[2], bottom = owner->rect[3];
        if (owner->has_clip) {
            left = max_f32(left, owner->clip[0]);
            top = max_f32(top, owner->clip[1]);
            right = min_f32(right, owner->clip[2]);
            bottom = min_f32(bottom, owner->clip[3]);
        }
        size_t x0 = f32_as_usize(max_f32(floorf(left), 0.0f));
        size_t y0 = f32_as_usize(max_f32(floorf(top), 0.0f));
        size_t x1 = f32_as_usize(max_f32(min_f32(ceilf(right), (float)width), 0.0f));
        size_t y1 = f32_as_usize(max_f32(min_f32(ceilf(bottom), (float)height), 0.0f));
        if (x1 < x0) {
            x1 = x0;
        }
        if (y1 < y0) {
            y1 = y0;
        }
        if (x1 > x0 && y1 > y0) {
            filled[filled_count].owner = owner;
            filled[filled_count].area[0] = x0;
            filled[filled_count].area[1] = y0;
            filled[filled_count].area[2] = x1;
            filled[filled_count].area[3] = y1;
            filled_count++;
        }
    }
    if (filled_count == 0) {
        free(filled);
        return 0;
    }
    size_t area[4] = {filled[0].area[0], filled[0].area[1], filled[0].area[2], filled[0].area[3]};
    for (size_t i = 0; i < filled_count; i++) {
        const size_t *a = filled[i].area;
        area[0] = area[0] < a[0] ? area[0] : a[0];
        area[1] = area[1] < a[1] ? area[1] : a[1];
        area[2] = area[2] > a[2] ? area[2] : a[2];
        area[3] = area[3] > a[3] ? area[3] : a[3];
    }
    size_t aw = area[2] - area[0];
    size_t ah = area[3] - area[1];
    /* Premultiplied layer: R, G, B, A. */
    uint8_t *layer = calloc(aw * ah, 4);
    if (layer == NULL) {
        free(filled);
        return -1;
    }
    for (size_t i = 0; i < filled_count; i++) {
        const pam_desktop_pixels_painted_box *owner = filled[i].owner;
        const uint8_t *fill = owner->fill;
        uint32_t paint = fill[3];
        for (size_t y = filled[i].area[1]; y < filled[i].area[3]; y++) {
            for (size_t x = filled[i].area[0]; x < filled[i].area[2]; x++) {
                uint32_t coverage = rrect_coverage((float)x, (float)y, owner->rect, owner->radii);
                if (owner->has_clip) {
                    const float *clip = owner->clip;
                    float inside = span(clip[0], clip[2], (float)x) * span(clip[1], clip[3], (float)y);
                    coverage = f32_as_u32((float)coverage * inside + 0.5f);
                }
                if (coverage == 0) {
                    continue;
                }
                uint32_t alpha = coverage == 255 ? paint : (paint * (coverage + 1)) >> 8;
                uint8_t *cell = layer + ((y - area[1]) * aw + (x - area[0])) * 4;
                for (size_t channel = 0; channel < 3; channel++) {
                    uint32_t source = ((uint32_t)fill[channel] * alpha + 127) / 255;
                    cell[channel] = pam_desktop_pixels_over_channel(source, alpha, cell[channel]);
                }
                cell[3] = pam_desktop_pixels_over_channel(alpha, alpha, cell[3]);
            }
        }
    }
    for (size_t y = area[1]; y < area[3]; y++) {
        for (size_t x = area[0]; x < area[2]; x++) {
            const uint8_t *cell = layer + ((y - area[1]) * aw + (x - area[0])) * 4;
            if (cell[3] == 0) {
                continue;
            }
            size_t at = y * stride + x * 4;
            for (size_t channel = 0; channel < 3; channel++) {
                pixels[at + channel] =
                    pam_desktop_pixels_over_channel(cell[channel], cell[3], pixels[at + channel]);
            }
        }
    }
    free(layer);
    free(filled);
    return 0;
}

int pam_desktop_pixels_composite(uint8_t *pixels, size_t length, size_t width, size_t height,
                                 size_t stride, float sigma, const uint8_t *fill,
                                 const pam_desktop_pixels_painted_box *boxes, size_t box_count) {
    if (width == 0 || height == 0 || length < stride * (height - 1) + width * 4) {
        return 0;
    }
    size_t kernel[3];
    size_t kernel_count = pam_desktop_pixels_box_sizes(sigma, kernel);
    if (kernel_count > 0) {
        uint8_t *blurred = blur_image(pixels, width, height, stride, kernel, kernel_count, 4);
        if (blurred == NULL) {
            return -1;
        }
        /* The blur over the unblurred backdrop. */
        for (size_t y = 0; y < height; y++) {
            for (size_t x = 0; x < width; x++) {
                size_t at = y * stride + x * 4;
                const uint8_t *pixel = blurred + (y * width + x) * 4;
                uint32_t alpha = pixel[3];
                for (size_t channel = 0; channel < 3; channel++) {
                    pixels[at + channel] =
                        pam_desktop_pixels_over_channel(pixel[channel], alpha, pixels[at + channel]);
                }
                pixels[at + 3] = 255;
            }
        }
        free(blurred);
    }
    if (fill != NULL && fill[3] == 0) {
        fill = NULL;
    }
    /* The boxes' shadows, last box first. */
    shadow_field *shadows = NULL;
    size_t shadow_count = 0;
    int status = 0;
    if (box_count > 0) {
        shadows = malloc(box_count * sizeof(shadow_field));
        if (shadows == NULL) {
            return -1;
        }
    }
    for (size_t i = box_count; i-- > 0;) {
        const pam_desktop_pixels_painted_box *owner = &boxes[i];
        if (!owner->has_shadow || owner->shadow.color[3] == 0) {
            continue;
        }
        uint8_t *alpha = malloc(width * height);
        if (alpha == NULL || shadow_alpha(width, height, owner, &owner->shadow, alpha) != 0) {
            free(alpha);
            status = -1;
            break;
        }
        shadows[shadow_count].alpha = alpha;
        shadows[shadow_count].color = owner->shadow.color;
        shadow_count++;
    }
    if (status == 0 && (fill != NULL || shadow_count > 0)) {
        mask_layer(pixels, width, height, stride, fill, shadows, shadow_count);
    }
    for (size_t s = 0; s < shadow_count; s++) {
        free(shadows[s].alpha);
    }
    free(shadows);
    if (status != 0) {
        return status;
    }
    return box_fills(pixels, width, height, stride, boxes, box_count);
}

/* paint.rs: box decoration, images and drawing surfaces painted with Core
 * Graphics inside a flipped view (the origin is the top-left corner, y
 * points down). Arithmetic stays in float, as the Rust code's f32. */
#import "appkit.h"
#import "paint.h"
#import "text.h"

#include <float.h>

/* Control point distance of the cubic that approximates a quarter circle. */
static const float KAPPA = 0.5522848f;
/* Stops a repeating gradient may expand to. */
#define MAX_REPEATED_STOPS 512
/* Rust f32::to_radians. */
static const float RADS_PER_DEG = 3.14159274f / 180.0f;

/* Core Graphics takes shadow offsets in the context's base space, which no
   transform reaches. The backing layer of a flipped view has flipped
   contents, so that space already has its origin at the top-left corner and
   a positive y falls below the shape. */
static const bool SHADOW_SPACE_Y_DOWN = true;

CGSize shadow_offset(pam_desktop_point offset)
{
    return CGSizeMake((CGFloat)offset.x, (CGFloat)(SHADOW_SPACE_Y_DOWN ? offset.y : -offset.y));
}

/* Receives path segments: the current path of a context, or a path object. */
typedef struct path_sink {
    CGContextRef context;
    CGMutablePathRef path;
} path_sink;

static void sink_move_to(path_sink *s, float x, float y)
{
    if (s->context)
        CGContextMoveToPoint(s->context, x, y);
    else
        CGPathMoveToPoint(s->path, NULL, x, y);
}

static void sink_line_to(path_sink *s, float x, float y)
{
    if (s->context)
        CGContextAddLineToPoint(s->context, x, y);
    else
        CGPathAddLineToPoint(s->path, NULL, x, y);
}

static void sink_curve_to(path_sink *s, float x1, float y1, float x2, float y2, float x, float y)
{
    if (s->context)
        CGContextAddCurveToPoint(s->context, x1, y1, x2, y2, x, y);
    else
        CGPathAddCurveToPoint(s->path, NULL, x1, y1, x2, y2, x, y);
}

static void sink_close(path_sink *s)
{
    if (s->context)
        CGContextClosePath(s->context);
    else
        CGPathCloseSubpath(s->path);
}

pab_rounded_rect rounded_rect_new(pam_desktop_size size, pam_desktop_radii radii, pam_desktop_insets insets)
{
    pab_rounded_rect out;
    out.rect = (pam_desktop_rect){insets.left, insets.top, fmaxf(size.width - insets_horizontal(insets), 0.0f),
                                  fmaxf(size.height - insets_vertical(insets), 0.0f)};
    pam_desktop_radii r = pam_desktop_radii_clamped(radii, size);
#define CORNER(i, radius, h, v)                                                                                    \
    out.corners[i][0] = fmaxf((radius) - (h), 0.0f);                                                               \
    out.corners[i][1] = fmaxf((radius) - (v), 0.0f)
    CORNER(0, r.top_left, insets.left, insets.top);
    CORNER(1, r.top_right, insets.right, insets.top);
    CORNER(2, r.bottom_right, insets.right, insets.bottom);
    CORNER(3, r.bottom_left, insets.left, insets.bottom);
#undef CORNER
    return out;
}

static float grow(float radius, float amount)
{
    return radius <= 0.0f && amount > 0.0f ? 0.0f : fmaxf(radius + amount, 0.0f);
}

/* The outline grown by `amount` on every side (shadow spread). Sharp corners
   stay sharp, as in CSS. */
pab_rounded_rect rounded_rect_outset(const pab_rounded_rect *self, float amount)
{
    pab_rounded_rect out;
    pam_desktop_rect rect = rect_outset(self->rect, amount);
    out.rect = (pam_desktop_rect){rect.x, rect.y, fmaxf(rect.width, 0.0f), fmaxf(rect.height, 0.0f)};
    for (int i = 0; i < 4; i++) {
        out.corners[i][0] = grow(self->corners[i][0], amount);
        out.corners[i][1] = grow(self->corners[i][1], amount);
    }
    return out;
}

pab_rounded_rect rounded_rect_translate(const pab_rounded_rect *self, float dx, float dy)
{
    pab_rounded_rect out = *self;
    out.rect.x = self->rect.x + dx;
    out.rect.y = self->rect.y + dy;
    return out;
}

bool rounded_rect_is_rect(const pab_rounded_rect *self)
{
    for (int i = 0; i < 4; i++)
        if (!(self->corners[i][0] <= 0.0f || self->corners[i][1] <= 0.0f))
            return false;
    return true;
}

bool rounded_rect_uniform_radius(const pab_rounded_rect *self, float *radius)
{
    float r = self->corners[0][0];
    for (int i = 0; i < 4; i++)
        if (!(self->corners[i][0] == r && self->corners[i][1] == r))
            return false;
    *radius = r;
    return true;
}

static void rounded_rect_add_to(const pab_rounded_rect *self, path_sink *sink)
{
    float x = self->rect.x, y = self->rect.y, width = self->rect.width, height = self->rect.height;
    float right = x + width, bottom = y + height;
    if (rounded_rect_is_rect(self)) {
        sink_move_to(sink, x, y);
        sink_line_to(sink, right, y);
        sink_line_to(sink, right, bottom);
        sink_line_to(sink, x, bottom);
        sink_close(sink);
        return;
    }
    /* Radii never exceed half the box they were clamped to, but an inset or
       outset copy is clamped again to stay a valid outline. */
    float c[4][2];
    for (int i = 0; i < 4; i++) {
        c[i][0] = fmaxf(fminf(self->corners[i][0], width / 2.0f), 0.0f);
        c[i][1] = fmaxf(fminf(self->corners[i][1], height / 2.0f), 0.0f);
    }
    const float k = 1.0f - KAPPA;
    float *tl = c[0], *tr = c[1], *br = c[2], *bl = c[3];
    sink_move_to(sink, x + tl[0], y);
    sink_line_to(sink, right - tr[0], y);
    sink_curve_to(sink, right - tr[0] * k, y, right, y + tr[1] * k, right, y + tr[1]);
    sink_line_to(sink, right, bottom - br[1]);
    sink_curve_to(sink, right, bottom - br[1] * k, right - br[0] * k, bottom, right - br[0], bottom);
    sink_line_to(sink, x + bl[0], bottom);
    sink_curve_to(sink, x + bl[0] * k, bottom, x, bottom - bl[1] * k, x, bottom - bl[1]);
    sink_line_to(sink, x, y + tl[1]);
    sink_curve_to(sink, x, y + tl[1] * k, x + tl[0] * k, y, x + tl[0], y);
    sink_close(sink);
}

void rounded_rect_add_to_context(const pab_rounded_rect *self, CGContextRef context)
{
    path_sink sink = {.context = context};
    rounded_rect_add_to(self, &sink);
}

CGPathRef rounded_rect_path(const pab_rounded_rect *self)
{
    path_sink sink = {.path = CGPathCreateMutable()};
    rounded_rect_add_to(self, &sink);
    return sink.path;
}

static void add_rect(path_sink *sink, pam_desktop_rect rect)
{
    float right = rect.x + rect.width, bottom = rect.y + rect.height;
    sink_move_to(sink, rect.x, rect.y);
    sink_line_to(sink, right, rect.y);
    sink_line_to(sink, right, bottom);
    sink_line_to(sink, rect.x, bottom);
    sink_close(sink);
}

/* `frame` with this outline cut out of it (fill with the even-odd rule). */
CGPathRef rounded_rect_cutout_path(const pab_rounded_rect *self, pam_desktop_rect frame)
{
    path_sink sink = {.path = CGPathCreateMutable()};
    add_rect(&sink, frame);
    rounded_rect_add_to(self, &sink);
    return sink.path;
}

static void set_fill(CGContextRef context, pam_desktop_color color)
{
    CGColorRef c = cg_color(color);
    CGContextSetFillColorWithColor(context, c);
    CGColorRelease(c);
}

static void set_stroke(CGContextRef context, pam_desktop_color color)
{
    CGColorRef c = cg_color(color);
    CGContextSetStrokeColorWithColor(context, c);
    CGColorRelease(c);
}

static void fill_rect(CGContextRef context, pam_desktop_rect rect) { CGContextFillRect(context, cg_rect(rect)); }

typedef struct offset_color {
    float offset;
    pam_desktop_color color;
} offset_color;

/* Core Graphics interpolates stops unpremultiplied; CSS interpolates with
   premultiplied alpha, so a fade to `transparent` keeps its hue instead of
   darkening. A transparent stop takes each neighbour's colour on its side
   (exact), and a segment between two different partial alphas gets
   premultiplied intermediate stops. `out` holds 9 entries per stop. */
static size_t premultiplied_stops(const pam_desktop_gradient_stop *source, size_t count, offset_color *out)
{
    const uint8_t STEPS = 8;
    size_t n = 0;
    for (size_t index = 0; index < count; index++) {
        const pam_desktop_gradient_stop *stop = &source[index];
        const pam_desktop_gradient_stop *previous = index > 0 ? &source[index - 1] : NULL;
        if (stop->color.a == 0) {
            const pam_desktop_gradient_stop *next = index + 1 < count ? &source[index + 1] : NULL;
            if (!previous && !next)
                out[n++] = (offset_color){stop->offset, stop->color};
            if (previous) {
                pam_desktop_color c = previous->color;
                c.a = 0;
                out[n++] = (offset_color){stop->offset, c};
            }
            if (next) {
                pam_desktop_color c = next->color;
                c.a = 0;
                out[n++] = (offset_color){stop->offset, c};
            }
            continue;
        }
        if (previous && previous->color.a != 0 && previous->color.a != stop->color.a &&
            !(previous->color.r == stop->color.r && previous->color.g == stop->color.g &&
              previous->color.b == stop->color.b)) {
            for (uint8_t step = 1; step < STEPS; step++) {
                float t = (float)step / (float)STEPS;
                out[n++] = (offset_color){previous->offset + (stop->offset - previous->offset) * t,
                                          pam_desktop_color_lerp(previous->color, stop->color, t)};
            }
        }
        out[n++] = (offset_color){stop->offset, stop->color};
    }
    return n;
}

static CGColorSpaceRef srgb(void)
{
    static CGColorSpaceRef space;
    if (!space)
        space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return space;
}

static CGGradientRef cg_gradient(const pam_desktop_gradient_stop *stops, size_t count) CF_RETURNS_RETAINED;
static CGGradientRef cg_gradient(const pam_desktop_gradient_stop *stops, size_t count)
{
    if (count == 0)
        return NULL;
    offset_color *flat = malloc(count * 9 * sizeof *flat);
    size_t n = premultiplied_stops(stops, count, flat);
    CGFloat *components = malloc(n * 4 * sizeof(CGFloat));
    CGFloat *locations = malloc(n * sizeof(CGFloat));
    for (size_t i = 0; i < n; i++) {
        pab_color_f(flat[i].color, &components[i * 4]);
        locations[i] = (CGFloat)pab_clampf(flat[i].offset, 0.0f, 1.0f);
    }
    CGGradientRef gradient = CGGradientCreateWithColorComponents(srgb(), components, locations, n);
    free(flat);
    free(components);
    free(locations);
    return gradient;
}

static int32_t sat_i32(float v)
{
    return v != v ? 0 : v <= -2147483648.0f ? INT32_MIN : v >= 2147483648.0f ? INT32_MAX : (int32_t)v;
}

/* Stops of a repeating gradient unrolled over `from..to` (in units of the
   gradient line), renormalised to 0..1 over that range. `out` holds
   repeat_capacity(count) stops. */
static size_t repeat_capacity(size_t count) { return count > MAX_REPEATED_STOPS ? count : MAX_REPEATED_STOPS; }
static size_t repeated_stops(const pam_desktop_gradient_stop *stops, size_t count, float from, float to,
                             pam_desktop_gradient_stop *out)
{
    if (count == 0)
        return 0;
    const pam_desktop_gradient_stop *first = &stops[0], *last = &stops[count - 1];
    float period = last->offset - first->offset;
    float span = to - from;
    if (period <= 1e-4f || span <= 0.0f) {
        memcpy(out, stops, count * sizeof *out);
        return count;
    }
    int32_t start = sat_i32(floorf((from - first->offset) / period));
    int32_t end = sat_i32(ceilf((to - first->offset) / period));
    int32_t after = start == INT32_MAX ? INT32_MAX : start + 1;
    int32_t limit = end > after ? end : after;
    size_t n = 0;
    for (int32_t cycle = start; cycle < limit; cycle++) {
        for (size_t i = 0; i < count; i++) {
            if (n >= MAX_REPEATED_STOPS)
                return n;
            float offset = stops[i].offset + (float)cycle * period;
            out[n++] = (pam_desktop_gradient_stop){stops[i].color, pab_clampf((offset - from) / span, 0.0f, 1.0f)};
        }
    }
    return n;
}

/* Fills the current clip with `gradient`, laid out for a box of `size`. */
static void paint_gradient(CGContextRef context, pam_desktop_size size, const pam_desktop_gradient *gradient)
{
    if (gradient->stop_count == 0 || size_is_empty(size))
        return;
    const CGGradientDrawingOptions extend =
        kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation;
    const pam_desktop_point corners[4] = {{0, 0}, {size.width, 0}, {size.width, size.height}, {0, size.height}};
    switch (gradient->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR:
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS: {
        pam_desktop_point start, end;
        if (!pam_desktop_gradient_line(gradient, size, &start, &end))
            return;
        float dx = end.x - start.x, dy = end.y - start.y;
        float length_squared = dx * dx + dy * dy;
        if (gradient->repeating && length_squared > 0.0f) {
            /* Cover the box: project its corners on the gradient line. */
            float from = FLT_MAX, to = -FLT_MAX;
            for (int i = 0; i < 4; i++) {
                float t = ((corners[i].x - start.x) * dx + (corners[i].y - start.y) * dy) / length_squared;
                from = fminf(from, t);
                to = fmaxf(to, t);
            }
            pam_desktop_gradient_stop *stops = malloc(repeat_capacity(gradient->stop_count) * sizeof *stops);
            size_t n = repeated_stops(gradient->stops, gradient->stop_count, from, to, stops);
            CGGradientRef native = cg_gradient(stops, n);
            free(stops);
            if (!native)
                return;
            CGPoint a = cg_point((pam_desktop_point){start.x + dx * from, start.y + dy * from});
            CGPoint b = cg_point((pam_desktop_point){start.x + dx * to, start.y + dy * to});
            CGContextDrawLinearGradient(context, native, a, b, extend);
            CGGradientRelease(native);
        } else {
            CGGradientRef native = cg_gradient(gradient->stops, gradient->stop_count);
            if (native) {
                CGContextDrawLinearGradient(context, native, cg_point(start), cg_point(end), extend);
                CGGradientRelease(native);
            }
        }
        break;
    }
    case PAM_DESKTOP_GRADIENT_RADIAL: {
        pam_desktop_point center = {gradient->center.x * size.width, gradient->center.y * size.height};
        float horizontal = 1.0f, vertical = 1.0f;
        if (!pam_desktop_gradient_radii(gradient, size, &horizontal, &vertical)) {
            horizontal = 1.0f;
            vertical = 1.0f;
        }
        /* How many radii the farthest corner is away, in the space where the
           ellipse is the unit circle. */
        float reach = 1.0f;
        if (gradient->repeating) {
            for (int i = 0; i < 4; i++) {
                float x = (corners[i].x - center.x) / horizontal, y = (corners[i].y - center.y) / vertical;
                reach = fmaxf(reach, sqrtf(x * x + y * y));
            }
        }
        CGGradientRef native;
        if (gradient->repeating) {
            pam_desktop_gradient_stop *stops = malloc(repeat_capacity(gradient->stop_count) * sizeof *stops);
            size_t n = repeated_stops(gradient->stops, gradient->stop_count, 0.0f, reach, stops);
            native = cg_gradient(stops, n);
            free(stops);
        } else {
            native = cg_gradient(gradient->stops, gradient->stop_count);
        }
        if (!native)
            return;
        CGContextSaveGState(context);
        /* Core Graphics draws circles: squash the space into the ellipse. */
        CGContextTranslateCTM(context, (CGFloat)center.x, (CGFloat)center.y);
        CGContextScaleCTM(context, 1.0, (CGFloat)(vertical / horizontal));
        CGContextDrawRadialGradient(context, native, CGPointZero, 0.0, CGPointZero, (CGFloat)(horizontal * reach),
                                    extend);
        CGContextRestoreGState(context);
        CGGradientRelease(native);
        break;
    }
    case PAM_DESKTOP_GRADIENT_CONIC: {
        pam_desktop_point center = {gradient->center.x * size.width, gradient->center.y * size.height};
        float radius = 0.0f;
        for (int i = 0; i < 4; i++)
            radius = fmaxf(radius, hypotf(corners[i].x - center.x, corners[i].y - center.y));
        radius += 1.0f;
        /* Core Graphics has no conic gradient before macOS 14: a fan of
           one-degree wedges, unsmoothed so their edges do not show. */
        enum { WEDGES = 360 };
        float angle = gradient->angle;
        CGContextSaveGState(context);
        CGContextSetShouldAntialias(context, false);
        for (uint32_t wedge = 0; wedge < WEDGES; wedge++) {
#define TURN(index) ((angle - 90.0f + (float)(index) * 360.0f / (float)WEDGES) * RADS_PER_DEG)
            float from = TURN(wedge), to = TURN(wedge + 1) + 0.005f;
#undef TURN
            set_fill(context, pam_desktop_gradient_color_at(gradient, ((float)wedge + 0.5f) / (float)WEDGES));
            path_sink path = {.context = context};
            CGContextBeginPath(context);
            sink_move_to(&path, center.x, center.y);
            sink_line_to(&path, center.x + radius * cosf(from), center.y + radius * sinf(from));
            sink_line_to(&path, center.x + radius * cosf(to), center.y + radius * sinf(to));
            sink_close(&path);
            CGContextFillPath(context);
        }
        CGContextRestoreGState(context);
        break;
    }
    }
}

/* An inset shadow: the blurred edge of a frame around the box, seen through
   the box. The frame itself lies outside the clip. */
static void paint_inset_shadow(CGContextRef context, const pab_rounded_rect *outline,
                               const pam_desktop_shadow *shadow)
{
    pab_rounded_rect hole = rounded_rect_outset(outline, -shadow->spread);
    float reach = shadow->blur * 2.0f + fabsf(shadow->offset.x) + fabsf(shadow->offset.y) + fabsf(shadow->spread) +
                  8.0f;
    CGContextSaveGState(context);
    CGContextBeginPath(context);
    rounded_rect_add_to_context(outline, context);
    CGContextClip(context);
    CGColorRef color = cg_color(shadow->color);
    CGContextSetShadowWithColor(context, shadow_offset(shadow->offset), (CGFloat)fmaxf(shadow->blur, 0.0f), color);
    CGColorRelease(color);
    /* The frame casts at full strength; the shadow color carries the alpha. */
    set_fill(context, (pam_desktop_color){shadow->color.r, shadow->color.g, shadow->color.b, 255});
    CGContextBeginPath(context);
    path_sink path = {.context = context};
    add_rect(&path, rect_outset(outline->rect, reach));
    rounded_rect_add_to(&hole, &path);
    CGContextEOFillPath(context);
    CGContextRestoreGState(context);
}

/* Background color and gradients, and inset shadows. Outer shadows are
   composited by the view's shadow layers, never painted here. */
void paint_background(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration)
{
    if (size_is_empty(size))
        return;
    pab_rounded_rect outline = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){0, 0, 0, 0});
    if (!color_is_transparent(decoration->background) || decoration->gradient_count) {
        CGContextSaveGState(context);
        CGContextBeginPath(context);
        rounded_rect_add_to_context(&outline, context);
        CGContextClip(context);
        if (!color_is_transparent(decoration->background)) {
            set_fill(context, decoration->background);
            fill_rect(context, (pam_desktop_rect){0, 0, size.width, size.height});
        }
        /* The first gradient layer is the topmost one. */
        for (size_t i = decoration->gradient_count; i-- > 0;)
            paint_gradient(context, size, &decoration->gradients[i]);
        CGContextRestoreGState(context);
    }
    for (size_t i = 0; i < decoration->shadow_count; i++) {
        const pam_desktop_shadow *shadow = &decoration->shadows[i];
        if (shadow->inset && !color_is_transparent(shadow->color))
            paint_inset_shadow(context, &outline, shadow);
    }
}

void paint_border(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration)
{
    const pam_desktop_border *border = &decoration->border;
    if (size_is_empty(size) || !border_has_width(border))
        return;
    float left = border->widths[0], top = border->widths[1], right = border->widths[2], bottom = border->widths[3];
    pab_rounded_rect outline = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){0, 0, 0, 0});
    pab_rounded_rect inner = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){left, top, right, bottom});
    /* The ring between the border box and the padding box. */
#define CLIP_TO_RING()                                                                                             \
    do {                                                                                                           \
        CGContextBeginPath(context);                                                                               \
        rounded_rect_add_to_context(&outline, context);                                                            \
        rounded_rect_add_to_context(&inner, context);                                                              \
        CGContextEOClip(context);                                                                                  \
    } while (0)
    if (decoration->border_gradient) {
        CGContextSaveGState(context);
        CLIP_TO_RING();
        paint_gradient(context, size, decoration->border_gradient);
        CGContextRestoreGState(context);
        return;
    }
    if (!border_is_visible(border))
        return;
    if (border->style == PAM_DESKTOP_BORDER_SOLID) {
        CGContextSaveGState(context);
        CLIP_TO_RING();
        bool same = true;
        for (int i = 1; i < 4; i++)
            same = same && color_eq(border->colors[i], border->colors[0]);
        if (same) {
            set_fill(context, border->colors[0]);
            fill_rect(context, (pam_desktop_rect){0, 0, size.width, size.height});
        } else {
            /* Each side owns the trapezoid between its outer edge and the
               matching edge of the padding box (corners split diagonally). */
            float il = inner.rect.x, it = inner.rect.y, ir = inner.rect.x + inner.rect.width,
                  ib = inner.rect.y + inner.rect.height;
            const float sides[4][4][2] = {
                {{0, 0}, {il, it}, {il, ib}, {0, size.height}},
                {{0, 0}, {size.width, 0}, {ir, it}, {il, it}},
                {{size.width, 0}, {size.width, size.height}, {ir, ib}, {ir, it}},
                {{0, size.height}, {il, ib}, {ir, ib}, {size.width, size.height}},
            };
            const float widths[4] = {left, top, right, bottom};
            for (int side = 0; side < 4; side++) {
                pam_desktop_color color = border->colors[side];
                if (widths[side] <= 0.0f || color_is_transparent(color))
                    continue;
                set_fill(context, color);
                CGContextBeginPath(context);
                path_sink path = {.context = context};
                sink_move_to(&path, sides[side][0][0], sides[side][0][1]);
                for (int k = 1; k < 4; k++)
                    sink_line_to(&path, sides[side][k][0], sides[side][k][1]);
                sink_close(&path);
                CGContextFillPath(context);
            }
        }
        CGContextRestoreGState(context);
        return;
    }
#undef CLIP_TO_RING
    /* Dashed and dotted borders follow the center line of the ring. */
    float width = fmaxf(fmaxf(fmaxf(left, top), right), bottom);
    float half = width / 2.0f;
    pab_rounded_rect center_line = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){half, half, half, half});
    pam_desktop_color color = {0, 0, 0, 0};
    for (int i = 0; i < 4; i++)
        if (!color_is_transparent(border->colors[i])) {
            color = border->colors[i];
            break;
        }
    bool dotted = border->style == PAM_DESKTOP_BORDER_DOTTED;
    CGFloat dashes[2] = {dotted ? 0.0 : (CGFloat)(width * 3.0f), (CGFloat)(width * 2.0f)};
    CGContextSaveGState(context);
    set_stroke(context, color);
    CGContextSetLineWidth(context, (CGFloat)width);
    if (dotted)
        CGContextSetLineCap(context, kCGLineCapRound);
    CGContextSetLineDash(context, 0.0, dashes, 2);
    CGContextBeginPath(context);
    rounded_rect_add_to_context(&center_line, context);
    CGContextStrokePath(context);
    CGContextRestoreGState(context);
}

/* Clips the context to the rounded padding box of a decoration. */
void clip_to_padding_box(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration)
{
    const float *w = decoration->border.widths;
    CGContextBeginPath(context);
    pab_rounded_rect box = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){w[0], w[1], w[2], w[3]});
    rounded_rect_add_to_context(&box, context);
    CGContextClip(context);
}

/* Draws `image` upright in `target` (Core Graphics images have their origin
   at the bottom-left, the view at the top-left). */
static void draw_upright(CGContextRef context, CGImageRef image, pam_desktop_rect target, bool tiled)
{
    CGContextSaveGState(context);
    CGContextTranslateCTM(context, (CGFloat)target.x, (CGFloat)(target.y + target.height));
    CGContextScaleCTM(context, 1.0, -1.0);
    CGRect rect = CGRectMake(0, 0, (CGFloat)target.width, (CGFloat)target.height);
    if (tiled)
        CGContextDrawTiledImage(context, rect, image);
    else
        CGContextDrawImage(context, rect, image);
    CGContextRestoreGState(context);
}

void paint_image(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration,
                 const pam_desktop_image_content *content, CGImageRef image)
{
    pam_desktop_insets insets = content->insets;
    pam_desktop_rect area = {insets.left, insets.top, fmaxf(size.width - insets_horizontal(insets), 0.0f),
                             fmaxf(size.height - insets_vertical(insets), 0.0f)};
    pam_desktop_size natural = {(float)CGImageGetWidth(image), (float)CGImageGetHeight(image)};
    if (area.width <= 0 || area.height <= 0 || size_is_empty(natural) || content->opacity <= 0.0f)
        return;
    float scale = content->fit == PAM_DESKTOP_IMAGE_FIT_COVER
                      ? fmaxf(area.width / natural.width, area.height / natural.height)
                  : content->fit == PAM_DESKTOP_IMAGE_FIT_CONTAIN
                      ? fminf(area.width / natural.width, area.height / natural.height)
                      : 1.0f;
    pam_desktop_rect target;
    if (content->fit == PAM_DESKTOP_IMAGE_FIT_FILL) {
        target = area;
    } else if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) {
        target = (pam_desktop_rect){area.x, area.y, natural.width, natural.height};
    } else {
        float width = natural.width * scale, height = natural.height * scale;
        target = (pam_desktop_rect){area.x + (area.width - width) / 2.0f, area.y + (area.height - height) / 2.0f,
                                    width, height};
    }
    bool tiled = content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT;

    CGContextSaveGState(context);
    /* Images never paint outside their (rounded) box. */
    CGContextBeginPath(context);
    pab_rounded_rect box = rounded_rect_new(size, decoration->radii, insets);
    rounded_rect_add_to_context(&box, context);
    CGContextClip(context);
    bool grouped = content->opacity < 1.0f && (content->has_tint || content->has_overlay);
    if (content->opacity < 1.0f)
        CGContextSetAlpha(context, (CGFloat)content->opacity);
    /* The image, its tint and its overlay fade as one. */
    if (grouped)
        CGContextBeginTransparencyLayer(context, NULL);
    if (content->has_tint) {
        /* The image is only a shape: its opaque pixels take the tint. */
        CGContextBeginTransparencyLayer(context, NULL);
        draw_upright(context, image, target, tiled);
        CGContextSetBlendMode(context, kCGBlendModeSourceIn);
        set_fill(context, content->tint);
        fill_rect(context, area);
        CGContextEndTransparencyLayer(context);
    } else {
        draw_upright(context, image, target, tiled);
    }
    if (content->has_overlay) {
        CGContextSetBlendMode(context, kCGBlendModeNormal);
        set_fill(context, content->overlay);
        fill_rect(context, area);
    }
    if (grouped)
        CGContextEndTransparencyLayer(context);
    CGContextRestoreGState(context);
}

static void append_segments(CGContextRef context, const pam_desktop_path_segment *segments, size_t count)
{
    CGContextBeginPath(context);
    path_sink path = {.context = context};
    for (size_t i = 0; i < count; i++) {
        const pam_desktop_path_segment *s = &segments[i];
        switch (s->kind) {
        case PAM_DESKTOP_SEGMENT_MOVE: sink_move_to(&path, s->points[0].x, s->points[0].y); break;
        case PAM_DESKTOP_SEGMENT_LINE: sink_line_to(&path, s->points[0].x, s->points[0].y); break;
        case PAM_DESKTOP_SEGMENT_CUBIC:
            sink_curve_to(&path, s->points[0].x, s->points[0].y, s->points[1].x, s->points[1].y, s->points[2].x,
                          s->points[2].y);
            break;
        case PAM_DESKTOP_SEGMENT_CLOSE: sink_close(&path); break;
        }
    }
}

static void close_group(CGContextRef context)
{
    CGContextEndTransparencyLayer(context);
    CGContextRestoreGState(context);
}

/* Rasterises a drawing surface. `hairline` is the width of one device pixel
   in logical units. */
void paint_drawing(CGContextRef context, const pam_desktop_draw_command *commands, size_t count, float hairline)
{
    uint32_t groups = 0;
    bool bitmap = false;
    for (size_t index = 0; index < count; index++) {
        const pam_desktop_draw_command *command = &commands[index];
        switch (command->kind) {
        case PAM_DESKTOP_DRAW_PATH: {
            const __typeof__(command->u.path) *p = &command->u.path;
            if (p->has_fill) {
                append_segments(context, p->segments, p->segment_count);
                if (p->fill.kind == PAM_DESKTOP_PAINT_SOLID) {
                    set_fill(context, p->fill.start);
                    CGContextFillPath(context);
                } else {
                    CGContextSaveGState(context);
                    CGContextClip(context);
                    pam_desktop_gradient_stop stops[2] = {{p->fill.start, 0.0f}, {p->fill.end, 1.0f}};
                    CGGradientRef gradient = cg_gradient(stops, 2);
                    if (gradient) {
                        CGContextDrawLinearGradient(context, gradient, cg_point(p->fill.from), cg_point(p->fill.to),
                                                    kCGGradientDrawsBeforeStartLocation |
                                                        kCGGradientDrawsAfterEndLocation);
                        CGGradientRelease(gradient);
                    }
                    CGContextRestoreGState(context);
                }
            }
            if (p->has_stroke) {
                append_segments(context, p->segments, p->segment_count);
                set_stroke(context, p->stroke);
                CGContextSetLineCap(context, kCGLineCapButt);
                CGContextSetLineJoin(context, kCGLineJoinRound);
                CGContextSetLineWidth(context, (CGFloat)(p->width > 0.0f ? p->width : hairline));
                CGContextStrokePath(context);
            }
            break;
        }
        case PAM_DESKTOP_DRAW_TEXT: {
            const __typeof__(command->u.text) *t = &command->u.text;
            pam_desktop_text_run run = {
                .text = t->text, .font = t->font, .has_color = true, .color = t->color};
            pam_desktop_text_block block = {.runs = &run, .run_count = 1, .max_lines = 1};
            PABParagraph *paragraph = [[PABParagraph alloc] initWithBlock:&block];
            pam_desktop_text_metrics metrics = [paragraph measure:INFINITY];
            float offset = t->align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? metrics.width / 2.0f
                           : t->align == PAM_DESKTOP_TEXT_ALIGN_END  ? metrics.width
                                                                     : 0.0f;
            [paragraph draw:context
                     origin:cg_point((pam_desktop_point){t->baseline.x - offset, t->baseline.y - metrics.first_baseline})
                       wrap:INFINITY
                  selection:NULL];
            break;
        }
        case PAM_DESKTOP_DRAW_RECT: {
            const __typeof__(command->u.rect) *r = &command->u.rect;
            set_fill(context, r->color);
            float radius = fmaxf(fminf(fminf(r->radius, r->rect.width / 2.0f), r->rect.height / 2.0f), 0.0f);
            CGContextBeginPath(context);
            pab_rounded_rect shape = {.rect = r->rect};
            for (int i = 0; i < 4; i++)
                shape.corners[i][0] = shape.corners[i][1] = radius;
            rounded_rect_add_to_context(&shape, context);
            CGContextFillPath(context);
            break;
        }
        case PAM_DESKTOP_DRAW_CIRCLE: {
            const __typeof__(command->u.circle) *c = &command->u.circle;
            set_fill(context, c->color);
            pam_desktop_rect bounds = {c->center.x - c->radius, c->center.y - c->radius, c->radius * 2.0f,
                                       c->radius * 2.0f};
            CGContextBeginPath(context);
            CGContextAddEllipseInRect(context, cg_rect(bounds));
            CGContextFillPath(context);
            break;
        }
        case PAM_DESKTOP_DRAW_LINE: {
            const __typeof__(command->u.line) *l = &command->u.line;
            set_stroke(context, l->color);
            CGContextSetLineCap(context, kCGLineCapRound);
            CGContextSetLineWidth(context, (CGFloat)(l->width > 0.0f ? l->width : hairline));
            CGContextBeginPath(context);
            CGContextMoveToPoint(context, l->from.x, l->from.y);
            CGContextAddLineToPoint(context, l->to.x, l->to.y);
            CGContextStrokePath(context);
            break;
        }
        case PAM_DESKTOP_DRAW_STROKE: {
            const __typeof__(command->u.stroke) *s = &command->u.stroke;
            if (s->point_count == 0)
                continue;
            pam_desktop_point first = s->points[0];
            /* Erasing clears whatever the current group (or the view) holds. */
            pam_desktop_color color = s->erase ? (pam_desktop_color){0, 0, 0, 255} : s->color;
            CGContextSetBlendMode(context, s->erase ? kCGBlendModeClear : kCGBlendModeNormal);
            CGContextBeginPath(context);
            if (s->point_count == 1) {
                set_fill(context, color);
                pam_desktop_rect bounds = {first.x - s->width / 2.0f, first.y - s->width / 2.0f, s->width, s->width};
                CGContextAddEllipseInRect(context, cg_rect(bounds));
                CGContextFillPath(context);
            } else {
                set_stroke(context, color);
                CGContextSetLineCap(context, kCGLineCapRound);
                CGContextSetLineJoin(context, kCGLineJoinRound);
                CGContextSetLineWidth(context, (CGFloat)s->width);
                CGContextMoveToPoint(context, first.x, first.y);
                for (size_t i = 1; i < s->point_count; i++)
                    CGContextAddLineToPoint(context, s->points[i].x, s->points[i].y);
                CGContextStrokePath(context);
            }
            CGContextSetBlendMode(context, kCGBlendModeNormal);
            break;
        }
        case PAM_DESKTOP_DRAW_PUSH_GROUP:
            CGContextSaveGState(context);
            CGContextClipToRect(context, cg_rect(command->u.push_group.clip));
            CGContextBeginTransparencyLayer(context, NULL);
            groups++;
            break;
        case PAM_DESKTOP_DRAW_POP_GROUP:
            if (groups > 0) {
                groups--;
                close_group(context);
            }
            break;
        case PAM_DESKTOP_DRAW_BITMAP: {
            /* The rest draws on the canvas bitmap, scaled into the box. */
            if (!bitmap) {
                CGContextSaveGState(context);
                bitmap = true;
            }
            CGContextScaleCTM(context, (CGFloat)command->u.bitmap.scale_x, (CGFloat)command->u.bitmap.scale_y);
            CGContextClipToRect(context,
                                cg_rect((pam_desktop_rect){0, 0, command->u.bitmap.size.width, command->u.bitmap.size.height}));
            break;
        }
        }
    }
    /* An unbalanced list must not leave groups open on the view's context. */
    for (uint32_t i = 0; i < groups; i++)
        close_group(context);
    if (bitmap)
        CGContextRestoreGState(context);
}

CGAffineTransform cg_affine(pam_desktop_affine t)
{
    return (CGAffineTransform){(CGFloat)t.a, (CGFloat)t.b, (CGFloat)t.c, (CGFloat)t.d, (CGFloat)t.tx, (CGFloat)t.ty};
}

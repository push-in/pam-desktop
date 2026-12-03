/* paint.rs: decorations with Direct2D: rounded shapes, gradients (conic as
 * wedges), borders (ring or per-side geometries, dashed and dotted
 * strokes), outer shadows (nine-patch cache of blurred shapes), inset
 * shadows, images, canvas drawings, filters and backdrops. */
#include "w32.h"

#define DC ID2D1DeviceContext
#define FACTORY ID2D1Factory1

const D2D1_RECT_F PAINT_INFINITE = {-FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX};

typedef struct corner {
    float x, y;
} corner;

static D2D1_MATRIX_3X2_F get_transform(DC *context)
{
    D2D1_MATRIX_3X2_F m;
    D2(ID2D1DeviceContext, context, GetTransform, &m);
    return m;
}

static void corners_of(size2 size, pam_desktop_radii radii, insets in, rect *out_rect, corner out[4])
{
    rect r = rc(in.left, in.top, maxf(size.width - insets_horizontal(in), 0.0f),
                maxf(size.height - insets_vertical(in), 0.0f));
    pam_desktop_radii clamped = pam_desktop_radii_clamped(radii, size);
    const float values[4] = {clamped.top_left, clamped.top_right, clamped.bottom_right, clamped.bottom_left};
    const float horizontal[4] = {in.left, in.right, in.right, in.left};
    const float vertical[4] = {in.top, in.top, in.bottom, in.bottom};
    for (int i = 0; i < 4; i++) {
        float x = maxf(values[i] - horizontal[i], 0.0f), y = maxf(values[i] - vertical[i], 0.0f);
        if (x <= 0.0f || y <= 0.0f)
            out[i] = (corner){0.0f, 0.0f};
        else
            out[i] = (corner){minf(x, r.width), minf(y, r.height)};
    }
    *out_rect = r;
}

static ID2D1PathGeometry *new_path(FACTORY *factory, ID2D1GeometrySink **sink)
{
    ID2D1PathGeometry *path = NULL;
    if (FAILED(D2(ID2D1Factory1, factory, CreatePathGeometry, (void **)&path)))
        return NULL;
    if (FAILED(D2(ID2D1PathGeometry, path, Open, (void **)sink))) {
        RELEASE(path);
        return NULL;
    }
    return path;
}

/* Closes the sink; the path on success, NULL (released) otherwise. */
static ID2D1Geometry *close_path(ID2D1PathGeometry *path, ID2D1GeometrySink *sink)
{
    HRESULT hr = D2(ID2D1GeometrySink, sink, Close);
    RELEASE(sink);
    if (FAILED(hr)) {
        RELEASE(path);
        return NULL;
    }
    return (ID2D1Geometry *)path;
}

static ID2D1Geometry *path_geometry(FACTORY *factory, rect r, const corner c[4])
{
    ID2D1GeometrySink *sink = NULL;
    ID2D1PathGeometry *path = new_path(factory, &sink);
    if (!path)
        return NULL;
    corner top_left = c[0], top_right = c[1], bottom_right = c[2], bottom_left = c[3];
    float left = r.x, top = r.y, right = rect_right(r), bottom = rect_bottom(r);
#define ARC(to_x, to_y, radius)                                                                                    \
    do {                                                                                                           \
        if ((radius).x > 0.0f && (radius).y > 0.0f) {                                                              \
            D2D1_ARC_SEGMENT arc = {vec2(to_x, to_y), {(radius).x, (radius).y}, 0.0f,                              \
                                    D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL};                          \
            D2(ID2D1GeometrySink, sink, AddArc, &arc);                                                             \
        }                                                                                                          \
    } while (0)
    D2(ID2D1GeometrySink, sink, BeginFigure, vec2(left + top_left.x, top), D2D1_FIGURE_BEGIN_FILLED);
    D2(ID2D1GeometrySink, sink, AddLine, vec2(right - top_right.x, top));
    ARC(right, top + top_right.y, top_right);
    D2(ID2D1GeometrySink, sink, AddLine, vec2(right, bottom - bottom_right.y));
    ARC(right - bottom_right.x, bottom, bottom_right);
    D2(ID2D1GeometrySink, sink, AddLine, vec2(left + bottom_left.x, bottom));
    ARC(left, bottom - bottom_left.y, bottom_left);
    D2(ID2D1GeometrySink, sink, AddLine, vec2(left, top + top_left.y));
    ARC(left + top_left.x, top, top_left);
#undef ARC
    D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_CLOSED);
    return close_path(path, sink);
}

w32_shape paint_rounded(FACTORY *factory, size2 size, pam_desktop_radii radii, insets in)
{
    rect r;
    corner c[4];
    corners_of(size, radii, in, &r, c);
    w32_shape shape = {SHAPE_RECT, r, {{0}}, NULL};
    bool all_zero = true;
    for (int i = 0; i < 4; i++)
        all_zero &= c[i].x == 0.0f && c[i].y == 0.0f;
    if (all_zero)
        return shape;
    bool same = c[0].x == c[0].y;
    for (int i = 1; i < 4 && same; i++)
        same = c[i].x == c[0].x && c[i].y == c[0].y;
    if (same) {
        shape.kind = SHAPE_ROUNDED;
        shape.rounded.rect = rect_f(r);
        shape.rounded.radiusX = c[0].x;
        shape.rounded.radiusY = c[0].y;
        return shape;
    }
    ID2D1Geometry *path = path_geometry(factory, r, c);
    if (path) {
        shape.kind = SHAPE_PATH;
        shape.path = path;
    }
    return shape;
}

void shape_free(w32_shape *shape) { RELEASE(shape->path); }

void shape_fill(const w32_shape *shape, DC *context, ID2D1Brush *brush)
{
    switch (shape->kind) {
    case SHAPE_RECT: {
        D2D1_RECT_F r = rect_f(shape->r);
        D2(ID2D1DeviceContext, context, FillRectangle, &r, brush);
        break;
    }
    case SHAPE_ROUNDED:
        D2(ID2D1DeviceContext, context, FillRoundedRectangle, &shape->rounded, brush);
        break;
    case SHAPE_PATH:
        D2(ID2D1DeviceContext, context, FillGeometry, shape->path, brush, NULL);
        break;
    }
}

void shape_stroke(const w32_shape *shape, DC *context, ID2D1Brush *brush, float width, ID2D1StrokeStyle *style)
{
    switch (shape->kind) {
    case SHAPE_RECT: {
        D2D1_RECT_F r = rect_f(shape->r);
        D2(ID2D1DeviceContext, context, DrawRectangle, &r, brush, width, style);
        break;
    }
    case SHAPE_ROUNDED:
        D2(ID2D1DeviceContext, context, DrawRoundedRectangle, &shape->rounded, brush, width, style);
        break;
    case SHAPE_PATH:
        D2(ID2D1DeviceContext, context, DrawGeometry, shape->path, brush, width, style);
        break;
    }
}

/* New reference (release it). */
ID2D1Geometry *shape_geometry(const w32_shape *shape, FACTORY *factory)
{
    ID2D1Geometry *geometry = NULL;
    switch (shape->kind) {
    case SHAPE_RECT: {
        D2D1_RECT_F r = rect_f(shape->r);
        if (FAILED(D2(ID2D1Factory1, factory, CreateRectangleGeometry, &r, (void **)&geometry)))
            return NULL;
        return geometry;
    }
    case SHAPE_ROUNDED:
        if (FAILED(D2(ID2D1Factory1, factory, CreateRoundedRectangleGeometry, &shape->rounded, (void **)&geometry)))
            return NULL;
        return geometry;
    case SHAPE_PATH:
        D2(ID2D1Geometry, shape->path, AddRef);
        return shape->path;
    }
    return NULL;
}

void paint_push_layer(DC *context, D2D1_RECT_F bounds, ID2D1Geometry *mask, float opacity)
{
    D2D1_LAYER_PARAMETERS1 parameters;
    memset(&parameters, 0, sizeof parameters);
    parameters.contentBounds = bounds;
    parameters.geometricMask = mask;
    parameters.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    parameters.maskTransform = m3x2_identity();
    parameters.opacity = opacity;
    parameters.opacityBrush = NULL;
    parameters.layerOptions = D2D1_LAYER_OPTIONS1_NONE;
    D2(ID2D1DeviceContext, context, PushLayer, &parameters, NULL);
}

clip_kind paint_push_clip(DC *context, FACTORY *factory, const w32_shape *shape)
{
    D2D1_MATRIX_3X2_F transform = get_transform(context);
    bool upright = transform._12 == 0.0f && transform._21 == 0.0f;
    if (shape->kind == SHAPE_RECT && upright) {
        D2D1_RECT_F r = rect_f(shape->r);
        D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        return CLIP_AXIS;
    }
    ID2D1Geometry *geometry = shape_geometry(shape, factory);
    if (geometry) {
        paint_push_layer(context, PAINT_INFINITE, geometry, 1.0f);
        RELEASE(geometry);
        return CLIP_LAYER;
    }
    D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &PAINT_INFINITE, D2D1_ANTIALIAS_MODE_ALIASED);
    return CLIP_AXIS;
}

void paint_pop_clip(DC *context, clip_kind clip)
{
    if (clip == CLIP_AXIS)
        D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
    else
        D2(ID2D1DeviceContext, context, PopLayer);
}

/* ---- PaintCache ----------------------------------------------------------------- */

w32_paint_cache *paint_cache_new(void) { return calloc(1, sizeof(w32_paint_cache)); }

static void cache_release_shapes(w32_paint_cache *cache)
{
    for (size_t i = 0; i < cache->gradient_count; i++)
        RELEASE(cache->gradients[i]);
    free(cache->gradients);
    cache->gradients = NULL;
    cache->gradient_count = 0;
    RELEASE(cache->border_gradient);
    RELEASE(cache->ring);
    for (int i = 0; i < 4; i++)
        RELEASE(cache->sides[i]);
    RELEASE(cache->dash);
}

void paint_cache_free(w32_paint_cache *cache)
{
    if (!cache)
        return;
    cache_release_shapes(cache);
    RELEASE(cache->drawing);
    RELEASE(cache->backdrop);
    free(cache);
}

void paint_cache_invalidate(w32_paint_cache *cache) { cache->valid = false; }
void paint_cache_invalidate_drawing(w32_paint_cache *cache) { RELEASE(cache->drawing); }
void paint_cache_forget_backdrop(w32_paint_cache *cache) { RELEASE(cache->backdrop); }

static ID2D1Brush *gradient_brush(DC *context, size2 size, const pam_desktop_gradient *gradient);

static ID2D1Geometry *side_geometry(FACTORY *factory, ID2D1Geometry *ring, const point quad[4])
{
    ID2D1GeometrySink *sink = NULL;
    ID2D1PathGeometry *trapezoid = new_path(factory, &sink);
    if (!trapezoid)
        return NULL;
    D2(ID2D1GeometrySink, sink, BeginFigure, point_vec(quad[0]), D2D1_FIGURE_BEGIN_FILLED);
    D2(ID2D1GeometrySink, sink, AddLine, point_vec(quad[1]));
    D2(ID2D1GeometrySink, sink, AddLine, point_vec(quad[2]));
    D2(ID2D1GeometrySink, sink, AddLine, point_vec(quad[3]));
    D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_CLOSED);
    ID2D1Geometry *trapezoid_geometry = close_path(trapezoid, sink);
    if (!trapezoid_geometry)
        return NULL;
    ID2D1PathGeometry *side = new_path(factory, &sink);
    if (!side) {
        RELEASE(trapezoid_geometry);
        return NULL;
    }
    HRESULT hr = D2(ID2D1Geometry, ring, CombineWithGeometry, trapezoid_geometry, D2D1_COMBINE_MODE_INTERSECT, NULL,
                    0.1f, sink);
    RELEASE(trapezoid_geometry);
    if (FAILED(hr)) {
        RELEASE(sink);
        RELEASE(side);
        return NULL;
    }
    return close_path(side, sink);
}

static ID2D1Geometry *geometry_group(FACTORY *factory, ID2D1Geometry *a, ID2D1Geometry *b)
{
    ID2D1Geometry *geometries[2] = {a, b};
    ID2D1Geometry *group = NULL;
    if (FAILED(D2(ID2D1Factory1, factory, CreateGeometryGroup, D2D1_FILL_MODE_ALTERNATE, (const void **)geometries, 2,
                  (void **)&group)))
        return NULL;
    return group;
}

static void cache_prepare(w32_paint_cache *cache, w32_graphics *graphics, w32_device *device, size2 size,
                          const pam_desktop_decoration *decoration)
{
    if (cache->valid && size_eq(cache->size, size) && cache->generation == graphics->generation)
        return;
    cache->size = size;
    cache->generation = graphics->generation;
    cache->valid = true;
    cache_release_shapes(cache);
    cache->gradient_count = decoration->gradient_count;
    cache->gradients = calloc(decoration->gradient_count ? decoration->gradient_count : 1, sizeof(ID2D1Brush *));
    for (size_t i = 0; i < decoration->gradient_count; i++)
        cache->gradients[i] = gradient_brush(device->context, size, &decoration->gradients[i]);
    cache->border_gradient =
        decoration->border_gradient ? gradient_brush(device->context, size, decoration->border_gradient) : NULL;
    const pam_desktop_border *border = &decoration->border;
    if (!border_has_width(border))
        return;
    float left = border->widths[0], top = border->widths[1], right = border->widths[2], bottom = border->widths[3];
    if (border->style != PAM_DESKTOP_BORDER_SOLID && !decoration->border_gradient) {
        bool dotted = border->style == PAM_DESKTOP_BORDER_DOTTED;
        D2D1_STROKE_STYLE_PROPERTIES properties = {D2D1_CAP_STYLE_FLAT,
                                                   D2D1_CAP_STYLE_FLAT,
                                                   dotted ? D2D1_CAP_STYLE_ROUND : D2D1_CAP_STYLE_FLAT,
                                                   D2D1_LINE_JOIN_MITER,
                                                   10.0f,
                                                   D2D1_DASH_STYLE_CUSTOM,
                                                   0.0f};
        const float dashes[2] = {dotted ? 0.0f : 3.0f, 2.0f};
        if (FAILED(D2(ID2D1Factory1, graphics->factory, CreateStrokeStyle_v1, &properties, dashes, 2, (void **)&cache->dash)))
            cache->dash = NULL;
        return;
    }
    w32_shape outer_shape = paint_rounded(graphics->factory, size, decoration->radii, insets_all(0.0f));
    w32_shape inner_shape =
        paint_rounded(graphics->factory, size, decoration->radii, (insets){left, top, right, bottom});
    ID2D1Geometry *outer = shape_geometry(&outer_shape, graphics->factory);
    ID2D1Geometry *inner = shape_geometry(&inner_shape, graphics->factory);
    shape_free(&outer_shape);
    shape_free(&inner_shape);
    ID2D1Geometry *ring = outer && inner ? geometry_group(graphics->factory, outer, inner) : NULL;
    RELEASE(outer);
    RELEASE(inner);
    if (!ring)
        return;
    bool single = true;
    bool has_first = false;
    color first = {0};
    for (int i = 0; i < 4; i++) {
        if (border->widths[i] <= 0.0f)
            continue;
        if (!has_first) {
            first = border->colors[i];
            has_first = true;
        } else if (!color_eq(first, border->colors[i])) {
            single = false;
        }
    }
    if (single || decoration->border_gradient) {
        cache->ring = ring;
        return;
    }
    float width = size.width, height = size.height;
    rect inner_rect = rc(left, top, maxf(width - left - right, 0.0f), maxf(height - top - bottom, 0.0f));
    point outer_points[4] = {pt(0, 0), pt(width, 0), pt(width, height), pt(0, height)};
    point inner_points[4] = {pt(inner_rect.x, inner_rect.y), pt(rect_right(inner_rect), inner_rect.y),
                             pt(rect_right(inner_rect), rect_bottom(inner_rect)),
                             pt(inner_rect.x, rect_bottom(inner_rect))};
    static const int quads[4][2] = {{3, 0}, {0, 1}, {1, 2}, {2, 3}};
    for (int side = 0; side < 4; side++) {
        if (border->widths[side] <= 0.0f || color_is_transparent(border->colors[side]))
            continue;
        int from = quads[side][0], to = quads[side][1];
        point quad[4] = {outer_points[from], outer_points[to], inner_points[to], inner_points[from]};
        cache->sides[side] = side_geometry(graphics->factory, ring, quad);
    }
    RELEASE(ring);
}

/* ---- gradients -------------------------------------------------------------------- */

static ID2D1GradientStopCollection *stop_collection(DC *context, const pam_desktop_gradient *gradient, float first,
                                                    float span, D2D1_EXTEND_MODE extend)
{
    size_t count = gradient->stop_count;
    D2D1_GRADIENT_STOP *stops = calloc(count + 1, sizeof *stops);
    for (size_t i = 0; i < count; i++) {
        stops[i].position = clampf((gradient->stops[i].offset - first) / span, 0.0f, 1.0f);
        stops[i].color = color_f(gradient->stops[i].color);
    }
    if (count == 1) {
        stops[1].position = 1.0f;
        stops[1].color = stops[0].color;
        count = 2;
    }
    ID2D1GradientStopCollection1 *collection = NULL;
    HRESULT hr = D2(ID2D1DeviceContext, context, CreateGradientStopCollection, stops, (UINT32)count, D2D1_COLOR_SPACE_SRGB,
                    D2D1_COLOR_SPACE_SRGB, D2D1_BUFFER_PRECISION_8BPC_UNORM, extend,
                    D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED, (void **)&collection);
    free(stops);
    return SUCCEEDED(hr) ? (ID2D1GradientStopCollection *)collection : NULL;
}

static ID2D1Brush *gradient_brush(DC *context, size2 size, const pam_desktop_gradient *gradient)
{
    if (!gradient->stop_count || gradient->shape == PAM_DESKTOP_GRADIENT_CONIC)
        return NULL;
    float first = gradient->stops[0].offset, last = gradient->stops[gradient->stop_count - 1].offset;
    D2D1_EXTEND_MODE extend = gradient->repeating ? D2D1_EXTEND_MODE_WRAP : D2D1_EXTEND_MODE_CLAMP;
    ID2D1Brush *brush = NULL;
    if (gradient->shape == PAM_DESKTOP_GRADIENT_LINEAR || gradient->shape == PAM_DESKTOP_GRADIENT_LINEAR_POINTS) {
        float base = 0.0f, span = 1.0f;
        if (gradient->repeating && last - first > 0.0001f) {
            base = first;
            span = last - first;
        }
        ID2D1GradientStopCollection *collection = stop_collection(context, gradient, base, span, extend);
        if (!collection)
            return NULL;
        point start, end;
        if (!pam_desktop_gradient_line(gradient, size, &start, &end)) {
            RELEASE(collection);
            return NULL;
        }
        float a = base, b = base + span;
        D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES properties = {
            vec2(start.x + (end.x - start.x) * a, start.y + (end.y - start.y) * a),
            vec2(start.x + (end.x - start.x) * b, start.y + (end.y - start.y) * b)};
        if (FAILED(D2(ID2D1DeviceContext, context, CreateLinearGradientBrush, &properties, NULL, collection, (void **)&brush)))
            brush = NULL;
        RELEASE(collection);
        return brush;
    }
    float span = gradient->repeating && last > 0.0001f ? last : 1.0f;
    ID2D1GradientStopCollection *collection = stop_collection(context, gradient, 0.0f, span, extend);
    if (!collection)
        return NULL;
    float horizontal, vertical;
    if (!pam_desktop_gradient_radii(gradient, size, &horizontal, &vertical)) {
        RELEASE(collection);
        return NULL;
    }
    D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES properties = {vec2(gradient->center.x * size.width, gradient->center.y * size.height),
                                                         vec2(0.0f, 0.0f), horizontal * span, vertical * span};
    if (FAILED(D2(ID2D1DeviceContext, context, CreateRadialGradientBrush, &properties, NULL, collection, (void **)&brush)))
        brush = NULL;
    RELEASE(collection);
    return brush;
}

static void paint_conic(DC *context, w32_device *device, FACTORY *factory, size2 size,
                        const pam_desktop_gradient *gradient, point center_fraction, float angle)
{
    enum { WEDGES = 180 };
    point center = pt(center_fraction.x * size.width, center_fraction.y * size.height);
    float reach = (size.width + size.height) * 2.0f;
    const float tau = 6.28318530717958647692f;
    D2(ID2D1DeviceContext, context, SetAntialiasMode, D2D1_ANTIALIAS_MODE_ALIASED);
    for (int index = 0; index < WEDGES; index++) {
        color c = pam_desktop_gradient_color_at(gradient, ((float)index + 0.5f) / (float)WEDGES);
        if (color_is_transparent(c))
            continue;
        ID2D1GeometrySink *sink = NULL;
        ID2D1PathGeometry *path = new_path(factory, &sink);
        if (!path)
            break;
        point directions[2];
        for (int k = 0; k < 2; k++) {
            /* f32::to_radians: degrees * (PI / 180). */
            float radians = (angle - 90.0f) * (3.14159265358979323846f / 180.0f) +
                            tau * (float)(index + k) / (float)WEDGES;
            directions[k] = pt(center.x + cosf(radians) * reach, center.y + sinf(radians) * reach);
        }
        D2(ID2D1GeometrySink, sink, BeginFigure, point_vec(center), D2D1_FIGURE_BEGIN_FILLED);
        D2(ID2D1GeometrySink, sink, AddLine, point_vec(directions[0]));
        D2(ID2D1GeometrySink, sink, AddLine, point_vec(directions[1]));
        D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_CLOSED);
        ID2D1Geometry *geometry = close_path(path, sink);
        if (geometry) {
            D2(ID2D1DeviceContext, context, FillGeometry, geometry, device_solid(device, c), NULL);
            RELEASE(geometry);
        }
    }
    D2(ID2D1DeviceContext, context, SetAntialiasMode, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

/* ---- shadows ------------------------------------------------------------------------ */

#define SHADOW_CACHE_LIMIT 256
#define SHADOW_IDLE_FRAMES 240

void shadow_cache_begin_frame(w32_shadow_cache *cache, uint64_t generation)
{
    if (cache->generation != generation) {
        shadow_cache_clear(cache);
        cache->generation = generation;
    }
    cache->frame++;
    uint64_t frame = cache->frame;
    bool all = cache->entries.len > SHADOW_CACHE_LIMIT;
    if (!all && frame % 60 != 0)
        return;
    size_t kept = 0;
    for (size_t i = 0; i < cache->entries.len; i++) {
        w32_shadow_entry *entry = &cache->entries.data[i];
        bool keep = all ? frame - entry->last_used < 2 : frame - entry->last_used < SHADOW_IDLE_FRAMES;
        if (keep)
            cache->entries.data[kept++] = *entry;
        else
            RELEASE(entry->bitmap);
    }
    cache->entries.len = kept;
}

void shadow_cache_clear(w32_shadow_cache *cache)
{
    for (size_t i = 0; i < cache->entries.len; i++)
        RELEASE(cache->entries.data[i].bitmap);
    cache->entries.len = 0;
}

static void set_float(ID2D1Effect *effect, UINT32 index, float value)
{
    D2(ID2D1Effect, effect, SetValue, index, D2D1_PROPERTY_TYPE_FLOAT, (const BYTE *)&value, sizeof value);
}

static void set_floats(ID2D1Effect *effect, UINT32 index, D2D1_PROPERTY_TYPE kind, const float *values, size_t count)
{
    D2(ID2D1Effect, effect, SetValue, index, kind, (const BYTE *)values, (UINT32)(count * sizeof(float)));
}

static ID2D1Image *effect_output(ID2D1Effect *effect)
{
    ID2D1Image *image = NULL;
    D2(ID2D1Effect, effect, GetOutput, (void **)&image);
    return image;
}

static ID2D1Image *shadow_image(w32_device *device, DC *painter, size_t depth, float dpi, float sigma, color c,
                                paint_draw_fn draw, void *data)
{
    DC *recorder = device_offscreen(device, depth);
    if (!recorder)
        return NULL;
    ID2D1CommandList *list = NULL;
    if (FAILED(D2(ID2D1DeviceContext, recorder, CreateCommandList, (void **)&list)))
        return NULL;
    D2(ID2D1DeviceContext, recorder, SetDpi, dpi, dpi);
    D2(ID2D1DeviceContext, recorder, SetTarget, list);
    D2(ID2D1DeviceContext, recorder, BeginDraw);
    D2D1_MATRIX_3X2_F identity = m3x2_identity();
    D2(ID2D1DeviceContext, recorder, SetTransform, &identity);
    draw(recorder, device, data);
    HRESULT drawn = D2(ID2D1DeviceContext, recorder, EndDraw, NULL, NULL);
    D2(ID2D1DeviceContext, recorder, SetTarget, NULL);
    if (FAILED(drawn) || FAILED(D2(ID2D1CommandList, list, Close))) {
        RELEASE(list);
        return NULL;
    }
    ID2D1Effect *effect = NULL;
    if (FAILED(D2(ID2D1DeviceContext, painter, CreateEffect, &PD_CLSID_D2D1Shadow, (void **)&effect))) {
        RELEASE(list);
        return NULL;
    }
    D2(ID2D1Effect, effect, SetInput, 0, list, TRUE);
    set_float(effect, D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, sigma);
    D2D1_COLOR_F value = color_f(c);
    float vector[4] = {value.r, value.g, value.b, value.a};
    set_floats(effect, D2D1_SHADOW_PROP_COLOR, D2D1_PROPERTY_TYPE_VECTOR4, vector, 4);
    ID2D1Image *image = effect_output(effect);
    RELEASE(effect);
    RELEASE(list);
    return image;
}

typedef struct slice {
    float source_start, source_end, target_start, target_end;
} slice;

static size_t slices(float source_extent, float patch, float start, float end, bool stretched, slice out[3])
{
    if (stretched) {
        out[0] = (slice){0.0f, patch, start, start + patch};
        out[1] = (slice){patch, source_extent - patch, start + patch, end - patch};
        out[2] = (slice){source_extent - patch, source_extent, end - patch, end};
        return 3;
    }
    out[0] = (slice){0.0f, source_extent, start, end};
    return 1;
}

static uint32_t f32_bits(float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    return bits;
}

typedef struct fill_shape_data {
    w32_shape *shape;
    float margin;
} fill_shape_data;

static void draw_filled_shape(DC *recorder, w32_device *device, void *data)
{
    fill_shape_data *fill = data;
    D2D1_MATRIX_3X2_F translation = m3x2_translation(fill->margin, fill->margin);
    D2(ID2D1DeviceContext, recorder, SetTransform, &translation);
    shape_fill(fill->shape, recorder, device_solid(device, COLOR_BLACK));
}

static float radii_max(pam_desktop_radii r)
{
    float values[4] = {r.top_left, r.top_right, r.bottom_right, r.bottom_left};
    float m = 0.0f;
    for (int i = 0; i < 4; i++)
        m = fmaxf(m, values[i]);
    return m;
}

static void paint_outer_shadow(DC *context, w32_paint_env *env, size2 size, pam_desktop_radii radii,
                               const pam_desktop_shadow *shadow)
{
    float spread = shadow->spread;
    size2 shape_size = sz(size.width + 2.0f * spread, size.height + 2.0f * spread);
    if (size_is_empty(shape_size))
        return;
    point origin = pt(shadow->offset.x - spread, shadow->offset.y - spread);
    pam_desktop_radii shape_radii =
        pam_desktop_radii_clamped(pam_desktop_radii_outset(pam_desktop_radii_clamped(radii, size), spread), shape_size);
    float sigma = shadow->blur / 2.0f;
    FACTORY *factory = env->graphics->factory;
    w32_device *device = env->graphics->device;
    if (!device)
        return;
    if (sigma < 0.05f) {
        w32_shape shape = paint_rounded(factory, shape_size, shape_radii, insets_all(0.0f));
        D2D1_MATRIX_3X2_F saved = get_transform(context);
        D2D1_MATRIX_3X2_F moved = m3x2_mul(m3x2_translation(origin.x, origin.y), saved);
        D2(ID2D1DeviceContext, context, SetTransform, &moved);
        shape_fill(&shape, context, device_solid(device, shadow->color));
        D2(ID2D1DeviceContext, context, SetTransform, &saved);
        shape_free(&shape);
        return;
    }
    float margin = ceilf(sigma * 3.0f) + 1.0f;
    float corner_extent = ceilf(radii_max(shape_radii)) + margin;
    bool stretch_x = shape_size.width > 2.0f * corner_extent + 2.0f;
    bool stretch_y = shape_size.height > 2.0f * corner_extent + 2.0f;
    size2 sample = sz(stretch_x ? 2.0f * corner_extent + 2.0f : shape_size.width,
                      stretch_y ? 2.0f * corner_extent + 2.0f : shape_size.height);
    w32_shadow_key key = {f32_bits(sample.width),
                          f32_bits(sample.height),
                          {f32_bits(shape_radii.top_left), f32_bits(shape_radii.top_right),
                           f32_bits(shape_radii.bottom_right), f32_bits(shape_radii.bottom_left)},
                          f32_bits(sigma),
                          color_to_argb(shadow->color),
                          f32_bits(env->scale)};
    size2 extent = sz(sample.width + 2.0f * margin, sample.height + 2.0f * margin);
    uint64_t frame = env->shadows->frame;
    w32_shadow_entry *entry = NULL;
    for (size_t i = 0; i < env->shadows->entries.len; i++)
        if (!memcmp(&env->shadows->entries.data[i].key, &key, sizeof key))
            entry = &env->shadows->entries.data[i];
    if (!entry) {
        float dpi = 96.0f * env->scale;
        w32_shape shape = paint_rounded(factory, sample, pam_desktop_radii_clamped(shape_radii, sample), insets_all(0.0f));
        DC *renderer = device_offscreen(device, env->depth);
        if (!renderer) {
            shape_free(&shape);
            return;
        }
        fill_shape_data data = {&shape, margin};
        ID2D1Image *image = shadow_image(device, renderer, env->depth, dpi, sigma, shadow->color, draw_filled_shape, &data);
        shape_free(&shape);
        if (!image)
            return;
        uint32_t width = sat_u32(ceilf(extent.width * env->scale)), height = sat_u32(ceilf(extent.height * env->scale));
        ID2D1Bitmap1 *bitmap = NULL;
        if (FAILED(device_create_target_bitmap(device, width, height, dpi, &bitmap))) {
            RELEASE(image);
            return;
        }
        D2(ID2D1DeviceContext, renderer, SetDpi, dpi, dpi);
        D2(ID2D1DeviceContext, renderer, SetTarget, bitmap);
        D2(ID2D1DeviceContext, renderer, BeginDraw);
        D2D1_MATRIX_3X2_F identity = m3x2_identity();
        D2(ID2D1DeviceContext, renderer, SetTransform, &identity);
        D2(ID2D1DeviceContext, renderer, Clear, NULL);
        D2(ID2D1DeviceContext, renderer, DrawImage, image, NULL, NULL, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
        HRESULT drawn = D2(ID2D1DeviceContext, renderer, EndDraw, NULL, NULL);
        D2(ID2D1DeviceContext, renderer, SetTarget, NULL);
        RELEASE(image);
        if (FAILED(drawn)) {
            RELEASE(bitmap);
            return;
        }
        w32_shadow_entry fresh = {key, bitmap, frame};
        VEC_PUSH(env->shadows->entries, fresh);
        entry = &env->shadows->entries.data[env->shadows->entries.len - 1];
    }
    entry->last_used = frame;
    float patch = corner_extent + margin;
    slice columns[3], rows[3];
    size_t column_count = slices(extent.width, patch, origin.x - margin, origin.x + shape_size.width + margin,
                                 stretch_x, columns);
    size_t row_count = slices(extent.height, patch, origin.y - margin, origin.y + shape_size.height + margin, stretch_y,
                              rows);
    D2(ID2D1DeviceContext, context, SetAntialiasMode, D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t r = 0; r < row_count; r++) {
        for (size_t c = 0; c < column_count; c++) {
            D2D1_RECT_F source = {columns[c].source_start, rows[r].source_start, columns[c].source_end,
                                  rows[r].source_end};
            D2D1_RECT_F target = {columns[c].target_start, rows[r].target_start, columns[c].target_end,
                                  rows[r].target_end};
            D2(ID2D1DeviceContext, context, DrawBitmap, entry->bitmap, &target, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, &source, NULL);
        }
    }
    D2(ID2D1DeviceContext, context, SetAntialiasMode, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

typedef struct inset_data {
    FACTORY *factory;
    w32_shape *hole;
    const pam_desktop_shadow *shadow;
    float spread;
    rect frame;
} inset_data;

static void draw_inset(DC *recorder, w32_device *device, void *raw)
{
    inset_data *data = raw;
    ID2D1Geometry *hole = shape_geometry(data->hole, data->factory);
    if (!hole)
        return;
    D2D1_MATRIX_3X2_F moved =
        m3x2_translation(data->shadow->offset.x + data->spread, data->shadow->offset.y + data->spread);
    ID2D1Geometry *placed = NULL, *outer = NULL;
    D2(ID2D1Factory1, data->factory, CreateTransformedGeometry, hole, &moved, (void **)&placed);
    D2D1_RECT_F frame = rect_f(data->frame);
    D2(ID2D1Factory1, data->factory, CreateRectangleGeometry, &frame, (void **)&outer);
    if (placed && outer) {
        ID2D1Geometry *group = geometry_group(data->factory, outer, placed);
        if (group) {
            D2(ID2D1DeviceContext, recorder, FillGeometry, group, device_solid(device, COLOR_BLACK), NULL);
            RELEASE(group);
        }
    }
    RELEASE(placed);
    RELEASE(outer);
    RELEASE(hole);
}

static void paint_inset_shadow(DC *context, w32_paint_env *env, size2 size, pam_desktop_radii radii,
                               const w32_shape *outline, const pam_desktop_shadow *shadow)
{
    FACTORY *factory = env->graphics->factory;
    w32_device *device = env->graphics->device;
    if (!device)
        return;
    float sigma = maxf(shadow->blur / 2.0f, 0.0f);
    float spread = shadow->spread;
    size2 hole_size = sz(maxf(size.width - 2.0f * spread, 0.0f), maxf(size.height - 2.0f * spread, 0.0f));
    w32_shape hole = paint_rounded(
        factory, hole_size,
        pam_desktop_radii_clamped(pam_desktop_radii_outset(pam_desktop_radii_clamped(radii, size), -spread), hole_size),
        insets_all(0.0f));
    float reach = sigma * 3.0f + maxf(fabsf(shadow->offset.x), fabsf(shadow->offset.y)) + fabsf(spread) + 8.0f;
    rect frame = rc(-reach, -reach, size.width + 2.0f * reach, size.height + 2.0f * reach);
    float dpi = 96.0f * env->scale;
    inset_data data = {factory, &hole, shadow, spread, frame};
    ID2D1Image *image = shadow_image(device, context, env->depth, dpi, sigma, shadow->color, draw_inset, &data);
    shape_free(&hole);
    if (!image)
        return;
    clip_kind clip = paint_push_clip(context, factory, outline);
    D2(ID2D1DeviceContext, context, DrawImage, image, NULL, NULL, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    paint_pop_clip(context, clip);
    RELEASE(image);
}

static void paint_border(DC *context, w32_device *device, FACTORY *factory, w32_paint_cache *cache, size2 size,
                         const pam_desktop_decoration *decoration)
{
    const pam_desktop_border *border = &decoration->border;
    if (!border_has_width(border))
        return;
    if (cache->border_gradient) {
        if (cache->ring)
            D2(ID2D1DeviceContext, context, FillGeometry, cache->ring, cache->border_gradient, NULL);
        return;
    }
    if (!border_is_visible(border))
        return;
    if (border->style != PAM_DESKTOP_BORDER_SOLID) {
        float width = fmaxf(fmaxf(fmaxf(border->widths[0], border->widths[1]), border->widths[2]), border->widths[3]);
        w32_shape center_line = paint_rounded(factory, size, decoration->radii, insets_all(width / 2.0f));
        color c = COLOR_TRANSPARENT;
        for (int i = 0; i < 4; i++) {
            if (!color_is_transparent(border->colors[i])) {
                c = border->colors[i];
                break;
            }
        }
        shape_stroke(&center_line, context, device_solid(device, c), width, cache->dash);
        shape_free(&center_line);
        return;
    }
    if (cache->ring) {
        color c = COLOR_TRANSPARENT;
        for (int i = 0; i < 4; i++) {
            if (border->widths[i] > 0.0f) {
                c = border->colors[i];
                break;
            }
        }
        if (!color_is_transparent(c))
            D2(ID2D1DeviceContext, context, FillGeometry, cache->ring, device_solid(device, c), NULL);
        return;
    }
    for (int side = 0; side < 4; side++)
        if (cache->sides[side])
            D2(ID2D1DeviceContext, context, FillGeometry, cache->sides[side], device_solid(device, border->colors[side]), NULL);
}

void paint_decoration(DC *context, w32_paint_env *env, w32_paint_cache *cache, size2 size,
                      const pam_desktop_decoration *decoration)
{
    if (size_is_empty(size))
        return;
    FACTORY *factory = env->graphics->factory;
    w32_shape outline = paint_rounded(factory, size, decoration->radii, insets_all(0.0f));
    bool has_fill = !color_is_transparent(decoration->background) || decoration->gradient_count > 0;

    if (decoration_has_outer_shadow(decoration)) {
        bool covered = color_is_opaque(decoration->background);
        bool masked = false;
        ID2D1Geometry *inner = covered ? NULL : shape_geometry(&outline, factory);
        if (inner) {
            rect reach = rect_outset(decoration_overflow_bounds(decoration, rect_from_size(size)), 4.0f);
            D2D1_RECT_F reach_f = rect_f(reach);
            ID2D1Geometry *outer = NULL, *outside = NULL;
            if (SUCCEEDED(D2(ID2D1Factory1, factory, CreateRectangleGeometry, &reach_f, (void **)&outer)))
                outside = geometry_group(factory, outer, inner);
            RELEASE(outer);
            if (outside) {
                paint_push_layer(context, reach_f, outside, 1.0f);
                RELEASE(outside);
                masked = true;
            }
            RELEASE(inner);
        }
        for (size_t i = 0; i < decoration->shadow_count; i++) {
            const pam_desktop_shadow *shadow = &decoration->shadows[i];
            if (!shadow->inset && !color_is_transparent(shadow->color))
                paint_outer_shadow(context, env, size, decoration->radii, shadow);
        }
        if (masked)
            D2(ID2D1DeviceContext, context, PopLayer);
    }

    w32_device *device = env->graphics->device;
    if (!device) {
        shape_free(&outline);
        return;
    }
    cache_prepare(cache, env->graphics, device, size, decoration);
    if (has_fill) {
        if (!color_is_transparent(decoration->background))
            shape_fill(&outline, context, device_solid(device, decoration->background));
        for (size_t index = decoration->gradient_count; index-- > 0;) {
            const pam_desktop_gradient *gradient = &decoration->gradients[index];
            if (gradient->shape == PAM_DESKTOP_GRADIENT_CONIC) {
                clip_kind clip = paint_push_clip(context, factory, &outline);
                paint_conic(context, device, factory, size, gradient, gradient->center, gradient->angle);
                paint_pop_clip(context, clip);
            } else if (index < cache->gradient_count && cache->gradients[index]) {
                shape_fill(&outline, context, cache->gradients[index]);
            }
        }
    }
    for (size_t i = 0; i < decoration->shadow_count; i++) {
        const pam_desktop_shadow *shadow = &decoration->shadows[i];
        if (shadow->inset && !color_is_transparent(shadow->color))
            paint_inset_shadow(context, env, size, decoration->radii, &outline, shadow);
    }
    device = env->graphics->device;
    if (device)
        paint_border(context, device, factory, cache, size, decoration);
    shape_free(&outline);
}

/* ---- images ---------------------------------------------------------------------- */

void paint_image(DC *context, w32_device *device, FACTORY *factory, size2 size,
                 const pam_desktop_decoration *decoration, const pam_desktop_image_content *content,
                 ID2D1Bitmap1 *bitmap)
{
    insets in = content->insets;
    rect area = rc(in.left, in.top, maxf(size.width - insets_horizontal(in), 0.0f),
                   maxf(size.height - insets_vertical(in), 0.0f));
    D2D1_SIZE_F pixels;
    D2(ID2D1Bitmap1, bitmap, GetSize, &pixels);
    size2 natural = sz(pixels.width, pixels.height);
    float opacity = clampf(content->opacity, 0.0f, 1.0f);
    if (rect_is_empty(area) || size_is_empty(natural) || opacity <= 0.0f)
        return;
    float scale = 1.0f;
    if (content->fit == PAM_DESKTOP_IMAGE_FIT_COVER)
        scale = maxf(area.width / natural.width, area.height / natural.height);
    else if (content->fit == PAM_DESKTOP_IMAGE_FIT_CONTAIN)
        scale = minf(area.width / natural.width, area.height / natural.height);
    rect target;
    if (content->fit == PAM_DESKTOP_IMAGE_FIT_FILL) {
        target = area;
    } else if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) {
        target = rc(area.x, area.y, natural.width, natural.height);
    } else {
        float width = natural.width * scale, height = natural.height * scale;
        target = rc(area.x + (area.width - width) / 2.0f, area.y + (area.height - height) / 2.0f, width, height);
    }
    float shrink = minf(target.width / natural.width, target.height / natural.height);
    D2D1_INTERPOLATION_MODE interpolation =
        shrink < 0.5f ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC : D2D1_INTERPOLATION_MODE_LINEAR;
    w32_shape clip_shape = paint_rounded(factory, size, decoration->radii, in);
    bool covers = content->fit == PAM_DESKTOP_IMAGE_FIT_COVER || content->fit == PAM_DESKTOP_IMAGE_FIT_FILL;

    if (covers && !content->has_tint && clip_shape.kind != SHAPE_RECT) {
        D2D1_MATRIX_3X2_F transform;
        transform._11 = target.width / natural.width;
        transform._12 = 0.0f;
        transform._21 = 0.0f;
        transform._22 = target.height / natural.height;
        transform._31 = target.x;
        transform._32 = target.y;
        D2D1_BRUSH_PROPERTIES brush_properties = {opacity, transform};
        D2D1_BITMAP_BRUSH_PROPERTIES1 bitmap_properties = {D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                           interpolation};
        ID2D1BitmapBrush1 *brush = NULL;
        if (SUCCEEDED(D2(ID2D1DeviceContext, context, CreateBitmapBrush, bitmap, &bitmap_properties, &brush_properties,
                         (void **)&brush))) {
            shape_fill(&clip_shape, context, (ID2D1Brush *)brush);
            RELEASE(brush);
            if (content->has_overlay) {
                ID2D1Brush *tint = device_solid(device, content->overlay);
                D2(ID2D1Brush, tint, SetOpacity, opacity);
                shape_fill(&clip_shape, context, tint);
                D2(ID2D1Brush, tint, SetOpacity, 1.0f);
            }
            shape_free(&clip_shape);
            return;
        }
    }
    clip_kind clip = paint_push_clip(context, factory, &clip_shape);
    if (content->has_tint) {
        ID2D1Brush *brush = device_solid(device, content->tint);
        D2(ID2D1Brush, brush, SetOpacity, opacity);
        D2(ID2D1DeviceContext, context, SetAntialiasMode, D2D1_ANTIALIAS_MODE_ALIASED);
        float tiles = ceilf(area.width / natural.width) * ceilf(area.height / natural.height);
        if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT && tiles <= 1024.0f) {
            for (float y = area.y; y < rect_bottom(area); y += natural.height) {
                for (float x = area.x; x < rect_right(area); x += natural.width) {
                    D2D1_RECT_F tile = {x, y, x + natural.width, y + natural.height};
                    D2(ID2D1DeviceContext, context, FillOpacityMask, bitmap, brush, &tile, NULL);
                }
            }
        } else if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) {
            D2D1_RECT_F whole = rect_f(area);
            D2(ID2D1DeviceContext, context, FillOpacityMask, bitmap, brush, &whole, NULL);
        } else {
            D2D1_RECT_F whole = rect_f(target);
            D2(ID2D1DeviceContext, context, FillOpacityMask, bitmap, brush, &whole, NULL);
        }
        D2(ID2D1DeviceContext, context, SetAntialiasMode, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        D2(ID2D1Brush, brush, SetOpacity, 1.0f);
    } else if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) {
        D2D1_BRUSH_PROPERTIES brush_properties = {opacity, m3x2_translation(area.x, area.y)};
        D2D1_BITMAP_BRUSH_PROPERTIES1 bitmap_properties = {D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP,
                                                           D2D1_INTERPOLATION_MODE_LINEAR};
        ID2D1BitmapBrush1 *brush = NULL;
        if (SUCCEEDED(D2(ID2D1DeviceContext, context, CreateBitmapBrush, bitmap, &bitmap_properties, &brush_properties,
                         (void **)&brush))) {
            D2D1_RECT_F whole = rect_f(area);
            D2(ID2D1DeviceContext, context, FillRectangle, &whole, brush);
            RELEASE(brush);
        }
    } else {
        D2D1_RECT_F whole = rect_f(target);
        D2(ID2D1DeviceContext, context, DrawBitmap, bitmap, &whole, opacity, interpolation, NULL, NULL);
    }
    if (content->has_overlay) {
        ID2D1Brush *tint = device_solid(device, content->overlay);
        D2(ID2D1Brush, tint, SetOpacity, opacity);
        D2D1_RECT_F whole = rect_f(area);
        D2(ID2D1DeviceContext, context, FillRectangle, &whole, tint);
        D2(ID2D1Brush, tint, SetOpacity, 1.0f);
    }
    paint_pop_clip(context, clip);
    shape_free(&clip_shape);
}

/* ---- drawings --------------------------------------------------------------------- */

static ID2D1Geometry *polyline(FACTORY *factory, const point *points, size_t count)
{
    if (!count)
        return NULL;
    ID2D1GeometrySink *sink = NULL;
    ID2D1PathGeometry *path = new_path(factory, &sink);
    if (!path)
        return NULL;
    D2(ID2D1GeometrySink, sink, BeginFigure, point_vec(points[0]), D2D1_FIGURE_BEGIN_HOLLOW);
    for (size_t i = 1; i < count; i++)
        D2(ID2D1GeometrySink, sink, AddLine, point_vec(points[i]));
    D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_OPEN);
    return close_path(path, sink);
}

static ID2D1Geometry *vector_path(FACTORY *factory, const pam_desktop_path_segment *segments, size_t count)
{
    ID2D1GeometrySink *sink = NULL;
    ID2D1PathGeometry *path = new_path(factory, &sink);
    if (!path)
        return NULL;
    D2(ID2D1GeometrySink, sink, SetFillMode, D2D1_FILL_MODE_WINDING);
    bool open = false;
    for (size_t i = 0; i < count; i++) {
        const pam_desktop_path_segment *segment = &segments[i];
        switch (segment->kind) {
        case PAM_DESKTOP_SEGMENT_MOVE:
            if (open)
                D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_OPEN);
            D2(ID2D1GeometrySink, sink, BeginFigure, point_vec(segment->points[0]), D2D1_FIGURE_BEGIN_FILLED);
            open = true;
            break;
        case PAM_DESKTOP_SEGMENT_LINE:
            if (open)
                D2(ID2D1GeometrySink, sink, AddLine, point_vec(segment->points[0]));
            break;
        case PAM_DESKTOP_SEGMENT_CUBIC:
            if (open) {
                D2D1_BEZIER_SEGMENT bezier = {point_vec(segment->points[0]), point_vec(segment->points[1]),
                                              point_vec(segment->points[2])};
                D2(ID2D1GeometrySink, sink, AddBezier, &bezier);
            }
            break;
        case PAM_DESKTOP_SEGMENT_CLOSE:
            if (open) {
                D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_CLOSED);
                open = false;
            }
            break;
        }
    }
    if (open)
        D2(ID2D1GeometrySink, sink, EndFigure, D2D1_FIGURE_END_OPEN);
    return close_path(path, sink);
}

static ID2D1Brush *canvas_gradient(DC *context, point from, point to, color start, color end)
{
    D2D1_GRADIENT_STOP stops[2] = {{0.0f, color_f(start)}, {1.0f, color_f(end)}};
    ID2D1GradientStopCollection1 *collection = NULL;
    if (FAILED(D2(ID2D1DeviceContext, context, CreateGradientStopCollection, stops, 2, D2D1_COLOR_SPACE_SRGB, D2D1_COLOR_SPACE_SRGB,
                  D2D1_BUFFER_PRECISION_8BPC_UNORM, D2D1_EXTEND_MODE_CLAMP,
                  D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED, (void **)&collection)))
        return NULL;
    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES properties = {point_vec(from), point_vec(to)};
    ID2D1Brush *brush = NULL;
    if (FAILED(D2(ID2D1DeviceContext, context, CreateLinearGradientBrush, &properties, NULL, collection, (void **)&brush)))
        brush = NULL;
    RELEASE(collection);
    return brush;
}

bool paint_drawing_needs_surface(const pam_desktop_draw_command *commands, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (commands[i].kind == PAM_DESKTOP_DRAW_STROKE && commands[i].u.stroke.erase)
            return true;
    return false;
}

static bool group_erases(const pam_desktop_draw_command *commands, size_t count)
{
    uint32_t depth = 0;
    for (size_t i = 0; i < count; i++) {
        switch (commands[i].kind) {
        case PAM_DESKTOP_DRAW_PUSH_GROUP:
            depth++;
            break;
        case PAM_DESKTOP_DRAW_POP_GROUP:
            if (depth == 0)
                return false;
            depth--;
            break;
        case PAM_DESKTOP_DRAW_STROKE:
            if (commands[i].u.stroke.erase)
                return true;
            break;
        default:
            break;
        }
    }
    return false;
}

void paint_drawing(DC *context, w32_device *device, w32_graphics *graphics, w32_text_engine *text,
                   const pam_desktop_draw_command *commands, size_t count, float hairline, bool isolated)
{
    VEC(bool) groups = {0};
    bool has_bitmap = false;
    D2D1_MATRIX_3X2_F bitmap_saved = m3x2_identity();
    for (size_t index = 0; index < count; index++) {
        const pam_desktop_draw_command *command = &commands[index];
        switch (command->kind) {
        case PAM_DESKTOP_DRAW_PATH: {
            ID2D1Geometry *path = vector_path(graphics->factory, command->u.path.segments, command->u.path.segment_count);
            if (!path)
                break;
            if (command->u.path.has_fill) {
                const pam_desktop_paint *fill = &command->u.path.fill;
                if (fill->kind == PAM_DESKTOP_PAINT_SOLID) {
                    D2(ID2D1DeviceContext, context, FillGeometry, path, device_solid(device, fill->start), NULL);
                } else {
                    ID2D1Brush *brush = canvas_gradient(context, fill->from, fill->to, fill->start, fill->end);
                    if (brush) {
                        D2(ID2D1DeviceContext, context, FillGeometry, path, brush, NULL);
                        RELEASE(brush);
                    }
                }
            }
            if (command->u.path.has_stroke)
                D2(ID2D1DeviceContext, context, DrawGeometry, path, device_solid(device, command->u.path.stroke),
                   command->u.path.width > 0.0f ? command->u.path.width : hairline, graphics->path_stroke);
            RELEASE(path);
            break;
        }
        case PAM_DESKTOP_DRAW_TEXT: {
            pam_desktop_text_run run;
            memset(&run, 0, sizeof run);
            run.text = command->u.text.text;
            run.font = command->u.text.font;
            pam_desktop_text_block block;
            memset(&block, 0, sizeof block);
            block.runs = &run;
            block.run_count = 1;
            block.max_lines = 1;
            w32_layout *layout = text_engine_build(text, graphics->dwrite, &block, INFINITY);
            if (layout) {
                float offset = command->u.text.align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? layout->width / 2.0f
                               : command->u.text.align == PAM_DESKTOP_TEXT_ALIGN_END  ? layout->width
                                                                                       : 0.0f;
                D2(ID2D1DeviceContext, context, DrawTextLayout,
                   vec2(command->u.text.baseline.x - offset, command->u.text.baseline.y - layout->first_baseline),
                   layout->layout, device_solid(device, command->u.text.color),
                   D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                layout_free(layout);
            }
            break;
        }
        case PAM_DESKTOP_DRAW_RECT: {
            rect r = command->u.rect.rect;
            float radius = minf(minf(command->u.rect.radius, r.width / 2.0f), r.height / 2.0f);
            if (radius > 0.0f) {
                D2D1_ROUNDED_RECT rounded = {rect_f(r), radius, radius};
                D2(ID2D1DeviceContext, context, FillRoundedRectangle, &rounded, device_solid(device, command->u.rect.color));
            } else {
                D2D1_RECT_F f = rect_f(r);
                D2(ID2D1DeviceContext, context, FillRectangle, &f, device_solid(device, command->u.rect.color));
            }
            break;
        }
        case PAM_DESKTOP_DRAW_CIRCLE: {
            D2D1_ELLIPSE ellipse = {point_vec(command->u.circle.center), command->u.circle.radius,
                                    command->u.circle.radius};
            D2(ID2D1DeviceContext, context, FillEllipse, &ellipse, device_solid(device, command->u.circle.color));
            break;
        }
        case PAM_DESKTOP_DRAW_LINE: {
            float width = command->u.line.width > 0.0f ? command->u.line.width : hairline;
            D2(ID2D1DeviceContext, context, DrawLine, point_vec(command->u.line.from), point_vec(command->u.line.to),
               device_solid(device, command->u.line.color), width, graphics->round_stroke);
            break;
        }
        case PAM_DESKTOP_DRAW_STROKE: {
            if (!command->u.stroke.point_count)
                break;
            bool erasing = command->u.stroke.erase;
            if (erasing && !isolated)
                break;
            color c = erasing ? COLOR_TRANSPARENT : command->u.stroke.color;
            if (erasing)
                D2(ID2D1DeviceContext, context, SetPrimitiveBlend, D2D1_PRIMITIVE_BLEND_COPY);
            if (command->u.stroke.point_count == 1) {
                D2D1_ELLIPSE ellipse = {point_vec(command->u.stroke.points[0]), command->u.stroke.width / 2.0f,
                                        command->u.stroke.width / 2.0f};
                D2(ID2D1DeviceContext, context, FillEllipse, &ellipse, device_solid(device, c));
            } else {
                ID2D1Geometry *path = polyline(graphics->factory, command->u.stroke.points, command->u.stroke.point_count);
                if (path) {
                    D2(ID2D1DeviceContext, context, DrawGeometry, path, device_solid(device, c), command->u.stroke.width,
                       graphics->round_stroke);
                    RELEASE(path);
                }
            }
            if (erasing)
                D2(ID2D1DeviceContext, context, SetPrimitiveBlend, D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            break;
        }
        case PAM_DESKTOP_DRAW_PUSH_GROUP: {
            bool painted_before = false;
            for (size_t k = 0; k < index; k++) {
                pam_desktop_draw_kind kind = commands[k].kind;
                if (kind != PAM_DESKTOP_DRAW_PUSH_GROUP && kind != PAM_DESKTOP_DRAW_POP_GROUP &&
                    kind != PAM_DESKTOP_DRAW_BITMAP)
                    painted_before = true;
            }
            bool layer = isolated && painted_before && group_erases(commands + index + 1, count - index - 1);
            D2D1_RECT_F clip = rect_f(command->u.push_group.clip);
            if (layer)
                paint_push_layer(context, clip, NULL, 1.0f);
            else
                D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            VEC_PUSH(groups, layer);
            break;
        }
        case PAM_DESKTOP_DRAW_POP_GROUP:
            if (groups.len) {
                if (groups.data[--groups.len])
                    D2(ID2D1DeviceContext, context, PopLayer);
                else
                    D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
            }
            break;
        case PAM_DESKTOP_DRAW_BITMAP: {
            if (has_bitmap || groups.len)
                break;
            bitmap_saved = get_transform(context);
            D2D1_MATRIX_3X2_F scaled = m3x2_mul(m3x2_scale(command->u.bitmap.scale_x, command->u.bitmap.scale_y), bitmap_saved);
            D2(ID2D1DeviceContext, context, SetTransform, &scaled);
            D2D1_RECT_F clip = rect_f(rect_from_size(command->u.bitmap.size));
            D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            has_bitmap = true;
            break;
        }
        }
    }
    while (groups.len) {
        if (groups.data[--groups.len])
            D2(ID2D1DeviceContext, context, PopLayer);
        else
            D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
    }
    VEC_FREE(groups);
    if (has_bitmap) {
        D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
        D2(ID2D1DeviceContext, context, SetTransform, &bitmap_saved);
    }
}

/* ---- filters and backdrops ------------------------------------------------------------ */

ID2D1Image *paint_filter_image(DC *painter, ID2D1Image *image, float blur, const float *color_matrix)
{
    ID2D1Image *current = image;
    D2(ID2D1Image, current, AddRef);
    if (color_matrix) {
        ID2D1Effect *effect = NULL;
        if (FAILED(D2(ID2D1DeviceContext, painter, CreateEffect, &PD_CLSID_D2D1ColorMatrix, (void **)&effect))) {
            RELEASE(current);
            return NULL;
        }
        D2(ID2D1Effect, effect, SetInput, 0, current, TRUE);
        float values[20] = {0};
        for (int output = 0; output < 4; output++)
            for (int input = 0; input < 5; input++) {
                float value = color_matrix[output * 5 + input];
                values[input * 4 + output] = input == 4 ? value / 255.0f : value;
            }
        set_floats(effect, D2D1_COLORMATRIX_PROP_COLOR_MATRIX, D2D1_PROPERTY_TYPE_MATRIX_5X4, values, 20);
        RELEASE(current);
        current = effect_output(effect);
        RELEASE(effect);
        if (!current)
            return NULL;
    }
    if (blur > 0.0f) {
        ID2D1Effect *effect = NULL;
        if (FAILED(D2(ID2D1DeviceContext, painter, CreateEffect, &PD_CLSID_D2D1GaussianBlur, (void **)&effect))) {
            RELEASE(current);
            return NULL;
        }
        D2(ID2D1Effect, effect, SetInput, 0, current, TRUE);
        set_float(effect, D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blur / 2.0f);
        RELEASE(current);
        current = effect_output(effect);
        RELEASE(effect);
    }
    return current;
}

void paint_skia_over_matrix(color fill, float values[20])
{
    uint32_t alpha = fill.a;
    float scale = (float)(256 - alpha) / 256.0f;
    memset(values, 0, 20 * sizeof(float));
    values[0] = scale;
    values[5] = scale;
    values[10] = scale;
    const uint8_t channels[3] = {fill.r, fill.g, fill.b};
    for (int i = 0; i < 3; i++) {
        uint32_t premultiplied = ((uint32_t)channels[i] * alpha + 127) / 255;
        values[16 + i] = ((float)premultiplied - 0.5f + 1.0f / 512.0f) / 255.0f;
    }
    values[19] = 1.0f;
}

bool paint_backdrop_image(DC *context, w32_device *device, w32_paint_cache *cache, uint64_t generation, size2 size,
                          float sigma, const color *fill, ID2D1Image **image_out, point *origin)
{
    ID2D1Image *target_image = NULL;
    D2(ID2D1DeviceContext, context, GetTarget, (void **)&target_image);
    if (!target_image)
        return false;
    ID2D1Bitmap1 *target = NULL;
    HRESULT hr = D2(ID2D1Image, target_image, QueryInterface, &PD_IID_ID2D1Bitmap1, (void **)&target);
    RELEASE(target_image);
    if (FAILED(hr))
        return false;
    D2D1_MATRIX_3X2_F transform = get_transform(context);
    float dpi = 96.0f, dpi_y = 96.0f;
    D2(ID2D1DeviceContext, context, GetDpi, &dpi, &dpi_y);
    float scale = dpi / 96.0f;
    float left = FLT_MAX, top = FLT_MAX, right = -FLT_MAX, bottom = -FLT_MAX;
    const float xs[4] = {0.0f, size.width, 0.0f, size.width}, ys[4] = {0.0f, 0.0f, size.height, size.height};
    for (int i = 0; i < 4; i++) {
        float x = (xs[i] * transform._11 + ys[i] * transform._21 + transform._31) * scale;
        float y = (xs[i] * transform._12 + ys[i] * transform._22 + transform._32) * scale;
        left = minf(left, x);
        top = minf(top, y);
        right = maxf(right, x);
        bottom = maxf(bottom, y);
    }
    D2D1_SIZE_U pixels;
    D2(ID2D1Bitmap1, target, GetPixelSize, &pixels);
    left = maxf(floorf(left), 0.0f);
    top = maxf(floorf(top), 0.0f);
    right = minf(ceilf(right), (float)pixels.width);
    bottom = minf(ceilf(bottom), (float)pixels.height);
    if (!(right > left && bottom > top)) {
        RELEASE(target);
        return false;
    }
    uint32_t extent_w = sat_u32(right - left), extent_h = sat_u32(bottom - top);
    bool fresh = cache->backdrop && cache->backdrop_width == extent_w && cache->backdrop_height == extent_h &&
                 cache->backdrop_dpi == dpi && cache->backdrop_generation == generation;
    if (!fresh) {
        RELEASE(cache->backdrop);
        D2D1_BITMAP_PROPERTIES1 properties;
        memset(&properties, 0, sizeof properties);
        D2(ID2D1Bitmap1, target, GetPixelFormat, &properties.pixelFormat);
        properties.dpiX = dpi;
        properties.dpiY = dpi;
        properties.bitmapOptions = D2D1_BITMAP_OPTIONS_NONE;
        D2D1_SIZE_U extent = {extent_w, extent_h};
        if (FAILED(D2(ID2D1DeviceContext, context, CreateBitmap, extent, NULL, 0, &properties, (void **)&cache->backdrop))) {
            cache->backdrop = NULL;
            RELEASE(target);
            return false;
        }
        cache->backdrop_width = extent_w;
        cache->backdrop_height = extent_h;
        cache->backdrop_dpi = dpi;
        cache->backdrop_generation = generation;
    }
    D2D1_RECT_U source = {sat_u32(left), sat_u32(top), sat_u32(right), sat_u32(bottom)};
    hr = D2(ID2D1Bitmap1, cache->backdrop, CopyFromBitmap, NULL, target, &source);
    RELEASE(target);
    if (FAILED(hr))
        return false;
    ID2D1Effect *effect = device_backdrop_blur(device);
    if (!effect)
        return false;
    D2(ID2D1Effect, effect, SetInput, 0, cache->backdrop, TRUE);
    set_float(effect, D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, maxf(sigma, 0.0f));
    ID2D1Image *image = effect_output(effect);
    if (!image)
        return false;
    if (fill) {
        if (!device_backdrop_fill(device)) {
            RELEASE(image);
            return false;
        }
        D2(ID2D1Effect, device->backdrop_composite, SetInput, 0, cache->backdrop, TRUE);
        D2(ID2D1Effect, device->backdrop_composite, SetInput, 1, image, TRUE);
        RELEASE(image);
        ID2D1Image *composite = effect_output(device->backdrop_composite);
        if (!composite)
            return false;
        D2(ID2D1Effect, device->backdrop_matrix, SetInput, 0, composite, TRUE);
        RELEASE(composite);
        float values[20];
        paint_skia_over_matrix(*fill, values);
        set_floats(device->backdrop_matrix, D2D1_COLORMATRIX_PROP_COLOR_MATRIX, D2D1_PROPERTY_TYPE_MATRIX_5X4, values,
                   20);
        image = effect_output(device->backdrop_matrix);
        if (!image)
            return false;
    }
    *image_out = image;
    *origin = pt(left / scale, top / scale);
    return true;
}

ID2D1Image *paint_text_shadow_image(w32_device *device, DC *painter, size_t depth, float dpi, float radius, color c,
                                    paint_draw_fn draw, void *data)
{
    return shadow_image(device, painter, depth, dpi, maxf(radius / 2.0f, 0.0f), c, draw, data);
}

D2D1_MATRIX_3X2_F paint_concat_transform(DC *context, const affine *a)
{
    D2D1_MATRIX_3X2_F saved = get_transform(context);
    D2D1_MATRIX_3X2_F combined = m3x2_mul(matrix_of(a), saved);
    D2(ID2D1DeviceContext, context, SetTransform, &combined);
    return saved;
}

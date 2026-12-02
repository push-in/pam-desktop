/* Box decoration painted with GSK render nodes (GPU composited by GTK).
   Port of crates/pam-desktop-gtk/src/paint.rs. */
#include "gtk_backend.h"

#include <math.h>
#include <pango/pangocairo.h>
#include <string.h>

/* Canvas text options like Chromium's canvas (Skia). */
static cairo_font_options_t *canvas_font_options(void)
{
    cairo_font_options_t *options = cairo_font_options_create();
    if (cairo_font_options_status(options) != CAIRO_STATUS_SUCCESS) {
        cairo_font_options_destroy(options);
        return NULL;
    }
    cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
    const char *style = pgtk_default_hint_style();
    cairo_font_options_set_hint_style(options, style && strcmp(style, "hintnone") == 0     ? CAIRO_HINT_STYLE_NONE
                                               : style && strcmp(style, "hintmedium") == 0 ? CAIRO_HINT_STYLE_MEDIUM
                                               : style && strcmp(style, "hintfull") == 0   ? CAIRO_HINT_STYLE_FULL
                                                                                           : CAIRO_HINT_STYLE_SLIGHT);
    return options;
}

GdkRGBA pgtk_rgba(pam_desktop_color color)
{
    return (GdkRGBA){(float)color.r / 255.0f, (float)color.g / 255.0f, (float)color.b / 255.0f,
                     (float)color.a / 255.0f};
}

graphene_rect_t pgtk_bounds(pam_desktop_size size)
{
    graphene_rect_t rect;
    graphene_rect_init(&rect, 0.0f, 0.0f, size.width, size.height);
    return rect;
}

GskRoundedRect pgtk_rounded(pam_desktop_size size, pam_desktop_radii radii, pam_desktop_insets insets)
{
    GskRoundedRect out;
    graphene_rect_init(&out.bounds, insets.left, insets.top, fmaxf(size.width - insets.left - insets.right, 0.0f),
                       fmaxf(size.height - insets.top - insets.bottom, 0.0f));
    radii = pam_desktop_radii_clamped(radii, size);
#define CORNER(i, radius, horizontal, vertical)                                                    \
    graphene_size_init(&out.corner[i], fmaxf((radius) - (horizontal), 0.0f), fmaxf((radius) - (vertical), 0.0f))
    CORNER(GSK_CORNER_TOP_LEFT, radii.top_left, insets.left, insets.top);
    CORNER(GSK_CORNER_TOP_RIGHT, radii.top_right, insets.right, insets.top);
    CORNER(GSK_CORNER_BOTTOM_RIGHT, radii.bottom_right, insets.right, insets.bottom);
    CORNER(GSK_CORNER_BOTTOM_LEFT, radii.bottom_left, insets.left, insets.bottom);
#undef CORNER
    return out;
}

/* CSS interpolates stops with premultiplied alpha; GSK and Cairo do not. */
static GArray *stops(const pam_desktop_gradient *gradient)
{
    enum { STEPS = 8 };
    const pam_desktop_gradient_stop *source = gradient->stops;
    size_t count = gradient->stop_count;
    GArray *out = g_array_sized_new(FALSE, FALSE, sizeof(GskColorStop), (guint)(count * 2));
#define PUSH(offset_, color_)                                                                      \
    do {                                                                                           \
        GskColorStop stop_ = {pgtk_clampf((offset_), 0.0f, 1.0f), pgtk_rgba(color_)};             \
        g_array_append_val(out, stop_);                                                            \
    } while (0)
    for (size_t index = 0; index < count; index++) {
        const pam_desktop_gradient_stop *stop = &source[index];
        const pam_desktop_gradient_stop *previous = index > 0 ? &source[index - 1] : NULL;
        if (stop->color.a == 0) {
            const pam_desktop_gradient_stop *next = index + 1 < count ? &source[index + 1] : NULL;
            if (!previous && !next)
                PUSH(stop->offset, stop->color);
            const pam_desktop_gradient_stop *neighbours[2] = {previous, next};
            for (int n = 0; n < 2; n++) {
                if (!neighbours[n])
                    continue;
                pam_desktop_color color = neighbours[n]->color;
                color.a = 0;
                PUSH(stop->offset, color);
            }
            continue;
        }
        if (previous && previous->color.a != 0 && previous->color.a != stop->color.a &&
            !(previous->color.r == stop->color.r && previous->color.g == stop->color.g &&
              previous->color.b == stop->color.b)) {
            for (int step = 1; step < STEPS; step++) {
                float t = (float)step / (float)STEPS;
                PUSH(previous->offset + (stop->offset - previous->offset) * t,
                     pam_desktop_color_lerp(previous->color, stop->color, t));
            }
        }
        PUSH(stop->offset, stop->color);
    }
#undef PUSH
    if (out->len == 1) {
        GskColorStop last = {1.0f, g_array_index(out, GskColorStop, 0).color};
        g_array_append_val(out, last);
    }
    return out;
}

static void append_gradient(GtkSnapshot *snapshot, pam_desktop_size size, const pam_desktop_gradient *gradient)
{
    graphene_rect_t area = pgtk_bounds(size);
    GArray *list = stops(gradient);
    if (list->len < 2) {
        g_array_unref(list);
        return;
    }
    const GskColorStop *data = (const GskColorStop *)list->data;
    gsize n = list->len;
    switch (gradient->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR:
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS: {
        pam_desktop_point a, b;
        if (!pam_desktop_gradient_line(gradient, size, &a, &b))
            break;
        graphene_point_t start = GRAPHENE_POINT_INIT(a.x, a.y), end = GRAPHENE_POINT_INIT(b.x, b.y);
        if (gradient->repeating)
            gtk_snapshot_append_repeating_linear_gradient(snapshot, &area, &start, &end, data, n);
        else
            gtk_snapshot_append_linear_gradient(snapshot, &area, &start, &end, data, n);
        break;
    }
    case PAM_DESKTOP_GRADIENT_RADIAL: {
        graphene_point_t center =
            GRAPHENE_POINT_INIT(gradient->center.x * size.width, gradient->center.y * size.height);
        float horizontal, vertical;
        if (!pam_desktop_gradient_radii(gradient, size, &horizontal, &vertical))
            break;
        if (gradient->repeating)
            gtk_snapshot_append_repeating_radial_gradient(snapshot, &area, &center, horizontal, vertical, 0.0f, 1.0f,
                                                          data, n);
        else
            gtk_snapshot_append_radial_gradient(snapshot, &area, &center, horizontal, vertical, 0.0f, 1.0f, data, n);
        break;
    }
    case PAM_DESKTOP_GRADIENT_CONIC: {
        graphene_point_t center =
            GRAPHENE_POINT_INIT(gradient->center.x * size.width, gradient->center.y * size.height);
        gtk_snapshot_append_conic_gradient(snapshot, &area, &center, gradient->angle, data, n);
        break;
    }
    }
    g_array_unref(list);
}

/* Whether the window's renderer is GTK's GL renderer from before 4.16,
   whose blurred outset shadows read their colour as premultiplied:
   -1 unknown, 0, 1. */
static int PREMULTIPLIED_BLUR_SHADOWS = -1;

void pgtk_note_renderer(GtkWidget *widget)
{
    if (PREMULTIPLIED_BLUR_SHADOWS >= 0)
        return;
    GtkNative *native = gtk_widget_get_native(widget);
    GskRenderer *renderer = native ? gtk_native_get_renderer(native) : NULL;
    if (!renderer)
        return;
    const char *name = G_OBJECT_TYPE_NAME(renderer);
    bool old_gl = gtk_get_minor_version() < 16 &&
                  (strcmp(name, "GskNglRenderer") == 0 || strcmp(name, "GskGLRenderer") == 0);
    PREMULTIPLIED_BLUR_SHADOWS = old_gl;
}

static GdkRGBA shadow_rgba(pam_desktop_color color, float blur)
{
    GdkRGBA rgba = pgtk_rgba(color);
    if (blur > 0.0f && PREMULTIPLIED_BLUR_SHADOWS == 1)
        return (GdkRGBA){rgba.red * rgba.alpha, rgba.green * rgba.alpha, rgba.blue * rgba.alpha, rgba.alpha};
    return rgba;
}

static bool size_empty(pam_desktop_size size) { return size.width <= 0.0f || size.height <= 0.0f; }

static const pam_desktop_insets ZERO_INSETS = {0, 0, 0, 0};

void pgtk_paint_background(GtkSnapshot *snapshot, pam_desktop_size size, const pam_desktop_decoration *decoration)
{
    if (size_empty(size))
        return;
    GskRoundedRect outline = pgtk_rounded(size, decoration->radii, ZERO_INSETS);
    bool has_inset = false;
    for (size_t i = 0; i < decoration->shadow_count; i++) {
        const pam_desktop_shadow *shadow = &decoration->shadows[i];
        has_inset |= shadow->inset;
        if (shadow->inset || shadow->color.a == 0)
            continue;
        GdkRGBA color = shadow_rgba(shadow->color, shadow->blur);
        gtk_snapshot_append_outset_shadow(snapshot, &outline, &color, shadow->offset.x, shadow->offset.y,
                                          shadow->spread, shadow->blur);
    }
    bool has_fill = decoration->background.a != 0 || decoration->gradient_count > 0;
    if (!has_fill && !has_inset)
        return;
    bool rounded_corners = !pgtk_radii_is_zero(decoration->radii);
    if (rounded_corners)
        gtk_snapshot_push_rounded_clip(snapshot, &outline);
    if (decoration->background.a != 0) {
        GdkRGBA color = pgtk_rgba(decoration->background);
        graphene_rect_t area = pgtk_bounds(size);
        gtk_snapshot_append_color(snapshot, &color, &area);
    }
    /* The first gradient layer is the topmost one. */
    for (size_t i = decoration->gradient_count; i-- > 0;)
        append_gradient(snapshot, size, &decoration->gradients[i]);
    if (rounded_corners)
        gtk_snapshot_pop(snapshot);
    for (size_t i = 0; i < decoration->shadow_count; i++) {
        const pam_desktop_shadow *shadow = &decoration->shadows[i];
        if (!shadow->inset || shadow->color.a == 0)
            continue;
        GdkRGBA color = pgtk_rgba(shadow->color);
        gtk_snapshot_append_inset_shadow(snapshot, &outline, &color, shadow->offset.x, shadow->offset.y,
                                         shadow->spread, shadow->blur);
    }
}

/* Adds the outline of `rect` to the Cairo path, clockwise from the top left. */
static void trace_rounded(cairo_t *context, const GskRoundedRect *rect)
{
    double x = rect->bounds.origin.x, y = rect->bounds.origin.y;
    double width = rect->bounds.size.width, height = rect->bounds.size.height;
    const double arcs[4][5] = {
        {x, y, 1.0, 1.0, M_PI},
        {x + width, y, -1.0, 1.0, -M_PI_2},
        {x + width, y + height, -1.0, -1.0, 0.0},
        {x, y + height, 1.0, -1.0, M_PI_2},
    };
    cairo_new_sub_path(context);
    for (int i = 0; i < 4; i++) {
        double rx = rect->corner[i].width, ry = rect->corner[i].height;
        double cx = arcs[i][0], cy = arcs[i][1], sx = arcs[i][2], sy = arcs[i][3], start = arcs[i][4];
        if (rx <= 0.0 || ry <= 0.0) {
            cairo_line_to(context, cx, cy);
            continue;
        }
        cairo_save(context);
        cairo_translate(context, cx + sx * rx, cy + sy * ry);
        cairo_scale(context, rx, ry);
        cairo_arc(context, 0.0, 0.0, 1.0, start, start + M_PI_2);
        cairo_restore(context);
    }
    cairo_close_path(context);
}

/* `gradient` as a Cairo pattern over a box of `size`; NULL when none. */
static cairo_pattern_t *cairo_gradient(pam_desktop_size size, const pam_desktop_gradient *gradient)
{
    GArray *list = stops(gradient);
    if (list->len < 2) {
        g_array_unref(list);
        return NULL;
    }
    const GskColorStop *stop = (const GskColorStop *)list->data;
    size_t n = list->len;
    cairo_pattern_t *pattern = NULL;
    switch (gradient->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR:
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS: {
        pam_desktop_point a, b;
        if (pam_desktop_gradient_line(gradient, size, &a, &b))
            pattern = cairo_pattern_create_linear(a.x, a.y, b.x, b.y);
        break;
    }
    case PAM_DESKTOP_GRADIENT_RADIAL: {
        double cx = (double)(gradient->center.x * size.width), cy = (double)(gradient->center.y * size.height);
        float h, v;
        if (!pam_desktop_gradient_radii(gradient, size, &h, &v))
            break;
        double horizontal = h, vertical = v;
        pattern = cairo_pattern_create_radial(cx, cy, 0.0, cx, cy, horizontal);
        double ratio = horizontal / vertical;
        cairo_matrix_t matrix;
        cairo_matrix_init(&matrix, 1.0, 0.0, 0.0, ratio, 0.0, cy - cy * ratio);
        cairo_pattern_set_matrix(pattern, &matrix);
        break;
    }
    case PAM_DESKTOP_GRADIENT_CONIC: {
        /* Cairo has no conic gradient: thin triangles around the center. */
        double cx = (double)(gradient->center.x * size.width), cy = (double)(gradient->center.y * size.height);
        double reach = (double)(size.width + size.height) * 2.0;
        pattern = cairo_pattern_create_mesh();
        enum { SEGMENTS = 72 };
        for (int segment = 0; segment < SEGMENTS; segment++) {
            float from = (float)segment / (float)SEGMENTS, to = (float)(segment + 1) / (float)SEGMENTS;
            float offsets[2] = {from, to};
            double points[2][2];
            double colors[2][4];
            for (int k = 0; k < 2; k++) {
                float offset = offsets[k];
                double radians = (double)(gradient->angle + offset * 360.0f) * (M_PI / 180.0);
                points[k][0] = cx + reach * sin(radians);
                points[k][1] = cy - reach * cos(radians);
                size_t after = n;
                for (size_t i = 0; i < n; i++) {
                    if (stop[i].offset >= offset) {
                        after = i;
                        break;
                    }
                }
                const GskColorStop *a, *b;
                if (after == n)
                    a = b = &stop[n - 1];
                else if (after == 0)
                    a = b = &stop[0];
                else
                    a = &stop[after - 1], b = &stop[after];
                float span = b->offset - a->offset;
                float t = span > 0.0f ? (offset - a->offset) / span : 0.0f;
                colors[k][0] = (double)(a->color.red + (b->color.red - a->color.red) * t);
                colors[k][1] = (double)(a->color.green + (b->color.green - a->color.green) * t);
                colors[k][2] = (double)(a->color.blue + (b->color.blue - a->color.blue) * t);
                colors[k][3] = (double)(a->color.alpha + (b->color.alpha - a->color.alpha) * t);
            }
            cairo_mesh_pattern_begin_patch(pattern);
            cairo_mesh_pattern_move_to(pattern, cx, cy);
            cairo_mesh_pattern_line_to(pattern, points[0][0], points[0][1]);
            cairo_mesh_pattern_line_to(pattern, points[1][0], points[1][1]);
            cairo_mesh_pattern_line_to(pattern, cx, cy);
            const int corner_offset[4] = {0, 0, 1, 1};
            for (unsigned corner = 0; corner < 4; corner++) {
                const double *c = colors[corner_offset[corner]];
                cairo_mesh_pattern_set_corner_color_rgba(pattern, corner, c[0], c[1], c[2], c[3]);
            }
            cairo_mesh_pattern_end_patch(pattern);
        }
        g_array_unref(list);
        return pattern;
    }
    }
    if (pattern) {
        for (size_t i = 0; i < n; i++)
            cairo_pattern_add_color_stop_rgba(pattern, stop[i].offset, stop[i].color.red, stop[i].color.green,
                                              stop[i].color.blue, stop[i].color.alpha);
        cairo_pattern_set_extend(pattern, gradient->repeating ? CAIRO_EXTEND_REPEAT : CAIRO_EXTEND_PAD);
    }
    g_array_unref(list);
    return pattern;
}

void pgtk_paint_border(GtkSnapshot *snapshot, pam_desktop_size size, const pam_desktop_decoration *decoration)
{
    const pam_desktop_border *border = &decoration->border;
    if (size_empty(size) || !pgtk_border_has_width(border))
        return;
    float left = border->widths[0], top = border->widths[1], right = border->widths[2], bottom = border->widths[3];
    GskRoundedRect outline = pgtk_rounded(size, decoration->radii, ZERO_INSETS);
    graphene_rect_t area = pgtk_bounds(size);
    if (decoration->border_gradient) {
        const pam_desktop_gradient *gradient = decoration->border_gradient;
        if (!pgtk_push_alpha_mask(snapshot)) {
            /* GTK before 4.10 has no masks: Cairo fills the ring. */
            GskRoundedRect inner =
                pgtk_rounded(size, decoration->radii, (pam_desktop_insets){left, top, right, bottom});
            cairo_pattern_t *pattern = cairo_gradient(size, gradient);
            if (pattern) {
                cairo_t *context = gtk_snapshot_append_cairo(snapshot, &area);
                cairo_set_fill_rule(context, CAIRO_FILL_RULE_EVEN_ODD);
                trace_rounded(context, &outline);
                trace_rounded(context, &inner);
                cairo_set_source(context, pattern);
                cairo_fill(context);
                cairo_destroy(context);
                cairo_pattern_destroy(pattern);
            }
            return;
        }
        /* The gradient shows only through the border ring. */
        const float widths[4] = {top, right, bottom, left};
        const GdkRGBA opaque[4] = {{0, 0, 0, 1}, {0, 0, 0, 1}, {0, 0, 0, 1}, {0, 0, 0, 1}};
        gtk_snapshot_append_border(snapshot, &outline, widths, opaque);
        gtk_snapshot_pop(snapshot);
        append_gradient(snapshot, size, gradient);
        gtk_snapshot_pop(snapshot);
        return;
    }
    if (!pgtk_border_is_visible(border))
        return;
    if (border->style == PAM_DESKTOP_BORDER_SOLID) {
        const float widths[4] = {top, right, bottom, left};
        const GdkRGBA colors[4] = {pgtk_rgba(border->colors[1]), pgtk_rgba(border->colors[2]),
                                   pgtk_rgba(border->colors[3]), pgtk_rgba(border->colors[0])};
        gtk_snapshot_append_border(snapshot, &outline, widths, colors);
        return;
    }
    /* Dashed and dotted borders follow the center line of the ring. */
    float width = fmaxf(fmaxf(fmaxf(left, top), right), bottom);
    float half = width / 2.0f;
    GskRoundedRect center_line = pgtk_rounded(size, decoration->radii, (pam_desktop_insets){half, half, half, half});
    bool dotted = border->style == PAM_DESKTOP_BORDER_DOTTED;
    float dash[2] = {dotted ? 0.0f : width * 3.0f, width * 2.0f};
    pam_desktop_color found = {0, 0, 0, 0};
    for (int i = 0; i < 4; i++) {
        if (border->colors[i].a != 0) {
            found = border->colors[i];
            break;
        }
    }
    GdkRGBA color = pgtk_rgba(found);
    if (pgtk_stroke_rounded_rect(snapshot, &center_line, width, dash, 2, dotted, &color))
        return;
    /* GTK before 4.14 strokes no paths: Cairo does. */
    cairo_t *context = gtk_snapshot_append_cairo(snapshot, &area);
    trace_rounded(context, &center_line);
    cairo_set_source_rgba(context, color.red, color.green, color.blue, color.alpha);
    cairo_set_line_width(context, width);
    if (dotted)
        cairo_set_line_cap(context, CAIRO_LINE_CAP_ROUND);
    double dashes[2] = {dash[0], dash[1]};
    cairo_set_dash(context, dashes, 2, 0.0);
    cairo_stroke(context);
    cairo_destroy(context);
}

static void source(cairo_t *context, pam_desktop_color color)
{
    GdkRGBA c = pgtk_rgba(color);
    cairo_set_source_rgba(context, c.red, c.green, c.blue, c.alpha);
}

static void draw_text(cairo_t *context, const pam_desktop_draw_command *command)
{
    PangoLayout *layout = pango_cairo_create_layout(context);
    cairo_font_options_t *options = canvas_font_options();
    if (options) {
        pango_cairo_context_set_font_options(pango_layout_get_context(layout), options);
        cairo_font_options_destroy(options);
        pango_layout_context_changed(layout);
    }
    const pam_desktop_font_spec *font = &command->u.text.font;
    PangoFontDescription *description = pango_font_description_new();
    char *family;
    if (font->family.len == 0) {
        family = g_strdup("Sans");
    } else {
        bool changed;
        family = pgtk_font_stack(font->family.ptr, &changed);
    }
    pango_font_description_set_family(description, family);
    g_free(family);
    pango_font_description_set_absolute_size(description, pgtk_text_face_size(font->size));
    pango_font_description_set_weight(description, pgtk_text_weight(font->weight));
    pango_layout_set_font_description(layout, description);
    pango_font_description_free(description);
    pango_layout_set_text(layout, command->u.text.text.ptr, (int)command->u.text.text.len);
    pgtk_text_use_subpixel_positions(layout);
    int layout_width, layout_height;
    pango_layout_get_size(layout, &layout_width, &layout_height);
    double width = (double)layout_width / (double)PANGO_SCALE;
    double x = (double)command->u.text.baseline.x;
    if (command->u.text.align == PAM_DESKTOP_TEXT_ALIGN_CENTER)
        x -= width / 2.0;
    else if (command->u.text.align == PAM_DESKTOP_TEXT_ALIGN_END)
        x -= width;
    /* Skia puts horizontal glyph runs on a whole device-pixel baseline. */
    cairo_matrix_t matrix;
    cairo_get_matrix(context, &matrix);
    double baseline_y = (double)command->u.text.baseline.y;
    if (matrix.xy == 0.0 && matrix.yx == 0.0) {
        double device_x = x, device_y = baseline_y;
        cairo_user_to_device(context, &device_x, &device_y);
        device_y = round(device_y);
        if (cairo_status(context) == CAIRO_STATUS_SUCCESS) {
            cairo_device_to_user(context, &device_x, &device_y);
            baseline_y = device_y;
        }
    }
    double y = baseline_y - (double)pango_layout_get_baseline(layout) / (double)PANGO_SCALE;
    source(context, command->u.text.color);
    cairo_move_to(context, x, y);
    pango_cairo_show_layout(context, layout);
    g_object_unref(layout);
}

void pgtk_paint_drawing(cairo_t *context, const pam_desktop_draw_command *commands, size_t count, double hairline)
{
    uint32_t groups = 0;
    bool bitmap = false;
    for (size_t index = 0; index < count; index++) {
        const pam_desktop_draw_command *command = &commands[index];
        switch (command->kind) {
        case PAM_DESKTOP_DRAW_PATH: {
            cairo_new_path(context);
            for (size_t i = 0; i < command->u.path.segment_count; i++) {
                const pam_desktop_path_segment *segment = &command->u.path.segments[i];
                const pam_desktop_point *p = segment->points;
                switch (segment->kind) {
                case PAM_DESKTOP_SEGMENT_MOVE: cairo_move_to(context, p[0].x, p[0].y); break;
                case PAM_DESKTOP_SEGMENT_LINE: cairo_line_to(context, p[0].x, p[0].y); break;
                case PAM_DESKTOP_SEGMENT_CUBIC:
                    cairo_curve_to(context, p[0].x, p[0].y, p[1].x, p[1].y, p[2].x, p[2].y);
                    break;
                case PAM_DESKTOP_SEGMENT_CLOSE: cairo_close_path(context); break;
                }
            }
            if (command->u.path.has_fill) {
                const pam_desktop_paint *fill = &command->u.path.fill;
                if (fill->kind == PAM_DESKTOP_PAINT_SOLID) {
                    source(context, fill->start);
                } else {
                    cairo_pattern_t *gradient = cairo_pattern_create_linear(fill->from.x, fill->from.y, fill->to.x,
                                                                            fill->to.y);
                    GdkRGBA start = pgtk_rgba(fill->start), end = pgtk_rgba(fill->end);
                    cairo_pattern_add_color_stop_rgba(gradient, 0.0, start.red, start.green, start.blue, start.alpha);
                    cairo_pattern_add_color_stop_rgba(gradient, 1.0, end.red, end.green, end.blue, end.alpha);
                    cairo_set_source(context, gradient);
                    cairo_pattern_destroy(gradient);
                }
                cairo_fill_preserve(context);
            }
            if (command->u.path.has_stroke) {
                source(context, command->u.path.stroke);
                cairo_set_line_cap(context, CAIRO_LINE_CAP_BUTT);
                cairo_set_line_join(context, CAIRO_LINE_JOIN_ROUND);
                cairo_set_line_width(context, command->u.path.width > 0.0f ? (double)command->u.path.width : hairline);
                cairo_stroke(context);
            } else {
                cairo_new_path(context);
            }
            break;
        }
        case PAM_DESKTOP_DRAW_TEXT:
            draw_text(context, command);
            break;
        case PAM_DESKTOP_DRAW_RECT: {
            const pam_desktop_rect *rect = &command->u.rect.rect;
            double x = rect->x, y = rect->y, width = rect->width, height = rect->height;
            double radius = fmin(fmin((double)command->u.rect.radius, width / 2.0), height / 2.0);
            source(context, command->u.rect.color);
            if (radius > 0.0) {
                cairo_new_sub_path(context);
                cairo_arc(context, x + width - radius, y + radius, radius, -M_PI_2, 0.0);
                cairo_arc(context, x + width - radius, y + height - radius, radius, 0.0, M_PI_2);
                cairo_arc(context, x + radius, y + height - radius, radius, M_PI_2, M_PI);
                cairo_arc(context, x + radius, y + radius, radius, M_PI, M_PI + M_PI_2);
                cairo_close_path(context);
            } else {
                cairo_rectangle(context, x, y, width, height);
            }
            cairo_fill(context);
            break;
        }
        case PAM_DESKTOP_DRAW_CIRCLE:
            source(context, command->u.circle.color);
            cairo_new_sub_path(context);
            cairo_arc(context, command->u.circle.center.x, command->u.circle.center.y, command->u.circle.radius, 0.0,
                      2.0 * M_PI);
            cairo_fill(context);
            break;
        case PAM_DESKTOP_DRAW_LINE:
            source(context, command->u.line.color);
            cairo_set_line_cap(context, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_width(context, command->u.line.width > 0.0f ? (double)command->u.line.width : hairline);
            cairo_move_to(context, command->u.line.from.x, command->u.line.from.y);
            cairo_line_to(context, command->u.line.to.x, command->u.line.to.y);
            cairo_stroke(context);
            break;
        case PAM_DESKTOP_DRAW_STROKE: {
            const pam_desktop_point *points = command->u.stroke.points;
            size_t n = command->u.stroke.point_count;
            if (n == 0)
                break;
            source(context, command->u.stroke.color);
            cairo_set_operator(context, command->u.stroke.erase ? CAIRO_OPERATOR_CLEAR : CAIRO_OPERATOR_OVER);
            if (n == 1) {
                cairo_new_sub_path(context);
                cairo_arc(context, points[0].x, points[0].y, (double)command->u.stroke.width / 2.0, 0.0, 2.0 * M_PI);
                cairo_fill(context);
            } else {
                cairo_set_line_cap(context, CAIRO_LINE_CAP_ROUND);
                cairo_set_line_join(context, CAIRO_LINE_JOIN_ROUND);
                cairo_set_line_width(context, command->u.stroke.width);
                cairo_move_to(context, points[0].x, points[0].y);
                for (size_t i = 1; i < n; i++)
                    cairo_line_to(context, points[i].x, points[i].y);
                cairo_stroke(context);
            }
            cairo_set_operator(context, CAIRO_OPERATOR_OVER);
            break;
        }
        case PAM_DESKTOP_DRAW_PUSH_GROUP: {
            const pam_desktop_rect *clip = &command->u.push_group.clip;
            cairo_save(context);
            cairo_rectangle(context, clip->x, clip->y, clip->width, clip->height);
            cairo_clip(context);
            cairo_push_group(context);
            groups += 1;
            break;
        }
        case PAM_DESKTOP_DRAW_POP_GROUP:
            if (groups > 0) {
                groups -= 1;
                cairo_pop_group_to_source(context);
                cairo_paint(context);
                cairo_restore(context);
            }
            break;
        case PAM_DESKTOP_DRAW_BITMAP:
            if (!bitmap) {
                cairo_save(context);
                bitmap = true;
            }
            cairo_scale(context, command->u.bitmap.scale_x, command->u.bitmap.scale_y);
            cairo_rectangle(context, 0.0, 0.0, command->u.bitmap.size.width, command->u.bitmap.size.height);
            cairo_clip(context);
            break;
        }
    }
    /* An unbalanced list must not leave groups open on the shared context. */
    for (uint32_t i = 0; i < groups; i++) {
        cairo_pop_group_to_source(context);
        cairo_paint(context);
        cairo_restore(context);
    }
    if (bitmap)
        cairo_restore(context);
}

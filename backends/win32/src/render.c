/* render.rs: paints a window's view tree into its swap chain with Direct2D
 * (decorations, images, drawings, text, scroll bars, focus rings, filters
 * and frosted backdrops), presents it, and snapshots views. */
#include "w32.h"

#define DC ID2D1DeviceContext

#ifndef D2DERR_RECREATE_TARGET
#define D2DERR_RECREATE_TARGET ((HRESULT)0x8899000CL)
#endif

typedef struct painter {
    w32_app *app;
    w32_scene *scene;
    w32_graphics *graphics;
    w32_text_engine *text;
    w32_images *images;
    w32_shadow_cache *shadows;
    w32_theme theme;
    float scale;
    size_t depth;
    rect_vec rects;
    bool wants_tick;
    size_t layers;
    bool blurred;
    bool has_filled;
    node_id filled;
    HRESULT failed; /* S_OK for None */
} painter;

static void paint_content(painter *p, DC *context, node_id id, size_t level, const rect *visible);

static D2D1_MATRIX_3X2_F get_transform(DC *context)
{
    D2D1_MATRIX_3X2_F m;
    D2(ID2D1DeviceContext, context, GetTransform, &m);
    return m;
}

static void set_transform(DC *context, D2D1_MATRIX_3X2_F m) { D2(ID2D1DeviceContext, context, SetTransform, &m); }

static bool env_flag_unset(const char *name)
{
    char buffer[4];
    return GetEnvironmentVariableA(name, buffer, sizeof buffer) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND;
}

static bool partial_present_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = env_flag_unset("PAM_DESKTOP_FULL_PRESENT");
    return enabled;
}

static bool backdrop_blur_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        char value[8] = {0};
        DWORD n = GetEnvironmentVariableA("PAM_DESKTOP_BACKDROP_BLUR", value, sizeof value);
        enabled = n == 0 || !(n == 1 && value[0] == '0');
    }
    return enabled;
}

static void paint_backdrop(painter *p, DC *context, node_id id, float opacity)
{
    if (p->depth != 0 || p->layers != 0 || p->graphics->backdrop_failed || !backdrop_blur_enabled())
        return;
    ID2D1Factory1 *factory = p->graphics->factory;
    uint64_t generation = p->graphics->generation;
    w32_view *view = scene_view(p->scene, id);
    if (!view)
        return;
    size2 size = view_size(view);
    if (size_is_empty(size) || color_is_opaque(view->decoration.background))
        return;
    w32_device *device = p->graphics->device;
    if (!device)
        return;
    if (!view->cache)
        view->cache = paint_cache_new();
    HRESULT flushed = D2(ID2D1DeviceContext, context, Flush, NULL, NULL);
    if (FAILED(flushed)) {
        if (p->failed == S_OK)
            p->failed = flushed;
        p->blurred = true;
        return;
    }
    float sigma = view->decoration.backdrop_blur;
    color fill;
    bool has_fill = pam_desktop_backdrop_fill(&view->decoration, &fill);
    ID2D1Image *image = NULL;
    point origin;
    if (!paint_backdrop_image(context, device, view->cache, generation, size, sigma, has_fill ? &fill : NULL, &image,
                              &origin))
        return;
    if (has_fill) {
        p->has_filled = true;
        p->filled = id;
    }
    w32_shape outline = paint_rounded(factory, size, view->decoration.radii, insets_all(0.0f));
    clip_kind clip = paint_push_clip(context, factory, &outline);
    if (opacity < 0.999f)
        paint_push_layer(context, rect_f(rect_from_size(size)), NULL, opacity);
    D2D1_POINT_2F offset = vec2(origin.x, origin.y);
    D2D1_MATRIX_3X2_F transform = get_transform(context);
    set_transform(context, m3x2_identity());
    D2(ID2D1DeviceContext, context, DrawImage, image, &offset, NULL, D2D1_INTERPOLATION_MODE_LINEAR,
       D2D1_COMPOSITE_MODE_SOURCE_OVER);
    set_transform(context, transform);
    if (opacity < 0.999f)
        D2(ID2D1DeviceContext, context, PopLayer);
    paint_pop_clip(context, clip);
    shape_free(&outline);
    RELEASE(image);
    p->blurred = true;
}

static void paint_filtered(painter *p, DC *context, node_id id, size_t level, float opacity)
{
    w32_view *view = scene_view(p->scene, id);
    if (!view)
        return;
    float blur = view->decoration.blur;
    const float *color_matrix = view->decoration.has_color_matrix ? view->decoration.color_matrix : NULL;
    float dpi = 96.0f * p->scale;
    w32_device *device = p->graphics->device;
    if (!device)
        return;
    DC *recorder = device_offscreen(device, p->depth);
    if (!recorder)
        return;
    ID2D1CommandList *list = NULL;
    if (FAILED(D2(ID2D1DeviceContext, recorder, CreateCommandList, (void **)&list)))
        return;
    D2D1_MATRIX_3X2_F transform = get_transform(context);
    D2(ID2D1DeviceContext, recorder, SetDpi, dpi, dpi);
    D2(ID2D1DeviceContext, recorder, SetTarget, list);
    D2(ID2D1DeviceContext, recorder, BeginDraw);
    set_transform(recorder, transform);
    p->depth++;
    paint_content(p, recorder, id, level, NULL);
    p->depth--;
    HRESULT drawn = D2(ID2D1DeviceContext, recorder, EndDraw, NULL, NULL);
    D2(ID2D1DeviceContext, recorder, SetTarget, NULL);
    if (FAILED(drawn) || FAILED(D2(ID2D1CommandList, list, Close))) {
        RELEASE(list);
        return;
    }
    ID2D1Image *image = paint_filter_image(context, (ID2D1Image *)list, blur, color_matrix);
    RELEASE(list);
    if (!image)
        return;
    set_transform(context, m3x2_identity());
    if (opacity < 0.999f)
        paint_push_layer(context, PAINT_INFINITE, NULL, opacity);
    D2(ID2D1DeviceContext, context, DrawImage, image, NULL, NULL, D2D1_INTERPOLATION_MODE_LINEAR,
       D2D1_COMPOSITE_MODE_SOURCE_OVER);
    if (opacity < 0.999f)
        D2(ID2D1DeviceContext, context, PopLayer);
    set_transform(context, transform);
    RELEASE(image);
}

static void paint_view(painter *p, DC *context, node_id id, size_t level, const rect *visible)
{
    w32_view *view = scene_view(p->scene, id);
    if (!view)
        return;
    if (!view->layer.visible || view->layer.opacity <= 0.001f || level > 512)
        return;
    float opacity = minf(view->layer.opacity, 1.0f);
    bool filtered = view->decoration.blur > 0.0f || view->decoration.has_color_matrix;
    bool frosted = view->decoration.backdrop_blur > 0.0f;
    affine placed = view_to_parent(view);
    rect local;
    const rect *inner = NULL;
    if (visible) {
        affine inverse;
        if (affine_invert(&placed, &inverse)) {
            local = affine_bounds(&inverse, *visible);
            inner = &local;
        }
    }
    D2D1_MATRIX_3X2_F saved = paint_concat_transform(context, &placed);
    if (frosted && !filtered)
        paint_backdrop(p, context, id, opacity);
    if (filtered) {
        paint_filtered(p, context, id, level, opacity);
    } else if (opacity < 0.999f) {
        rect bounds = rect_outset(scene_subtree_bounds(p->scene, id, 0, true), 8.0f);
        paint_push_layer(context, rect_f(bounds), NULL, opacity);
        p->layers++;
        paint_content(p, context, id, level, inner);
        p->layers--;
        D2(ID2D1DeviceContext, context, PopLayer);
    } else {
        paint_content(p, context, id, level, inner);
    }
    set_transform(context, saved);
}

typedef struct text_shadow_draw {
    point origin;
    IDWriteTextLayout *layout;
    color text;
} text_shadow_draw;

static void draw_text_shadow(DC *recorder, w32_device *device, void *data)
{
    text_shadow_draw *draw = data;
    D2(ID2D1DeviceContext, recorder, DrawTextLayout, vec2(draw->origin.x, draw->origin.y), draw->layout,
       device_solid(device, draw->text), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

static void push_truncation_clip(DC *context, point origin, float height)
{
    D2D1_RECT_F visible = {-1.0e6f, origin.y - 1.0f, 1.0e6f, origin.y + height + 1.0f};
    D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &visible, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

static void paint_text(painter *p, DC *context, node_id id, size2 size)
{
    uint64_t generation = p->graphics->generation;
    float dpi = 96.0f * p->scale;
    w32_view *view = scene_view(p->scene, id);
    if (!view || !view->text)
        return;
    w32_text_state *state = view->text;
    insets in = state->content.insets;
    float available = maxf(view->has_text_wrap ? view->text_wrap : size.width - insets_horizontal(in), 0.0f);
    if (!state->layout || state->wrapped_to != available) {
        layout_free(state->layout);
        state->layout = text_engine_build(p->text, p->graphics->dwrite, &state->content.block, available);
        state->wrapped_to = available;
        state->colored_for = 0;
    }
    w32_layout *layout = state->layout;
    if (!layout)
        return;
    if (layout->box_count) {
        point origin = text_origin(size, in, state->content.vertical, state->content.is_inline, layout->height);
        w32_paint_env env = {p->graphics, p->shadows, p->scale, p->depth};
        w32_paint_cache cache;
        memset(&cache, 0, sizeof cache);
        D2D1_MATRIX_3X2_F transform = get_transform(context);
        if (layout->truncated)
            push_truncation_clip(context, origin, layout->height);
        for (size_t i = 0; i < layout->box_count; i++) {
            const w32_fragment *fragment = &layout->boxes[i];
            set_transform(context, m3x2_mul(m3x2_translation(origin.x + fragment->r.x, origin.y + fragment->r.y),
                                            transform));
            paint_cache_invalidate(&cache);
            paint_decoration(context, &env, &cache, sz(fragment->r.width, fragment->r.height),
                             &fragment->decoration);
        }
        set_transform(context, transform);
        if (layout->truncated)
            D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
        /* The PaintCache default is dropped here (its COM objects too). */
        for (size_t i = 0; i < cache.gradient_count; i++)
            RELEASE(cache.gradients[i]);
        free(cache.gradients);
        RELEASE(cache.border_gradient);
        RELEASE(cache.ring);
        for (int i = 0; i < 4; i++)
            RELEASE(cache.sides[i]);
        RELEASE(cache.dash);
        RELEASE(cache.drawing);
        RELEASE(cache.backdrop);
    }
    w32_device *device = p->graphics->device;
    if (!device)
        return;
    if (state->colored_for != generation) {
        layout_apply_colors(layout, &state->content.block, device, state->has_selection, state->selection_start,
                            state->selection_end, p->theme.highlight_text);
        state->colored_for = generation;
    }
    point origin = text_origin(size, in, state->content.vertical, state->content.is_inline, layout->height);
    if (layout->truncated)
        push_truncation_clip(context, origin, layout->height);
    const pam_desktop_text_block *block = &state->content.block;
    size_t pairs = block->run_count < layout->range_count ? block->run_count : layout->range_count;
    for (size_t i = 0; i < pairs; i++) {
        const pam_desktop_text_run *run = &block->runs[i];
        if (!run->has_background || color_is_transparent(run->background))
            continue;
        DWRITE_TEXT_RANGE range = layout->ranges[i];
        layout_range_rects(layout, range.startPosition, range.startPosition + range.length, &p->rects);
        for (size_t k = 0; k < p->rects.len; k++) {
            D2D1_RECT_F r = rect_f(rect_translate(p->rects.data[k], origin.x, origin.y));
            D2(ID2D1DeviceContext, context, FillRectangle, &r, device_solid(device, run->background));
        }
    }
    if (state->has_selection) {
        layout_range_rects(layout, layout_visible_index(layout, state->selection_start, true),
                           layout_visible_index(layout, state->selection_end, false), &p->rects);
        for (size_t k = 0; k < p->rects.len; k++) {
            D2D1_RECT_F r = rect_f(rect_translate(p->rects.data[k], origin.x, origin.y));
            D2(ID2D1DeviceContext, context, FillRectangle, &r, device_solid(device, p->theme.highlight));
        }
    }
    if (block->has_shadow && !color_is_transparent(block->shadow.color)) {
        text_shadow_draw draw = {origin, layout->layout, p->theme.text};
        ID2D1Image *image = paint_text_shadow_image(device, context, p->depth, dpi, block->shadow.radius,
                                                    block->shadow.color, draw_text_shadow, &draw);
        if (image) {
            D2D1_POINT_2F offset = vec2(block->shadow.offset.x, block->shadow.offset.y);
            D2(ID2D1DeviceContext, context, DrawImage, image, &offset, NULL, D2D1_INTERPOLATION_MODE_LINEAR,
               D2D1_COMPOSITE_MODE_SOURCE_OVER);
            RELEASE(image);
        }
    }
    D2(ID2D1DeviceContext, context, DrawTextLayout, vec2(origin.x, origin.y), layout->layout,
       device_solid(device, p->theme.text), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    if (layout->truncated)
        D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
}

static void paint_scrollbars(painter *p, DC *context, node_id id, size2 size)
{
    w32_view *view = scene_view(p->scene, id);
    if (!view || !view->scroll)
        return;
    const w32_scroll *scroll = view->scroll;
    float opacity = scroll->config.reserved_gutter && scroll->config.has_scrollbar_thickness ? 1.0f
                                                                                            : scroll->bar_opacity;
    if (opacity <= 0.0f)
        return;
    w32_device *device = p->graphics->device;
    if (!device)
        return;
    color base = p->theme.dark ? (color){255, 255, 255, 140} : (color){0, 0, 0, 115};
    if (scroll->config.has_scrollbar_color)
        base = scroll->config.scrollbar_color;
    color c = pam_desktop_color_with_alpha(base, opacity);
    for (int vertical = 1; vertical >= 0; vertical--) {
        rect track, thumb;
        if (!scroll_bar(scroll, size, vertical, &track, &thumb))
            continue;
        float radius = minf(thumb.width, thumb.height) / 2.0f;
        D2D1_ROUNDED_RECT rounded = {rect_f(thumb), radius, radius};
        D2(ID2D1DeviceContext, context, FillRoundedRectangle, &rounded, device_solid(device, c));
    }
}

static void paint_drawing_of(painter *p, DC *context, w32_view *view, size2 size)
{
    uint64_t generation = p->graphics->generation;
    float hairline = 1.0f / maxf(p->scale, 0.1f);
    if (paint_drawing_needs_surface(view->drawing, view->drawing_count)) {
        if (!view->cache)
            view->cache = paint_cache_new();
        w32_paint_cache *cache = view->cache;
        bool fresh = cache->drawing && size_eq(cache->drawing_size, size) && cache->drawing_scale == p->scale &&
                     cache->drawing_generation == generation;
        if (!fresh) {
            RELEASE(cache->drawing);
            UINT32 maximum = D2(ID2D1DeviceContext, context, GetMaximumBitmapSize);
            float limit = (float)(maximum < 1024 ? 1024 : maximum > 16384 ? 16384 : maximum);
            float raster = minf(minf(p->scale, limit / size.width), limit / size.height);
            float dpi = 96.0f * raster;
            uint32_t width = sat_u32(ceilf(size.width * raster)), height = sat_u32(ceilf(size.height * raster));
            w32_device *device = p->graphics->device;
            DC *surface = device ? device_offscreen(device, p->depth) : NULL;
            ID2D1Bitmap1 *bitmap = NULL;
            if (device && FAILED(device_create_target_bitmap(device, width, height, dpi, &bitmap)))
                bitmap = NULL;
            if (surface && bitmap) {
                D2(ID2D1DeviceContext, surface, SetDpi, dpi, dpi);
                D2(ID2D1DeviceContext, surface, SetTarget, bitmap);
                D2(ID2D1DeviceContext, surface, BeginDraw);
                set_transform(surface, m3x2_identity());
                D2(ID2D1DeviceContext, surface, Clear, NULL);
                paint_drawing(surface, device, p->graphics, p->text, view->drawing, view->drawing_count, hairline,
                              true);
                HRESULT drawn = D2(ID2D1DeviceContext, surface, EndDraw, NULL, NULL);
                D2(ID2D1DeviceContext, surface, SetTarget, NULL);
                if (SUCCEEDED(drawn)) {
                    cache->drawing = bitmap;
                    bitmap = NULL;
                    cache->drawing_size = size;
                    cache->drawing_scale = p->scale;
                    cache->drawing_generation = generation;
                }
            }
            RELEASE(bitmap);
        }
        if (cache->drawing) {
            D2D1_RECT_F whole = rect_f(rect_from_size(size));
            D2(ID2D1DeviceContext, context, DrawBitmap, cache->drawing, &whole, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR,
               NULL, NULL);
        }
    } else if (p->graphics->device) {
        D2D1_RECT_F whole = rect_f(rect_from_size(size));
        D2(ID2D1DeviceContext, context, PushAxisAlignedClip, &whole, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        paint_drawing(context, p->graphics->device, p->graphics, p->text, view->drawing, view->drawing_count,
                      hairline, false);
        D2(ID2D1DeviceContext, context, PopAxisAlignedClip);
    }
}

static void paint_content(painter *p, DC *context, node_id id, size_t level, const rect *visible_in)
{
    ID2D1Factory1 *factory = p->graphics->factory;
    w32_view *view = scene_view(p->scene, id);
    if (!view)
        return;
    size2 size = view_size(view);
    pam_desktop_view_class view_class = view->view_class;

    if (!decoration_is_plain(&view->decoration) || (p->has_filled && p->filled == id)) {
        pam_desktop_decoration cleared = view->decoration; /* shallow: lists are shared, not owned */
        if (p->has_filled && p->filled == id)
            cleared.background = COLOR_TRANSPARENT;
        if (!decoration_is_plain(&cleared)) {
            if (!view->cache)
                view->cache = paint_cache_new();
            w32_paint_env env = {p->graphics, p->shadows, p->scale, p->depth};
            paint_decoration(context, &env, view->cache, size, &cleared);
        }
    }

    bool has_clip = false;
    clip_kind clip = CLIP_AXIS;
    if (view->decoration.clip) {
        const float *w = view->decoration.border.widths;
        w32_shape padding_box = paint_rounded(factory, size, view->decoration.radii, (insets){w[0], w[1], w[2], w[3]});
        clip = paint_push_clip(context, factory, &padding_box);
        shape_free(&padding_box);
        has_clip = true;
    } else if (view_class == PAM_DESKTOP_VIEW_SCROLL) {
        w32_shape whole = {SHAPE_RECT, rect_from_size(size), {{0}}, NULL};
        clip = paint_push_clip(context, factory, &whole);
        has_clip = true;
    }
    bool layered = has_clip && clip == CLIP_LAYER;
    if (layered)
        p->layers++;

    if (view->has_image && p->graphics->device) {
        ID2D1Bitmap1 *bitmap = images_bitmap(p->images, view->image.key);
        if (bitmap)
            paint_image(context, p->graphics->device, factory, size, &view->decoration, &view->image, bitmap);
    }
    if (view->media && p->graphics->device)
        p->wants_tick |= media_paint_video(view->media, context, p->graphics->device, size);

    if (view->drawing_count && !size_is_empty(size))
        paint_drawing_of(p, context, view, size);

    paint_text(p, context, id, size);

    view = scene_view(p->scene, id);
    if (!view)
        return;
    point offset = view_content_offset(view);
    node_vec children = view->children;
    view->children = (node_vec){0};
    rect seen;
    bool has_visible = false, hidden = false;
    if (has_clip) {
        if (visible_in) {
            if (rect_intersect(*visible_in, rect_from_size(size), &seen))
                has_visible = true;
            else
                hidden = true;
        } else {
            seen = rect_from_size(size);
            has_visible = true;
        }
    } else if (visible_in) {
        seen = *visible_in;
        has_visible = true;
    }
    if (has_visible)
        seen = rect_translate(seen, offset.x, offset.y);
    if (children.len && !hidden) {
        bool moved = !point_eq(offset, pt(0.0f, 0.0f));
        D2D1_MATRIX_3X2_F saved = m3x2_identity();
        if (moved) {
            affine shift = affine_translation(-offset.x, -offset.y);
            saved = paint_concat_transform(context, &shift);
        }
        for (size_t i = 0; i < children.len; i++) {
            node_id child = children.data[i];
            if (has_visible) {
                w32_view *child_view = scene_view(p->scene, child);
                if (!child_view)
                    continue;
                affine placed = view_to_parent(child_view);
                if (!rect_intersects(affine_bounds(&placed, view_bounds(child_view)), seen) &&
                    !rect_intersects(affine_bounds(&placed, scene_subtree_bounds(p->scene, child, 0, false)), seen))
                    continue;
            }
            paint_view(p, context, child, level + 1, has_visible ? &seen : NULL);
        }
        if (moved)
            set_transform(context, saved);
    }
    view = scene_view(p->scene, id);
    if (view) {
        VEC_FREE(view->children);
        view->children = children;
    } else {
        VEC_FREE(children);
    }

    paint_scrollbars(p, context, id, size);
    view = scene_view(p->scene, id);
    if (view && p->graphics->device && view->media)
        media_paint_controls(view->media, context, p->graphics->device, p->graphics, p->text, size);
    if (has_clip)
        paint_pop_clip(context, clip);
    if (layered)
        p->layers--;

    if (p->scene->has_focus && p->scene->focus == id && p->scene->focus_visible &&
        view_class == PAM_DESKTOP_VIEW_BOX && (view = scene_view(p->scene, id)) && p->graphics->device) {
        w32_shape ring = paint_rounded(factory, size, view->decoration.radii, insets_all(-3.0f));
        shape_stroke(&ring, context, device_solid(p->graphics->device, p->theme.accent), 2.0f, NULL);
        shape_free(&ring);
    }
}

static painter painter_new(w32_app *app, float scale, size_t depth)
{
    painter p;
    memset(&p, 0, sizeof p);
    p.app = app;
    p.scene = &app->scene;
    p.graphics = &app->graphics;
    p.text = &app->text;
    p.images = app->images;
    p.shadows = &app->shadows;
    p.theme = app->theme;
    p.scale = scale;
    p.depth = depth;
    p.failed = S_OK;
    return p;
}

static render_outcome surface_failed(w32_app *app, window_id window)
{
    if (app->graphics.device && device_is_removed(app->graphics.device)) {
        app_device_lost(app);
        return OUTCOME_DEVICE_LOST;
    }
    w32_window *entry = scene_window(&app->scene, window);
    if (entry) {
        surface_free(entry->surface);
        entry->surface = NULL;
        entry->dirty.kind = DAMAGE_ALL;
    }
    if (app->graphics.device) {
        ID3D11DeviceContext_ClearState(app->graphics.device->d3d_context);
        ID3D11DeviceContext_Flush(app->graphics.device->d3d_context);
    }
    return OUTCOME_SKIPPED;
}

/* Paints the roots and overlays of `entry` into `context`, already bound to
 * a target and begun; returns the painter's flags. */
static HRESULT paint_window_tree(w32_app *app, DC *context, w32_window *entry, float scale, bool *wants_tick,
                                 bool *blurred)
{
    painter p = painter_new(app, scale, 0);
    rect everything = rect_from_size(entry->size);
    node_vec layers = {0};
    if (entry->has_root)
        VEC_PUSH(layers, entry->root);
    for (size_t i = 0; i < entry->overlays.len; i++)
        VEC_PUSH(layers, entry->overlays.data[i]);
    for (size_t i = 0; i < layers.len; i++)
        paint_view(&p, context, layers.data[i], 0, &everything);
    VEC_FREE(layers);
    VEC_FREE(p.rects);
    *wants_tick = p.wants_tick;
    *blurred = p.blurred;
    return p.failed;
}

render_outcome render_window(w32_app *app, window_id window)
{
    w32_window *entry = scene_window(&app->scene, window);
    if (!entry)
        return OUTCOME_SKIPPED;
    w32_damage damage = entry->dirty;
    uint32_t width = entry->pixel_width, height = entry->pixel_height;
    if (width == 0 || height == 0)
        return OUTCOME_SKIPPED;
    if (!graphics_ensure_device(&app->graphics))
        return OUTCOME_SKIPPED;
    uint64_t generation = app->graphics.generation;
    if (entry->surface && entry->surface->generation != generation) {
        surface_free(entry->surface);
        entry->surface = NULL;
    }
    if (!entry->surface && FAILED(surface_new(&app->graphics, entry->hwnd, width, height, &entry->surface)))
        entry->surface = NULL;
    if (!entry->surface)
        return surface_failed(app, window);
    float dpi = (float)entry->dpi;
    float scale = window_scale(entry);
    if (FAILED(surface_resize(entry->surface, width, height)))
        return surface_failed(app, window);
    w32_device *device = app->graphics.device;
    if (!device)
        return OUTCOME_SKIPPED;
    ID2D1Bitmap1 *target = NULL;
    if (FAILED(surface_target(entry->surface, device, dpi, &target)))
        return surface_failed(app, window);
    DC *context = device->context;
    D2(ID2D1DeviceContext, context, AddRef);
    shadow_cache_begin_frame(&app->shadows, generation);
    w32_theme theme = app->theme;

    D2(ID2D1DeviceContext, context, SetTarget, target);
    D2(ID2D1DeviceContext, context, SetDpi, dpi, dpi);
    D2(ID2D1DeviceContext, context, BeginDraw);
    set_transform(context, m3x2_identity());
    D2D1_COLOR_F background = color_f(theme.window);
    D2(ID2D1DeviceContext, context, Clear, &background);
    bool wants_tick = false, blurred = false;
    HRESULT failed = paint_window_tree(app, context, entry, scale, &wants_tick, &blurred);
    HRESULT drawn = D2(ID2D1DeviceContext, context, EndDraw, NULL, NULL);
    D2(ID2D1DeviceContext, context, SetTarget, NULL);
    RELEASE(context);
    if (failed != S_OK)
        drawn = failed;
    if (wants_tick)
        app_request_tick(app);
    if (blurred && app->graphics.device)
        device_release_backdrop(app->graphics.device);
    RELEASE(target);
    if (FAILED(drawn)) {
        if (drawn == (HRESULT)D2DERR_RECREATE_TARGET) {
            app_device_lost(app);
            return OUTCOME_DEVICE_LOST;
        }
        entry = scene_window(&app->scene, window);
        if (entry) {
            entry->dirty.kind = DAMAGE_ALL;
            if (blurred && !app->graphics.backdrop_failed)
                window_damage(entry, NULL);
        }
        app->graphics.backdrop_failed |= blurred;
        return OUTCOME_SKIPPED;
    }

    entry = scene_window(&app->scene, window);
    if (!entry || !entry->surface)
        return OUTCOME_SKIPPED;
    w32_surface *surface = entry->surface;
    RECT full = {0, 0, (LONG)width, (LONG)height};
    bool has_region = false;
    RECT clipped = {0};
    if (damage.kind == DAMAGE_REGION && surface->presented && partial_present_enabled() && !blurred) {
        RECT r = pixel_rect(damage.region, scale);
        clipped.left = r.left > 0 ? r.left : 0;
        clipped.top = r.top > 0 ? r.top : 0;
        clipped.right = r.right < full.right ? r.right : full.right;
        clipped.bottom = r.bottom < full.bottom ? r.bottom : full.bottom;
        has_region = clipped.right > clipped.left && clipped.bottom > clipped.top;
    }
    HRESULT presented;
    if (has_region) {
        DXGI_PRESENT_PARAMETERS parameters = {1, &clipped, NULL, NULL};
        presented = IDXGISwapChain1_Present1(surface->swap_chain, 1, 0, &parameters);
    } else {
        presented = IDXGISwapChain1_Present(surface->swap_chain, 1, 0);
    }
    if (presented == (HRESULT)DXGI_ERROR_DEVICE_REMOVED || presented == (HRESULT)DXGI_ERROR_DEVICE_RESET) {
        app_device_lost(app);
        return OUTCOME_DEVICE_LOST;
    }
    surface->presented = SUCCEEDED(presented);
    if (SUCCEEDED(presented))
        entry->dirty.kind = DAMAGE_CLEAN;
    return OUTCOME_PRESENTED;
}

#define SNAPSHOT_LIMIT 640.0f

/* Copies `target` into CPU memory: premultiplied BGRA, top row first. */
static bool read_back(DC *context, ID2D1Bitmap1 *target, uint32_t width, uint32_t height, float dpi,
                      uint8_t **pixels_out)
{
    D2D1_BITMAP_PROPERTIES1 properties;
    memset(&properties, 0, sizeof properties);
    properties.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    properties.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    properties.dpiX = dpi;
    properties.dpiY = dpi;
    properties.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    D2D1_SIZE_U extent = {width, height};
    ID2D1Bitmap1 *readable = NULL;
    if (FAILED(D2(ID2D1DeviceContext, context, CreateBitmap, extent, NULL, 0, &properties, (void **)&readable)))
        return false;
    if (FAILED(D2(ID2D1Bitmap1, readable, CopyFromBitmap, NULL, target, NULL))) {
        RELEASE(readable);
        return false;
    }
    D2D1_MAPPED_RECT mapped;
    if (FAILED(D2(ID2D1Bitmap1, readable, Map, D2D1_MAP_OPTIONS_READ, &mapped))) {
        RELEASE(readable);
        return false;
    }
    size_t row = (size_t)width * 4;
    uint8_t *pixels = calloc(row * height + 1, 1);
    if (mapped.bits && mapped.pitch >= row)
        for (size_t line = 0; line < height; line++)
            memcpy(pixels + line * row, mapped.bits + line * mapped.pitch, row);
    D2(ID2D1Bitmap1, readable, Unmap);
    RELEASE(readable);
    *pixels_out = pixels;
    return true;
}

bool render_snapshot_view(w32_app *app, node_id id, uint8_t **pixels, uint32_t *width_out, uint32_t *height_out)
{
    window_id window;
    if (!scene_window_of(&app->scene, id, &window))
        return false;
    w32_window *entry = scene_window(&app->scene, window);
    w32_view *view = scene_view(&app->scene, id);
    if (!entry || !view)
        return false;
    float scale = window_scale(entry);
    size2 size = view_size(view);
    float width = minf(ceilf(size.width * scale), SNAPSHOT_LIMIT);
    float height = minf(ceilf(size.height * scale), SNAPSHOT_LIMIT);
    if (width < 1.0f || height < 1.0f || !graphics_ensure_device(&app->graphics))
        return false;
    uint32_t w = sat_u32(width), h = sat_u32(height);
    float dpi = 96.0f * scale;
    uint64_t generation = app->graphics.generation;
    w32_device *device = app->graphics.device;
    if (!device)
        return false;
    ID2D1Bitmap1 *target = NULL;
    if (FAILED(device_create_target_bitmap(device, w, h, dpi, &target)))
        return false;
    DC *context = device_offscreen(device, 0);
    if (!context) {
        RELEASE(target);
        return false;
    }
    shadow_cache_begin_frame(&app->shadows, generation);
    D2(ID2D1DeviceContext, context, SetDpi, dpi, dpi);
    D2(ID2D1DeviceContext, context, SetTarget, target);
    D2(ID2D1DeviceContext, context, BeginDraw);
    set_transform(context, m3x2_identity());
    D2(ID2D1DeviceContext, context, Clear, NULL);
    painter p = painter_new(app, scale, 1);
    paint_content(&p, context, id, 0, NULL);
    VEC_FREE(p.rects);
    HRESULT drawn = D2(ID2D1DeviceContext, context, EndDraw, NULL, NULL);
    D2(ID2D1DeviceContext, context, SetTarget, NULL);
    bool ok = SUCCEEDED(drawn) && read_back(context, target, w, h, dpi, pixels);
    RELEASE(target);
    if (ok) {
        *width_out = w;
        *height_out = h;
    }
    return ok;
}

/* Not in render.rs: the in-process capture for trace replays (the Rust
 * backend gains the same function in its temporary trace module). It
 * paints like render_window into an offscreen bitmap, without presenting. */
bool render_capture_window(w32_app *app, window_id window, uint8_t **pixels, uint32_t *width_out,
                           uint32_t *height_out)
{
    w32_window *entry = scene_window(&app->scene, window);
    if (!entry || !entry->pixel_width || !entry->pixel_height || !graphics_ensure_device(&app->graphics))
        return false;
    uint32_t width = entry->pixel_width, height = entry->pixel_height;
    float dpi = (float)entry->dpi, scale = window_scale(entry);
    w32_device *device = app->graphics.device;
    ID2D1Bitmap1 *target = NULL;
    if (FAILED(device_create_target_bitmap(device, width, height, dpi, &target)))
        return false;
    DC *context = device->context;
    shadow_cache_begin_frame(&app->shadows, app->graphics.generation);
    D2(ID2D1DeviceContext, context, SetTarget, target);
    D2(ID2D1DeviceContext, context, SetDpi, dpi, dpi);
    D2(ID2D1DeviceContext, context, BeginDraw);
    set_transform(context, m3x2_identity());
    D2D1_COLOR_F background = color_f(app->theme.window);
    D2(ID2D1DeviceContext, context, Clear, &background);
    bool wants_tick = false, blurred = false;
    HRESULT failed = paint_window_tree(app, context, entry, scale, &wants_tick, &blurred);
    HRESULT drawn = D2(ID2D1DeviceContext, context, EndDraw, NULL, NULL);
    D2(ID2D1DeviceContext, context, SetTarget, NULL);
    if (blurred)
        device_release_backdrop(device);
    bool ok = failed == S_OK && SUCCEEDED(drawn) && read_back(context, target, width, height, dpi, pixels);
    RELEASE(target);
    if (ok) {
        *width_out = width;
        *height_out = height;
    }
    return ok;
}

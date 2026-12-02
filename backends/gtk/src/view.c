/* `PamView`: the widget behind every box, text and image node. It positions
   its children at the frames computed by the layout engine and paints its own
   decoration and text. Port of crates/pam-desktop-gtk/src/view.rs. */
#include "gtk_backend.h"

#include <math.h>
#include <string.h>

/* ---- child layouts ------------------------------------------------------ */

/* Engine frames of every node widget, keyed by widget address. */
static GHashTable *LAYOUTS;

bool pgtk_layout_of(GtkWidget *widget, PgtkChildLayout *out)
{
    PgtkChildLayout *layout = LAYOUTS ? g_hash_table_lookup(LAYOUTS, widget) : NULL;
    if (!layout)
        return false;
    if (out)
        *out = *layout;
    return true;
}

PgtkChildLayout *pgtk_layout_entry(GtkWidget *widget)
{
    if (!LAYOUTS)
        LAYOUTS = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    PgtkChildLayout *layout = g_hash_table_lookup(LAYOUTS, widget);
    if (!layout) {
        layout = g_new0(PgtkChildLayout, 1);
        layout->transform = (pam_desktop_affine){1, 0, 0, 1, 0, 0};
        layout->pointer_targetable = true;
        g_hash_table_insert(LAYOUTS, widget, layout);
    }
    return layout;
}

void pgtk_forget_layout(GtkWidget *widget)
{
    if (LAYOUTS)
        g_hash_table_remove(LAYOUTS, widget);
}

/* ---- rectangles ----------------------------------------------------------- */

static pam_desktop_rect rect(float x, float y, float width, float height)
{
    return (pam_desktop_rect){x, y, width, height};
}
static float right(pam_desktop_rect r) { return r.x + r.width; }
static float bottom(pam_desktop_rect r) { return r.y + r.height; }

static bool intersect(pam_desktop_rect a, pam_desktop_rect b, pam_desktop_rect *out)
{
    float x = fmaxf(a.x, b.x), y = fmaxf(a.y, b.y);
    float r = fminf(right(a), right(b)), btm = fminf(bottom(a), bottom(b));
    if (!(r > x && btm > y))
        return false;
    *out = rect(x, y, r - x, btm - y);
    return true;
}

static bool size_empty(pam_desktop_size size) { return size.width <= 0.0f || size.height <= 0.0f; }
static bool size_eq(pam_desktop_size a, pam_desktop_size b) { return a.width == b.width && a.height == b.height; }

/* ---- text ---------------------------------------------------------------- */

float pgtk_snap_text_top(float top) { return floorf(top + 0.5f); }

static void text_state_free(PgtkTextState *text)
{
    if (!text)
        return;
    pgtk_text_block_clear(&text->content.block);
    g_object_unref(text->layout);
    pam_desktop_spacer_map_free(&text->spacers);
    g_array_unref(text->boxes);
    g_free(text);
}

/* Wraps the layout to the view; where its top-left corner sits inside a
   view of `size` laid out at `geometry` (exact). */
static void text_place(PgtkTextState *text, pam_desktop_size size, const pam_desktop_text_geometry *geometry,
                       float *left_out, float *top_out)
{
    pam_desktop_insets insets = text->content.insets;
    float available = geometry ? geometry->wrap_width : fmaxf(size.width - (insets.left + insets.right), 0.0f);
    float offset_y = geometry ? geometry->offset_y : 0.0f;
    float height = geometry ? geometry->height : size.height;
    if (text->wrapped_to != available) {
        float width = pgtk_text_nowrap(&text->content.block) ? INFINITY : available;
        pgtk_text_set_width(text->layout, width);
        text->wrapped_to = available;
        g_array_unref(text->boxes);
        text->boxes = pgtk_text_box_fragments(text->layout, &text->content.block);
    }
    float free_space = height - (insets.top + insets.bottom) - pgtk_text_height(text->layout);
    float top = insets.top;
    switch (text->content.vertical) {
    case PAM_DESKTOP_VERTICAL_TOP: break;
    case PAM_DESKTOP_VERTICAL_CENTER:
        top += text->content.is_inline ? ceilf(free_space / 2.0f) : fmaxf(free_space / 2.0f, 0.0f);
        break;
    case PAM_DESKTOP_VERTICAL_BOTTOM: top += fmaxf(free_space, 0.0f); break;
    }
    float exact = offset_y + top;
    float snapped = pgtk_snap_text_top(exact);
    text->line_phase = exact - snapped;
    *left_out = insets.left + pgtk_text_alignment_shift(&text->content.block);
    *top_out = snapped + text->baseline_shift;
}

/* ---- the widget ------------------------------------------------------------ */

typedef struct {
    GtkWidget *level;
    GskRenderNode *node;
} Behind;

typedef struct {
    pam_desktop_color fill;
    float blur;
    pam_desktop_backdrop_box *boxes;
    size_t box_count;
    pam_desktop_size size;
    int scale;
} BackdropRequest;

typedef struct {
    bool has_made;
    BackdropRequest made;
    uint64_t digest;
    GdkTexture *texture;
    bool has_wanted;
    BackdropRequest wanted;
    GArray *wanted_layers; /* Behind */
    bool pending;
} CpuBackdrop;

struct _PamView {
    GtkWidget parent_instance;
    PgtkViewState state;
    PgtkRowCache *rows;
    CpuBackdrop backdrop;
};

G_DEFINE_TYPE(PamView, pam_view, GTK_TYPE_WIDGET)

static void weak_free(gpointer data)
{
    GWeakRef *ref = data;
    g_weak_ref_clear(ref);
    g_free(ref);
}

static void request_clear(BackdropRequest *request)
{
    g_free(request->boxes);
    memset(request, 0, sizeof *request);
}

static void request_copy(BackdropRequest *dst, const BackdropRequest *src)
{
    *dst = *src;
    dst->boxes = src->box_count ? g_memdup2(src->boxes, src->box_count * sizeof *src->boxes) : NULL;
}

static bool request_eq(const BackdropRequest *a, const BackdropRequest *b)
{
    if (!(a->fill.r == b->fill.r && a->fill.g == b->fill.g && a->fill.b == b->fill.b && a->fill.a == b->fill.a &&
          a->blur == b->blur && a->box_count == b->box_count && size_eq(a->size, b->size) && a->scale == b->scale))
        return false;
    for (size_t i = 0; i < a->box_count; i++)
        if (!pgtk_backdrop_box_eq(&a->boxes[i], &b->boxes[i]))
            return false;
    return true;
}

static void behind_clear(gpointer data)
{
    Behind *behind = data;
    g_object_unref(behind->level);
    gsk_render_node_unref(behind->node);
}

static GArray *layers_new(void)
{
    GArray *layers = g_array_new(FALSE, FALSE, sizeof(Behind));
    g_array_set_clear_func(layers, behind_clear);
    return layers;
}

static GArray *layers_clone(GArray *source)
{
    GArray *layers = layers_new();
    for (guint i = 0; i < source->len; i++) {
        Behind item = g_array_index(source, Behind, i);
        item.level = g_object_ref(item.level);
        item.node = gsk_render_node_ref(item.node);
        g_array_append_val(layers, item);
    }
    return layers;
}

static void backdrop_reset(CpuBackdrop *cache, bool keep_pending)
{
    bool pending = cache->pending;
    if (cache->has_made)
        request_clear(&cache->made);
    g_clear_object(&cache->texture);
    if (cache->has_wanted)
        request_clear(&cache->wanted);
    if (cache->wanted_layers)
        g_array_unref(cache->wanted_layers);
    memset(cache, 0, sizeof *cache);
    cache->pending = keep_pending && pending;
}

/* Views with `backdrop-filter` (weakly held). */
static GPtrArray *BACKDROP_VIEWS; /* GWeakRef* */
/* While a subtree holding a backdrop view is painted: each ancestor level
   and the render node of everything it painted before that subtree. */
static GArray *BEHIND;

static GPtrArray *backdrop_views(void)
{
    if (!BACKDROP_VIEWS)
        BACKDROP_VIEWS = g_ptr_array_new_with_free_func(weak_free);
    return BACKDROP_VIEWS;
}

bool pgtk_view_backdrop_inside(GtkWidget *widget)
{
    GPtrArray *views = backdrop_views();
    for (guint i = views->len; i-- > 0;) {
        GObject *view = g_weak_ref_get(views->pdata[i]);
        if (!view)
            g_ptr_array_remove_index(views, i);
        else
            g_object_unref(view);
    }
    bool inside = false;
    for (guint i = 0; i < views->len && !inside; i++) {
        GtkWidget *view = g_weak_ref_get(views->pdata[i]);
        if (view) {
            inside = gtk_widget_is_ancestor(view, widget);
            g_object_unref(view);
        }
    }
    return inside;
}

static void pam_view_dispose(GObject *object)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(object))))
        gtk_widget_unparent(child);
    G_OBJECT_CLASS(pam_view_parent_class)->dispose(object);
}

static void pam_view_finalize(GObject *object)
{
    PamView *view = PAM_VIEW(object);
    PgtkViewState *state = &view->state;
    g_clear_object(&state->texture);
    pgtk_draw_commands_free(state->drawing, state->drawing_count);
    pgtk_decoration_clear(&state->decoration);
    text_state_free(state->text);
    if (state->on_resize_destroy)
        state->on_resize_destroy(state->on_resize_data);
    if (view->rows) {
        pgtk_row_cache_clear(view->rows);
        g_free(view->rows);
    }
    backdrop_reset(&view->backdrop, false);
    G_OBJECT_CLASS(pam_view_parent_class)->finalize(object);
}

static void pam_view_unmap(GtkWidget *widget)
{
    GTK_WIDGET_CLASS(pam_view_parent_class)->unmap(widget);
    /* Hidden text keeps no paragraph texture. */
    if (PAM_VIEW(widget)->state.text)
        pgtk_raster_clear();
}

static gboolean pam_view_contains(GtkWidget *widget, double x, double y)
{
    return !PAM_VIEW(widget)->state.pointer_passthrough &&
           GTK_WIDGET_CLASS(pam_view_parent_class)->contains(widget, x, y);
}

static GtkSizeRequestMode pam_view_get_request_mode(GtkWidget *widget) { return GTK_SIZE_REQUEST_CONSTANT_SIZE; }

static void pam_view_measure(GtkWidget *widget, GtkOrientation orientation, int for_size, int *minimum, int *natural,
                             int *minimum_baseline, int *natural_baseline)
{
    PgtkViewState *state = &PAM_VIEW(widget)->state;
    int extent = 0;
    if (state->has_content_size) {
        float value = orientation == GTK_ORIENTATION_HORIZONTAL ? state->content_size.width : state->content_size.height;
        /* Snapped like Chromium's scrollHeight (rounded, not ceiled). */
        extent = pgtk_f32_to_i32(fmaxf(roundf(value), 0.0f));
    }
    *minimum = extent;
    *natural = extent;
    *minimum_baseline = -1;
    *natural_baseline = -1;
}

static void pam_view_size_allocate(GtkWidget *widget, int width, int height, int baseline)
{
    PamView *view = PAM_VIEW(widget);
    if (view->state.on_resize)
        view->state.on_resize(view->state.on_resize_data, (float)width, (float)height);
    GtkWidget *current = gtk_widget_get_first_child(widget);
    while (current) {
        /* Popovers are their own surfaces: presented, not allocated here. */
        if (GTK_IS_POPOVER(current)) {
            gtk_popover_present(GTK_POPOVER(current));
            current = gtk_widget_get_next_sibling(current);
            continue;
        }
        PgtkChildLayout layout;
        if (pgtk_layout_of(current, &layout)) {
            pam_desktop_rect frame = layout.frame;
            /* A field's control starts at the exact left edge. */
            float exact_x = view->state.has_text_geometry ? view->state.text_geometry.offset_x : 0.0f;
            graphene_point_t origin = GRAPHENE_POINT_INIT(frame.x + exact_x, frame.y);
            GskTransform *transform = gsk_transform_translate(NULL, &origin);
            if (!pgtk_affine_is_identity(layout.transform)) {
                pam_desktop_affine affine = layout.transform;
                if (pgtk_affine_is_translation(affine)) {
                    graphene_point_t shift = GRAPHENE_POINT_INIT(affine.tx, affine.ty);
                    transform = gsk_transform_translate(transform, &shift);
                } else {
                    graphene_matrix_t matrix;
                    graphene_matrix_init_from_2d(&matrix, affine.a, affine.b, affine.c, affine.d, affine.tx,
                                                 affine.ty);
                    transform = gsk_transform_matrix(transform, &matrix);
                }
            }
            /* Native children keep at least their minimum size, unless they
               clip their width to the frame. */
            int minimum_width, minimum_height;
            gtk_widget_measure(current, GTK_ORIENTATION_HORIZONTAL, -1, &minimum_width, NULL, NULL, NULL);
            int ceiled_width = pgtk_f32_to_i32(ceilf(frame.width));
            int allocated_width = layout.clip_width ? ceiled_width : MAX(ceiled_width, minimum_width);
            gtk_widget_measure(current, GTK_ORIENTATION_VERTICAL, allocated_width, &minimum_height, NULL, NULL, NULL);
            int allocated_height = MAX(pgtk_f32_to_i32(ceilf(frame.height)), minimum_height);
            gtk_widget_allocate(current, allocated_width, allocated_height, -1, transform);
        } else {
            gtk_widget_allocate(current, width, height, -1, NULL);
        }
        current = gtk_widget_get_next_sibling(current);
    }
}

/* Appends the paragraph at the snapshot origin, which is `origin` in the
   view: rasterized like Chromium when the view sits on the window with a
   plain translation, otherwise as GSK glyphs. */
static void append_text(PamView *view, GtkSnapshot *snapshot, PgtkTextState *text, float origin_x, float origin_y,
                        const GdkRGBA *color)
{
    GtkWidget *widget = GTK_WIDGET(view);
    bool has_point = false;
    float point_x = 0, point_y = 0;
    GtkRoot *root = gtk_widget_get_root(widget);
    graphene_matrix_t transform;
    if (root && gtk_widget_compute_transform(widget, GTK_WIDGET(root), &transform)) {
        double xx, yx, xy, yy, x0, y0;
        if (graphene_matrix_to_2d(&transform, &xx, &yx, &xy, &yy, &x0, &y0)) {
            double eps = 1e-6;
            if (fabs(xx - 1.0) < eps && fabs(yy - 1.0) < eps && fabs(yx) < eps && fabs(xy) < eps) {
                has_point = true;
                point_x = (float)x0 + origin_x;
                point_y = (float)y0 + origin_y;
            }
        }
    }
    double phase = (double)text->line_phase;
    bool drawn = has_point && pgtk_raster_append(widget, snapshot, text->layout, color, (double)point_x,
                                                 (double)point_y, phase, gtk_widget_get_scale_factor(widget));
    if (!drawn) {
        /* GSK rounds each glyph baseline to the pixel grid: offsetting by the
           first line's phase (plus a 1/256 bias) snaps lines like Blink. */
        float shift = text->line_phase + 1.0f / 256.0f;
        gtk_snapshot_save(snapshot);
        graphene_point_t offset = GRAPHENE_POINT_INIT(0.0f, shift);
        gtk_snapshot_translate(snapshot, &offset);
        gtk_snapshot_append_layout(snapshot, text->layout, color);
        gtk_snapshot_restore(snapshot);
    }
}

/* ---- CPU backdrop ------------------------------------------------------------- */

static void schedule_cpu_backdrop(PamView *view);

/* Chromium's backdrop exactly: the last composite matching `request`, if
   any (a new reference); schedules a job refreshing it. */
static GdkTexture *cpu_backdrop(PamView *view, const BackdropRequest *request, GArray *layers)
{
    CpuBackdrop *cache = &view->backdrop;
    if (cache->has_wanted) {
        request_clear(&cache->wanted);
        g_array_unref(cache->wanted_layers);
    }
    request_copy(&cache->wanted, request);
    cache->wanted_layers = layers_clone(layers);
    cache->has_wanted = true;
    if (!cache->pending) {
        cache->pending = true;
        schedule_cpu_backdrop(view);
    }
    if (cache->has_made && request_eq(&cache->made, request) && cache->texture)
        return g_object_ref(cache->texture);
    return NULL;
}

static uint64_t digest_pixels(const uint8_t *pixels, size_t len)
{
    /* Any stable 64-bit digest: it is only compared with itself. */
    uint64_t hash = 0xcbf29ce484222325ull ^ len;
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t word;
        memcpy(&word, pixels + i, 8);
        hash = (hash ^ word) * 0x100000001b3ull;
        hash ^= hash >> 29;
    }
    for (; i < len; i++)
        hash = (hash ^ pixels[i]) * 0x100000001b3ull;
    return hash;
}

static void refresh_cpu_backdrop(PamView *view);

static void backdrop_done(PamView *view) { view->backdrop.pending = false; }

static void refresh_cpu_backdrop(PamView *view)
{
    CpuBackdrop *cache = &view->backdrop;
    if (!cache->has_wanted)
        return backdrop_done(view);
    BackdropRequest request = cache->wanted;
    GArray *layers = cache->wanted_layers;
    cache->has_wanted = false;
    cache->wanted_layers = NULL;
    memset(&cache->wanted, 0, sizeof cache->wanted);
    int scale = MAX(request.scale, 1);
    size_t width = (size_t)pgtk_f32_to_u32(ceilf(request.size.width * (float)scale));
    size_t height = (size_t)pgtk_f32_to_u32(ceilf(request.size.height * (float)scale));
    GtkNative *native = gtk_widget_get_native(GTK_WIDGET(view));
    GskRenderer *renderer = native ? gtk_native_get_renderer(native) : NULL;
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gtk_snapshot_scale(snapshot, (float)scale, (float)scale);
    for (guint i = 0; i < layers->len; i++) {
        Behind *layer = &g_array_index(layers, Behind, i);
        graphene_point_t zero = GRAPHENE_POINT_INIT(0, 0), origin;
        if (!gtk_widget_compute_point(layer->level, GTK_WIDGET(view), &zero, &origin))
            continue;
        gtk_snapshot_save(snapshot);
        gtk_snapshot_translate(snapshot, &origin);
        gtk_snapshot_append_node(snapshot, layer->node);
        gtk_snapshot_restore(snapshot);
    }
    g_array_unref(layers);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    if (!renderer || !node || width == 0 || height == 0) {
        if (node)
            gsk_render_node_unref(node);
        request_clear(&request);
        return backdrop_done(view);
    }
    graphene_rect_t viewport;
    graphene_rect_init(&viewport, 0.0f, 0.0f, (float)width, (float)height);
    GdkTexture *rendered = gsk_renderer_render_texture(renderer, node, &viewport);
    gsk_render_node_unref(node);
    uint8_t *pixels = g_malloc0(width * height * 4);
    /* GDK's default layout: B, G, R, A, premultiplied (opaque here). */
    gdk_texture_download(rendered, pixels, width * 4);
    g_object_unref(rendered);
    uint64_t digest = digest_pixels(pixels, width * height * 4);
    if (cache->has_made && request_eq(&cache->made, &request) && cache->digest == digest) {
        g_free(pixels);
        request_clear(&request);
        return backdrop_done(view);
    }
#define BGR(c) ((pam_desktop_color){(c).b, (c).g, (c).r, (c).a})
    pam_desktop_color fill = BGR(request.fill);
    pam_desktop_backdrop_box *boxes = request.box_count ? g_memdup2(request.boxes, request.box_count * sizeof *boxes) : NULL;
    for (size_t i = 0; i < request.box_count; i++) {
        if (boxes[i].has_shadow)
            boxes[i].shadow.color = BGR(boxes[i].shadow.color);
        if (boxes[i].has_fill)
            boxes[i].fill = BGR(boxes[i].fill);
    }
#undef BGR
    float sigma = request.blur * (float)scale;
    pam_desktop_backdrop_composite(pixels, width, height, width * 4, sigma, &fill, boxes, request.box_count,
                                   (float)scale);
    g_free(boxes);
    GBytes *bytes = g_bytes_new_take(pixels, width * height * 4);
    GdkTexture *texture = gdk_memory_texture_new((int)width, (int)height, GDK_MEMORY_B8G8R8A8_PREMULTIPLIED, bytes,
                                                 width * 4);
    g_bytes_unref(bytes);
    if (cache->has_made)
        request_clear(&cache->made);
    cache->made = request;
    cache->has_made = true;
    cache->digest = digest;
    if (cache->texture)
        g_object_unref(cache->texture);
    cache->texture = texture;
    cache->pending = false;
    bool again = cache->has_wanted;
    gtk_widget_queue_draw(GTK_WIDGET(view));
    if (again && !cache->pending) {
        cache->pending = true;
        schedule_cpu_backdrop(view);
    }
}

static void backdrop_timeout(gpointer data)
{
    GWeakRef *ref = data;
    PamView *view = g_weak_ref_get(ref);
    weak_free(ref);
    if (view) {
        refresh_cpu_backdrop(view);
        g_object_unref(view);
    }
}

/* Runs the job once the view stops changing for a moment. */
static void schedule_cpu_backdrop(PamView *view)
{
    GWeakRef *ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(ref, view);
    pgtk_timeout_once(80, backdrop_timeout, ref);
}

void pgtk_skia_over_matrix(pam_desktop_color fill, graphene_matrix_t *matrix, graphene_vec4_t *offset)
{
    uint32_t alpha = fill.a;
    float scale = (float)(256 - alpha) / 256.0f;
#define OFFSET(channel) (((float)(((uint32_t)(channel) * alpha + 127) / 255) - 0.5f + 1.0f / 512.0f) / 255.0f)
    float values[16] = {0};
    values[0] = scale;
    values[5] = scale;
    values[10] = scale;
    graphene_matrix_init_from_float(matrix, values);
    graphene_vec4_init(offset, OFFSET(fill.r), OFFSET(fill.g), OFFSET(fill.b), 1.0f);
#undef OFFSET
}

static void append_layers(PamView *view, GtkSnapshot *snapshot, GArray *layers)
{
    for (guint i = 0; i < layers->len; i++) {
        Behind *layer = &g_array_index(layers, Behind, i);
        graphene_point_t zero = GRAPHENE_POINT_INIT(0, 0), origin;
        if (!gtk_widget_compute_point(layer->level, GTK_WIDGET(view), &zero, &origin))
            continue;
        gtk_snapshot_save(snapshot);
        gtk_snapshot_translate(snapshot, &origin);
        gtk_snapshot_append_node(snapshot, layer->node);
        gtk_snapshot_restore(snapshot);
    }
}

/* Paints what the ancestors drew behind this view, blurred and clipped to
   the view, like CSS `backdrop-filter: blur()`. */
static void paint_backdrop(PamView *view, GtkSnapshot *snapshot, pam_desktop_size size, bool has_fill,
                           pam_desktop_color fill)
{
    const pam_desktop_decoration *decoration = &view->state.decoration;
    if (!BEHIND || BEHIND->len == 0 || size_empty(size)) {
        if (has_fill) {
            pam_desktop_decoration plain;
            memset(&plain, 0, sizeof plain);
            plain.background = fill;
            plain.radii = decoration->radii;
            pgtk_paint_background(snapshot, size, &plain);
        }
        return;
    }
    GArray *layers = layers_clone(BEHIND);
    GskRoundedRect outline = pgtk_rounded(size, decoration->radii, (pam_desktop_insets){0, 0, 0, 0});
    /* The exact CPU composite only under a dialog (the topmost one). */
    if (decoration->backdrop_box_count == 0 && view->backdrop.texture)
        backdrop_reset(&view->backdrop, true);
    if (has_fill && decoration->backdrop_box_count > 0) {
        BackdropRequest request = {fill, decoration->backdrop_blur, (pam_desktop_backdrop_box *)decoration->backdrop_boxes,
                                   decoration->backdrop_box_count, size, gtk_widget_get_scale_factor(GTK_WIDGET(view))};
        GdkTexture *texture = cpu_backdrop(view, &request, layers);
        if (texture) {
            gtk_snapshot_push_rounded_clip(snapshot, &outline);
            graphene_rect_t bounds = pgtk_bounds(size);
            gtk_snapshot_append_texture(snapshot, texture, &bounds);
            gtk_snapshot_pop(snapshot);
            g_object_unref(texture);
            g_array_unref(layers);
            return;
        }
    }
    gtk_snapshot_push_rounded_clip(snapshot, &outline);
    if (has_fill) {
        graphene_matrix_t matrix;
        graphene_vec4_t offset;
        pgtk_skia_over_matrix(fill, &matrix, &offset);
        gtk_snapshot_push_color_matrix(snapshot, &matrix, &offset);
        /* GSK's blur fades out at its edges: the sharp backdrop under it
           keeps the composited input opaque there. */
        append_layers(view, snapshot, layers);
    }
    /* CSS blur(r) is a Gaussian with standard deviation r; GSK's radius is 2σ. */
    gtk_snapshot_push_blur(snapshot, (double)decoration->backdrop_blur * 2.0);
    append_layers(view, snapshot, layers);
    gtk_snapshot_pop(snapshot);
    if (has_fill) {
        gtk_snapshot_pop(snapshot);
        /* Until the CPU composite is ready: the boxes' shadows and fills. */
        for (size_t i = 0; i < decoration->backdrop_box_count; i++) {
            const pam_desktop_backdrop_box *painted = &decoration->backdrop_boxes[i];
            pam_desktop_decoration box;
            memset(&box, 0, sizeof box);
            box.background = painted->has_fill ? painted->fill : (pam_desktop_color){0, 0, 0, 0};
            box.shadows = painted->has_shadow ? &painted->shadow : NULL;
            box.shadow_count = painted->has_shadow ? 1 : 0;
            box.radii = painted->radii;
            if (painted->has_clip) {
                graphene_rect_t clip;
                graphene_rect_init(&clip, painted->clip.x, painted->clip.y, painted->clip.width, painted->clip.height);
                gtk_snapshot_push_clip(snapshot, &clip);
            }
            gtk_snapshot_save(snapshot);
            graphene_point_t at = GRAPHENE_POINT_INIT(painted->rect.x, painted->rect.y);
            gtk_snapshot_translate(snapshot, &at);
            pgtk_paint_background(snapshot, (pam_desktop_size){painted->rect.width, painted->rect.height}, &box);
            gtk_snapshot_restore(snapshot);
            if (painted->has_clip)
                gtk_snapshot_pop(snapshot);
        }
    }
    gtk_snapshot_pop(snapshot);
    g_array_unref(layers);
}

/* ---- images ------------------------------------------------------------------ */

static void draw_image(GtkSnapshot *snapshot, const pam_desktop_image_content *content, GdkTexture *texture,
                       const graphene_rect_t *bounds, const graphene_rect_t *area_rect)
{
    if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) {
        gtk_snapshot_push_repeat(snapshot, area_rect, bounds);
        pgtk_append_scaled_texture(snapshot, texture, GSK_SCALING_FILTER_LINEAR, bounds);
        gtk_snapshot_pop(snapshot);
    } else {
        pgtk_append_scaled_texture(snapshot, texture, GSK_SCALING_FILTER_TRILINEAR, bounds);
    }
}

static void paint_image(GtkSnapshot *snapshot, pam_desktop_size size, const pam_desktop_decoration *decoration,
                        const pam_desktop_image_content *content, GdkTexture *texture)
{
    pam_desktop_insets insets = content->insets;
    pam_desktop_rect area = rect(insets.left, insets.top, fmaxf(size.width - (insets.left + insets.right), 0.0f),
                                 fmaxf(size.height - (insets.top + insets.bottom), 0.0f));
    pam_desktop_size natural = {(float)gdk_texture_get_width(texture), (float)gdk_texture_get_height(texture)};
    if (area.width <= 0.0f || area.height <= 0.0f || size_empty(natural) || content->opacity <= 0.0f)
        return;
    float scale = 1.0f;
    if (content->fit == PAM_DESKTOP_IMAGE_FIT_COVER)
        scale = fmaxf(area.width / natural.width, area.height / natural.height);
    else if (content->fit == PAM_DESKTOP_IMAGE_FIT_CONTAIN)
        scale = fminf(area.width / natural.width, area.height / natural.height);
    pam_desktop_rect target;
    if (content->fit == PAM_DESKTOP_IMAGE_FIT_FILL) {
        target = area;
    } else if (content->fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) {
        target = rect(area.x, area.y, natural.width, natural.height);
    } else {
        float width = natural.width * scale, height = natural.height * scale;
        target = rect(area.x + (area.width - width) / 2.0f, area.y + (area.height - height) / 2.0f, width, height);
    }
    graphene_rect_t bounds, area_rect;
    graphene_rect_init(&bounds, target.x, target.y, target.width, target.height);
    graphene_rect_init(&area_rect, area.x, area.y, area.width, area.height);
    /* Images never paint outside their (rounded) box. */
    GskRoundedRect clip = pgtk_rounded(size, decoration->radii, insets);
    gtk_snapshot_push_rounded_clip(snapshot, &clip);
    if (content->opacity < 1.0f)
        gtk_snapshot_push_opacity(snapshot, (double)content->opacity);
    if (content->has_tint && pgtk_push_alpha_mask(snapshot)) {
        draw_image(snapshot, content, texture, &bounds, &area_rect);
        gtk_snapshot_pop(snapshot);
        GdkRGBA tint = pgtk_rgba(content->tint);
        gtk_snapshot_append_color(snapshot, &tint, &area_rect);
        gtk_snapshot_pop(snapshot);
    } else if (content->has_tint) {
        /* Without masks (GTK before 4.10): the tint with the image's alpha. */
        GdkRGBA tint = pgtk_rgba(content->tint);
        float values[16] = {0};
        values[15] = tint.alpha;
        graphene_matrix_t matrix;
        graphene_matrix_init_from_float(&matrix, values);
        graphene_vec4_t offset;
        graphene_vec4_init(&offset, tint.red, tint.green, tint.blue, 0.0f);
        gtk_snapshot_push_color_matrix(snapshot, &matrix, &offset);
        draw_image(snapshot, content, texture, &bounds, &area_rect);
        gtk_snapshot_pop(snapshot);
    } else {
        draw_image(snapshot, content, texture, &bounds, &area_rect);
    }
    if (content->has_overlay) {
        GdkRGBA overlay = pgtk_rgba(content->overlay);
        gtk_snapshot_append_color(snapshot, &overlay, &area_rect);
    }
    if (content->opacity < 1.0f)
        gtk_snapshot_pop(snapshot);
    gtk_snapshot_pop(snapshot);
}

/* ---- flattened translucent fills ----------------------------------------- */

/* At most this many clip rectangles for a partly flattened fill. */
#define MAX_FLAT_PIECES 8

GArray *pgtk_subtract(pam_desktop_rect area, const pam_desktop_rect *holes, size_t count)
{
    GArray *pieces = g_array_new(FALSE, FALSE, sizeof(pam_desktop_rect));
    g_array_append_val(pieces, area);
    for (size_t h = 0; h < count; h++) {
        float x = floorf(holes[h].x), y = floorf(holes[h].y);
        pam_desktop_rect hole = rect(x, y, ceilf(right(holes[h])) - x, ceilf(bottom(holes[h])) - y);
        GArray *next = g_array_sized_new(FALSE, FALSE, sizeof(pam_desktop_rect), pieces->len + 3);
        for (guint i = 0; i < pieces->len; i++) {
            pam_desktop_rect piece = g_array_index(pieces, pam_desktop_rect, i), cut;
            if (!intersect(piece, hole, &cut)) {
                g_array_append_val(next, piece);
                continue;
            }
            /* Bands above and below the hole, then its left and right sides. */
            pam_desktop_rect bands[4] = {
                rect(piece.x, piece.y, piece.width, cut.y - piece.y),
                rect(piece.x, bottom(cut), piece.width, bottom(piece) - bottom(cut)),
                rect(piece.x, cut.y, cut.x - piece.x, cut.height),
                rect(right(cut), cut.y, right(piece) - right(cut), cut.height),
            };
            for (int b = 0; b < 4; b++)
                if (bands[b].width > 0.0f && bands[b].height > 0.0f)
                    g_array_append_val(next, bands[b]);
        }
        g_array_unref(pieces);
        pieces = next;
        if (pieces->len > MAX_FLAT_PIECES * 2)
            break;
    }
    return pieces;
}

static pam_desktop_size view_size(PamView *view)
{
    if (size_empty(view->state.size))
        return (pam_desktop_size){(float)gtk_widget_get_width(GTK_WIDGET(view)),
                                  (float)gtk_widget_get_height(GTK_WIDGET(view))};
    return view->state.size;
}

/* The opaque colour under `area` (widget-local); see view.rs opaque_under. */
static bool opaque_under(GtkWidget *widget, pam_desktop_rect area, const pam_desktop_rect *target_in, GArray *blocked,
                         uint32_t depth, pam_desktop_color *out)
{
    if (depth > 32)
        return false;
    GtkWidget *wrapper = gtk_widget_get_parent(widget);
    if (wrapper && (GTK_IS_VIEWPORT(wrapper) || GTK_IS_SCROLLED_WINDOW(wrapper))) {
        GtkWidget *scrolled = wrapper;
        if (GTK_IS_VIEWPORT(wrapper)) {
            scrolled = gtk_widget_get_parent(wrapper);
            if (!scrolled || !GTK_IS_SCROLLED_WINDOW(scrolled))
                return false;
        }
        pam_desktop_rect full =
            rect(0.0f, 0.0f, (float)gtk_widget_get_width(scrolled), (float)gtk_widget_get_height(scrolled));
        return opaque_under(scrolled, full, NULL, blocked, depth + 1, out);
    }
    PgtkChildLayout layout;
    if (!pgtk_layout_of(widget, &layout) || !pgtk_affine_is_identity(layout.transform))
        return false;
    area = rect(area.x + layout.frame.x, area.y + layout.frame.y, area.width, area.height);
    bool has_target = target_in != NULL;
    pam_desktop_rect target = {0};
    if (has_target)
        target = rect(target_in->x + layout.frame.x, target_in->y + layout.frame.y, target_in->width,
                      target_in->height);
    GtkWidget *parent_widget = gtk_widget_get_parent(widget);
    if (!parent_widget || !PAM_IS_VIEW(parent_widget))
        return false;
    PamView *parent = PAM_VIEW(parent_widget);
    for (GtkWidget *current = gtk_widget_get_first_child(parent_widget); current;
         current = gtk_widget_get_next_sibling(current)) {
        if (current == widget)
            break;
        if (!gtk_widget_get_visible(current))
            continue;
        PgtkChildLayout other;
        if (!pgtk_layout_of(current, &other))
            return false;
        pam_desktop_rect painted = other.frame;
        if (PAM_IS_VIEW(current)) {
            const pam_desktop_decoration *decoration = &PAM_VIEW(current)->state.decoration;
            for (size_t i = 0; i < decoration->shadow_count; i++) {
                if (decoration->shadows[i].inset)
                    continue;
                pam_desktop_rect reach = pam_desktop_shadow_bounds(&decoration->shadows[i], other.frame);
                float x = fminf(painted.x, reach.x), y = fminf(painted.y, reach.y);
                painted = rect(x, y, fmaxf(right(painted), right(reach)) - x, fmaxf(bottom(painted), bottom(reach)) - y);
            }
        }
        bool overlaps = painted.x < right(area) && area.x < right(painted) && painted.y < bottom(area) &&
                        area.y < bottom(painted);
        if (!overlaps)
            continue;
        if (!has_target)
            return false;
        pam_desktop_rect cut;
        if (intersect(painted, target, &cut)) {
            if (blocked->len >= MAX_FLAT_PIECES)
                return false;
            pam_desktop_rect local = rect(cut.x - target.x, cut.y - target.y, cut.width, cut.height);
            g_array_append_val(blocked, local);
        }
    }
    PgtkViewState *state = &parent->state;
    pam_desktop_size size = view_size(parent);
    bool plain_content = !state->has_image && state->drawing_count == 0 && !state->text;
    const pam_desktop_decoration *decoration = &state->decoration;
    bool inset_shadow = false;
    for (size_t i = 0; i < decoration->shadow_count; i++)
        inset_shadow |= decoration->shadows[i].inset;
    if (!plain_content || decoration->gradient_count > 0 || decoration->backdrop_blur > 0.0f ||
        decoration->blur > 0.0f || inset_shadow)
        return false;
    /* Inside the border and clear of the rounded corners. */
    float left = decoration->border.widths[0], top = decoration->border.widths[1];
    float right_width = decoration->border.widths[2], bottom_width = decoration->border.widths[3];
    float radius = fmaxf(fmaxf(fmaxf(decoration->radii.top_left, decoration->radii.top_right),
                               decoration->radii.bottom_left),
                         decoration->radii.bottom_right);
    bool inside = area.x >= left && area.y >= top && right(area) <= size.width - right_width &&
                  bottom(area) <= size.height - bottom_width;
    bool clear_of_corners =
        radius <= 0.0f || ((area.x >= radius || area.y >= radius) && (right(area) <= size.width - radius || area.y >= radius) &&
                           (area.x >= radius || bottom(area) <= size.height - radius) &&
                           (right(area) <= size.width - radius || bottom(area) <= size.height - radius));
    if (!inside || !clear_of_corners)
        return false;
    pam_desktop_color background = decoration->background;
    const pam_desktop_rect *next_target = has_target ? &target : NULL;
    if (background.a == 255) {
        *out = background;
        return true;
    }
    if (gtk_widget_get_opacity(parent_widget) < 1.0)
        return false;
    if (background.a == 0)
        return opaque_under(parent_widget, area, next_target, blocked, depth + 1, out);
    pam_desktop_color under;
    if (!opaque_under(parent_widget, rect(0.0f, 0.0f, size.width, size.height), next_target, blocked, depth + 1,
                      &under))
        return false;
    *out = pam_desktop_backdrop_skia_over(background, under);
    return true;
}

/* The opaque fill to paint instead of a translucent background; `pieces`
   (box-local rectangles, empty: the whole box) is set on success. */
static bool flattened_background(GtkWidget *widget, const pam_desktop_decoration *decoration, pam_desktop_size size,
                                 pam_desktop_color *background_out, GArray **pieces_out)
{
    pam_desktop_color background = decoration->background;
    if (background.a == 0 || background.a == 255 || decoration->gradient_count > 0 ||
        decoration->backdrop_blur > 0.0f || decoration->blur > 0.0f || gtk_widget_get_opacity(widget) < 1.0)
        return false;
    pam_desktop_rect target = rect(0.0f, 0.0f, size.width, size.height);
    GArray *blocked = g_array_new(FALSE, FALSE, sizeof(pam_desktop_rect));
    pam_desktop_color under;
    if (!opaque_under(widget, target, &target, blocked, 0, &under)) {
        g_array_unref(blocked);
        return false;
    }
    GArray *pieces;
    if (blocked->len == 0) {
        pieces = g_array_new(FALSE, FALSE, sizeof(pam_desktop_rect));
    } else {
        pieces = pgtk_subtract(target, (const pam_desktop_rect *)blocked->data, blocked->len);
        if (pieces->len == 0 || pieces->len > MAX_FLAT_PIECES) {
            g_array_unref(pieces);
            g_array_unref(blocked);
            return false;
        }
    }
    g_array_unref(blocked);
    *background_out = pam_desktop_backdrop_skia_over(background, under);
    *pieces_out = pieces;
    return true;
}

static bool decoration_is_plain(const pam_desktop_decoration *d)
{
    return d->background.a == 0 && d->gradient_count == 0 && !pgtk_border_is_visible(&d->border) &&
           d->shadow_count == 0 && !d->clip && d->blur <= 0.0f && !d->has_color_matrix && d->backdrop_blur <= 0.0f;
}

static void pam_view_snapshot(GtkWidget *widget, GtkSnapshot *snapshot)
{
    PamView *view = PAM_VIEW(widget);
    pgtk_note_renderer(widget);
    PgtkViewState *state = &view->state;
    pam_desktop_size size = view_size(view);
    float blur = state->blur;
    if (blur > 0.0f)
        gtk_snapshot_push_blur(snapshot, (double)blur * 2.0);
    float backdrop_blur = state->decoration.backdrop_blur;
    pam_desktop_color precomposited;
    bool has_precomposited = pam_desktop_backdrop_fill(&state->decoration, &precomposited);
    if (backdrop_blur > 0.0f)
        paint_backdrop(view, snapshot, size, has_precomposited, precomposited);
    pam_desktop_decoration cleared = state->decoration; /* shallow: borrows the arrays */
    const pam_desktop_decoration *decoration = &state->decoration;
    if (has_precomposited || state->decoration.fill_composited) {
        cleared.background = (pam_desktop_color){0, 0, 0, 0};
        decoration = &cleared;
    }
    if (!decoration_is_plain(decoration)) {
        pam_desktop_color background;
        GArray *pieces = NULL;
        if (flattened_background(widget, decoration, size, &background, &pieces)) {
            if (pieces->len == 0) {
                pam_desktop_decoration flat = state->decoration;
                flat.background = background;
                pgtk_paint_background(snapshot, size, &flat);
            } else {
                /* Earlier siblings paint under part of the box. */
                pgtk_paint_background(snapshot, size, &state->decoration);
                pam_desktop_decoration flat;
                memset(&flat, 0, sizeof flat);
                flat.background = background;
                flat.radii = state->decoration.radii;
                for (guint i = 0; i < pieces->len; i++) {
                    pam_desktop_rect piece = g_array_index(pieces, pam_desktop_rect, i);
                    graphene_rect_t clip;
                    graphene_rect_init(&clip, piece.x, piece.y, piece.width, piece.height);
                    gtk_snapshot_push_clip(snapshot, &clip);
                    pgtk_paint_background(snapshot, size, &flat);
                    gtk_snapshot_pop(snapshot);
                }
            }
            g_array_unref(pieces);
        } else {
            pgtk_paint_background(snapshot, size, decoration);
        }
        pgtk_paint_border(snapshot, size, decoration);
    }
    bool clip = state->decoration.clip;
    if (clip) {
        const float *widths = state->decoration.border.widths;
        GskRoundedRect padding_box =
            pgtk_rounded(size, state->decoration.radii, (pam_desktop_insets){widths[0], widths[1], widths[2], widths[3]});
        gtk_snapshot_push_rounded_clip(snapshot, &padding_box);
    }
    if (state->has_image && state->texture)
        paint_image(snapshot, size, &state->decoration, &state->image, state->texture);
    if (state->drawing_count > 0 && !size_empty(size)) {
        graphene_rect_t bounds;
        graphene_rect_init(&bounds, 0.0f, 0.0f, size.width, size.height);
        cairo_t *context = gtk_snapshot_append_cairo(snapshot, &bounds);
        pgtk_paint_drawing(context, state->drawing, state->drawing_count,
                           1.0 / (double)MAX(gtk_widget_get_scale_factor(widget), 1));
        cairo_destroy(context);
    }
    const pam_desktop_text_geometry *geometry = state->has_text_geometry ? &state->text_geometry : NULL;
    float offset_x = geometry ? geometry->offset_x : 0.0f;
    if (state->text) {
        PgtkTextState *text = state->text;
        float left, top;
        text_place(text, size, geometry, &left, &top);
        left += offset_x;
        GdkRGBA color = pgtk_widget_color(widget);
        gtk_snapshot_save(snapshot);
        graphene_point_t at = GRAPHENE_POINT_INIT(left, top);
        gtk_snapshot_translate(snapshot, &at);
        for (guint i = 0; i < text->boxes->len; i++) {
            PgtkFragment *fragment = &g_array_index(text->boxes, PgtkFragment, i);
            gtk_snapshot_save(snapshot);
            graphene_point_t corner = GRAPHENE_POINT_INIT(fragment->rect.x, fragment->rect.y);
            gtk_snapshot_translate(snapshot, &corner);
            pam_desktop_size box = {fragment->rect.width, fragment->rect.height};
            pgtk_paint_background(snapshot, box, &fragment->decoration);
            pgtk_paint_border(snapshot, box, &fragment->decoration);
            gtk_snapshot_restore(snapshot);
        }
        if (text->content.block.has_shadow) {
            pam_desktop_text_shadow shadow = text->content.block.shadow;
            GskShadow gsk_shadow = {pgtk_rgba(shadow.color), shadow.offset.x, shadow.offset.y, shadow.radius};
            gtk_snapshot_push_shadow(snapshot, &gsk_shadow, 1);
            append_text(view, snapshot, text, left, top, &color);
            gtk_snapshot_pop(snapshot);
        } else {
            append_text(view, snapshot, text, left, top, &color);
        }
        gtk_snapshot_restore(snapshot);
    }
    bool keeps_behind = pgtk_view_backdrop_inside(widget);
    bool cached = !keeps_behind && view->rows && pgtk_row_cache_snapshot_children(view->rows, widget, snapshot);
    GPtrArray *behind = g_ptr_array_new_with_free_func((GDestroyNotify)gsk_render_node_unref);
    for (GtkWidget *current = cached ? NULL : gtk_widget_get_first_child(widget); current;
         current = gtk_widget_get_next_sibling(current)) {
        if (keeps_behind && pgtk_view_backdrop_inside(current)) {
            /* Everything painted before this subtree is what its backdrop
               view frosts. */
            if (!BEHIND)
                BEHIND = layers_new();
            Behind level = {g_object_ref(widget),
                            gsk_container_node_new((GskRenderNode **)behind->pdata, behind->len)};
            g_array_append_val(BEHIND, level);
            GtkSnapshot *recorder = gtk_snapshot_new();
            gtk_widget_snapshot_child(widget, current, recorder);
            g_array_set_size(BEHIND, BEHIND->len - 1);
            GskRenderNode *node = gtk_snapshot_free_to_node(recorder);
            if (node) {
                gtk_snapshot_append_node(snapshot, node);
                g_ptr_array_add(behind, node);
            }
        } else if (keeps_behind) {
            GtkSnapshot *recorder = gtk_snapshot_new();
            gtk_widget_snapshot_child(widget, current, recorder);
            GskRenderNode *node = gtk_snapshot_free_to_node(recorder);
            if (node) {
                gtk_snapshot_append_node(snapshot, node);
                g_ptr_array_add(behind, node);
            }
        } else {
            gtk_widget_snapshot_child(widget, current, snapshot);
        }
    }
    g_ptr_array_unref(behind);
    if (clip)
        gtk_snapshot_pop(snapshot);
    if (blur > 0.0f)
        gtk_snapshot_pop(snapshot);
}

static void pam_view_class_init(PamViewClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);
    object_class->dispose = pam_view_dispose;
    object_class->finalize = pam_view_finalize;
    widget_class->unmap = pam_view_unmap;
    widget_class->contains = pam_view_contains;
    widget_class->get_request_mode = pam_view_get_request_mode;
    widget_class->measure = pam_view_measure;
    widget_class->size_allocate = pam_view_size_allocate;
    widget_class->snapshot = pam_view_snapshot;
}

static void pam_view_init(PamView *view) { (void)view; }

/* ---- the view API ---------------------------------------------------------- */

PamView *pam_view_new(void) { return g_object_new(PAM_TYPE_VIEW, NULL); }

PgtkViewState *pam_view_state(PamView *view) { return &view->state; }

void pam_view_set_on_resize(PamView *view, PgtkResize on_resize, void *data, GDestroyNotify destroy)
{
    if (view->state.on_resize_destroy)
        view->state.on_resize_destroy(view->state.on_resize_data);
    view->state.on_resize = on_resize;
    view->state.on_resize_data = data;
    view->state.on_resize_destroy = destroy;
}

static bool geometry_eq(const pam_desktop_text_geometry *a, const pam_desktop_text_geometry *b)
{
    return a->wrap_width == b->wrap_width && a->offset_x == b->offset_x && a->offset_y == b->offset_y &&
           a->height == b->height;
}

void pam_view_set_text_geometry(PamView *view, pam_desktop_text_geometry geometry)
{
    PgtkViewState *state = &view->state;
    bool changed = !(state->has_text_geometry && geometry_eq(&state->text_geometry, &geometry));
    state->text_geometry = geometry;
    state->has_text_geometry = true;
    if (changed) {
        gtk_widget_queue_draw(GTK_WIDGET(view));
        if (gtk_widget_get_first_child(GTK_WIDGET(view)))
            gtk_widget_queue_allocate(GTK_WIDGET(view));
    }
}

void pam_view_set_size(PamView *view, pam_desktop_size size)
{
    bool changed = !size_eq(view->state.size, size);
    view->state.size = size;
    if (changed)
        gtk_widget_queue_draw(GTK_WIDGET(view));
}

void pam_view_set_decoration(PamView *view, const pam_desktop_decoration *decoration)
{
    view->state.blur = decoration->blur;
    pam_desktop_decoration copy;
    pgtk_decoration_copy(&copy, decoration);
    pgtk_decoration_clear(&view->state.decoration);
    view->state.decoration = copy;
    GPtrArray *views = backdrop_views();
    for (guint i = views->len; i-- > 0;) {
        GObject *other = g_weak_ref_get(views->pdata[i]);
        bool keep = other && other != G_OBJECT(view);
        if (other)
            g_object_unref(other);
        if (!keep)
            g_ptr_array_remove_index(views, i);
    }
    if (decoration->backdrop_blur > 0.0f) {
        GWeakRef *ref = g_new0(GWeakRef, 1);
        g_weak_ref_init(ref, view);
        g_ptr_array_add(views, ref);
    }
    gtk_widget_queue_draw(GTK_WIDGET(view));
}

void pam_view_set_text(PamView *view, const pam_desktop_text_content *content)
{
    PgtkTextState *next = NULL;
    if (content) {
        next = g_new0(PgtkTextState, 1);
        next->content = *content;
        pgtk_text_block_copy(&next->content.block, &content->block);
        next->layout = gtk_widget_create_pango_layout(GTK_WIDGET(view), NULL);
        pgtk_text_use_subpixel_positions(next->layout);
        pgtk_text_configure(next->layout, &next->content.block);
        next->baseline_shift = pgtk_text_baseline_shift(next->layout, &next->content.block);
        next->wrapped_to = NAN;
        next->spacers = pam_desktop_text_block_spacer_map(&next->content.block);
        next->boxes = g_array_new(FALSE, TRUE, sizeof(PgtkFragment));
    }
    text_state_free(view->state.text);
    view->state.text = next;
    gtk_widget_queue_draw(GTK_WIDGET(view));
}

void pam_view_set_text_selection(PamView *view, bool has_range, uint32_t start, uint32_t end)
{
    PgtkTextState *text = view->state.text;
    if (!text)
        return;
    bool same = text->has_selection == has_range &&
                (!has_range || (text->selection_start == start && text->selection_end == end));
    if (same)
        return;
    text->has_selection = has_range;
    text->selection_start = has_range ? start : 0;
    text->selection_end = has_range ? end : 0;
    pgtk_text_set_selection(text->layout, &text->content.block, has_range, start, end);
    gtk_widget_queue_draw(GTK_WIDGET(view));
}

bool pam_view_text_index_at(PamView *view, float x, float y, uint32_t *out)
{
    PgtkTextState *text = view->state.text;
    if (!text)
        return false;
    pam_desktop_size size = view_size(view);
    const pam_desktop_text_geometry *geometry = view->state.has_text_geometry ? &view->state.text_geometry : NULL;
    float offset_x = geometry ? geometry->offset_x : 0.0f;
    float left, top;
    text_place(text, size, geometry, &left, &top);
    left += offset_x;
    *out = pgtk_text_index_at(text->layout, &text->spacers, x - left, y - top);
    return true;
}

void pam_view_set_image(PamView *view, const pam_desktop_image_content *content, GdkTexture *texture)
{
    g_clear_object(&view->state.texture);
    view->state.has_image = content && texture;
    if (view->state.has_image) {
        view->state.image = *content;
        view->state.texture = g_object_ref(texture);
    }
    gtk_widget_queue_draw(GTK_WIDGET(view));
}

void pam_view_set_drawing(PamView *view, const pam_desktop_draw_command *commands, size_t count)
{
    pam_desktop_draw_command *copy = pgtk_draw_commands_copy(commands, count);
    pgtk_draw_commands_free(view->state.drawing, view->state.drawing_count);
    view->state.drawing = copy;
    view->state.drawing_count = count;
    gtk_widget_queue_draw(GTK_WIDGET(view));
}

static void release_rows(PamView *view, gint64 delay_us);

static void rows_timeout(gpointer data)
{
    GWeakRef *ref = data;
    PamView *view = g_weak_ref_get(ref);
    g_weak_ref_clear(ref);
    g_free(ref);
    if (!view)
        return;
    gint64 remaining = view->rows ? pgtk_row_cache_release(view->rows) : -1;
    if (remaining >= 0)
        release_rows(view, remaining);
    else
        gtk_widget_queue_draw(GTK_WIDGET(view));
    g_object_unref(view);
}

static void release_rows(PamView *view, gint64 delay_us)
{
    GWeakRef *ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(ref, view);
    pgtk_timeout_once((guint)(delay_us / 1000), rows_timeout, ref);
}

/* The scroll view this view is the content of moved. */
static void view_scrolled(PamView *view)
{
    if (!pgtk_software_rendered(GTK_WIDGET(view)) || !view->rows)
        return;
    bool arm = pgtk_row_cache_scrolled(view->rows);
    gtk_widget_queue_draw(GTK_WIDGET(view));
    if (arm)
        release_rows(view, PGTK_ROWS_KEPT_US);
}

static void on_value_changed(GtkAdjustment *adjustment, gpointer data)
{
    PamView *view = g_weak_ref_get(data);
    if (!view)
        return;
    pgtk_keep_pace(GTK_WIDGET(view));
    view_scrolled(view);
    g_object_unref(view);
}

static void on_adjustment_changed(GtkAdjustment *adjustment, gpointer data)
{
    PamView *view = g_weak_ref_get(data);
    if (!view)
        return;
    if (view->rows && pgtk_row_cache_active(view->rows))
        gtk_widget_queue_draw(GTK_WIDGET(view));
    g_object_unref(view);
}

static void weak_closure_free(gpointer data, GClosure *closure) { weak_free(data); }

static GWeakRef *weak_of(gpointer object)
{
    GWeakRef *ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(ref, object);
    return ref;
}

void pam_view_cache_rows(PamView *view, GtkScrolledWindow *scrolled)
{
    if (view->rows) {
        pgtk_row_cache_clear(view->rows);
        g_free(view->rows);
    }
    view->rows = g_new0(PgtkRowCache, 1);
    pgtk_row_cache_init(view->rows);
    GtkAdjustment *adjustments[2] = {gtk_scrolled_window_get_hadjustment(scrolled),
                                     gtk_scrolled_window_get_vadjustment(scrolled)};
    for (int i = 0; i < 2; i++) {
        g_signal_connect_data(adjustments[i], "value-changed", G_CALLBACK(on_value_changed), weak_of(view),
                              weak_closure_free, 0);
        g_signal_connect_data(adjustments[i], "changed", G_CALLBACK(on_adjustment_changed), weak_of(view),
                              weak_closure_free, 0);
    }
}

void pam_view_set_content_size(PamView *view, bool has_size, pam_desktop_size size)
{
    PgtkViewState *state = &view->state;
    bool changed = state->has_content_size != has_size || (has_size && !size_eq(state->content_size, size));
    state->has_content_size = has_size;
    state->content_size = has_size ? size : (pam_desktop_size){0, 0};
    if (changed)
        gtk_widget_queue_resize(GTK_WIDGET(view));
}

/* Raster cache of the rows of a scroll view, for GTK's software renderer.
   Port of crates/pam-desktop-gtk/src/raster.rs. */
#include "gtk_backend.h"

#include <math.h>

/* Rows larger than this many device pixels are always drawn directly. */
#define MAX_PIXELS ((int64_t)4096 * 1024)
/* A row whose render node changed this many frames in a row is drawn
   directly for VOLATILE_FRAMES frames. */
#define MAX_MISSES 3
#define VOLATILE_FRAMES 60
/* How long the frame clock keeps a steady cadence after the last scroll. */
#define SCROLL_PACE_US ((gint64)150 * 1000)

typedef struct {
    GskRenderNode *source;
    GskRenderNode *image; /* NULL = None */
    guint8 misses;
    guint16 volatile_;
} Entry;

static void entry_free(gpointer data)
{
    Entry *entry = data;
    gsk_render_node_unref(entry->source);
    if (entry->image)
        gsk_render_node_unref(entry->image);
    g_free(entry);
}

void pgtk_row_cache_init(PgtkRowCache *cache)
{
    cache->entries = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, entry_free);
    cache->scrolled = false;
    cache->scrolled_at = 0;
}

void pgtk_row_cache_clear(PgtkRowCache *cache)
{
    if (cache->entries)
        g_hash_table_unref(cache->entries);
    cache->entries = NULL;
}

bool pgtk_software_rendered(GtkWidget *widget)
{
    GtkNative *native = gtk_widget_get_native(widget);
    if (!native)
        return false;
    GskRenderer *renderer = gtk_native_get_renderer(native);
    return renderer && GSK_IS_CAIRO_RENDERER(renderer);
}

static bool intersects(const graphene_rect_t *a, const graphene_rect_t *b)
{
    return a->origin.x < b->origin.x + b->size.width && b->origin.x < a->origin.x + a->size.width &&
           a->origin.y < b->origin.y + b->size.height && b->origin.y < a->origin.y + a->size.height;
}

static graphene_rect_t grown(const graphene_rect_t *rect, float x, float y)
{
    graphene_rect_t out;
    graphene_rect_init(&out, rect->origin.x - x, rect->origin.y - y, rect->size.width + 2.0f * x,
                       rect->size.height + 2.0f * y);
    return out;
}

bool pgtk_row_cache_active(const PgtkRowCache *cache) { return cache->scrolled; }

bool pgtk_row_cache_scrolled(PgtkRowCache *cache)
{
    bool started = !cache->scrolled;
    cache->scrolled = true;
    cache->scrolled_at = g_get_monotonic_time();
    return started;
}

gint64 pgtk_row_cache_release(PgtkRowCache *cache)
{
    if (!cache->scrolled)
        return -1;
    gint64 elapsed = g_get_monotonic_time() - cache->scrolled_at;
    gint64 remaining = PGTK_ROWS_KEPT_US - elapsed;
    if (remaining > 0)
        return remaining;
    cache->scrolled = false;
    g_hash_table_remove_all(cache->entries);
    return -1;
}

/* Draws `node` into an image of whole device pixels and returns a node
   that paints it, in the coordinates of `node`. */
static GskRenderNode *rasterize(GskRenderNode *node, float scale)
{
    graphene_rect_t bounds;
    gsk_render_node_get_bounds(node, &bounds);
    float left = floorf(bounds.origin.x);
    float top = floorf(bounds.origin.y);
    float width = ceilf(bounds.origin.x + bounds.size.width) - left;
    float height = ceilf(bounds.origin.y + bounds.size.height) - top;
    int pixel_width = pgtk_f32_to_i32(ceilf(width * scale));
    int pixel_height = pgtk_f32_to_i32(ceilf(height * scale));
    if (pixel_width <= 0 || pixel_height <= 0 || (int64_t)pixel_width * pixel_height > MAX_PIXELS)
        return NULL;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixel_width, pixel_height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return NULL;
    }
    cairo_surface_set_device_scale(surface, scale, scale);
    {
        cairo_t *context = cairo_create(surface);
        cairo_translate(context, -(double)left, -(double)top);
        gsk_render_node_draw(node, context);
        cairo_destroy(context);
    }
    cairo_surface_flush(surface);
    GtkSnapshot *recorder = gtk_snapshot_new();
    graphene_rect_t rect;
    graphene_rect_init(&rect, left, top, (float)pixel_width / scale, (float)pixel_height / scale);
    cairo_t *context = gtk_snapshot_append_cairo(recorder, &rect);
    cairo_set_source_surface(context, surface, left, top);
    bool ok = cairo_status(context) == CAIRO_STATUS_SUCCESS;
    if (ok) {
        cairo_paint(context);
        ok = cairo_status(context) == CAIRO_STATUS_SUCCESS;
    }
    cairo_destroy(context);
    cairo_surface_destroy(surface);
    GskRenderNode *image = gtk_snapshot_free_to_node(recorder);
    if (!ok && image) {
        gsk_render_node_unref(image);
        return NULL;
    }
    return image;
}

bool pgtk_row_cache_snapshot_children(PgtkRowCache *cache, GtkWidget *view, GtkSnapshot *snapshot)
{
    if (!cache->scrolled || !pgtk_software_rendered(view)) {
        g_hash_table_remove_all(cache->entries);
        return false;
    }
    GtkWidget *viewport = gtk_widget_get_parent(view);
    if (!viewport || !GTK_IS_VIEWPORT(viewport)) {
        g_hash_table_remove_all(cache->entries);
        return false;
    }
    graphene_rect_t visible;
    GtkNative *native = gtk_widget_get_native(view);
    if (!gtk_widget_compute_bounds(viewport, view, &visible) || !native)
        return false;
    graphene_point_t zero = GRAPHENE_POINT_INIT(0, 0), origin;
    if (!gtk_widget_compute_point(view, GTK_WIDGET(native), &zero, &origin))
        return false;
    float scale = (float)MAX(gtk_widget_get_scale_factor(view), 1);
    /* Shadows and outlines paint a little outside their widget. */
    visible = grown(&visible, 32.0f, 32.0f);
    graphene_rect_t keep = grown(&visible, visible.size.width, visible.size.height);
    GHashTable *entries = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, entry_free);
    for (GtkWidget *current = gtk_widget_get_first_child(view), *next; current; current = next) {
        next = gtk_widget_get_next_sibling(current);
        gpointer key = current;
        graphene_rect_t bounds;
        if (!gtk_widget_compute_bounds(current, view, &bounds)) {
            gtk_widget_snapshot_child(view, current, snapshot);
            continue;
        }
        if (!intersects(&bounds, &visible)) {
            if (intersects(&bounds, &keep)) {
                gpointer stolen_key, stolen;
                if (g_hash_table_steal_extended(cache->entries, key, &stolen_key, &stolen))
                    g_hash_table_insert(entries, key, stolen);
            }
            continue;
        }
        GtkSnapshot *recorder = gtk_snapshot_new();
        gtk_widget_snapshot_child(view, current, recorder);
        GskRenderNode *node = gtk_snapshot_free_to_node(recorder);
        if (!node)
            continue;
        GskRenderNode *inner;
        float dx = 0.0f, dy = 0.0f;
        if (gsk_render_node_get_node_type(node) == GSK_TRANSFORM_NODE) {
            GskTransform *transform = gsk_transform_node_get_transform(node);
            if (gsk_transform_get_category(transform) < GSK_TRANSFORM_CATEGORY_2D_TRANSLATE) {
                gtk_snapshot_append_node(snapshot, node);
                gsk_render_node_unref(node);
                continue;
            }
            gsk_transform_to_translate(transform, &dx, &dy);
            inner = gsk_render_node_ref(gsk_transform_node_get_child(node));
        } else {
            inner = gsk_render_node_ref(node);
        }
        Entry *entry = NULL;
        gpointer stolen_key, stolen;
        if (g_hash_table_steal_extended(cache->entries, key, &stolen_key, &stolen)) {
            Entry *old = stolen;
            if (old->source == inner) {
                entry = old;
                entry->misses = 0;
            } else {
                entry = g_new0(Entry, 1);
                entry->source = gsk_render_node_ref(inner);
                entry->misses = old->misses == 255 ? 255 : old->misses + 1;
                entry->volatile_ = old->volatile_;
                entry_free(old);
            }
        } else {
            entry = g_new0(Entry, 1);
            entry->source = gsk_render_node_ref(inner);
        }
        if (entry->misses >= MAX_MISSES) {
            entry->volatile_ = VOLATILE_FRAMES;
            entry->misses = 0;
        }
        if (entry->volatile_ > 0) {
            entry->volatile_ -= 1;
            if (entry->image) {
                gsk_render_node_unref(entry->image);
                entry->image = NULL;
            }
        } else if (!entry->image) {
            entry->image = rasterize(inner, scale);
        }
        if (entry->image) {
            /* Whole device pixels: the image is copied, not resampled. */
#define SNAP(position) ((roundf((position) * scale) / scale) - (position))
            gtk_snapshot_save(snapshot);
            graphene_point_t at =
                GRAPHENE_POINT_INIT(dx + SNAP(origin.x + dx), dy + SNAP(origin.y + dy));
#undef SNAP
            gtk_snapshot_translate(snapshot, &at);
            gtk_snapshot_append_node(snapshot, entry->image);
            gtk_snapshot_restore(snapshot);
        } else {
            gtk_snapshot_append_node(snapshot, node);
        }
        gsk_render_node_unref(inner);
        gsk_render_node_unref(node);
        g_hash_table_insert(entries, key, entry);
    }
    g_hash_table_unref(cache->entries);
    cache->entries = entries;
    return true;
}

/* ---- frame clock pacing --------------------------------------------- */

static GdkFrameClock *paced_clock;
static gint64 paced_last;

static void arm_pace(gint64 delay_us);

static gboolean pace_check(gpointer data)
{
    (void)data;
    gint64 remaining = -1;
    if (paced_clock) {
        gint64 elapsed = g_get_monotonic_time() - paced_last;
        remaining = SCROLL_PACE_US > elapsed ? SCROLL_PACE_US - elapsed : 0;
    }
    if (remaining > 0) {
        arm_pace(remaining);
    } else if (paced_clock) {
        GdkFrameClock *clock = paced_clock;
        paced_clock = NULL;
        gdk_frame_clock_end_updating(clock);
        g_object_unref(clock);
    }
    return G_SOURCE_REMOVE;
}

static void arm_pace(gint64 delay_us)
{
    g_timeout_add((guint)(delay_us / 1000), pace_check, NULL);
}

void pgtk_keep_pace(GtkWidget *view)
{
    GdkFrameClock *clock = gtk_widget_get_frame_clock(view);
    if (!clock)
        return;
    if (paced_clock) {
        if (paced_clock == clock)
            paced_last = g_get_monotonic_time();
        return;
    }
    paced_clock = g_object_ref(clock);
    paced_last = g_get_monotonic_time();
    gdk_frame_clock_begin_updating(clock);
    arm_pace(SCROLL_PACE_US);
}

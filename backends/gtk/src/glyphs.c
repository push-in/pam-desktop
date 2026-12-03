/* Text drawn like Chromium on Linux, from one glyph atlas shared by every
   view of the process. Port of crates/pam-desktop-gtk/src/glyphs.rs. */
#include "gtk_backend.h"
#include "aaa.h"
#include "glyphs_internal.h"

#include <hb-ot.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdlib.h>
#include <string.h>

/* Chromium's SK_GAMMA_EXPONENT 1.2 as Skia stores it: 76/64. */
#define GAMMA (76.0f / 64.0f)
/* SK_GAMMA_CONTRAST 0.2 as Skia stores it (51/255). */
#define CONTRAST (51.0f / 255.0f)
/* On by default (see docs/text-rendering.md). */
#define DEFAULT_ENABLED true
/* Glyphs wider or taller than this (device pixels) stay GSK text nodes. */
#define MAX_GLYPH 256
/* Widest page row (device pixels). */
#define PAGE_WIDTH 512
#define GLYPH_EMPTY 0x0FFFFFFFu
#define GLYPH_UNKNOWN_FLAG 0x10000000u

/* Whether the font has colour glyphs (COLR, sbix/CBDT, SVG). */
static bool is_colour_font(PangoFont *font)
{
    hb_font_t *hb = pango_font_get_hb_font(font);
    if (!hb)
        return true;
    hb_face_t *face = hb_font_get_face(hb);
    return hb_ot_color_has_layers(face) || hb_ot_color_has_png(face) || hb_ot_color_has_svg(face);
}

/* Skia SkTMaskGamma_build_correcting_lut for one source luminance. */
static void correcting_table(uint8_t source, uint8_t table[256])
{
    float src = (float)source / 255.0f;
    float lin_src = powf(src, GAMMA);
    float dst = 1.0f - src;
    float lin_dst = powf(dst, GAMMA);
    float contrast = CONTRAST * lin_dst;
    for (int index = 0; index < 256; index++) {
        float raw = (float)index / 255.0f;
        float coverage = raw + (1.0f - raw) * contrast * raw;
        float value;
        if (fabsf(src - dst) < 1.0f / 256.0f) {
            value = coverage;
        } else {
            float linear = lin_src * coverage + (1.0f - coverage) * lin_dst;
            value = (powf(linear, 1.0f / GAMMA) - dst) / (src - dst);
        }
        float v = floorf(value * 255.0f + 0.5f);
        v = v < 0.0f ? 0.0f : v > 255.0f ? 255.0f : v;
        table[index] = pgtk_f32_to_u8(v);
    }
}

static uint32_t scale255(uint32_t level) { return (level << 5) | (level << 2) | (level >> 1); }

const uint8_t (*pgtk_glyph_tables(void))[256]
{
    static uint8_t tables[PGTK_GLYPH_LEVELS][256];
    static gsize once;
    if (g_once_init_enter(&once)) {
        for (uint32_t level = 0; level < PGTK_GLYPH_LEVELS; level++)
            correcting_table((uint8_t)scale255(level), tables[level]);
        g_once_init_leave(&once, 1);
    }
    return (const uint8_t(*)[256])tables;
}

size_t pgtk_glyph_level(uint32_t red, uint32_t green, uint32_t blue)
{
#define CANONICAL(c) scale255((c) >> 5)
    uint32_t luminance = (CANONICAL(red) * 54 + CANONICAL(green) * 183 + CANONICAL(blue) * 19) >> 8;
#undef CANONICAL
    return luminance >> 5;
}

static bool enabled(void)
{
    static int value = -1;
    if (value < 0) {
        const char *env = getenv("PAM_DESKTOP_TEXT_GAMMA");
        if (env && strcmp(env, "1") == 0)
            value = 1;
        else if (env && strcmp(env, "0") == 0)
            value = 0;
        else
            value = DEFAULT_ENABLED;
    }
    return value;
}

void pgtk_glyph_position(double device, int32_t *whole_out, uint8_t *phase_out)
{
    double shifted = device + 0.125;
    double whole = floor(shifted);
    int64_t phase = pgtk_f64_to_i64(floor(shifted * 4.0) - whole * 4.0);
    *whole_out = pgtk_f64_to_i32(whole);
    *phase_out = (uint8_t)(phase < 0 ? 0 : phase > 3 ? 3 : phase);
}

PgtkGlyphKey pgtk_glyph_key(uint32_t font, uint32_t glyph, uint8_t scale, uint8_t phase_x,
                            uint8_t phase_y, const uint8_t color[4])
{
    PgtkGlyphKey key;
    memset(&key, 0, sizeof key);
    key.font = font;
    key.glyph = glyph;
    key.scale = scale;
    key.phase = (uint8_t)(phase_x | (phase_y << 2));
    key.color = ((uint32_t)color[0] << 24) | ((uint32_t)color[1] << 16) | ((uint32_t)color[2] << 8) | color[3];
    return key;
}

/* FxHash of the key fields, in the Rust derive(Hash) field order. */
static guint key_hash(gconstpointer data)
{
    const PgtkGlyphKey *key = data;
    uint64_t h = 0;
#define FX(v) h = ((h << 5 | h >> 59) ^ (uint64_t)(v)) * 0x517cc1b727220a95ull
    FX(key->font);
    FX(key->glyph);
    FX(key->scale);
    FX(key->phase);
    FX(key->color);
#undef FX
    return (guint)(h ^ (h >> 32));
}

static gboolean key_equal(gconstpointer a, gconstpointer b)
{
    const PgtkGlyphKey *x = a, *y = b;
    return x->font == y->font && x->glyph == y->glyph && x->scale == y->scale && x->phase == y->phase &&
           x->color == y->color;
}

/* ---- pages and glyphs ------------------------------------------------- */

static PgtkGlyphPage *page_ref(PgtkGlyphPage *page)
{
    page->refs++;
    return page;
}

static void page_unref(PgtkGlyphPage *page)
{
    if (--page->refs > 0)
        return;
    g_free(page->keys);
    if (page->surface)
        cairo_surface_destroy(page->surface);
    g_free(page);
}

static void glyph_free(gpointer data)
{
    PgtkGlyph *glyph = data;
    if (glyph->texture)
        g_object_unref(glyph->texture);
    page_unref(glyph->page);
    g_free(glyph);
}

typedef struct {
    PangoFont *font;
    uint32_t id;
    bool colour;
} FontEntry;

static void font_entry_free(gpointer data)
{
    FontEntry *entry = data;
    g_object_unref(entry->font);
    g_free(entry);
}

PgtkAtlas *pgtk_atlas_new(bool software)
{
    PgtkAtlas *atlas = g_new0(PgtkAtlas, 1);
    atlas->glyphs = g_hash_table_new_full(key_hash, key_equal, g_free, glyph_free);
    atlas->special = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
    atlas->pages = g_ptr_array_new();
    atlas->fonts = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, font_entry_free);
    atlas->software = software;
    return atlas;
}

void pgtk_atlas_free(PgtkAtlas *atlas)
{
    g_hash_table_unref(atlas->glyphs);
    g_hash_table_unref(atlas->special);
    for (guint i = 0; i < atlas->pages->len; i++)
        page_unref(atlas->pages->pdata[i]);
    g_ptr_array_unref(atlas->pages);
    g_hash_table_unref(atlas->fonts);
    g_free(atlas);
}

/* The shared atlas (GTK draws on one thread). */
static PgtkAtlas *ATLAS;

PgtkAtlas *pgtk_atlas_shared(void)
{
    if (!ATLAS)
        ATLAS = pgtk_atlas_new(false);
    return ATLAS;
}

/* `*atlas = Atlas { clock, software, ..default }`. */
static void atlas_reset(bool software)
{
    PgtkAtlas *atlas = pgtk_atlas_shared();
    uint64_t clock = atlas->clock;
    pgtk_atlas_free(atlas);
    ATLAS = pgtk_atlas_new(software);
    ATLAS->clock = clock;
}

static void font_id(PgtkAtlas *atlas, PangoFont *font, uint32_t *id, bool *colour)
{
    FontEntry *entry = g_hash_table_lookup(atlas->fonts, font);
    if (!entry) {
        entry = g_new0(FontEntry, 1);
        entry->font = g_object_ref(font);
        entry->id = g_hash_table_size(atlas->fonts);
        entry->colour = is_colour_font(font);
        g_hash_table_insert(atlas->fonts, font, entry);
    }
    *id = entry->id;
    *colour = entry->colour;
}

const PgtkGlyph *pgtk_atlas_hit(PgtkAtlas *atlas, const PgtkGlyphKey *key)
{
    PgtkGlyph *glyph = g_hash_table_lookup(atlas->glyphs, key);
    if (!glyph)
        return NULL;
    glyph->page->stamp = atlas->clock;
    return glyph;
}

void pgtk_atlas_add_page(PgtkAtlas *atlas, PgtkPacked *packed)
{
    PgtkGlyphPage *page = g_new0(PgtkGlyphPage, 1);
    page->refs = 1;
    page->stamp = atlas->clock;
    page->bytes = packed->bytes;
    page->keys = g_new(PgtkGlyphKey, packed->len ? packed->len : 1);
    page->keys_len = packed->len;
    page->surface = packed->surface;
    packed->surface = NULL;
    for (size_t i = 0; i < packed->len; i++) {
        page->keys[i] = packed->glyphs[i].key;
        PgtkGlyph *glyph = g_new0(PgtkGlyph, 1);
        *glyph = packed->glyphs[i].parts;
        packed->glyphs[i].parts.texture = NULL;
        glyph->page = page_ref(page);
        g_hash_table_insert(atlas->glyphs, g_memdup2(&packed->glyphs[i].key, sizeof(PgtkGlyphKey)), glyph);
    }
    atlas->bytes += packed->bytes;
    g_ptr_array_add(atlas->pages, page);
}

static int by_stamp(const void *a, const void *b)
{
    uint64_t x = (*(PgtkGlyphPage *const *)a)->stamp, y = (*(PgtkGlyphPage *const *)b)->stamp;
    return (x > y) - (x < y);
}

void pgtk_atlas_enforce_budget(PgtkAtlas *atlas)
{
    if (atlas->bytes <= PGTK_GLYPH_BUDGET_BYTES)
        return;
    size_t target = PGTK_GLYPH_BUDGET_BYTES / 8 * 7;
    /* Stable sort by stamp (Rust sort_by_key). */
    PgtkGlyphPage **pages = (PgtkGlyphPage **)atlas->pages->pdata;
    for (guint i = 1; i < atlas->pages->len; i++) {
        PgtkGlyphPage *item = pages[i];
        guint j = i;
        while (j > 0 && by_stamp(&pages[j - 1], &item) > 0) {
            pages[j] = pages[j - 1];
            j--;
        }
        pages[j] = item;
    }
    guint dropped = 0;
    for (guint i = 0; i < atlas->pages->len; i++) {
        PgtkGlyphPage *page = pages[i];
        if (atlas->bytes <= target || page->stamp == atlas->clock)
            break;
        for (size_t k = 0; k < page->keys_len; k++) {
            PgtkGlyph *glyph = g_hash_table_lookup(atlas->glyphs, &page->keys[k]);
            if (glyph && glyph->page == page)
                g_hash_table_remove(atlas->glyphs, &page->keys[k]);
        }
        atlas->bytes -= page->bytes;
        dropped++;
    }
    for (guint i = 0; i < dropped; i++)
        page_unref(pages[i]);
    g_ptr_array_remove_range(atlas->pages, 0, dropped);
}

/* ---- rasterizing -------------------------------------------------------- */

static void rgba8(const GdkRGBA *color, uint8_t out[4])
{
#define CH(v) pgtk_f32_to_u8(roundf(((v) < 0.0f ? 0.0f : (v) > 1.0f ? 1.0f : (v)) * 255.0f))
    out[0] = CH(color->red);
    out[1] = CH(color->green);
    out[2] = CH(color->blue);
    out[3] = CH(color->alpha);
#undef CH
}

static GdkRGBA part_color(PangoRenderer *renderer, PangoRenderPart part, const GdkRGBA *fallback)
{
    PangoColor *color = pango_renderer_get_color(renderer, part);
    guint16 alpha = pango_renderer_get_alpha(renderer, part);
    if (color)
        return (GdkRGBA){(float)color->red / 65535.0f, (float)color->green / 65535.0f,
                         (float)color->blue / 65535.0f,
                         alpha ? (float)alpha / 65535.0f : fallback->alpha};
    if (alpha) {
        GdkRGBA out = *fallback;
        out.alpha = (float)alpha / 65535.0f;
        return out;
    }
    return *fallback;
}

typedef struct {
    uint8_t *data;
    int32_t left, top, width, height;
} Coverage;

static cairo_t *outline_context(void)
{
    static cairo_t *context;
    static bool tried;
    if (!tried) {
        tried = true;
        cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
        if (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS) {
            context = cairo_create(surface);
            if (cairo_status(context) != CAIRO_STATUS_SUCCESS) {
                cairo_destroy(context);
                context = NULL;
            }
        }
        cairo_surface_destroy(surface);
    }
    return context;
}

typedef struct { float x, y; } F2;

static F2 device(double x, double y, double scale, double dx, double dy)
{
    return (F2){(float)(x * scale + dx), (float)(y * scale + dy)};
}

static float grid(float value, double offset)
{
    return (float)(round(((double)value - offset) * 64.0) / 64.0 + offset);
}

/* The hinted outline filled with Skia's analytic coverage; false for
   outlines with cubic curves (CFF) or nothing to fill. */
static bool outline(cairo_scaled_font_t *scaled, uint32_t glyph, double scale, uint8_t phase_x,
                    uint8_t phase_y, Coverage *out)
{
    cairo_t *context = outline_context();
    if (!context)
        return false;
    cairo_new_path(context);
    cairo_identity_matrix(context);
    cairo_scale(context, scale, scale);
    cairo_set_scaled_font(context, scaled);
    cairo_glyph_t g = {glyph, 0.0, 0.0};
    cairo_glyph_path(context, &g, 1);
    cairo_path_t *path = cairo_copy_path(context);
    cairo_new_path(context);
    if (!path)
        return false;
    if (path->status != CAIRO_STATUS_SUCCESS) {
        cairo_path_destroy(path);
        return false;
    }
    double dx = (double)phase_x / 4.0, dy = (double)phase_y / 4.0;
    AaaVerb *verbs = g_new(AaaVerb, path->num_data + 1);
    size_t len = 0;
    double last_x = 0, last_y = 0, start_x = 0, start_y = 0;
    bool ok = true;
    for (int i = 0; i < path->num_data; i += path->data[i].header.length) {
        cairo_path_data_t *data = &path->data[i];
        switch (data->header.type) {
        case CAIRO_PATH_MOVE_TO: {
            F2 p = device(data[1].point.x, data[1].point.y, scale, dx, dy);
            verbs[len++] = (AaaVerb){AAA_MOVE, 0, 0, p.x, p.y};
            last_x = start_x = data[1].point.x;
            last_y = start_y = data[1].point.y;
            break;
        }
        case CAIRO_PATH_LINE_TO: {
            F2 p = device(data[1].point.x, data[1].point.y, scale, dx, dy);
            verbs[len++] = (AaaVerb){AAA_LINE, 0, 0, p.x, p.y};
            last_x = data[1].point.x;
            last_y = data[1].point.y;
            break;
        }
        case CAIRO_PATH_CURVE_TO: {
            double c1x = data[1].point.x, c1y = data[1].point.y;
            double c2x = data[2].point.x, c2y = data[2].point.y;
            double px = data[3].point.x, py = data[3].point.y;
            F2 q = device((3.0 * c1x - last_x) / 2.0, (3.0 * c1y - last_y) / 2.0, scale, dx, dy);
            F2 other = device((3.0 * c2x - px) / 2.0, (3.0 * c2y - py) / 2.0, scale, dx, dy);
            if (fabsf(q.x - other.x) > 0.02f || fabsf(q.y - other.y) > 0.02f) {
                ok = false;
                break;
            }
            float cx = grid(q.x, dx), cy = grid(q.y, dy);
            F2 p = device(px, py, scale, dx, dy);
            verbs[len++] = (AaaVerb){AAA_QUAD, cx, cy, p.x, p.y};
            last_x = px;
            last_y = py;
            break;
        }
        case CAIRO_PATH_CLOSE_PATH:
            verbs[len++] = (AaaVerb){AAA_CLOSE, 0, 0, 0, 0};
            last_x = start_x;
            last_y = start_y;
            break;
        }
        if (!ok)
            break;
    }
    cairo_path_destroy(path);
    if (!ok || len == 0) {
        g_free(verbs);
        return false;
    }
    AaaMask mask;
    bool filled = aaa_fill(verbs, len, &mask);
    g_free(verbs);
    if (!filled)
        return false;
    out->data = mask.data;
    out->left = mask.left;
    out->top = mask.top;
    out->width = (int32_t)mask.width;
    out->height = (int32_t)mask.height;
    return true;
}

typedef enum { RASTER_MASK, RASTER_BLANK, RASTER_NATIVE } RasterResult;

static RasterResult rasterize(PangoFont *font, cairo_scaled_font_t *scaled, uint32_t glyph, double scale,
                              uint8_t phase_x, uint8_t phase_y, bool colour, Coverage *out)
{
    PangoRectangle ink;
    pango_font_get_glyph_extents(font, glyph, &ink, NULL);
    if (ink.width <= 0 || ink.height <= 0)
        return RASTER_BLANK;
    if (colour)
        return RASTER_NATIVE;
    if (outline(scaled, glyph, scale, phase_x, phase_y, out))
        return RASTER_MASK;
    double units = PANGO_SCALE;
#define DEV(v) ((double)(v) / units * scale)
    int32_t left = pgtk_f64_to_i32(floor(DEV(ink.x))) - 2;
    int32_t top = pgtk_f64_to_i32(floor(DEV(ink.y))) - 2;
    int32_t right = pgtk_f64_to_i32(ceil(DEV(ink.x + ink.width))) + 3;
    int32_t bottom = pgtk_f64_to_i32(ceil(DEV(ink.y + ink.height))) + 3;
#undef DEV
    int32_t width = right - left, height = bottom - top;
    if (width > MAX_GLYPH || height > MAX_GLYPH)
        return RASTER_NATIVE;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return RASTER_NATIVE;
    }
    {
        cairo_t *context = cairo_create(surface);
        cairo_scale(context, scale, scale);
        cairo_set_scaled_font(context, scaled);
        cairo_set_source_rgb(context, 0.0, 0.0, 0.0);
        double x = (double)-left + (double)phase_x / 4.0;
        double y = (double)-top + (double)phase_y / 4.0;
        cairo_glyph_t g = {glyph, x / scale, y / scale};
        cairo_show_glyphs(context, &g, 1);
        bool failed = cairo_status(context) != CAIRO_STATUS_SUCCESS;
        cairo_destroy(context);
        if (failed) {
            cairo_surface_destroy(surface);
            return RASTER_NATIVE;
        }
    }
    cairo_surface_flush(surface);
    int stride = cairo_image_surface_get_stride(surface);
    const uint8_t *data = cairo_image_surface_get_data(surface);
    if (!data) {
        cairo_surface_destroy(surface);
        return RASTER_NATIVE;
    }
    uint8_t *coverage = g_malloc((size_t)width * (size_t)height);
    size_t n = 0;
    for (int32_t line = 0; line < height; line++) {
        const uint8_t *row = data + (size_t)line * (size_t)stride;
        for (int32_t px = 0; px < width; px++) {
            const uint8_t *pixel = row + px * 4;
            if ((pixel[0] | pixel[1] | pixel[2]) != 0) {
                g_free(coverage);
                cairo_surface_destroy(surface);
                return RASTER_NATIVE;
            }
            coverage[n++] = pixel[3];
        }
    }
    cairo_surface_destroy(surface);
    out->data = coverage;
    out->left = left;
    out->top = top;
    out->width = width;
    out->height = height;
    return RASTER_MASK;
}

uint8_t *pgtk_glyph_tint(const uint8_t *coverage, size_t len, const uint8_t color[4])
{
    const uint8_t *table = pgtk_glyph_tables()[pgtk_glyph_level(color[0], color[1], color[2])];
    uint32_t alpha = color[3];
    uint8_t *pixels = g_malloc(len * 4 + 1);
    for (size_t i = 0; i < len; i++) {
        uint32_t corrected = ((uint32_t)table[coverage[i]] * alpha + 127) / 255;
#define PRE(c) (uint8_t)(((uint32_t)(c) * corrected + 127) / 255)
        pixels[i * 4 + 0] = PRE(color[2]);
        pixels[i * 4 + 1] = PRE(color[1]);
        pixels[i * 4 + 2] = PRE(color[0]);
        pixels[i * 4 + 3] = (uint8_t)corrected;
#undef PRE
    }
    return pixels;
}

/* ---- the frame being drawn --------------------------------------------- */

typedef enum { OP_GLYPH, OP_RECT, OP_NODE } OpKind;

typedef struct {
    OpKind kind;
    PgtkGlyphKey key;
    int32_t x, y;
    GdkRGBA color;
    graphene_rect_t rect;
    GskRenderNode *node;
} Op;

typedef struct {
    double origin_x, origin_y;
    double phase;
    bool has_first_baseline;
    int first_baseline;
    double scale;
    GdkRGBA color;
    GArray *ops;      /* Op */
    GArray *pending;  /* PgtkPending */
    GHashTable *pending_index; /* key -> index + 1 */
} Frame;

static Frame *FRAME;

static void op_clear(gpointer data)
{
    Op *op = data;
    if (op->kind == OP_NODE && op->node)
        gsk_render_node_unref(op->node);
}

static void pending_clear(gpointer data)
{
    PgtkPending *pending = data;
    g_free(pending->pixels);
}

static void ops_truncate(GArray *ops, guint start)
{
    if (ops->len > start)
        g_array_set_size(ops, start);
}

static bool frame_glyphs(Frame *frame, PgtkAtlas *atlas, PangoFont *font, PangoGlyphString *string,
                         int x, int y, GdkRGBA color)
{
    uint8_t color8[4];
    rgba8(&color, color8);
    if (color8[3] == 0)
        return true;
    cairo_scaled_font_t *scaled =
        PANGO_IS_CAIRO_FONT(font) ? pango_cairo_font_get_scaled_font(PANGO_CAIRO_FONT(font)) : NULL;
    if (!scaled)
        return false;
    uint32_t id;
    bool colour;
    font_id(atlas, font, &id, &colour);
    double scale = frame->scale;
    uint8_t scale8 = pgtk_f64_to_u8(scale);
    double units = PANGO_SCALE;
    if (!frame->has_first_baseline) {
        frame->has_first_baseline = true;
        frame->first_baseline = y;
    }
    int first = frame->first_baseline;
    double distance = (double)(y - first) / units;
    double shift = floor(frame->phase + distance + 0.5);
    double baseline = round((frame->origin_y + (double)first / units + shift) * scale);
    guint start = frame->ops->len;
    int advance = x;
    for (int i = 0; i < string->num_glyphs; i++) {
        PangoGlyphInfo *info = &string->glyphs[i];
        uint32_t glyph = info->glyph;
        PangoGlyphGeometry geometry = info->geometry;
        double glyph_x = (frame->origin_x + (double)(advance + geometry.x_offset) / units) * scale;
        double glyph_y = baseline + (double)geometry.y_offset / units * scale;
        advance += geometry.width;
        if (glyph == GLYPH_EMPTY || glyph == UINT32_MAX)
            continue;
        if (glyph & GLYPH_UNKNOWN_FLAG) {
            ops_truncate(frame->ops, start);
            return false;
        }
        int32_t pixel_x;
        uint8_t phase_x;
        pgtk_glyph_position(glyph_x, &pixel_x, &phase_x);
        int32_t pixel_y = pgtk_f64_to_i32(floor(glyph_y + 0.5));
        PgtkGlyphKey key = pgtk_glyph_key(id, glyph, scale8, phase_x, 0, color8);
        if (pgtk_atlas_hit(atlas, &key) || g_hash_table_contains(frame->pending_index, &key)) {
            Op op = {OP_GLYPH, key, pixel_x, pixel_y, {0}, {{0}}, NULL};
            g_array_append_val(frame->ops, op);
            continue;
        }
        /* (font, glyph, scale) as one key: atlas font ids stay below 2^24. */
        gint64 special_key = (gint64)(((guint64)id << 40) | ((guint64)glyph << 8) | scale8);
        gpointer special = g_hash_table_lookup(atlas->special, &special_key);
        if (special == GINT_TO_POINTER(PGTK_SPECIAL_BLANK))
            continue;
        if (special == GINT_TO_POINTER(PGTK_SPECIAL_NATIVE)) {
            ops_truncate(frame->ops, start);
            return false;
        }
        Coverage coverage;
        switch (rasterize(font, scaled, glyph, scale, phase_x, 0, colour, &coverage)) {
        case RASTER_MASK: {
            PgtkGlyphKey *stored = g_memdup2(&key, sizeof key);
            g_hash_table_insert(frame->pending_index, stored, GUINT_TO_POINTER(frame->pending->len + 1));
            PgtkPending pending = {key,
                                   pgtk_glyph_tint(coverage.data,
                                                   (size_t)coverage.width * (size_t)coverage.height, color8),
                                   coverage.left, coverage.top, coverage.width, coverage.height};
            g_free(coverage.data);
            g_array_append_val(frame->pending, pending);
            Op op = {OP_GLYPH, key, pixel_x, pixel_y, {0}, {{0}}, NULL};
            g_array_append_val(frame->ops, op);
            break;
        }
        case RASTER_BLANK:
            g_hash_table_insert(atlas->special, g_memdup2(&special_key, sizeof special_key),
                                GINT_TO_POINTER(PGTK_SPECIAL_BLANK));
            break;
        case RASTER_NATIVE:
            g_hash_table_insert(atlas->special, g_memdup2(&special_key, sizeof special_key),
                                GINT_TO_POINTER(PGTK_SPECIAL_NATIVE));
            ops_truncate(frame->ops, start);
            return false;
        }
    }
    return true;
}

static void free_bytes(void *data) { g_free(data); }
static const cairo_user_data_key_t PAGE_DATA;

bool pgtk_glyph_pack(PgtkPending *pending, size_t len, bool software, PgtkPacked *out)
{
    memset(out, 0, sizeof *out);
    if (len == 0)
        return false;
    size_t widest = 0, total = 0;
    for (size_t i = 0; i < len; i++) {
        widest = MAX(widest, (size_t)pending[i].width);
        total += (size_t)pending[i].width;
    }
    size_t page_width = MAX(MIN(total, (size_t)PAGE_WIDTH), widest);
    size_t (*places)[2] = g_malloc(len * sizeof *places);
    size_t x = 0, y = 0, shelf = 0;
    for (size_t i = 0; i < len; i++) {
        size_t width = (size_t)pending[i].width, height = (size_t)pending[i].height;
        if (x + width > page_width) {
            y += shelf;
            x = 0;
            shelf = 0;
        }
        places[i][0] = x;
        places[i][1] = y;
        x += width;
        shelf = MAX(shelf, height);
    }
    size_t page_height = y + shelf;
    size_t stride = page_width * 4;
    size_t bytes = stride * page_height;
    uint8_t *data = g_malloc0(bytes ? bytes : 1);
    for (size_t i = 0; i < len; i++) {
        size_t row = (size_t)pending[i].width * 4;
        for (size_t line = 0; row && line < (size_t)pending[i].height; line++) {
            size_t offset = (places[i][1] + line) * stride + places[i][0] * 4;
            memcpy(data + offset, pending[i].pixels + line * row, row);
        }
    }
    out->bytes = bytes;
    out->len = len;
    out->glyphs = g_new0(PgtkPackedGlyph, len);
    for (size_t i = 0; i < len; i++) {
        out->glyphs[i].key = pending[i].key;
        out->glyphs[i].parts.page_x = (int32_t)places[i][0];
        out->glyphs[i].parts.page_y = (int32_t)places[i][1];
        out->glyphs[i].parts.left = pending[i].left;
        out->glyphs[i].parts.top = pending[i].top;
        out->glyphs[i].parts.width = pending[i].width;
        out->glyphs[i].parts.height = pending[i].height;
    }
    if (software) {
        cairo_surface_t *surface = cairo_image_surface_create_for_data(
            data, CAIRO_FORMAT_ARGB32, (int)page_width, (int)page_height, (int)stride);
        if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(surface);
            g_free(data);
            g_free(places);
            g_free(out->glyphs);
            memset(out, 0, sizeof *out);
            return false;
        }
        cairo_surface_set_user_data(surface, &PAGE_DATA, data, free_bytes);
        out->surface = surface;
        g_free(places);
        return true;
    }
    GBytes *page = g_bytes_new_take(data, bytes);
    for (size_t i = 0; i < len; i++) {
        size_t start = places[i][1] * stride + places[i][0] * 4;
        size_t end = start + ((size_t)pending[i].height - 1) * stride + (size_t)pending[i].width * 4;
        GBytes *view = g_bytes_new_from_bytes(page, start, end - start);
        out->glyphs[i].parts.texture = gdk_memory_texture_new(
            pending[i].width, pending[i].height, GDK_MEMORY_B8G8R8A8_PREMULTIPLIED, view, stride);
        g_bytes_unref(view);
    }
    g_bytes_unref(page);
    g_free(places);
    return true;
}

void pgtk_packed_clear(PgtkPacked *packed)
{
    for (size_t i = 0; i < packed->len; i++)
        if (packed->glyphs[i].parts.texture)
            g_object_unref(packed->glyphs[i].parts.texture);
    g_free(packed->glyphs);
    if (packed->surface)
        cairo_surface_destroy(packed->surface);
    memset(packed, 0, sizeof *packed);
}

/* ---- the Pango renderer ------------------------------------------------- */

static void draw_glyphs(PangoRenderer *renderer, PangoFont *font, PangoGlyphString *glyphs, int x, int y)
{
    Frame *frame = FRAME;
    if (!frame)
        return;
    GdkRGBA color = part_color(renderer, PANGO_RENDER_PART_FOREGROUND, &frame->color);
    bool drawn = frame_glyphs(frame, pgtk_atlas_shared(), font, glyphs, x, y, color);
    if (!drawn) {
        float units = PANGO_SCALE;
        graphene_point_t offset = GRAPHENE_POINT_INIT((float)x / units, (float)y / units);
        GskRenderNode *node = gsk_text_node_new(font, glyphs, &color, &offset);
        if (node) {
            Op op = {OP_NODE, {0}, 0, 0, {0}, {{0}}, node};
            g_array_append_val(frame->ops, op);
        }
    }
}

static void draw_rectangle(PangoRenderer *renderer, PangoRenderPart part, int x, int y, int width, int height)
{
    Frame *frame = FRAME;
    if (!frame)
        return;
    GdkRGBA color = part_color(renderer, part, &frame->color);
    float units = PANGO_SCALE;
    Op op = {OP_RECT, {0}, 0, 0, color, {{0}}, NULL};
    graphene_rect_init(&op.rect, (float)x / units, (float)y / units, (float)width / units, (float)height / units);
    g_array_append_val(frame->ops, op);
}

static void draw_trapezoid(PangoRenderer *renderer, PangoRenderPart part, double y1, double x11, double x21,
                           double y2, double x12, double x22)
{
    double units = PANGO_SCALE;
    double left = fmin(x11, x12) * units;
    double right = fmax(x21, x22) * units;
    draw_rectangle(renderer, part, pgtk_f64_to_i32(left), pgtk_f64_to_i32(y1 * units),
                   pgtk_f64_to_i32(right - left), pgtk_f64_to_i32((y2 - y1) * units));
}

static void class_init(gpointer klass, gpointer data)
{
    (void)data;
    PangoRendererClass *class_ = klass;
    class_->draw_glyphs = draw_glyphs;
    class_->draw_rectangle = draw_rectangle;
    class_->draw_trapezoid = draw_trapezoid;
}

static PangoRenderer *renderer(void)
{
    static PangoRenderer *instance;
    static bool tried;
    if (!tried) {
        tried = true;
        GType type = g_type_register_static_simple(PANGO_TYPE_RENDERER, "PamAtlasRenderer",
                                                   sizeof(PangoRendererClass), class_init,
                                                   sizeof(PangoRenderer), NULL, 0);
        if (type)
            instance = g_object_new(type, NULL);
    }
    return instance;
}

static graphene_rect_t glyph_rect(const PgtkGlyph *glyph, int32_t x, int32_t y, double origin_x,
                                  double origin_y, double scale)
{
    graphene_rect_t rect;
    graphene_rect_init(&rect, (float)((double)(x + glyph->left) / scale - origin_x),
                       (float)((double)(y + glyph->top) / scale - origin_y),
                       (float)((double)glyph->width / scale), (float)((double)glyph->height / scale));
    return rect;
}

static void paint_glyphs(GtkSnapshot *snapshot, PgtkAtlas *atlas, const Op *ops, size_t len, double origin_x,
                         double origin_y, double scale)
{
    bool any = false;
    graphene_rect_t bounds;
    for (size_t i = 0; i < len; i++) {
        PgtkGlyph *glyph = g_hash_table_lookup(atlas->glyphs, &ops[i].key);
        if (!glyph)
            continue;
        graphene_rect_t rect = glyph_rect(glyph, ops[i].x, ops[i].y, origin_x, origin_y, scale);
        if (!any)
            bounds = rect;
        else
            graphene_rect_union(&bounds, &rect, &bounds);
        any = true;
    }
    if (!any)
        return;
    cairo_t *context = gtk_snapshot_append_cairo(snapshot, &bounds);
    cairo_scale(context, 1.0 / scale, 1.0 / scale);
    for (size_t i = 0; i < len; i++) {
        PgtkGlyph *glyph = g_hash_table_lookup(atlas->glyphs, &ops[i].key);
        if (!glyph || !glyph->page->surface)
            continue;
        double left = (double)(ops[i].x + glyph->left) - origin_x * scale;
        double top = (double)(ops[i].y + glyph->top) - origin_y * scale;
        cairo_save(context);
        cairo_rectangle(context, left, top, glyph->width, glyph->height);
        cairo_clip(context);
        cairo_set_source_surface(context, glyph->page->surface, left - glyph->page_x, top - glyph->page_y);
        if (cairo_status(context) == CAIRO_STATUS_SUCCESS)
            cairo_paint(context);
        cairo_restore(context);
    }
    cairo_destroy(context);
}

bool pgtk_glyphs_draw(GtkSnapshot *snapshot, PangoLayout *layout, const GdkRGBA *color, double origin_x,
                      double origin_y, double phase, int scale_factor, bool software)
{
    PangoRenderer *pango_renderer = renderer();
    if (!pango_renderer)
        return false;
    double scale = (double)CLAMP(scale_factor, 1, 8);
    if (pgtk_atlas_shared()->software != software)
        atlas_reset(software);
    ATLAS->clock += 1;
    Frame frame;
    memset(&frame, 0, sizeof frame);
    frame.origin_x = origin_x;
    frame.origin_y = origin_y;
    frame.phase = phase;
    frame.scale = scale;
    frame.color = *color;
    frame.ops = g_array_new(FALSE, FALSE, sizeof(Op));
    g_array_set_clear_func(frame.ops, op_clear);
    frame.pending = g_array_new(FALSE, FALSE, sizeof(PgtkPending));
    frame.pending_index = g_hash_table_new_full(key_hash, key_equal, g_free, NULL);
    FRAME = &frame;
    pango_renderer_draw_layout(pango_renderer, layout, 0, 0);
    FRAME = NULL;
    PgtkAtlas *atlas = ATLAS;
    PgtkPacked packed;
    if (pgtk_glyph_pack((PgtkPending *)frame.pending->data, frame.pending->len, software, &packed)) {
        pgtk_atlas_add_page(atlas, &packed);
        pgtk_packed_clear(&packed);
    }
    const Op *ops = (const Op *)frame.ops->data;
    size_t index = 0;
    while (index < frame.ops->len) {
        const Op *op = &ops[index];
        if (op->kind == OP_GLYPH && software) {
            size_t run = 0;
            while (index + run < frame.ops->len && ops[index + run].kind == OP_GLYPH)
                run++;
            paint_glyphs(snapshot, atlas, op, run, origin_x, origin_y, scale);
            index += run;
            continue;
        }
        switch (op->kind) {
        case OP_GLYPH: {
            PgtkGlyph *glyph = g_hash_table_lookup(atlas->glyphs, &op->key);
            if (glyph && glyph->texture) {
                graphene_rect_t rect = glyph_rect(glyph, op->x, op->y, origin_x, origin_y, scale);
                gtk_snapshot_append_texture(snapshot, glyph->texture, &rect);
            }
            break;
        }
        case OP_RECT:
            gtk_snapshot_append_color(snapshot, &op->color, &op->rect);
            break;
        case OP_NODE:
            gtk_snapshot_append_node(snapshot, op->node);
            break;
        }
        index += 1;
    }
    pgtk_atlas_enforce_budget(atlas);
    g_array_unref(frame.ops);
    for (guint i = 0; i < frame.pending->len; i++)
        pending_clear(&g_array_index(frame.pending, PgtkPending, i));
    g_array_unref(frame.pending);
    g_hash_table_unref(frame.pending_index);
    return true;
}

void pgtk_glyphs_release(void)
{
    if (ATLAS)
        atlas_reset(false);
}

void pgtk_glyphs_release_if_hidden(void)
{
    GListModel *toplevels = gtk_window_get_toplevels();
    guint count = g_list_model_get_n_items(toplevels);
    bool mapped = false;
    for (guint i = 0; i < count && !mapped; i++) {
        GtkWidget *window = g_list_model_get_item(toplevels, i);
        mapped = gtk_widget_get_mapped(window);
        g_object_unref(window);
    }
    if (!mapped)
        pgtk_glyphs_release();
}

bool pgtk_raster_append(GtkWidget *widget, GtkSnapshot *snapshot, PangoLayout *layout, const GdkRGBA *color,
                        double origin_x, double origin_y, double phase, int scale)
{
    return enabled() && pgtk_glyphs_draw(snapshot, layout, color, origin_x, origin_y, phase, scale,
                                         pgtk_software_rendered(widget));
}

void pgtk_raster_clear(void)
{
    if (enabled())
        pgtk_glyphs_release_if_hidden();
}

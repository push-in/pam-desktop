/* The glyph atlas of glyphs.c, exposed for its tests. */
#ifndef PGTK_GLYPHS_INTERNAL_H
#define PGTK_GLYPHS_INTERNAL_H

#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdint.h>

/* Luminance levels of the tables (Skia: 3 bits). */
#define PGTK_GLYPH_LEVELS 8
/* Upper bound of all atlas pages together. */
#define PGTK_GLYPH_BUDGET_BYTES ((size_t)4 * 1024 * 1024)

enum { PGTK_SPECIAL_BLANK = 1, PGTK_SPECIAL_NATIVE = 2 };

typedef struct {
    uint32_t font;
    uint32_t glyph;
    uint8_t scale;
    /* Quarter-pixel phases: x in bits 0-1, y in bits 2-3. */
    uint8_t phase;
    uint32_t color; /* RGBA, big-endian order */
} PgtkGlyphKey;

typedef struct PgtkGlyphPage {
    int refs;
    uint64_t stamp;
    size_t bytes;
    PgtkGlyphKey *keys;
    size_t keys_len;
    cairo_surface_t *surface; /* Cairo renderer pages only */
} PgtkGlyphPage;

typedef struct {
    GdkTexture *texture; /* NULL for the Cairo renderer */
    int32_t page_x, page_y, left, top, width, height;
    PgtkGlyphPage *page;
} PgtkGlyph;

typedef struct {
    uint64_t clock;
    GHashTable *glyphs;  /* PgtkGlyphKey* -> PgtkGlyph* */
    GHashTable *special; /* gint64* -> PGTK_SPECIAL_* */
    GPtrArray *pages;    /* PgtkGlyphPage* */
    size_t bytes;
    GHashTable *fonts;   /* PangoFont* -> entry */
    bool software;
} PgtkAtlas;

typedef struct {
    PgtkGlyphKey key;
    uint8_t *pixels;
    int32_t left, top, width, height;
} PgtkPending;

typedef struct {
    PgtkGlyphKey key;
    PgtkGlyph parts; /* page unset */
} PgtkPackedGlyph;

typedef struct {
    size_t bytes;
    cairo_surface_t *surface;
    PgtkPackedGlyph *glyphs;
    size_t len;
} PgtkPacked;

const uint8_t (*pgtk_glyph_tables(void))[256];
size_t pgtk_glyph_level(uint32_t red, uint32_t green, uint32_t blue);
void pgtk_glyph_position(double device, int32_t *whole, uint8_t *phase);
PgtkGlyphKey pgtk_glyph_key(uint32_t font, uint32_t glyph, uint8_t scale, uint8_t phase_x,
                            uint8_t phase_y, const uint8_t color[4]);
uint8_t *pgtk_glyph_tint(const uint8_t *coverage, size_t len, const uint8_t color[4]);
PgtkAtlas *pgtk_atlas_new(bool software);
void pgtk_atlas_free(PgtkAtlas *atlas);
PgtkAtlas *pgtk_atlas_shared(void);
const PgtkGlyph *pgtk_atlas_hit(PgtkAtlas *atlas, const PgtkGlyphKey *key);
void pgtk_atlas_add_page(PgtkAtlas *atlas, PgtkPacked *packed);
void pgtk_atlas_enforce_budget(PgtkAtlas *atlas);
bool pgtk_glyph_pack(PgtkPending *pending, size_t len, bool software, PgtkPacked *out);
void pgtk_packed_clear(PgtkPacked *packed);
bool pgtk_glyphs_draw(GtkSnapshot *snapshot, PangoLayout *layout, const GdkRGBA *color,
                      double origin_x, double origin_y, double phase, int scale, bool software);
void pgtk_glyphs_release(void);
void pgtk_glyphs_release_if_hidden(void);

#endif

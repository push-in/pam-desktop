/* Port of the tests of crates/pam-desktop-gtk/src/glyphs.rs. */
#include "../src/gtk_backend.h"
#include "../src/glyphs_internal.h"
#include "test.h"

static const uint8_t BLACK[4] = {0, 0, 0, 255};

void test_glyphs_tables_keep_the_ends_and_thicken_light_text(void)
{
    const uint8_t (*tables)[256] = pgtk_glyph_tables();
    for (int level = 0; level < PGTK_GLYPH_LEVELS; level++) {
        CHECK(tables[level][0] == 0);
        CHECK(tables[level][255] == 255);
    }
    CHECK(tables[PGTK_GLYPH_LEVELS - 1][128] > 140);
    CHECK(tables[0][128] < 128);
}

void test_glyphs_levels_follow_luminance(void)
{
    CHECK(pgtk_glyph_level(0, 0, 0) == 0);
    CHECK(pgtk_glyph_level(255, 255, 255) == PGTK_GLYPH_LEVELS - 1);
    CHECK(pgtk_glyph_level(231, 237, 245) == PGTK_GLYPH_LEVELS - 1);
}

static void check_position(double device, int32_t whole, uint8_t phase)
{
    int32_t w;
    uint8_t p;
    pgtk_glyph_position(device, &w, &p);
    CHECK_MSG(w == whole && p == phase, "position(%g) = (%d, %u)", device, w, p);
}

void test_glyphs_positions_bucket_to_cairo_quarter_pixels(void)
{
    check_position(10.0, 10, 0);
    check_position(10.25, 10, 1);
    check_position(10.5, 10, 2);
    check_position(10.75, 10, 3);
    check_position(10.124, 10, 0);
    check_position(10.13, 10, 1);
    check_position(10.9, 11, 0);
    check_position(-0.3, -1, 3);
}

static bool key_eq(PgtkGlyphKey a, PgtkGlyphKey b)
{
    return a.font == b.font && a.glyph == b.glyph && a.scale == b.scale && a.phase == b.phase &&
           a.color == b.color;
}

void test_glyphs_keys_separate_phase_colour_and_scale(void)
{
    const uint8_t white[4] = {255, 255, 255, 255};
    PgtkGlyphKey key = pgtk_glyph_key(1, 42, 1, 3, 0, BLACK);
    CHECK((key.phase & 3) == 3 && (key.phase >> 2) == 0);
    CHECK(key_eq(key, pgtk_glyph_key(1, 42, 1, 3, 0, BLACK)));
    CHECK(!key_eq(key, pgtk_glyph_key(1, 42, 1, 2, 0, BLACK)));
    CHECK(!key_eq(key, pgtk_glyph_key(1, 42, 1, 3, 1, BLACK)));
    CHECK(!key_eq(key, pgtk_glyph_key(1, 42, 2, 3, 0, BLACK)));
    CHECK(!key_eq(key, pgtk_glyph_key(1, 42, 1, 3, 0, white)));
    CHECK(!key_eq(key, pgtk_glyph_key(2, 42, 1, 3, 0, BLACK)));
}

void test_glyphs_tint_corrects_coverage_for_the_colour(void)
{
    const uint8_t white[4] = {255, 255, 255, 255}, black[4] = {0, 0, 0, 255}, red[4] = {255, 0, 0, 128};
    const uint8_t coverage[3] = {0, 128, 255};
    uint8_t *pixels = pgtk_glyph_tint(coverage, 3, white);
    CHECK(pixels[0] == 0 && pixels[1] == 0 && pixels[2] == 0 && pixels[3] == 0);
    CHECK(pixels[7] > 140);
    CHECK(pixels[8] == 255 && pixels[9] == 255 && pixels[10] == 255 && pixels[11] == 255);
    g_free(pixels);
    const uint8_t half[1] = {128}, full[1] = {255};
    uint8_t *dark = pgtk_glyph_tint(half, 1, black);
    CHECK(dark[3] < 128);
    CHECK(dark[0] == 0 && dark[1] == 0 && dark[2] == 0);
    g_free(dark);
    uint8_t *faded = pgtk_glyph_tint(full, 1, red);
    CHECK(faded[0] == 0 && faded[1] == 0 && faded[2] == 128 && faded[3] == 128);
    g_free(faded);
}

static void page_of(PgtkAtlas *atlas, uint32_t first, uint32_t count)
{
    PgtkPending *pending = g_new0(PgtkPending, count);
    for (uint32_t i = 0; i < count; i++) {
        pending[i].key = pgtk_glyph_key(0, first + i, 1, 0, 0, BLACK);
        pending[i].pixels = g_malloc0(64 * 64 * 4);
        pending[i].left = 0;
        pending[i].top = -64;
        pending[i].width = 64;
        pending[i].height = 64;
    }
    PgtkPacked packed;
    CHECK(pgtk_glyph_pack(pending, count, atlas->software, &packed));
    pgtk_atlas_add_page(atlas, &packed);
    pgtk_packed_clear(&packed);
    for (uint32_t i = 0; i < count; i++)
        g_free(pending[i].pixels);
    g_free(pending);
}

void test_glyphs_pages_pack_glyphs_as_views(void)
{
    PgtkAtlas *atlas = pgtk_atlas_new(false);
    page_of(atlas, 0, 10);
    CHECK(atlas->bytes == 512 * 128 * 4);
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, atlas->glyphs);
    CHECK(g_hash_table_iter_next(&iter, &key, &value));
    PgtkGlyph *glyph = value;
    CHECK(glyph->texture != NULL);
    CHECK(gdk_texture_get_width(glyph->texture) == 64 && gdk_texture_get_height(glyph->texture) == 64);
    CHECK(atlas->pages->len == 1);
    CHECK(((PgtkGlyphPage *)atlas->pages->pdata[0])->surface == NULL);
    pgtk_atlas_free(atlas);
    PgtkAtlas *software = pgtk_atlas_new(true);
    page_of(software, 0, 10);
    cairo_surface_t *surface = ((PgtkGlyphPage *)software->pages->pdata[0])->surface;
    CHECK(surface && cairo_image_surface_get_width(surface) == 512 &&
          cairo_image_surface_get_height(surface) == 128);
    PgtkGlyphKey ninth_key = pgtk_glyph_key(0, 8, 1, 0, 0, BLACK);
    PgtkGlyph *ninth = g_hash_table_lookup(software->glyphs, &ninth_key);
    CHECK(ninth && !ninth->texture);
    CHECK(ninth && ninth->page_x == 0 && ninth->page_y == 64);
    pgtk_atlas_free(software);
}

void test_glyphs_least_recently_drawn_pages_go_over_the_budget(void)
{
    PgtkAtlas *atlas = pgtk_atlas_new(false);
    PgtkGlyphKey second = pgtk_glyph_key(0, 64, 1, 0, 0, BLACK);
    for (uint32_t page = 0; page < 8; page++) {
        atlas->clock += 1;
        page_of(atlas, page * 64, 64);
        if (page >= 1)
            CHECK(pgtk_atlas_hit(atlas, &second) != NULL);
        pgtk_atlas_enforce_budget(atlas);
        CHECK_MSG(atlas->bytes <= PGTK_GLYPH_BUDGET_BYTES, "bound kept: %zu", atlas->bytes);
    }
    PgtkGlyphKey k0 = pgtk_glyph_key(0, 0, 1, 0, 0, BLACK), k7 = pgtk_glyph_key(0, 7 * 64, 1, 0, 0, BLACK);
    CHECK(!g_hash_table_contains(atlas->glyphs, &k0));
    CHECK(g_hash_table_contains(atlas->glyphs, &second));
    CHECK(g_hash_table_contains(atlas->glyphs, &k7));
    size_t bytes = 0, keys = 0;
    for (guint i = 0; i < atlas->pages->len; i++) {
        bytes += ((PgtkGlyphPage *)atlas->pages->pdata[i])->bytes;
        keys += ((PgtkGlyphPage *)atlas->pages->pdata[i])->keys_len;
    }
    CHECK(atlas->bytes == bytes);
    CHECK(g_hash_table_size(atlas->glyphs) == keys);
    pgtk_atlas_free(atlas);
}

void test_glyphs_release_drops_every_page(void)
{
    page_of(pgtk_atlas_shared(), 0, 4);
    pgtk_glyphs_release();
    PgtkAtlas *atlas = pgtk_atlas_shared();
    CHECK(g_hash_table_size(atlas->glyphs) == 0 && atlas->pages->len == 0);
    CHECK(atlas->bytes == 0);
}

static void count_nodes(GskRenderNode *node, int *textures, int *colors, int *cairo_nodes)
{
    switch (gsk_render_node_get_node_type(node)) {
    case GSK_TEXTURE_NODE: (*textures)++; break;
    case GSK_COLOR_NODE: (*colors)++; break;
    case GSK_CAIRO_NODE: (*cairo_nodes)++; break;
    case GSK_CONTAINER_NODE:
        for (guint i = 0; i < gsk_container_node_get_n_children(node); i++)
            count_nodes(gsk_container_node_get_child(node, i), textures, colors, cairo_nodes);
        break;
    default: break;
    }
}

/* glyphs.rs assert_atlas_draws_and_releases (run from the GTK test). */
void assert_atlas_draws_and_releases(void)
{
    GtkWidget *widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_ref_sink(widget);
    PangoLayout *layout = gtk_widget_create_pango_layout(widget, "Atlas text, atlas text");
    GdkRGBA black = {0.1f, 0.1f, 0.1f, 1.0f};
    GtkSnapshot *snapshot = gtk_snapshot_new();
    CHECK(pgtk_glyphs_draw(snapshot, layout, &black, 10.3, 20.0, 0.0, 1, false));
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    CHECK(node != NULL);
    PgtkAtlas *atlas = pgtk_atlas_shared();
    guint glyphs = g_hash_table_size(atlas->glyphs);
    CHECK(glyphs > 0);
    CHECK(atlas->pages->len == 1);
    int textures = 0, colors = 0, cairo_nodes = 0;
    if (node)
        count_nodes(node, &textures, &colors, &cairo_nodes);
    CHECK_MSG(textures >= 18, "one texture node per inked glyph: %d", textures);
    CHECK((int)glyphs < textures);
    if (node)
        gsk_render_node_unref(node);
    snapshot = gtk_snapshot_new();
    pgtk_glyphs_draw(snapshot, layout, &black, 10.3, 20.0, 0.0, 1, false);
    node = gtk_snapshot_free_to_node(snapshot);
    if (node)
        gsk_render_node_unref(node);
    CHECK(pgtk_atlas_shared()->pages->len == 1);
    PangoAttrList *attributes = pango_attr_list_new();
    pango_attr_list_insert(attributes, pango_attr_underline_new(PANGO_UNDERLINE_SINGLE));
    PangoAttribute *background = pango_attr_background_new(0x3535, 0x8484, 0xE4E4);
    background->start_index = 0;
    background->end_index = 5;
    pango_attr_list_insert(attributes, background);
    pango_layout_set_attributes(layout, attributes);
    pango_attr_list_unref(attributes);
    snapshot = gtk_snapshot_new();
    pgtk_glyphs_draw(snapshot, layout, &black, 10.0, 20.0, 0.0, 1, false);
    node = gtk_snapshot_free_to_node(snapshot);
    CHECK(node != NULL);
    textures = colors = cairo_nodes = 0;
    if (node) {
        count_nodes(node, &textures, &colors, &cairo_nodes);
        gsk_render_node_unref(node);
    }
    CHECK_MSG(colors >= 2, "background and underline rectangles: %d", colors);
    snapshot = gtk_snapshot_new();
    pgtk_glyphs_draw(snapshot, layout, &black, 10.0, 20.0, 0.0, 1, true);
    node = gtk_snapshot_free_to_node(snapshot);
    CHECK(node != NULL);
    textures = colors = cairo_nodes = 0;
    if (node) {
        count_nodes(node, &textures, &colors, &cairo_nodes);
        gsk_render_node_unref(node);
    }
    CHECK(textures == 0);
    CHECK(cairo_nodes >= 1);
    atlas = pgtk_atlas_shared();
    CHECK(atlas->software);
    for (guint i = 0; i < atlas->pages->len; i++)
        CHECK(((PgtkGlyphPage *)atlas->pages->pdata[i])->surface != NULL);
    pgtk_glyphs_release_if_hidden();
    atlas = pgtk_atlas_shared();
    CHECK(g_hash_table_size(atlas->glyphs) == 0 && atlas->pages->len == 0 &&
          g_hash_table_size(atlas->fonts) == 0);
    CHECK(atlas->bytes == 0);
    g_object_unref(layout);
    g_object_unref(widget);
}

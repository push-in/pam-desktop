/* Port of the tests of crates/pam-desktop-gtk/src/view.rs. */
#include "../src/gtk_backend.h"
#include "test.h"

#include <math.h>

void test_view_text_tops_snap_half_up_like_chromium(void)
{
    for (int k = 0; k < 64; k++) {
        float top = 790.0f + (float)k / 64.0f;
        float chromium = k >= 32 ? 791.0f : 790.0f;
        CHECK_MSG(pgtk_snap_text_top(top) == chromium, "top %g", top);
    }
    CHECK(pgtk_snap_text_top(-0.5f) == 0.0f);
}

static bool rect_eq(pam_desktop_rect a, pam_desktop_rect b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

void test_view_flattening_skips_what_earlier_siblings_paint(void)
{
    pam_desktop_rect area = {0.0f, 0.0f, 100.0f, 50.0f};
    pam_desktop_rect shadow = {-20.0f, -30.0f, 140.0f, 40.4f};
    GArray *pieces = pgtk_subtract(area, &shadow, 1);
    CHECK(pieces->len == 1 && rect_eq(g_array_index(pieces, pam_desktop_rect, 0),
                                      (pam_desktop_rect){0.0f, 11.0f, 100.0f, 39.0f}));
    g_array_unref(pieces);
    pam_desktop_rect hole = {40.0f, 10.0f, 20.0f, 20.0f};
    pieces = pgtk_subtract(area, &hole, 1);
    CHECK(pieces->len == 4);
    float covered = 0.0f;
    for (guint i = 0; i < pieces->len; i++) {
        pam_desktop_rect piece = g_array_index(pieces, pam_desktop_rect, i);
        covered += piece.width * piece.height;
    }
    CHECK(fabsf(covered - (5000.0f - 400.0f)) < 1e-3f);
    g_array_unref(pieces);
    pam_desktop_rect all = {-1.0f, -1.0f, 102.0f, 52.0f};
    pieces = pgtk_subtract(area, &all, 1);
    CHECK(pieces->len == 0);
    g_array_unref(pieces);
}

static pam_desktop_color rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return (pam_desktop_color){r, g, b, a}; }

void test_view_backdrop_matrix_rounds_to_the_skia_blend(void)
{
    pam_desktop_color fills[4] = {rgba(2, 6, 24, 179), rgba(0, 0, 0, 184), rgba(255, 128, 7, 1), rgba(250, 250, 250, 254)};
    for (int f = 0; f < 4; f++) {
        graphene_matrix_t matrix;
        graphene_vec4_t offset;
        pgtk_skia_over_matrix(fills[f], &matrix, &offset);
        float scale = graphene_matrix_get_value(&matrix, 0, 0);
        float offsets[3] = {graphene_vec4_get_x(&offset), graphene_vec4_get_y(&offset), graphene_vec4_get_z(&offset)};
        for (int under = 0; under <= 255; under++) {
            pam_desktop_color expected = pam_desktop_backdrop_skia_over(fills[f], rgba(under, under, under, 255));
            uint8_t want[3] = {expected.r, expected.g, expected.b};
            for (int channel = 0; channel < 3; channel++) {
                float value = roundf((((float)under / 255.0f) * scale + offsets[channel]) * 255.0f);
                uint8_t stored = pgtk_f32_to_u8(pgtk_clampf(value, 0.0f, 255.0f));
                CHECK_MSG(stored == want[channel], "fill %d over %d", f, under);
            }
        }
        CHECK(graphene_vec4_get_w(&offset) == 1.0f);
    }
    pam_desktop_color blended = pam_desktop_backdrop_skia_over(rgba(2, 6, 24, 179), rgba(0, 0, 0, 255));
    CHECK(blended.r == 1 && blended.g == 4 && blended.b == 17 && blended.a == 255);
}

void test_view_translucent_fills_composite_like_skia(void)
{
    pam_desktop_color page = {0x0C, 0x11, 0x17, 255};
    pam_desktop_color card = pam_desktop_backdrop_skia_over(rgba(29, 41, 61, 102), page);
    CHECK(card.r == 0x13 && card.g == 0x1A && card.b == 0x25);
    pam_desktop_color field = pam_desktop_backdrop_skia_over(rgba(15, 23, 43, 128), card);
    CHECK(field.r == 0x11 && field.g == 0x19 && field.b == 0x28);
}

/* view.rs assert_backdrop_registry (run from the GTK test). */
void assert_backdrop_registry(void)
{
    PamView *root = g_object_ref_sink(pam_view_new());
    PamView *layer = g_object_ref_sink(pam_view_new());
    PamView *backdrop = g_object_ref_sink(pam_view_new());
    gtk_widget_set_parent(GTK_WIDGET(layer), GTK_WIDGET(root));
    gtk_widget_set_parent(GTK_WIDGET(backdrop), GTK_WIDGET(layer));
    CHECK(!pgtk_view_backdrop_inside(GTK_WIDGET(root)));
    pam_desktop_decoration decoration = {0};
    decoration.backdrop_blur = 8.0f;
    pam_view_set_decoration(backdrop, &decoration);
    CHECK(pgtk_view_backdrop_inside(GTK_WIDGET(root)));
    CHECK(pgtk_view_backdrop_inside(GTK_WIDGET(layer)));
    pam_desktop_decoration plain = {0};
    pam_view_set_decoration(backdrop, &plain);
    CHECK(!pgtk_view_backdrop_inside(GTK_WIDGET(root)));
    gtk_widget_unparent(GTK_WIDGET(backdrop));
    gtk_widget_unparent(GTK_WIDGET(layer));
    g_object_unref(backdrop);
    g_object_unref(layer);
    g_object_unref(root);
}

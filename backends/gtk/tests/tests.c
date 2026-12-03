/* Runs the ported tests of crates/pam-desktop-gtk: the plain ones first
   (GTK not initialized, as in Rust's test threads), then the one that needs
   GTK (text::tracked_labels_fit_their_measured_width, which also runs the
   atlas and scrollbar checks). Run it under xvfb-run with WAYLAND_DISPLAY
   unset. */
#include "test.h"

#include <gtk/gtk.h>

int pgtk_test_failures;

#define TESTS(X)                                                   \
    X(aaa_glyph_masks_match_skia)                                  \
    X(aaa_empty_and_degenerate_paths_fill_nothing)                 \
    X(aaa_a_square_is_covered_exactly)                             \
    X(fonts_resolved_lists_become_gtk_css_lists)                   \
    X(fonts_css_font_lists_become_pango_family_lists)              \
    X(fonts_font_assets_reject_escape_and_non_font_files)          \
    X(glyphs_tables_keep_the_ends_and_thicken_light_text)          \
    X(glyphs_levels_follow_luminance)                              \
    X(glyphs_positions_bucket_to_cairo_quarter_pixels)             \
    X(glyphs_keys_separate_phase_colour_and_scale)                 \
    X(glyphs_tint_corrects_coverage_for_the_colour)                \
    X(glyphs_pages_pack_glyphs_as_views)                           \
    X(glyphs_least_recently_drawn_pages_go_over_the_budget)        \
    X(glyphs_release_drops_every_page)                             \
    X(text_line_heights_are_blink_layout_units)                    \
    X(text_faces_are_sized_in_freetype_26_6)                       \
    X(view_text_tops_snap_half_up_like_chromium)                   \
    X(view_flattening_skips_what_earlier_siblings_paint)           \
    X(view_backdrop_matrix_rounds_to_the_skia_blend)               \
    X(view_translucent_fills_composite_like_skia)                  \
    X(share_the_menu_follows_what_is_shared)                       \
    X(system_reads_the_color_scheme_whatever_its_nesting)          \
    X(hotkeys_keys_map_to_keysyms_and_portal_triggers)             \
    PGTK_MORE_TESTS(X)

#define GTK_TESTS(X) PGTK_MORE_GTK_TESTS(X)

#include "tests_more.h"

#define DECLARE(name) void test_##name(void);
TESTS(DECLARE)
GTK_TESTS(DECLARE)

typedef struct {
    const char *name;
    void (*run)(void);
} Test;

#define ENTRY(name) {#name, test_##name},
static const Test PLAIN[] = {TESTS(ENTRY)};
static const Test WITH_GTK[] = {GTK_TESTS(ENTRY){NULL, NULL}};

static int run(const Test *test, const char *filter, int *passed, int *total)
{
    if (filter && !strstr(test->name, filter))
        return 0;
    int before = pgtk_test_failures;
    test->run();
    bool ok = pgtk_test_failures == before;
    printf("test %s ... %s\n", test->name, ok ? "ok" : "FAILED");
    fflush(stdout);
    *passed += ok;
    *total += 1;
    return 1;
}

int main(int argc, char **argv)
{
    const char *filter = argc > 1 ? argv[1] : NULL;
    /* PGTK_TEST_REPEAT=n runs every test n times: a leak of ours grows with
       n, GTK's and fontconfig's one-time caches do not. */
    const char *repeat_text = getenv("PGTK_TEST_REPEAT");
    int repeat = repeat_text && atoi(repeat_text) > 0 ? atoi(repeat_text) : 1;
    int passed = 0, total = 0;
    for (int r = 0; r < repeat; r++)
        for (size_t i = 0; i < sizeof PLAIN / sizeof *PLAIN; i++)
            run(&PLAIN[i], filter, &passed, &total);
    bool needs_gtk = false;
    for (size_t i = 0; WITH_GTK[i].name; i++)
        needs_gtk |= !filter || strstr(WITH_GTK[i].name, filter);
    if (needs_gtk) {
        gtk_init();
        for (int r = 0; r < repeat; r++)
            for (size_t i = 0; WITH_GTK[i].name; i++)
                run(&WITH_GTK[i], filter, &passed, &total);
    }
    printf("test result: %s. %d passed; %d failed\n", passed == total ? "ok" : "FAILED", passed,
           total - passed);
    fflush(stdout); /* LeakSanitizer ends the process with _exit */
    return passed == total ? 0 : 1;
}

/* Port of the tests of crates/pam-desktop-gtk/src/backend.rs and of the GTK
   test text::tracked_labels_fit_their_measured_width with its helpers
   (backend::assert_classic_scrollbar, input::assert_placeholder_fallback,
   text's assert_inline_boxes and assert_tracked_centred_lines…). */
#include "../src/gtk_backend.h"
#include "test.h"

#include <math.h>

#define VECTOR_LIMIT 4096

void test_backend_pictures_shrink_and_drawings_take_the_shown_size(void)
{
    /* A picture is never enlarged. */
    CHECK(pgtk_decode_side(4000, 512, false) == 512);
    CHECK(pgtk_decode_side(100, 512, false) == 0);
    CHECK(pgtk_decode_side(100, 0, false) == 0);
    /* A drawing is rasterized at the size it is shown at. */
    CHECK(pgtk_decode_side(100, 512, true) == 512);
    CHECK(pgtk_decode_side(100, 48, true) == 48);
    CHECK(pgtk_decode_side(100, 0, true) == 200);
    CHECK(pgtk_decode_side(100, 100, true) == 0);
    CHECK(pgtk_decode_side(3000, 0, true) == VECTOR_LIMIT);
}

/* The renderer switches without a GPU, for GTK 4.14 and 4.16+, and the
   settings of the user that they keep. The environment is restored: the
   GTK tests that follow initialize GTK with it. */
static void gpu_environment(const char *renderer, const char *debug, const char *disable)
{
    const char *names[] = {"GSK_RENDERER", "GDK_DEBUG", "GDK_DISABLE"};
    const char *values[] = {renderer, debug, disable};
    for (int i = 0; i < 3; i++) {
        if (values[i])
            g_setenv(names[i], values[i], TRUE);
        else
            g_unsetenv(names[i]);
    }
}

static bool gpu_switches(const char *debug, const char *disable)
{
    const char *got_debug = g_getenv("GDK_DEBUG");
    const char *got_disable = g_getenv("GDK_DISABLE");
    return g_strcmp0(got_debug, debug) == 0 && g_strcmp0(got_disable, disable) == 0;
}

void test_backend_without_a_gpu_gtk_skips_software_gl_and_vulkan(void)
{
    char *saved[3];
    const char *names[] = {"GSK_RENDERER", "GDK_DEBUG", "GDK_DISABLE"};
    for (int i = 0; i < 3; i++)
        saved[i] = g_strdup(g_getenv(names[i]));

    /* GTK 4.16 and later: GDK_DISABLE, nothing in GDK_DEBUG (it warns). */
    gpu_environment(NULL, NULL, NULL);
    pgtk_skip_gpu_stacks(16, false);
    CHECK(gpu_switches(NULL, "gl,vulkan"));
    gpu_environment(NULL, "interactive", NULL);
    pgtk_skip_gpu_stacks(22, false);
    CHECK(gpu_switches("interactive", "gl,vulkan"));
    /* Cairo asked for explicitly still gets the switches. */
    gpu_environment("cairo", NULL, NULL);
    pgtk_skip_gpu_stacks(22, false);
    CHECK(gpu_switches(NULL, "gl,vulkan"));
    /* GTK up to 4.14: GDK_DEBUG=gl-disable, after the user's flags. */
    gpu_environment(NULL, NULL, NULL);
    pgtk_skip_gpu_stacks(14, false);
    CHECK(gpu_switches("gl-disable", NULL));
    gpu_environment(NULL, "interactive", NULL);
    pgtk_skip_gpu_stacks(6, false);
    CHECK(gpu_switches("interactive,gl-disable", NULL));
    /* A GPU, or a choice of the user, changes nothing. */
    gpu_environment(NULL, NULL, NULL);
    pgtk_skip_gpu_stacks(22, true);
    CHECK(gpu_switches(NULL, NULL));
    gpu_environment("ngl", NULL, NULL);
    pgtk_skip_gpu_stacks(22, false);
    CHECK(gpu_switches(NULL, NULL));
    gpu_environment(NULL, NULL, "vulkan");
    pgtk_skip_gpu_stacks(22, false);
    CHECK(gpu_switches(NULL, "vulkan"));
    gpu_environment(NULL, "gl-glx", NULL);
    pgtk_skip_gpu_stacks(14, false);
    CHECK(gpu_switches("gl-glx", NULL));

    gpu_environment(saved[0], saved[1], saved[2]);
    for (int i = 0; i < 3; i++)
        g_free(saved[i]);
}

/* backend.rs assert_classic_scrollbar: a classic (reserved-gutter) thin bar
   is shown only while its content overflows, at Chromium's thin metrics. */
static void assert_classic_scrollbar(void)
{
    pam_desktop_scroll_config config = {
        .enabled = true,
        .shows_indicators = true,
        .has_scrollbar_thickness = true,
        .scrollbar_thickness = 10.0f,
        .has_scrollbar_color = true,
        .scrollbar_color = {255, 255, 255, 20},
        .reserved_gutter = true,
        .thumb_inset = 2.0f,
    };
    GtkScrolledWindow *scrolled = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
    gtk_scrolled_window_set_policy(scrolled, GTK_POLICY_EXTERNAL, GTK_POLICY_AUTOMATIC);
    pgtk_style_scrollbar(scrolled, &config);
    CHECK_MSG(!gtk_scrolled_window_get_overlay_scrolling(scrolled), "a reserved gutter holds a classic bar");
    PamView *content = pam_view_new();
    gtk_scrolled_window_set_child(scrolled, GTK_WIDGET(content));
    GtkWidget *window = gtk_window_new();
    gtk_window_set_child(GTK_WINDOW(window), GTK_WIDGET(scrolled));
    const struct {
        float height;
        bool overflows;
    } cases[] = {{100.0f, false}, {1000.0f, true}};
    for (size_t i = 0; i < 2; i++) {
        pam_view_set_content_size(content, true, (pam_desktop_size){190.0f, cases[i].height});
        int minimum, natural;
        gtk_widget_measure(GTK_WIDGET(scrolled), GTK_ORIENTATION_VERTICAL, 200, &minimum, &natural, NULL, NULL);
        gtk_widget_allocate(GTK_WIDGET(scrolled), 200, 300, -1, NULL);
        GtkWidget *bar = gtk_scrolled_window_get_vscrollbar(scrolled);
        CHECK_MSG(gtk_widget_get_child_visible(bar) == cases[i].overflows, "content %g", cases[i].height);
        if (cases[i].overflows) {
            CHECK_MSG(gtk_widget_get_width(bar) == 10, "thin track %d", gtk_widget_get_width(bar));
            GtkWidget *range = gtk_widget_get_first_child(bar);
            GtkWidget *trough = range ? gtk_widget_get_first_child(range) : NULL;
            GtkWidget *slider = trough ? gtk_widget_get_first_child(trough) : NULL;
            CHECK_MSG(slider != NULL, "slider");
            if (slider) {
                CHECK_MSG(gtk_widget_get_width(slider) == 6, "Chromium's thin thumb %d", gtk_widget_get_width(slider));
                graphene_rect_t bounds;
                bool found = gtk_widget_compute_bounds(slider, bar, &bounds);
                CHECK_MSG(found, "slider bounds");
                CHECK_MSG(found && fabsf(bounds.origin.x - 2.0f) < 0.01f, "thumb inset %g", bounds.origin.x);
            }
        }
    }
    pam_desktop_scroll_config overlay = config;
    overlay.reserved_gutter = false;
    pgtk_style_scrollbar(scrolled, &overlay);
    CHECK_MSG(gtk_scrolled_window_get_overlay_scrolling(scrolled), "scrollbar-gutter: auto overlays the bar");
    gtk_window_destroy(GTK_WINDOW(window));
}

static pam_desktop_input_config input_config_default(void)
{
    return (pam_desktop_input_config){
        .placeholder = {"", 0},
        .font = {.family = {"", 0}, .size = 14.0f, .weight = 400, .features = {"", 0}},
        .align = PAM_DESKTOP_TEXT_ALIGN_START,
        .vertical = PAM_DESKTOP_VERTICAL_CENTER,
        .editable = true,
        .enabled = true,
        .capitalization = PAM_DESKTOP_CAPITALIZATION_SENTENCES,
        .spellcheck = true,
    };
}

static bool placeholder_color(PamView *container, pam_desktop_color *out)
{
    PgtkTextState *text = pam_view_state(container)->text;
    if (!text || text->content.block.run_count == 0 || !text->content.block.runs[0].has_color)
        return false;
    *out = text->content.block.runs[0].color;
    return true;
}

static bool same_color(pam_desktop_color a, pam_desktop_color b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/* input.rs assert_placeholder_fallback. */
static void assert_placeholder_fallback(void)
{
    PamView *container = g_object_ref_sink(pam_view_new());
    pam_desktop_input_config config = input_config_default();
    config.placeholder = (pam_desktop_str){"Buscar", 6};
    config.has_color = true;
    config.color = (pam_desktop_color){255, 255, 255, 255};
    pgtk_input_show_placeholder(container, &config, true);
    pam_desktop_color color;
    CHECK(placeholder_color(container, &color) && same_color(color, (pam_desktop_color){255, 255, 255, 115}));
    pam_desktop_input_config authored = config;
    authored.has_placeholder_color = true;
    authored.placeholder_color = (pam_desktop_color){98, 113, 132, 255};
    pgtk_input_show_placeholder(container, &authored, true);
    CHECK(placeholder_color(container, &color) && same_color(color, (pam_desktop_color){98, 113, 132, 255}));
    /* A multi-line hint sits in the text's CSS line box. */
    pam_desktop_input_config boxed = authored;
    boxed.has_line_height = true;
    boxed.line_height = 24.0f;
    pgtk_input_show_placeholder(container, &boxed, true);
    PgtkTextState *text = pam_view_state(container)->text;
    CHECK(text && text->content.block.line_height == 24.0f);
    g_object_unref(container);
}

void assert_backdrop_registry(void);
void assert_atlas_draws_and_releases(void);

static pam_desktop_str str(const char *text) { return (pam_desktop_str){text, strlen(text)}; }

static pam_desktop_text_run text_run(const char *text, float size, uint16_t weight, float letter_spacing)
{
    return (pam_desktop_text_run){
        .text = str(text),
        .font = {.family = str("DejaVu Sans"), .size = size, .weight = weight, .features = str("")},
        .letter_spacing = letter_spacing,
    };
}

static PangoLayout *test_layout(GtkWidget **widget)
{
    *widget = g_object_ref_sink(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
    PangoLayout *layout = gtk_widget_create_pango_layout(*widget, NULL);
    pgtk_text_use_subpixel_positions(layout);
    return layout;
}

static float pos_x(PangoLayout *layout, int index)
{
    PangoRectangle pos;
    pango_layout_index_to_pos(layout, index, &pos);
    return (float)pos.x / (float)PANGO_SCALE;
}

/* text.rs assert_tracked_centred_lines_keep_the_css_trailing_spacing. */
static void assert_tracked_centred_lines(void)
{
    GtkWidget *widget;
    PangoLayout *layout = test_layout(&widget);
    pam_desktop_text_run run = text_run("SEM IMAGEM", 12.0f, 700, 2.16f);
    pam_desktop_text_block start = {.runs = &run, .run_count = 1, .align = PAM_DESKTOP_TEXT_ALIGN_START};
    pgtk_text_configure(layout, &start);
    pgtk_text_set_width(layout, INFINITY);
    PangoRectangle logical;
    pango_layout_get_extents(layout, NULL, &logical);
    float css_width = (float)logical.width / (float)PANGO_SCALE + 2.16f;
#define FIRST_X(block, width)                                                                                \
    (pgtk_text_configure(layout, (block)), pgtk_text_set_width(layout, (width)),                             \
     pos_x(layout, 0) + pgtk_text_alignment_shift(block))
    float left = FIRST_X(&start, 158.0f);
    const struct {
        pam_desktop_text_align align;
        float share;
    } cases[] = {{PAM_DESKTOP_TEXT_ALIGN_CENTER, 0.5f}, {PAM_DESKTOP_TEXT_ALIGN_END, 1.0f}};
    for (size_t i = 0; i < 2; i++) {
        pam_desktop_text_block block = start;
        block.align = cases[i].align;
        float moved = FIRST_X(&block, 158.0f) - left;
        float css = (158.0f - css_width) * cases[i].share;
        CHECK_MSG(fabsf(moved - css) < 0.05f, "%d: %g vs CSS %g", cases[i].align, moved, css);
    }
#undef FIRST_X
    g_object_unref(layout);
    g_object_unref(widget);
}

/* text.rs assert_inline_boxes: `a <kbd>Ctrl</kbd> b`. */
static void assert_inline_boxes(PangoLayout *layout)
{
    pam_desktop_text_run runs[3] = {text_run("a ", 14.0f, 400, 0.0f), text_run("Ctrl", 14.0f, 400, 0.0f),
                                    text_run(" b", 14.0f, 400, 0.0f)};
    pam_desktop_text_block plain = {.runs = runs, .run_count = 3};
    pam_desktop_inline_box box = {
        .run_start = 1,
        .run_end = 2,
        .padding = {1.0f, 6.0f, 1.0f, 6.0f},
        .border = {1.0f, 1.0f, 2.0f, 1.0f},
        .has_border_color = true,
        .border_color = {255, 255, 255, 255},
        .radius = 4.0f,
        .has_background = true,
        .background = {0, 0, 0, 255},
    };
    pam_desktop_text_block boxed = plain;
    boxed.boxes = &box;
    boxed.box_count = 1;
    float without = pgtk_text_measure(layout, &plain, INFINITY).width;
    float with = pgtk_text_measure(layout, &boxed, INFINITY).width;
    CHECK_MSG(fabsf(with - without - 14.0f) <= 1.0f, "%g -> %g", without, with);

    pgtk_text_configure(layout, &boxed);
    pgtk_text_set_width(layout, INFINITY);
    GArray *fragments = pgtk_text_box_fragments(layout, &boxed);
    CHECK(fragments->len == 1);
    PgtkFragment fragment = fragments->len ? g_array_index(fragments, PgtkFragment, 0) : (PgtkFragment){0};
    g_array_unref(fragments);
    pam_desktop_rect rect = fragment.rect;
    pgtk_text_configure(layout, &plain);
    float ctrl_start = pos_x(layout, 2);
    float ctrl_end = pos_x(layout, 6);
    pgtk_text_configure(layout, &boxed);
    CHECK_MSG(fabsf(rect.x - ctrl_start) < 0.5f, "box at %g for %g", rect.x, ctrl_start);
    CHECK_MSG(fabsf(rect.width - (ctrl_end - ctrl_start + 14.0f)) < 0.5f, "box %g", rect.width);
    const float *widths = fragment.decoration.border.widths;
    CHECK(rect.height > 14.0f && widths[0] == 1.0f && widths[1] == 1.0f && widths[2] == 1.0f && widths[3] == 2.0f);

    /* The text after the box starts after its trailing edge. */
    pam_desktop_spacer_map map = pam_desktop_text_block_spacer_map(&boxed);
    const char *text = pango_layout_get_text(layout);
    int b_byte = (int)pgtk_text_byte_offset(text, strlen(text), pam_desktop_spacer_map_layout_index(&map, 7, true));
    float b = pos_x(layout, b_byte);
    CHECK_MSG(b >= rect.x + rect.width, "' b' at %g", b);
    /* Hit-testing the padding lands on the box edge, the text on its own
       characters, in paragraph offsets. */
    CHECK(pgtk_text_index_at(layout, &map, rect.x + 2.0f, 8.0f) == 2);
    CHECK(pgtk_text_index_at(layout, &map, rect.x + rect.width - 1.0f, 8.0f) == 6);
    CHECK(pgtk_text_index_at(layout, &map, b + 40.0f, 8.0f) == 8);
    pgtk_text_set_selection(layout, &boxed, true, 0, 8);
    pam_desktop_spacer_map_free(&map);

    /* A fixed line height is not grown by the edges, on any line. */
    pam_desktop_text_block tall = boxed;
    tall.line_height = 20.4f;
    float one_line = pgtk_text_measure(layout, &tall, INFINITY).height;
    CHECK_MSG(fabsf(one_line - 20.4f) < 0.01f, "height %g", one_line);
    pam_desktop_text_metrics wrapped = pgtk_text_measure(layout, &tall, ctrl_end - ctrl_start + 16.0f);
    CHECK_MSG(fabsf(wrapped.height - 20.4f * (float)wrapped.line_count) < 0.05f, "%u lines, height %g",
              (unsigned)wrapped.line_count, wrapped.height);

    /* Narrow: the line breaks after "a ", the leading edge stays with "Ctrl". */
    pgtk_text_configure(layout, &boxed);
    pgtk_text_set_width(layout, ctrl_end - ctrl_start + 16.0f);
    GSList *lines = pango_layout_get_lines_readonly(layout);
    guint count = g_slist_length(lines);
    CHECK_MSG(count >= 2, "%u lines", count);
    if (count >= 2)
        CHECK(pango_layout_line_get_start_index(g_slist_nth_data(lines, 1)) == 2);
    fragments = pgtk_text_box_fragments(layout, &boxed);
    CHECK(fragments->len == 1);
    if (fragments->len == 1) {
        PgtkFragment first = g_array_index(fragments, PgtkFragment, 0);
        CHECK(fabsf(first.rect.x) < 0.5f && first.rect.y > 10.0f);
    }
    g_array_unref(fragments);
}

static void count_state(void *data, pam_desktop_window_state state) { (*(int *)data)++; }

void test_text_tracked_labels_fit_their_measured_width(void)
{
    assert_backdrop_registry();
    assert_classic_scrollbar();
    assert_placeholder_fallback();
    assert_atlas_draws_and_releases();
    assert_tracked_centred_lines();
    /* Transparent widgets stay pickable (CSS opacity does not hit-test). */
    GtkWidget *probe = g_object_ref_sink(gtk_button_new());
    gtk_widget_set_opacity(probe, (double)pgtk_pickable_opacity(0.0f));
    CHECK(gtk_widget_get_opacity(probe) > 0.0 && gtk_widget_get_opacity(probe) < 0.005);
    CHECK(pgtk_pickable_opacity(0.5f) == 0.5f);
    g_object_unref(probe);
    GtkWidget *widget;
    PangoLayout *layout = test_layout(&widget);
    const struct {
        const char *label;
        float size, tracking;
    } labels[] = {
        {"POS", 9.0f, 1.62f},
        {"SYNC", 9.0f, 1.62f},
        {"POINT OF SALE TERMINAL", 11.52f, 1.3824f},
        {"CRÉDITO", 10.88f, 0.8704f},
        {"DÉBITO", 10.88f, 0.8704f},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(labels); i++) {
        pam_desktop_text_run run = text_run(labels[i].label, labels[i].size, 800, labels[i].tracking);
        pam_desktop_text_block block = {.runs = &run, .run_count = 1};
        pam_desktop_text_metrics metrics = pgtk_text_measure(layout, &block, 314.0f);
        pgtk_text_configure(layout, &block);
        pgtk_text_set_width(layout, metrics.width);
        CHECK_MSG(pango_layout_get_line_count(layout) == 1, "%s at %g", labels[i].label, metrics.width);
    }

    /* Fractional CSS line heights keep their exact height. */
    pam_desktop_text_run dashboard = text_run("Dashboard", 12.8f, 600, 0.0f);
    pam_desktop_text_block block = {.runs = &dashboard, .run_count = 1, .line_height = 19.2f};
    pam_desktop_text_metrics metrics = pgtk_text_measure(layout, &block, 314.0f);
    /* 19.2px is 19.203125 in Chromium (rounded to 1/64 px). */
    CHECK_MSG(fabsf(metrics.height - 19.203125f) < 0.001f, "height %g", metrics.height);

    /* Subpixel advances match Chromium: "R$ 37,50" in bold 18px is 89.59px. */
    pam_desktop_text_run price = text_run("R$ 37,50", 18.0f, 900, 0.0f);
    block = (pam_desktop_text_block){.runs = &price, .run_count = 1};
    metrics = pgtk_text_measure(layout, &block, 314.0f);
    CHECK_MSG(metrics.width <= 90.0f, "width %g", metrics.width);
    assert_inline_boxes(layout);
    /* A smaller kbd with its own CSS line height inside a taller line keeps
       the paragraph's line box. */
    pam_desktop_text_run text = text_run("Busque o cliente ", 12.16f, 400, 0.0f);
    text.font.family = str("DejaVu Sans");
    pam_desktop_text_run key = text_run("Ctrl", 11.0f, 600, 0.0f);
    pam_desktop_text_run kbd_runs[3] = {text, key, text};
    pam_desktop_inline_box kbd_box = {
        .run_start = 1,
        .run_end = 2,
        .padding = {1.0f, 6.0f, 1.0f, 6.0f},
        .border = {1.0f, 1.0f, 2.0f, 1.0f},
        .line_height = 15.4f,
    };
    pam_desktop_text_block kbd = {.runs = kbd_runs, .run_count = 3, .boxes = &kbd_box, .box_count = 1,
                                  .line_height = 20.4f};
    float height = pgtk_text_measure(layout, &kbd, INFINITY).height;
    CHECK_MSG(fabsf(height - 20.4f) < 0.01f, "kbd line %g", height);
    /* The same kbd as a CSS inline-block in a 17.024px paragraph: its padding
       and border grow the line to 20.4px and its baseline sits 13px below
       the line top, like Blink. */
    pam_desktop_inline_box inline_block = kbd_box;
    inline_block.line_height = 15.4f;
    inline_block.inline_block = true;
    block = kbd;
    block.boxes = &inline_block;
    block.line_height = 17.024f;
    height = pgtk_text_measure(layout, &block, INFINITY).height;
    CHECK_MSG(fabsf(height - 20.4f) < 0.05f, "inline-block line %g", height);
    float baseline = (float)pango_layout_get_baseline(layout) / (float)PANGO_SCALE +
                     pgtk_text_baseline_shift(layout, &block);
    CHECK_MSG(baseline == 13.0f, "inline-block baseline %g", baseline);
    g_object_unref(layout);
    g_object_unref(widget);

    /* A fresh id when PGTK_TEST_REPEAT runs this again: GTK keeps the last
       application exported until its main loop runs. */
    static int runs;
    char *id = runs++ ? g_strdup_printf("com.pamdesktop.gtk-window-state-test.r%d", runs)
                      : g_strdup("com.pamdesktop.gtk-window-state-test");
    GtkApplication *app = gtk_application_new(id, G_APPLICATION_FLAGS_NONE);
    g_free(id);
    GError *error = NULL;
    CHECK_MSG(g_application_register(G_APPLICATION(app), NULL, &error), "register isolated test application: %s",
              error ? error->message : "");
    g_clear_error(&error);
    GtkWidget *window = gtk_application_window_new(app);
    int state_changes = 0;
    pgtk_watch_toplevel_state(GTK_WINDOW(window), count_state, &state_changes, NULL);
    gtk_widget_realize(window);
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
    CHECK_MSG(surface && GDK_IS_TOPLEVEL(surface), "realized application window has a GDK toplevel");
    if (surface && GDK_IS_TOPLEVEL(surface))
        g_object_notify(G_OBJECT(surface), "state");
    CHECK_MSG(state_changes == 1, "GDK state notification is forwarded (%d)", state_changes);
    gtk_widget_unrealize(window);
    gtk_window_destroy(GTK_WINDOW(window));
    g_object_unref(app);
}

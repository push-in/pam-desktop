/* Unit tests of the AppKit backend in C: the Rust crate's #[test]s
 * (capture.rs, image.rs, fonts.rs, glyphs.rs, text.rs, media.rs), same
 * names and assertions, plus a check of the vtable. */
#import "../src/appkit.h"
#import "../src/capture.h"
#import "../src/fonts.h"
#import "../src/glyphs.h"
#import "../src/image.h"
#import "../src/media.h"
#import "../src/text.h"

#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

/* The tests run without a runtime. */
bool pam_desktop_runtime_busy(void) { return true; }

static int failures;

#define CHECK(cond)                                                                                                \
    do {                                                                                                           \
        if (!(cond)) {                                                                                             \
            fprintf(stderr, "  %s:%d: %s\n", __FILE__, __LINE__, #cond);                                          \
            failures++;                                                                                            \
        }                                                                                                          \
    } while (0)

/* ---- capture.rs ---------------------------------------------------------------- */

static void input_scripts_read_like_xdotool_recipes(void)
{
    pab_input_step *steps = NULL;
    size_t count =
        capture_parse_input("click:307,294; sleep:0.7;move:1199, 799;bogus;click:1;scroll:600,400,-40", &steps);
    CHECK(count == 4);
    if (count == 4) {
        CHECK(steps[0].kind == PAB_STEP_CLICK && steps[0].x == 307.0 && steps[0].y == 294.0);
        CHECK(steps[1].kind == PAB_STEP_SLEEP && steps[1].value == 0.7);
        CHECK(steps[2].kind == PAB_STEP_MOVE && steps[2].x == 1199.0 && steps[2].y == 799.0);
        CHECK(steps[3].kind == PAB_STEP_SCROLL && steps[3].x == 600.0 && steps[3].y == 400.0 &&
              steps[3].value == -40.0);
    }
    free(steps);
}

/* ---- image.rs ------------------------------------------------------------------ */

static bool svg(const char *text) { return image_is_svg((const uint8_t *)text, strlen(text)); }

static void svg_documents_are_recognised_by_their_root(void)
{
    CHECK(svg("<svg xmlns=\"http://www.w3.org/2000/svg\"/>"));
    CHECK(svg("\xEF\xBB\xBF  <?xml version=\"1.0\"?>\n<!-- logo -->\n<svg/>"));
    CHECK(svg("<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\" \"\">\n<svg/>"));
    CHECK(!image_is_svg((const uint8_t *)"\x89PNG\r\n\x1a\n", 8));
    CHECK(!svg("<?xml version=\"1.0\"?><plist/>"));
    CHECK(!svg(""));
}

static bool svg_at(double w, double h, bool has, uint32_t max, double ew, double eh)
{
    double ow = -1, oh = -1;
    return image_svg_pixels(w, h, has, max, &ow, &oh) && ow == ew && oh == eh;
}

static void svg_is_drawn_at_the_size_it_is_shown_at(void)
{
    /* The larger side takes the wanted size; the ratio is kept. */
    CHECK(svg_at(24.0, 12.0, true, 96, 96.0, 48.0));
    /* Unknown: twice the natural size. */
    CHECK(svg_at(24.0, 24.0, false, 0, 48.0, 48.0));
    CHECK(svg_at(24.0, 24.0, true, 0, 48.0, 48.0));
    /* Never larger than the limit. */
    CHECK(svg_at(8000.0, 4000.0, false, 0, 4096.0, 2048.0));
    double ow, oh;
    CHECK(!image_svg_pixels(0.0, 10.0, true, 64, &ow, &oh));
}

/* ---- fonts.rs ------------------------------------------------------------------ */

static void write_file(const char *path)
{
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs("test", file);
        fclose(file);
    }
}

static void font_assets_stay_inside_the_root(void)
{
    char made[512], path[1024];
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    snprintf(made, sizeof made, "%s/pam-appkit-fonts-%d", tmp, (int)getpid());
    mkdir(made, 0700);
    snprintf(path, sizeof path, "%s/font.ttf", made);
    write_file(path);
    snprintf(path, sizeof path, "%s/secret.txt", made);
    write_file(path);
    char *root = realpath(made, NULL);
    CHECK(root != NULL);
    if (!root)
        return;
    char *found = fonts_asset_path(root, "asset://font.ttf");
    snprintf(path, sizeof path, "%s/font.ttf", root);
    CHECK(found && !strcmp(found, path));
    free(found);
    const char *refused[] = {"asset://../font.ttf", "asset:///font.ttf", "asset://secret.txt", "asset://font.ttf?x"};
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        char *asset = fonts_asset_path(root, refused[i]);
        if (asset)
            fprintf(stderr, "  accepted %s\n", refused[i]);
        CHECK(asset == NULL);
        free(asset);
    }
    snprintf(path, sizeof path, "%s/font.ttf", root);
    unlink(path);
    snprintf(path, sizeof path, "%s/secret.txt", root);
    unlink(path);
    rmdir(root);
    free(root);
}

/* ---- glyphs.rs ----------------------------------------------------------------- */

static void correcting_tables_keep_the_ends(void)
{
    uint8_t table[256] = {0};
    for (uint32_t level = 0; level < 8; level++) {
        glyphs_correcting_table(table, (level << 5) | (level << 2) | (level >> 1));
        CHECK(table[0] == 0);
        CHECK(table[255] == 255);
    }
    /* Dark text (level 0) thins the mask, light text thickens it. */
    glyphs_correcting_table(table, 0);
    CHECK(table[128] < 128);
    glyphs_correcting_table(table, 255);
    CHECK(table[128] > 128);
}

static void pow2_undoes_the_smoothing_gamma(void)
{
    CHECK(glyphs_pow2(0) == 0);
    CHECK(glyphs_pow2(255) == 255);
    CHECK(glyphs_pow2(128) == 64);
}

/* ---- text.rs ------------------------------------------------------------------- */

static pam_desktop_text_run run(const char *text)
{
    return (pam_desktop_text_run){
        .text = pab_lit(text),
        .font = {.family = pab_lit("Helvetica"), .size = 14.0f, .weight = 400, .features = pab_lit("")},
    };
}

/* `a <kbd>Ctrl</kbd> b`: the box's horizontal padding and border push the
   neighbours, keep the line height, and are not characters of the
   paragraph for hit testing. */
static void inline_boxes_take_their_edges_in_the_line(void)
{
    pam_desktop_text_run runs[] = {run("a "), run("Ctrl"), run(" b")};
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
    pam_desktop_text_metrics without = [[[PABParagraph alloc] initWithBlock:&plain] measure:INFINITY];
    PABParagraph *paragraph = [[PABParagraph alloc] initWithBlock:&boxed];
    pam_desktop_text_metrics with = [paragraph measure:INFINITY];
    if (!(fabsf(with.width - without.width - 14.0f) <= 1.0f))
        fprintf(stderr, "  %g -> %g\n", without.width, with.width);
    CHECK(fabsf(with.width - without.width - 14.0f) <= 1.0f);
    CHECK(with.height == without.height);
    CHECK(with.line_count == 1);
    /* Far right is the end of the paragraph (8 characters), not of the
       laid-out string (10 with the two spacers). */
    CHECK([paragraph indexAt:INFINITY point:CGPointMake(1000.0, 5.0)] == 8);
    CHECK([paragraph indexAt:INFINITY point:CGPointMake(0.0, 5.0)] == 0);
}

/* CSS `overflow-wrap: normal`: a word wider than the column overflows it on
   a line of its own instead of being cut between characters; `break-all`
   still cuts it. */
static void words_wider_than_the_column_are_not_broken(void)
{
    pam_desktop_text_run sentence = run("Disponíveis para este"), word_run = run("Disponíveis");
    pam_desktop_text_block block = {.runs = &sentence, .run_count = 1};
    pam_desktop_text_block word_block = {.runs = &word_run, .run_count = 1};
    pam_desktop_text_metrics word = [[[PABParagraph alloc] initWithBlock:&word_block] measure:INFINITY];
    float narrow = word.width / 2.0f;
    pam_desktop_text_metrics metrics = [[[PABParagraph alloc] initWithBlock:&block] measure:narrow];
    CHECK(metrics.line_count == 3);
    CHECK(metrics.width <= narrow);
    pam_desktop_text_block char_block = block;
    char_block.wrap = PAM_DESKTOP_TEXT_WRAP_CHAR;
    pam_desktop_text_metrics char_wrapped = [[[PABParagraph alloc] initWithBlock:&char_block] measure:narrow];
    CHECK(char_wrapped.line_count > 3);
}

/* Baselines sit where Chromium puts them: whole pixels, ascent rounded and
   `floor(half-leading)` above, whatever the fractional line height. */
static void baselines_follow_chromium(void)
{
    const float heights[] = {0.0f, 13.5f, 17.024f, 18.4f, 24.0f};
    for (size_t i = 0; i < 5; i++) {
        float line_height = heights[i];
        pam_desktop_text_run hxg = run("Hxg");
        pam_desktop_text_block block = {.runs = &hxg, .run_count = 1, .line_height = line_height};
        PABParagraph *paragraph = [[PABParagraph alloc] initWithBlock:&block];
        NSFont *font = text_font(&hxg.font);
        float ascent = (float)round(font.ascender), descent = (float)round(-font.descender);
        float expected = ascent + (line_height > 0.0f ? floorf((line_height - ascent - descent) / 2.0f) : 0.0f);
        float baseline = [paragraph measure:INFINITY].first_baseline + [paragraph baselineShift:INFINITY];
        if (!(fabsf(baseline - expected) < 0.001f))
            fprintf(stderr, "  %g: %g != %g\n", line_height, baseline, expected);
        CHECK(fabsf(baseline - expected) < 0.001f);
        CHECK(baseline - truncf(baseline) == 0.0f);
    }
}

/* Lines 18.5625 px apart are drawn from the pixel of each exact top (round
   half up), like Blink: 0, 19, 37 from a whole-pixel top and 0, 18, 37 from
   a top 0.4 px above its snapped pixel. */
static void lines_snap_like_blink(void)
{
    pam_desktop_text_run lines = run("one\ntwo\nthree");
    pam_desktop_text_block block = {.runs = &lines, .run_count = 1, .line_height = 18.5625f};
    PABParagraph *paragraph = [[PABParagraph alloc] initWithBlock:&block];
    const float phases[] = {0.0f, -0.4f};
    const double expected[2][3] = {{0.0, 19.0, 37.0}, {0.0, 18.0, 37.0}};
    for (size_t p = 0; p < 2; p++) {
        [paragraph setLinePhase:phases[p] scale:1.0f];
        NSArray<NSNumber *> *tops = [paragraph snappedLineTops];
        bool same = tops.count == 3;
        for (NSUInteger i = 0; same && i < 3; i++)
            same = tops[i].doubleValue == expected[p][i];
        if (!same)
            fprintf(stderr, "  phase %g: %s\n", phases[p], tops.description.UTF8String);
        CHECK(same);
    }
}

/* An inline-block taller than the line grows its own line only: the next
   line keeps the block's line height, like CSS line boxes. */
static void inline_blocks_grow_only_their_line(void)
{
    pam_desktop_text_run runs[] = {run("a "), run("Ctrl"), run(" b\nlast")};
    pam_desktop_inline_box box = {
        .run_start = 1,
        .run_end = 2,
        .padding = {2.0f, 6.0f, 2.0f, 6.0f},
        .border = {1.0f, 1.0f, 1.0f, 1.0f},
        .radius = 4.0f,
        .line_height = 20.0f,
        .inline_block = true,
    };
    pam_desktop_text_block block = {.runs = runs, .run_count = 3, .boxes = &box, .box_count = 1, .line_height = 20.0f};
    pam_desktop_text_metrics metrics = [[[PABParagraph alloc] initWithBlock:&block] measure:INFINITY];
    CHECK(metrics.line_count == 2);
    CHECK(metrics.height == 26.0f + 20.0f);
}

/* ---- media.rs ------------------------------------------------------------------ */

static bool rect_is(pam_desktop_rect r, float x, float y, float w, float h)
{
    return r.x == x && r.y == y && r.width == w && r.height == h;
}

static void a_small_video_keeps_its_size_only_under_center_and_repeat(void)
{
    pam_desktop_size bounds = {400.0f, 300.0f}, small = {200.0f, 100.0f}, large = {800.0f, 600.0f}, zero = {0, 0};
    CHECK(rect_is(surface_frame(bounds, PAM_DESKTOP_IMAGE_FIT_CENTER, small), 100, 100, 200, 100));
    CHECK(rect_is(surface_frame(bounds, PAM_DESKTOP_IMAGE_FIT_REPEAT, small), 100, 100, 200, 100));
    /* A larger video is scaled down by the layer, in the whole box. */
    CHECK(rect_is(surface_frame(bounds, PAM_DESKTOP_IMAGE_FIT_CENTER, large), 0, 0, 400, 300));
    CHECK(rect_is(surface_frame(bounds, PAM_DESKTOP_IMAGE_FIT_CONTAIN, small), 0, 0, 400, 300));
    CHECK(rect_is(surface_frame(bounds, PAM_DESKTOP_IMAGE_FIT_COVER, small), 0, 0, 400, 300));
    /* Until the size of the video is known it has the box. */
    CHECK(rect_is(surface_frame(bounds, PAM_DESKTOP_IMAGE_FIT_CENTER, zero), 0, 0, 400, 300));
}

/* ---- backend.m ----------------------------------------------------------------- */

static void the_vtable_is_complete(void)
{
    const pam_desktop_backend_vtable *v = &PAM_DESKTOP_APPKIT_VTABLE;
    CHECK(v->abi_version == PAM_DESKTOP_BACKEND_ABI_VERSION);
    CHECK(v->size == sizeof *v);
    void *const *entries = (void *const *)((const char *)v + offsetof(pam_desktop_backend_vtable, set_asset_root));
    size_t count = (sizeof *v - offsetof(pam_desktop_backend_vtable, set_asset_root)) / sizeof(void *);
    CHECK(count == 62);
    for (size_t i = 0; i < count; i++)
        CHECK(entries[i] != NULL);
}

int main(void)
{
    struct {
        const char *name;
        void (*run)(void);
    } tests[] = {
#define T(name) {#name, name}
        T(input_scripts_read_like_xdotool_recipes),
        T(svg_documents_are_recognised_by_their_root),
        T(svg_is_drawn_at_the_size_it_is_shown_at),
        T(font_assets_stay_inside_the_root),
        T(correcting_tables_keep_the_ends),
        T(pow2_undoes_the_smoothing_gamma),
        T(inline_boxes_take_their_edges_in_the_line),
        T(words_wider_than_the_column_are_not_broken),
        T(baselines_follow_chromium),
        T(lines_snap_like_blink),
        T(inline_blocks_grow_only_their_line),
        T(a_small_video_keeps_its_size_only_under_center_and_repeat),
        T(the_vtable_is_complete),
#undef T
    };
    size_t total = sizeof tests / sizeof *tests, passed = 0;
    @autoreleasepool {
        [NSApplication sharedApplication];
        for (size_t i = 0; i < total; i++) {
            int before = failures;
            @autoreleasepool {
                tests[i].run();
            }
            bool ok = failures == before;
            passed += ok;
            fprintf(stderr, "%s %s\n", ok ? "ok  " : "FAIL", tests[i].name);
        }
    }
    fprintf(stderr, "%zu/%zu passed\n", passed, total);
    return passed == total ? 0 : 1;
}

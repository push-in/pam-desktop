/* Unit tests of the C Win32 backend, run under Wine (make test) and on
 * Windows. The first ones are the Rust crate's own tests (fonts.rs,
 * scene.rs, inline_boxes.rs, text.rs, svg.rs), then checks of the C port
 * itself: geometry, Rust float casts, the vtable, text measuring through
 * DirectWrite and a full window render through Direct2D. */
#include "w32.h"

#include <stdio.h>

static int failures, checks;

#define CHECK(cond)                                                                                                \
    do {                                                                                                           \
        checks++;                                                                                                  \
        if (!(cond)) {                                                                                             \
            failures++;                                                                                            \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);                               \
        }                                                                                                          \
    } while (0)
#define CHECK_F(a, b)                                                                                              \
    do {                                                                                                           \
        float a_ = (a), b_ = (b);                                                                                  \
        checks++;                                                                                                  \
        if (!(a_ == b_)) {                                                                                         \
            failures++;                                                                                            \
            fprintf(stderr, "%s:%d: %s = %.9g, expected %.9g\n", __FILE__, __LINE__, #a, a_, b_);                 \
        }                                                                                                          \
    } while (0)

static pam_desktop_str S(const char *text) { return (pam_desktop_str){text, strlen(text)}; }

/* ---- fonts.rs: font_assets_stay_inside_the_root ---- */
static void write_file(const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");
    fputs(text, file);
    fclose(file);
}

static void test_font_assets_stay_inside_the_root(void)
{
    char temp[MAX_PATH], root[MAX_PATH + 64], path[MAX_PATH + 128];
    GetTempPathA(sizeof temp, temp);
    snprintf(root, sizeof root, "%spam-win32-fonts-%lu", temp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(root, NULL);
    snprintf(path, sizeof path, "%s\\fonts", root);
    CreateDirectoryA(path, NULL);
    snprintf(path, sizeof path, "%s\\fonts\\Icons.TTF", root);
    write_file(path, "test");
    snprintf(path, sizeof path, "%s\\secret.txt", root);
    write_file(path, "test");
    char *found = fonts_asset_path(root, "asset://fonts/Icons.TTF");
    CHECK(found != NULL);
    if (found) {
        size_t n = strlen(found);
        CHECK(n > 16 && !strcmp(found + n - 16, "\\fonts\\Icons.TTF"));
        CHECK(!strncmp(found, "\\\\?\\", 4)); /* canonical, like Path::canonicalize */
        free(found);
    }
    const char *bad[] = {"asset://../fonts/Icons.TTF", "asset:///fonts/Icons.TTF", "asset://fonts\\Icons.TTF",
                         "asset://C:/Windows/Fonts/arial.ttf", "asset://secret.txt", "asset://fonts/Icons.TTF?x",
                         "fonts/Icons.TTF"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char *none = fonts_asset_path(root, bad[i]);
        if (none)
            fprintf(stderr, "  accepted %s\n", bad[i]);
        CHECK(none == NULL);
        free(none);
    }
    CHECK(fonts_asset_path("", "asset://fonts/Icons.TTF") == NULL);
    snprintf(path, sizeof path, "%s\\fonts\\Icons.TTF", root);
    DeleteFileA(path);
    snprintf(path, sizeof path, "%s\\secret.txt", root);
    DeleteFileA(path);
    snprintf(path, sizeof path, "%s\\fonts", root);
    RemoveDirectoryA(path);
    RemoveDirectoryA(root);
}

/* ---- scene.rs: text_wraps_at_the_exact_width_the_engine_gave ---- */
static void test_text_wraps_at_the_exact_width(void)
{
    w32_view view;
    memset(&view, 0, sizeof view);
    size2 size = sz(106.0f, 20.0f);
    insets in = {2.0f, 0.0f, 2.0f, 0.0f};
    CHECK_F(view_text_width(&view, size, in), 102.0f);
    view.has_text_wrap = true;
    view.text_wrap = 106.25f;
    CHECK_F(view_text_width(&view, size, in), 106.25f);
}

/* ---- inline_boxes.rs ---- */
static pam_desktop_text_run run_of(const char *text)
{
    pam_desktop_text_run run;
    memset(&run, 0, sizeof run);
    run.text = S(text);
    run.font.size = 14.0f;
    run.font.weight = 400;
    run.font.family = S("");
    run.font.features = S("");
    return run;
}

static pam_desktop_text_run block_runs[3];
static pam_desktop_inline_box block_box;

static pam_desktop_text_block boxed_block(void)
{
    block_runs[0] = run_of("Press ");
    block_runs[1] = run_of("Ctrl");
    block_runs[2] = run_of(" now");
    memset(&block_box, 0, sizeof block_box);
    block_box.run_start = 1;
    block_box.run_end = 2;
    const float padding[4] = {2, 6, 2, 6}, border[4] = {1, 1, 2, 1};
    memcpy(block_box.padding, padding, sizeof padding);
    memcpy(block_box.border, border, sizeof border);
    block_box.has_border_color = true;
    block_box.border_color = (color){0, 0, 0, 255};
    block_box.radius = 4.0f;
    block_box.has_background = true;
    block_box.background = (color){230, 230, 230, 255};
    pam_desktop_text_block block;
    memset(&block, 0, sizeof block);
    block.runs = block_runs;
    block.run_count = 3;
    block.boxes = &block_box;
    block.box_count = 1;
    return block;
}

static void test_spacers_surround_the_box_text(void)
{
    pam_desktop_text_block block = boxed_block();
    w32_u16 text = {0};
    DWRITE_TEXT_RANGE *ranges = NULL;
    w32_placed *placed = NULL;
    size_t placed_count = 0;
    inline_layout_text(&block, &text, &ranges, &placed, &placed_count);
    char *utf8 = from_wide(text.data, (ptrdiff_t)text.len);
    CHECK(!strcmp(utf8, "Press (Ctrl\xE2\x81\xA0 now"));
    free(utf8);
    CHECK(ranges[0].startPosition == 0 && ranges[1].startPosition == 7 && ranges[2].startPosition == 12);
    CHECK(placed_count == 2 && placed[0].position == 6 && placed[1].position == 11);
    CHECK_F(placed[0].spacer.width, 7.0f);
    u16_free(&text);
    free(ranges);
    free(placed);
}

static void test_boxes_take_their_width_in_the_line(IDWriteFactory *dwrite)
{
    w32_text_engine engine;
    text_engine_init(&engine, dwrite);
    pam_desktop_text_block boxed = boxed_block();
    pam_desktop_text_block plain = boxed;
    plain.boxes = NULL;
    plain.box_count = 0;
    w32_layout *with = text_engine_build(&engine, dwrite, &boxed, INFINITY);
    w32_layout *without = text_engine_build(&engine, dwrite, &plain, INFINITY);
    CHECK(with && without);
    if (with && without) {
        float grown = with->natural_width - without->natural_width;
        if (fabsf(grown - 14.0f) >= 0.5f)
            fprintf(stderr, "  %g vs %g\n", with->natural_width, without->natural_width);
        CHECK(fabsf(grown - 14.0f) < 0.5f);
        CHECK(fabsf(with->height - without->height) < 0.5f);
        CHECK(with->box_count == 1);
        if (with->box_count == 1) {
            rect fragment = with->boxes[0].r;
            CHECK(fragment.width > 14.0f && fragment.height > 14.0f);
            CHECK(layout_visible_index(with, 6, true) == 7);
            CHECK(layout_visible_index(with, 6, false) == 6);
            uint32_t index = layout_index_at(with, pt(fragment.x + 8.0f, fragment.y + fragment.height / 2.0f));
            if (!(index == 0 || (index >= 6 && index <= 7)))
                fprintf(stderr, "  index %u\n", index);
            CHECK(index == 0 || (index >= 6 && index <= 7));
            CHECK(fragment.x > 20.0f);
        }
        w32_layout *narrow = text_engine_build(&engine, dwrite, &boxed, without->natural_width - 20.0f);
        CHECK(narrow && narrow->line_count >= 2 && narrow->box_count == 1);
        layout_free(narrow);
    }
    layout_free(with);
    layout_free(without);
    text_engine_free(&engine);
}

/* ---- text.rs: widths_round_up_to_the_layout_unit ---- */
static void test_layout_unit_width(void)
{
    CHECK_F(layout_unit_width(91.78125f, INFINITY), 91.78125f);
    CHECK_F(layout_unit_width(65.9f, INFINITY), 65.90625f);
    CHECK_F(layout_unit_width(14.0f, INFINITY), 14.0f);
    CHECK_F(layout_unit_width(99.99f, 99.995f), 99.995f);
}

/* ---- svg.rs ---- */
static w32_shared_bytes shared_of(const char *text)
{
    w32_shared_bytes shared = {1, {(const uint8_t *)text, strlen(text), NULL, NULL}};
    return shared;
}

static bool svg_bytes(const char *text)
{
    w32_shared_bytes shared = shared_of(text);
    w32_image_source source = {PAM_DESKTOP_IMAGE_SOURCE_BYTES, &shared, NULL};
    return svg_is_svg(&source);
}

static bool svg_file(const char *path)
{
    w32_image_source source = {PAM_DESKTOP_IMAGE_SOURCE_FILE, NULL, (char *)path};
    return svg_is_svg(&source);
}

static void test_accelerator_labels_upper_case_like_rust(void)
{
    const char *cases[][2] = {{"k", "Ctrl+K"}, {"\xC3\x9F", "Ctrl+SS"}, {"\xEF\xAC\x80", "Ctrl+FF"},
                              {"\xC7\x85", "Ctrl+\xC7\x84"}, {"\xC3\xA9", "Ctrl+\xC3\x89"},
                              {"ArrowUp", "Ctrl+Up"}, {"F5", "Ctrl+F5"}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        pam_desktop_accelerator accelerator;
        memset(&accelerator, 0, sizeof accelerator);
        accelerator.modifiers.control = true;
        accelerator.key = str_from(cases[i][0]);
        char *label = events_accelerator_label(&accelerator);
        CHECK(label && !strcmp(label, cases[i][1]));
        free(label);
    }
}

static void test_recognizes_svg_documents(void)
{
    CHECK(svg_bytes("<svg xmlns='http://www.w3.org/2000/svg'/>"));
    CHECK(svg_bytes("\xEF\xBB\xBF<?xml version=\"1.0\"?>\n<!-- logo -->\n<!DOCTYPE svg>\n<svg>\n</svg>"));
    CHECK(!svg_bytes("<svgx/>"));
    CHECK(!svg_bytes("<html><svg/></html>"));
    CHECK(!svg_bytes("\x89PNG\r\n\x1a\n"));
    CHECK(svg_file("logo.SVG"));
    CHECK(!svg_file("logo.png"));
}

static void natural(const char *text, float *w, float *h) { svg_natural_size((const uint8_t *)text, strlen(text), w, h); }

static void test_natural_size(void)
{
    float w, h;
    natural("<svg width=\"24\" height=\"12px\"/>", &w, &h);
    CHECK(w == 24.0f && h == 12.0f);
    natural("<svg viewBox=\"0 0 100 50\"/>", &w, &h);
    CHECK(w == 100.0f && h == 50.0f);
    natural("<svg width='40' viewBox='0,0,100,50'/>", &w, &h);
    CHECK(w == 40.0f && h == 20.0f);
    natural("<svg height='10' viewBox='0 0 100 50'/>", &w, &h);
    CHECK(w == 20.0f && h == 10.0f);
    natural("<svg width=\"100%\" viewBox=\"0 0 8 4\"/>", &w, &h);
    CHECK(w == 8.0f && h == 4.0f);
    natural("<svg stroke-width=\"3\" viewBox=\"0 0 8 4\"/>", &w, &h);
    CHECK(w == 8.0f && h == 4.0f);
    natural("<svg/>", &w, &h);
    CHECK(w == 300.0f && h == 150.0f);
}

static void test_raster_side(void)
{
    CHECK(svg_raster_side(100.0f, true, 512) == 512);
    CHECK(svg_raster_side(100.0f, true, 48) == 48);
    CHECK(svg_raster_side(100.0f, false, 0) == 200);
    CHECK(svg_raster_side(3000.0f, false, 0) == 4096);
    CHECK(svg_raster_side(100.0f, true, 0) == 200);
}

static bool running_on_wine(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}

static void test_draws_svg_upright(void)
{
    const char *svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 20 10\"><rect width=\"20\" "
                      "height=\"5\" fill=\"#f00\"/><rect y=\"5\" width=\"20\" height=\"5\" fill=\"#00f\"/></svg>";
    IWICImagingFactory *wic = NULL;
    CHECK(SUCCEEDED(CoCreateInstance(&PD_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                     &PD_IID_IWICImagingFactory, (void **)&wic)));
    if (!wic)
        return;
    w32_pixels pixels = {0};
    char *error = NULL;
    if (svg_rasterize(wic, (const uint8_t *)svg, strlen(svg), true, 80, &pixels, &error)) {
        CHECK(pixels.width == 80 && pixels.height == 40);
        const uint8_t *top = pixels.data + 5 * pixels.stride + 40 * 4;
        const uint8_t *bottom = pixels.data + 35 * pixels.stride + 40 * 4;
        CHECK(top[0] == 0 && top[1] == 0 && top[2] == 255 && top[3] == 255);
        CHECK(bottom[0] == 255 && bottom[1] == 0 && bottom[2] == 0 && bottom[3] == 255);
        pixels_free(&pixels);
    } else {
        fprintf(stderr, "  svg: %s%s\n", error, running_on_wine() ? " (Wine: expected)" : "");
        CHECK(running_on_wine() && strstr(error, "SVG"));
        free(error);
    }
    RELEASE(wic);
}


/* The Direct2D effects the backend uses (shadows, blur, filters, backdrop):
 * each one draws a 16x16 opaque red bitmap into a 32x32 target. On Windows
 * the center must come out non-transparent; Wine's are reported only. */
static void test_effects_draw(void)
{
    w32_graphics g;
    if (FAILED(graphics_new(&g)) || !g.device) {
        CHECK(running_on_wine());
        return;
    }
    ID2D1DeviceContext *context = g.device->context;
    uint32_t red[16 * 16];
    for (size_t i = 0; i < 16 * 16; i++)
        red[i] = 0xffff0000u;
    ID2D1Bitmap1 *source = NULL, *target = NULL;
    CHECK(SUCCEEDED(device_create_pixel_bitmap(g.device, 16, 16, 64, (const uint8_t *)red, sizeof red, &source)));
    CHECK(SUCCEEDED(device_create_target_bitmap(g.device, 32, 32, 96.0f, &target)));
    const struct {
        const char *name;
        const GUID *clsid;
    } effects[] = {{"Shadow", &PD_CLSID_D2D1Shadow},
                   {"GaussianBlur", &PD_CLSID_D2D1GaussianBlur},
                   {"ColorMatrix", &PD_CLSID_D2D1ColorMatrix},
                   {"Composite", &PD_CLSID_D2D1Composite}};
    for (size_t i = 0; source && target && i < sizeof effects / sizeof *effects; i++) {
        void *effect = NULL;
        HRESULT created = D2(ID2D1DeviceContext, context, CreateEffect, effects[i].clsid, (void **)&effect);
        HRESULT drawn = E_FAIL;
        uint8_t alpha = 0;
        if (SUCCEEDED(created)) {
            D2(ID2D1Effect, effect, SetInput, 0, source, TRUE);
            /* Composite starts with two inputs, like device_backdrop_fill
             * uses it; an unset input fails EndDraw on Windows. */
            if (effects[i].clsid == &PD_CLSID_D2D1Composite)
                D2(ID2D1Effect, effect, SetInput, 1, source, TRUE);
            void *output = NULL;
            D2(ID2D1Effect, effect, GetOutput, &output);
            D2(ID2D1DeviceContext, context, SetTarget, target);
            D2(ID2D1DeviceContext, context, BeginDraw);
            D2D1_COLOR_F clear = {0, 0, 0, 0};
            D2(ID2D1DeviceContext, context, Clear, &clear);
            D2D1_POINT_2F at = {8, 8};
            if (output)
                D2(ID2D1DeviceContext, context, DrawImage, output, &at, NULL, D2D1_INTERPOLATION_MODE_LINEAR,
                   D2D1_COMPOSITE_MODE_SOURCE_OVER);
            drawn = D2(ID2D1DeviceContext, context, EndDraw, NULL, NULL);
            D2(ID2D1DeviceContext, context, SetTarget, NULL);
            if (output)
                IUnknown_Release((IUnknown *)output);
            IUnknown_Release((IUnknown *)effect);
            if (SUCCEEDED(drawn)) {
                ID2D1Bitmap1 *readable = NULL;
                D2D1_BITMAP_PROPERTIES1 properties = {{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED},
                                                      96.0f, 96.0f,
                                                      D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                      NULL};
                D2D1_SIZE_U size = {32, 32};
                D2D1_MAPPED_RECT mapped;
                if (SUCCEEDED(D2(ID2D1DeviceContext, context, CreateBitmap, size, NULL, 0, &properties,
                                 (void **)&readable)) &&
                    SUCCEEDED(D2(ID2D1Bitmap1, readable, CopyFromBitmap, NULL, target, NULL)) &&
                    SUCCEEDED(D2(ID2D1Bitmap1, readable, Map, D2D1_MAP_OPTIONS_READ, &mapped))) {
                    alpha = mapped.bits[16 * mapped.pitch + 16 * 4 + 3];
                    D2(ID2D1Bitmap1, readable, Unmap);
                }
                RELEASE(readable);
            }
        }
        fprintf(stderr, "  effect %s: create 0x%08lx, draw 0x%08lx, center alpha %u\n", effects[i].name,
                (unsigned long)created, (unsigned long)drawn, alpha);
        CHECK(running_on_wine() || (SUCCEEDED(drawn) && alpha > 0));
    }
    RELEASE(source);
    RELEASE(target);
    graphics_free(&g);
}

/* ---- C port checks ---- */
static void test_rust_casts(void)
{
    CHECK(sat_i32(NAN) == 0);
    CHECK(sat_i32(1e20f) == INT32_MAX);
    CHECK(sat_i32(-1e20f) == INT32_MIN);
    CHECK(sat_i32(-2.7f) == -2);
    CHECK(sat_u32(-5.0f) == 0);
    CHECK(sat_u32(5e9f) == UINT32_MAX);
    CHECK(sat_u32(3.99f) == 3);
}

static void test_geometry(void)
{
    rect r = rc(10, 20, 30, 40);
    CHECK(rect_contains(r, pt(10, 20)));
    CHECK(!rect_contains(r, pt(40, 60))); /* exclusive far edges, like Rect::contains */
    rect out;
    CHECK(rect_intersect(r, rc(20, 30, 100, 100), &out) && rect_eq(out, rc(20, 30, 20, 30)));
    CHECK(!rect_intersect(r, rc(100, 100, 5, 5), &out));
    affine a = affine_translation(5, 7), inverse;
    CHECK(affine_invert(&a, &inverse));
    point back = affine_apply(&inverse, affine_apply(&a, pt(1, 2)));
    CHECK(back.x == 1.0f && back.y == 2.0f);
    D2D1_MATRIX_3X2_F m = m3x2_mul(m3x2_scale(2, 3), m3x2_translation(10, 20));
    CHECK(m._11 == 2 && m._22 == 3 && m._31 == 10 && m._32 == 20);
}

static void test_parse_features(void)
{
    DWRITE_FONT_FEATURE features[8];
    size_t n = parse_features("\"tnum\", \"liga\" 0", features, 8);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(features[0].nameTag == DWRITE_MAKE_OPENTYPE_TAG('t', 'n', 'u', 'm') && features[0].parameter == 1);
        CHECK(features[1].nameTag == DWRITE_MAKE_OPENTYPE_TAG('l', 'i', 'g', 'a') && features[1].parameter == 0);
    }
}

static void test_vtable_shape(void)
{
    CHECK(W32_VTABLE.abi_version == PAM_DESKTOP_BACKEND_ABI_VERSION);
    CHECK(W32_VTABLE.size == sizeof(pam_desktop_backend_vtable));
    /* Every slot filled. */
    const void *const *slots = (const void *const *)&W32_VTABLE.set_asset_root;
    size_t count = (sizeof(pam_desktop_backend_vtable) - offsetof(pam_desktop_backend_vtable, set_asset_root)) /
                   sizeof(void *);
    size_t empty = 0;
    for (size_t i = 0; i < count; i++)
        empty += slots[i] == NULL;
    CHECK(count == 62 && empty == 0);
}

/* Through the vtable on an installed app: measuring, a window, a view tree,
 * a render and a capture. */
static void test_backend_renders_a_window(void)
{
    backend_prepare_process("dev.pam.win32.tests");
    pam_desktop_event_queue *queue = pam_desktop_event_queue_new();
    w32_app *app = NULL;
    HRESULT hr = app_install(GetModuleHandleW(NULL), "dev.pam.win32.tests", queue, &app);
    CHECK(SUCCEEDED(hr));
    if (FAILED(hr))
        return;
    window_register_class(app);
    const pam_desktop_backend_vtable *v = &W32_VTABLE;
    pam_desktop_text_run run = run_of("Hello, world");
    pam_desktop_text_block block;
    memset(&block, 0, sizeof block);
    block.runs = &run;
    block.run_count = 1;
    pam_desktop_text_metrics metrics;
    v->measure_text(app, &block, INFINITY, &metrics);
    fprintf(stderr, "  measure: %g x %g\n", metrics.width, metrics.height);
    CHECK(metrics.width > 40.0f && metrics.height > 10.0f);

    pam_desktop_window_config config;
    memset(&config, 0, sizeof config);
    config.title = S("tests");
    config.size = sz(200, 120);
    config.resizable = true;
    config.decorated = true;
    v->open_window(app, PAM_DESKTOP_MAIN_WINDOW, &config);
    pam_desktop_window_metrics wm;
    v->window_metrics(app, PAM_DESKTOP_MAIN_WINDOW, &wm);
    CHECK(wm.size.width == 200.0f && wm.size.height == 120.0f);
    v->create_view(app, 1, PAM_DESKTOP_VIEW_BOX);
    v->create_view(app, 2, PAM_DESKTOP_VIEW_BOX);
    v->set_frame(app, 1, rc(0, 0, 200, 120));
    v->set_frame(app, 2, rc(20, 20, 60, 40));
    pam_desktop_decoration decoration;
    decoration_init(&decoration);
    decoration.background = (color){255, 0, 0, 255};
    v->set_decoration(app, 2, &decoration);
    pam_desktop_layer_state layer;
    memset(&layer, 0, sizeof layer);
    layer.visible = true;
    layer.opacity = 1.0f;
    layer.transform = AFFINE_IDENTITY;
    v->set_layer(app, 1, &layer);
    v->set_layer(app, 2, &layer);
    node_id children[1] = {2};
    v->set_children(app, 1, children, 1);
    v->set_window_root(app, PAM_DESKTOP_MAIN_WINDOW, true, 1);
    uint8_t *pixels = NULL;
    uint32_t width = 0, height = 0;
    bool captured = false;
    if (app_borrow(app)) {
        captured = render_capture_window(app, PAM_DESKTOP_MAIN_WINDOW, &pixels, &width, &height);
        app_release(app);
    }
    CHECK(captured && width == 200 && height == 120);
    if (captured) {
        const uint8_t *inside = pixels + (40 * width + 50) * 4, *outside = pixels + (100 * width + 150) * 4;
        CHECK(inside[0] == 0 && inside[1] == 0 && inside[2] == 255 && inside[3] == 255);
        fprintf(stderr, "  background %u %u %u %u\n", outside[0], outside[1], outside[2], outside[3]);
        CHECK(outside[3] == 255 && !(outside[2] == 255 && outside[1] == 0));
    }
    free(pixels);
    uint32_t index;
    CHECK(!v->text_index_at(app, 2, pt(1, 1), &index)); /* no text */
    v->destroy_view(app, 2);
    v->destroy_view(app, 1);
    app->quitting = true;
    window_close_all(app);
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&message);
    app_uninstall(app);
    app_free(app);
    pam_desktop_event_queue_free(queue);
}

int main(void)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IDWriteFactory *dwrite = NULL;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &PD_IID_IDWriteFactory, (IUnknown **)&dwrite);
    test_font_assets_stay_inside_the_root();
    test_text_wraps_at_the_exact_width();
    test_spacers_surround_the_box_text();
    if (dwrite)
        test_boxes_take_their_width_in_the_line(dwrite);
    test_layout_unit_width();
    test_accelerator_labels_upper_case_like_rust();
    test_recognizes_svg_documents();
    test_natural_size();
    test_raster_side();
    test_draws_svg_upright();
    test_effects_draw();
    test_rust_casts();
    test_geometry();
    test_parse_features();
    test_vtable_shape();
    test_backend_renders_a_window();
    RELEASE(dwrite);
    printf("w32_tests: %d/%d checks passed%s\n", checks - failures, checks, running_on_wine() ? " (Wine)" : "");
    return failures ? 1 : 0;
}

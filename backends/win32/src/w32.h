/*
 * w32.h: internal header of the Win32 backend of PAM Desktop, the C port of
 * crates/pam-desktop-win32 (docs/rustless-plan.md, stage 9).
 *
 * One file of src/ per Rust module, with the same function names (prefixed
 * by the module: `scene_damage_view` is `Scene::damage_view` of scene.rs).
 * Everything runs on the UI thread except the image decoders, the frame
 * clock and the toast/print completions, which post to the message window.
 *
 * Direct2D 1.1 and DirectWrite through the widl-generated C headers of
 * mingw-w64 (public domain): COM calls go through `lpVtbl` (COBJMACROS).
 *
 * The Rust `RefCell<State>` borrowing rule is kept as a depth counter
 * (`app->borrowed`): code that Rust runs under `with_state` runs between
 * `w32_borrow()` and `w32_release()`, and `App::pump` postpones a drain
 * while the state is borrowed, exactly as `try_borrow_mut` fails there.
 */
#ifndef PAM_W32_H
#define PAM_W32_H

#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef WIDL_C_INLINE_WRAPPERS
#define WIDL_C_INLINE_WRAPPERS
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006
#endif

#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dwrite_3.h>
#include <dxgi1_2.h>
#include <wincodec.h>

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../include/backend_assumed.h"
#include "../include/d2d1_vtbl.h"
#include "../include/pam_desktop_win32.h"

/* ---- small values (util.rs, geometry.rs, color.rs) ------------------------ */

typedef pam_desktop_node_id node_id;
typedef pam_desktop_window_id window_id;
typedef pam_desktop_point point;
typedef pam_desktop_size size2;
typedef pam_desktop_rect rect;
typedef pam_desktop_insets insets;
typedef pam_desktop_affine affine;
typedef pam_desktop_color color;

static inline point pt(float x, float y) { return (point){x, y}; }
static inline size2 sz(float w, float h) { return (size2){w, h}; }
static inline rect rc(float x, float y, float w, float h) { return (rect){x, y, w, h}; }
static inline rect rect_from_size(size2 s) { return rc(0.0f, 0.0f, s.width, s.height); }
static inline size2 rect_size(rect r) { return sz(r.width, r.height); }
static inline float rect_right(rect r) { return r.x + r.width; }
static inline float rect_bottom(rect r) { return r.y + r.height; }
static inline bool size_is_empty(size2 s) { return s.width <= 0.0f || s.height <= 0.0f; }
static inline bool rect_is_empty(rect r) { return r.width <= 0.0f || r.height <= 0.0f; }
static inline bool size_eq(size2 a, size2 b) { return a.width == b.width && a.height == b.height; }
static inline bool point_eq(point a, point b) { return a.x == b.x && a.y == b.y; }
static inline bool rect_eq(rect a, rect b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}
static inline float insets_horizontal(insets i) { return i.left + i.right; }
static inline float insets_vertical(insets i) { return i.top + i.bottom; }
static inline insets insets_all(float v) { return (insets){v, v, v, v}; }
static inline float maxf(float a, float b) { return fmaxf(a, b); }
static inline float minf(float a, float b) { return fminf(a, b); }
/* Rust `f32::clamp`. */
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
float point_distance(point a, point b);

bool rect_contains(rect r, point p);
rect rect_translate(rect r, float dx, float dy);
rect rect_outset(rect r, float amount);
/* `Rect::intersect`: false for None. */
bool rect_intersect(rect a, rect b, rect *out);
bool rect_intersects(rect a, rect b);
rect rect_union(rect a, rect b);

extern const affine AFFINE_IDENTITY;
affine affine_translation(float tx, float ty);
bool affine_is_identity(const affine *a);
affine affine_then(const affine *self, const affine *next);
point affine_apply(const affine *a, point p);
bool affine_invert(const affine *a, affine *out);
rect affine_bounds(const affine *a, rect r);

static inline bool color_is_transparent(color c) { return c.a == 0; }
static inline bool color_is_opaque(color c) { return c.a == 255; }
static inline bool color_eq(color a, color b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
static inline uint32_t color_to_argb(color c)
{
    return ((uint32_t)c.a << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
}
#define COLOR_BLACK ((color){0, 0, 0, 255})
#define COLOR_TRANSPARENT ((color){0, 0, 0, 0})

/* Saturating float to integer casts (Rust `as`). */
int32_t sat_i32(float v);
uint32_t sat_u32(float v);
int32_t sat_i32_d(double v);
uint32_t sat_u32_d(double v);

/* util.rs */
D2D1_COLOR_F color_f(color c);
COLORREF colorref(color c);
color from_colorref(uint32_t value);
D2D1_RECT_F rect_f(rect r);
D2D1_POINT_2F vec2(float x, float y);
D2D1_POINT_2F point_vec(point p);
D2D1_MATRIX_3X2_F matrix_of(const affine *a);
RECT pixel_rect(rect r, float scale);
RECT pixel_rect_nearest(rect r, float scale);
static inline WORD loword(uintptr_t v) { return (WORD)(v & 0xFFFF); }
static inline WORD hiword(uintptr_t v) { return (WORD)((v >> 16) & 0xFFFF); }
static inline void lparam_point(LPARAM l, int32_t *x, int32_t *y)
{
    uintptr_t v = (uintptr_t)l;
    *x = (int16_t)loword(v);
    *y = (int16_t)hiword(v);
}

/* 3x2 matrices (windows-numerics `Matrix3x2`). */
D2D1_MATRIX_3X2_F m3x2_identity(void);
D2D1_MATRIX_3X2_F m3x2_translation(float x, float y);
D2D1_MATRIX_3X2_F m3x2_scale(float x, float y);
D2D1_MATRIX_3X2_F m3x2_mul(D2D1_MATRIX_3X2_F a, D2D1_MATRIX_3X2_F b);

/* ---- strings and buffers ---------------------------------------------- */

/* NUL-terminated UTF-16 copy (malloc'ed; free()). `len` bytes of UTF-8. */
WCHAR *wide_n(const char *text, size_t len);
WCHAR *wide(const char *text);
/* UTF-8 (malloc'ed) of UTF-16 up to `len` units or its NUL when len < 0;
 * unpaired surrogates become U+FFFD (String::from_utf16_lossy). */
char *from_wide(const WCHAR *text, ptrdiff_t len);
/* UTF-16 code units of UTF-8 text. */
uint32_t utf16_len(const char *text, size_t len);
/* UTF-16 of UTF-8 appended to a growing buffer. */
typedef struct w32_u16 {
    WCHAR *data;
    uint32_t len, cap;
} w32_u16;
void u16_push_utf8(w32_u16 *buffer, const char *text, size_t len);
void u16_push(w32_u16 *buffer, WCHAR unit);
void u16_free(w32_u16 *buffer);

typedef struct w32_str {
    char *data;
    size_t len, cap;
} w32_str;
void str_push(w32_str *s, const char *text, size_t len);
void str_cat(w32_str *s, const char *text);
void str_printf(w32_str *s, const char *format, ...);
void str_free(w32_str *s);

/* windows-rs `Error::message()` of an HRESULT (malloc'ed). */
char *hresult_message(HRESULT hr);

/* Growable arrays. */
#define VEC(T) struct { T *data; size_t len, cap; }
#define VEC_PUSH(v, value) do { \
        if ((v).len == (v).cap) { \
            (v).cap = (v).cap ? (v).cap * 2 : 8; \
            (v).data = realloc((v).data, (v).cap * sizeof *(v).data); \
        } \
        (v).data[(v).len++] = (value); \
    } while (0)
#define VEC_FREE(v) do { free((v).data); (v).data = NULL; (v).len = (v).cap = 0; } while (0)

typedef VEC(node_id) node_vec;
bool node_vec_contains(const node_vec *v, node_id id);
void node_vec_remove(node_vec *v, node_id id);
typedef VEC(rect) rect_vec;

/* `HashMap<u64, *>`: open addressing, never iterated in a meaningful order. */
typedef struct w32_map {
    uint64_t *keys;
    void **values;
    size_t count, cap, tombs;
} w32_map;
void *map_get(const w32_map *map, uint64_t key);
void map_put(w32_map *map, uint64_t key, void *value);
void *map_remove(w32_map *map, uint64_t key);
void map_free(w32_map *map);
/* Iteration: `for (size_t i = 0; map_next(map, &i, &key, &value);)`. */
bool map_next(const w32_map *map, size_t *at, uint64_t *key, void **value);

/* GUIDs (guids.c): the ones mingw-w64's libraries may lack. */
extern const GUID PD_IID_ID2D1Factory1, PD_IID_IDWriteFactory, PD_IID_IDWriteFactory5, PD_IID_IDXGIFactory2,
    PD_IID_IDXGIDevice, PD_IID_IDXGISurface, PD_IID_ID3D11Multithread, PD_IID_ID2D1Bitmap1,
    PD_IID_IDWriteTextLayout1, PD_IID_IDWriteTextLayout4, PD_IID_IDWriteFontCollection1,
    PD_IID_IWICImagingFactory, PD_CLSID_WICImagingFactory, PD_CLSID_D2D1GaussianBlur,
    PD_CLSID_D2D1Composite, PD_CLSID_D2D1ColorMatrix, PD_CLSID_D2D1Flood, PD_CLSID_D2D1Shadow,
    PD_IID_IWICBitmapSource, PD_IID_ID2D1GeometrySink, PD_IID_IDWriteFactory3, PD_IID_IDWriteTextFormat1,
    PD_IID_ID2D1Factory, PD_IID_ID2D1DeviceContext5, PD_GUID_WICPixelFormat32bppPBGRA, PD_GUID_WICPixelFormat32bppBGRA,
    PD_IID_IDWriteFontCollection, PD_IID_IDWriteInlineObject;

/* COM release helper. */
#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

/* ---- values.c: owned deep copies of ABI values -------------------------- */

pam_desktop_str str_dup(pam_desktop_str text);
pam_desktop_str str_from(const char *text);
void str_clear(pam_desktop_str *text);
bool pstr_eq(pam_desktop_str a, const char *b);
void decoration_init(pam_desktop_decoration *d);
void decoration_copy(pam_desktop_decoration *dst, const pam_desktop_decoration *src);
void decoration_clear(pam_desktop_decoration *d);
bool color_matrix_eq(const pam_desktop_decoration *a, const pam_desktop_decoration *b);
void text_block_copy(pam_desktop_text_block *dst, const pam_desktop_text_block *src);
void text_block_clear(pam_desktop_text_block *block);
void text_content_copy(pam_desktop_text_content *dst, const pam_desktop_text_content *src);
void text_content_clear(pam_desktop_text_content *content);
pam_desktop_draw_command *draw_commands_copy(const pam_desktop_draw_command *commands, size_t count);
void draw_commands_free(pam_desktop_draw_command *commands, size_t count);
pam_desktop_accessibility *accessibility_dup(const pam_desktop_accessibility *a);
void accessibility_free(pam_desktop_accessibility *a);
void input_config_copy(pam_desktop_input_config *dst, const pam_desktop_input_config *src);
void input_config_clear(pam_desktop_input_config *c);
pam_desktop_menu_node *menu_copy(const pam_desktop_menu_node *nodes, size_t count);
void menu_free(pam_desktop_menu_node *nodes, size_t count);
bool font_spec_eq(const pam_desktop_font_spec *a, const pam_desktop_font_spec *b);
/* `TextBlock::plain_text` (malloc'ed). */
char *text_block_plain(const pam_desktop_text_block *block);
/* `TextBlock::layout_key(max_width)`: a 64-bit hash of the same fields. */
uint64_t text_block_layout_key(const pam_desktop_text_block *block, float max_width);
/* style.rs */
bool border_is_visible(const pam_desktop_border *b);
bool border_has_width(const pam_desktop_border *b);
bool decoration_is_plain(const pam_desktop_decoration *d);
bool decoration_has_outer_shadow(const pam_desktop_decoration *d);
rect decoration_overflow_bounds(const pam_desktop_decoration *d, rect r);
pam_desktop_radii radii_all(float v);
bool accessibility_eq(const pam_desktop_accessibility *a, const pam_desktop_accessibility *b);
bool scroll_config_eq(const pam_desktop_scroll_config *a, const pam_desktop_scroll_config *b);
bool layer_eq(const pam_desktop_layer_state *a, const pam_desktop_layer_state *b);
bool image_content_eq(const pam_desktop_image_content *a, const pam_desktop_image_content *b);

/* ---- forward declarations ---------------------------------------------- */

typedef struct w32_app w32_app;
typedef struct w32_view w32_view;
typedef struct w32_window w32_window;
typedef struct w32_layout w32_layout;
typedef struct w32_paint_cache w32_paint_cache;
typedef struct w32_input w32_input;
typedef struct w32_media w32_media;
typedef struct w32_web w32_web;

/* ---- gfx.rs ------------------------------------------------------------ */

typedef struct w32_device {
    ID3D11Device *d3d;
    ID3D11DeviceContext *d3d_context;
    IDXGIFactory2 *dxgi_factory;
    ID2D1Device *d2d;
    ID2D1DeviceContext *context;
    VEC(ID2D1DeviceContext *) offscreen;
    ID2D1SolidColorBrush *brush;
    ID2D1Effect *backdrop;
    ID2D1Effect *backdrop_composite, *backdrop_matrix;
    bool video;
} w32_device;

typedef struct w32_graphics {
    ID2D1Factory1 *factory;
    IDWriteFactory *dwrite;
    ID2D1StrokeStyle *round_stroke;
    ID2D1StrokeStyle *path_stroke;
    w32_device *device;
    uint64_t generation;
    bool backdrop_failed;
} w32_graphics;

typedef struct w32_surface {
    IDXGISwapChain1 *swap_chain;
    ID2D1Bitmap1 *target;
    uint32_t width, height;
    uint64_t generation;
    bool presented;
} w32_surface;

HRESULT graphics_new(w32_graphics *graphics);
void graphics_free(w32_graphics *graphics);
bool graphics_ensure_device(w32_graphics *graphics);
void graphics_lose_device(w32_graphics *graphics);
bool device_is_removed(w32_device *device);
ID2D1DeviceContext *device_offscreen(w32_device *device, size_t depth);
ID2D1Effect *device_backdrop_blur(w32_device *device);
bool device_backdrop_fill(w32_device *device);
void device_release_backdrop(w32_device *device);
ID2D1Brush *device_solid(w32_device *device, color c);
HRESULT device_create_target_bitmap(w32_device *device, uint32_t width, uint32_t height, float dpi,
                                    ID2D1Bitmap1 **out);
HRESULT device_create_pixel_bitmap(w32_device *device, uint32_t width, uint32_t height, uint32_t stride,
                                   const uint8_t *pixels, size_t len, ID2D1Bitmap1 **out);
HRESULT surface_new(w32_graphics *graphics, HWND hwnd, uint32_t width, uint32_t height, w32_surface **out);
void surface_free(w32_surface *surface);
HRESULT surface_resize(w32_surface *surface, uint32_t width, uint32_t height);
HRESULT surface_target(w32_surface *surface, w32_device *device, float dpi, ID2D1Bitmap1 **out);

/* ---- fonts.rs ---------------------------------------------------------- */

typedef struct w32_asset_font {
    char *family;
    WCHAR *wfamily;
    IDWriteFontCollection *collection;
} w32_asset_font;

void fonts_set_root(const char *root);
/* The packaged font `family` names; NULL when it is not one or cannot load.
 * Borrowed (kept for the process). */
const w32_asset_font *fonts_asset(IDWriteFactory *dwrite, const char *family);
/* `asset_path` (malloc'ed, NULL for None); exposed for tests. */
char *fonts_asset_path(const char *root, const char *source);

/* ---- text.rs, inline_boxes.rs ----------------------------------------- */

typedef struct w32_placed {
    uint32_t position;
    pam_desktop_spacer spacer;
} w32_placed;

typedef struct w32_fragment {
    rect r;
    pam_desktop_decoration decoration; /* owns nothing (no lists) */
} w32_fragment;

struct w32_layout {
    IDWriteTextLayout *layout;
    DWRITE_TEXT_RANGE *ranges;
    size_t range_count;
    float height, width, natural_width, first_baseline;
    uint32_t line_count;
    bool truncated;
    uint32_t utf16_length;
    bool elided;
    uint32_t elided_from, elided_to;
    pam_desktop_spacer_map spacers;
    w32_fragment *boxes;
    size_t box_count;
};

typedef struct w32_family_entry {
    char *authored;
    char *resolved;
} w32_family_entry;

typedef struct w32_metrics_entry {
    uint64_t key;
    pam_desktop_text_metrics metrics;
} w32_metrics_entry;

typedef struct w32_text_engine {
    WCHAR locale[85];
    char *ui_font;
    w32_map metrics; /* key → w32_metrics_entry* */
    IDWriteFontCollection *collection;
    VEC(w32_family_entry) families;
    IDWriteFactory *dwrite;
} w32_text_engine;

void text_engine_init(w32_text_engine *engine, IDWriteFactory *dwrite);
void text_engine_free(w32_text_engine *engine);
void text_engine_forget_families(w32_text_engine *engine);
/* Borrowed from the engine's cache. */
const char *text_engine_family(w32_text_engine *engine, const pam_desktop_font_spec *font);
bool text_engine_control_metrics(w32_text_engine *engine, const pam_desktop_text_block *block,
                                 pam_desktop_char_metrics *out);
w32_layout *text_engine_build(w32_text_engine *engine, IDWriteFactory *dwrite, const pam_desktop_text_block *block,
                              float max_width);
pam_desktop_text_metrics text_engine_measure(w32_text_engine *engine, IDWriteFactory *dwrite,
                                             const pam_desktop_text_block *block, float max_width);
void text_engine_extents(w32_text_engine *engine, const pam_desktop_font_spec *font, float *ascent,
                         float *descent);
void layout_free(w32_layout *layout);
void layout_apply_colors(w32_layout *layout, const pam_desktop_text_block *block, w32_device *device,
                         bool has_selection, uint32_t start, uint32_t end, color selection);
uint32_t layout_index_at(const w32_layout *layout, point p);
uint32_t layout_visible_index(const w32_layout *layout, uint32_t index, bool after);
void layout_range_rects(const w32_layout *layout, uint32_t start, uint32_t end, rect_vec *rects);
point text_origin(size2 size, insets in, pam_desktop_vertical_align vertical, bool is_inline, float height);
float layout_unit_width(float width, float max_width);
/* text.rs helpers exposed for tests. */
size_t parse_features(const char *features, DWRITE_FONT_FEATURE *out, size_t capacity);

/* inline_boxes.rs */
void inline_layout_text(const pam_desktop_text_block *block, w32_u16 *text, DWRITE_TEXT_RANGE **ranges,
                        w32_placed **placed, size_t *placed_count);
void inline_font_extents(IDWriteFontCollection *collection, const WCHAR *family,
                         const pam_desktop_font_spec *font, float *ascent, float *descent);
bool inline_control_metrics(IDWriteFontCollection *collection, const WCHAR *family,
                            const pam_desktop_font_spec *font, pam_desktop_char_metrics *out);
void inline_attach(IDWriteTextLayout *layout, const pam_desktop_text_block *block, const w32_placed *placed,
                   size_t count, w32_text_engine *engine);
void inline_fragments(IDWriteTextLayout *layout, const pam_desktop_text_block *block, const w32_placed *placed,
                      size_t count, w32_text_engine *engine, w32_fragment **out, size_t *out_count);

/* ---- paint.rs ------------------------------------------------------------ */

typedef enum shape_kind { SHAPE_RECT, SHAPE_ROUNDED, SHAPE_PATH } shape_kind;
typedef struct w32_shape {
    shape_kind kind;
    rect r;
    D2D1_ROUNDED_RECT rounded;
    ID2D1Geometry *path; /* owned */
} w32_shape;

w32_shape paint_rounded(ID2D1Factory1 *factory, size2 size, pam_desktop_radii radii, insets in);
void shape_free(w32_shape *shape);
void shape_fill(const w32_shape *shape, ID2D1DeviceContext *context, ID2D1Brush *brush);
void shape_stroke(const w32_shape *shape, ID2D1DeviceContext *context, ID2D1Brush *brush, float width,
                  ID2D1StrokeStyle *style);
ID2D1Geometry *shape_geometry(const w32_shape *shape, ID2D1Factory1 *factory);

extern const D2D1_RECT_F PAINT_INFINITE;
typedef enum clip_kind { CLIP_AXIS, CLIP_LAYER } clip_kind;
void paint_push_layer(ID2D1DeviceContext *context, D2D1_RECT_F bounds, ID2D1Geometry *mask, float opacity);
clip_kind paint_push_clip(ID2D1DeviceContext *context, ID2D1Factory1 *factory, const w32_shape *shape);
void paint_pop_clip(ID2D1DeviceContext *context, clip_kind clip);

struct w32_paint_cache {
    size2 size;
    uint64_t generation;
    bool valid;
    ID2D1Brush **gradients;
    size_t gradient_count;
    ID2D1Brush *border_gradient;
    ID2D1Geometry *ring;
    ID2D1Geometry *sides[4];
    ID2D1StrokeStyle *dash;
    /* `drawing`: the rasterized drawing list. */
    ID2D1Bitmap1 *drawing;
    size2 drawing_size;
    float drawing_scale;
    uint64_t drawing_generation;
    /* `backdrop`: the copy behind a frosted view. */
    ID2D1Bitmap1 *backdrop;
    uint32_t backdrop_width, backdrop_height;
    float backdrop_dpi;
    uint64_t backdrop_generation;
};

w32_paint_cache *paint_cache_new(void);
void paint_cache_free(w32_paint_cache *cache);
void paint_cache_invalidate(w32_paint_cache *cache);
void paint_cache_invalidate_drawing(w32_paint_cache *cache);
void paint_cache_forget_backdrop(w32_paint_cache *cache);

typedef struct w32_shadow_key {
    uint32_t width, height, radii[4], sigma, color, scale;
} w32_shadow_key;
typedef struct w32_shadow_entry {
    w32_shadow_key key;
    ID2D1Bitmap1 *bitmap;
    uint64_t last_used;
} w32_shadow_entry;
typedef struct w32_shadow_cache {
    VEC(w32_shadow_entry) entries;
    uint64_t frame;
    uint64_t generation;
} w32_shadow_cache;
void shadow_cache_begin_frame(w32_shadow_cache *cache, uint64_t generation);
void shadow_cache_clear(w32_shadow_cache *cache);

typedef struct w32_paint_env {
    w32_graphics *graphics;
    w32_shadow_cache *shadows;
    float scale;
    size_t depth;
} w32_paint_env;

void paint_decoration(ID2D1DeviceContext *context, w32_paint_env *env, w32_paint_cache *cache, size2 size,
                      const pam_desktop_decoration *decoration);
void paint_image(ID2D1DeviceContext *context, w32_device *device, ID2D1Factory1 *factory, size2 size,
                 const pam_desktop_decoration *decoration, const pam_desktop_image_content *content,
                 ID2D1Bitmap1 *bitmap);
bool paint_drawing_needs_surface(const pam_desktop_draw_command *commands, size_t count);
void paint_drawing(ID2D1DeviceContext *context, w32_device *device, w32_graphics *graphics,
                   w32_text_engine *text, const pam_desktop_draw_command *commands, size_t count, float hairline,
                   bool isolated);
ID2D1Image *paint_filter_image(ID2D1DeviceContext *painter, ID2D1Image *image, float blur,
                               const float *color_matrix);
bool paint_backdrop_image(ID2D1DeviceContext *context, w32_device *device, w32_paint_cache *cache,
                          uint64_t generation, size2 size, float sigma, const color *fill, ID2D1Image **image,
                          point *origin);
typedef void (*paint_draw_fn)(ID2D1DeviceContext *recorder, w32_device *device, void *data);
ID2D1Image *paint_text_shadow_image(w32_device *device, ID2D1DeviceContext *painter, size_t depth, float dpi,
                                    float radius, color c, paint_draw_fn draw, void *data);
D2D1_MATRIX_3X2_F paint_concat_transform(ID2D1DeviceContext *context, const affine *a);
void paint_skia_over_matrix(color fill, float out[20]);

/* ---- scroll.rs ------------------------------------------------------------ */

#define SCROLL_LINE_EXTENT (100.0f / 3.0f)
#define SCROLL_BAR_HOLD_MS 1200u

typedef enum animation_kind { ANIM_NONE, ANIM_GLIDE, ANIM_TIMED } animation_kind;
typedef struct w32_animation {
    animation_kind kind;
    point from;
    float elapsed_ms;
} w32_animation;

typedef struct w32_scroll {
    size2 content;
    point offset;
    pam_desktop_scroll_config config;
    point target;
    w32_animation animation;
    float bar_opacity;
    uint64_t bar_deadline;
    bool bar_held;
    bool has_pending;
    point pending;
} w32_scroll;

typedef struct w32_bar_drag {
    node_id id;
    bool vertical;
    float grab;
    bool paged;
} w32_bar_drag;

void scroll_init(w32_scroll *scroll);
point scroll_max_offset(const w32_scroll *scroll, size2 viewport);
bool scroll_bar(const w32_scroll *scroll, size2 viewport, bool vertical, rect *track, rect *thumb);

typedef struct w32_scroll_context {
    struct w32_scene *scene;
    w32_app *app; /* for the outbox */
    uint64_t now_ms;
    bool reduced_motion;
} w32_scroll_context;

bool scroll_set_offset(w32_scroll_context *ctx, node_id id, point offset);
void scroll_reveal_bars(w32_scroll_context *ctx, node_id id);
void scroll_set_content(w32_scroll_context *ctx, node_id id, size2 size);
void scroll_settle(w32_scroll_context *ctx, node_id id);
void scroll_scroll_to(w32_scroll_context *ctx, node_id id, point offset, bool animated);
bool scroll_wheel(w32_scroll_context *ctx, const node_id *path, size_t count, point delta, bool smooth);
bool scroll_tick(w32_scroll_context *ctx, float elapsed_ms);
void scroll_hover(w32_scroll_context *ctx, const node_id *path, size_t count, point p);
bool scroll_press(w32_scroll_context *ctx, const node_id *path, size_t count, point p, w32_bar_drag *out);
void scroll_drag(w32_scroll_context *ctx, w32_bar_drag drag, point p);
bool scroll_key(w32_scroll_context *ctx, const char *key, bool control);

/* ---- scene.rs ------------------------------------------------------------- */

typedef struct w32_text_state {
    pam_desktop_text_content content;
    w32_layout *layout;
    float wrapped_to;
    uint64_t colored_for;
    bool has_selection;
    uint32_t selection_start, selection_end;
} w32_text_state;

struct w32_view {
    pam_desktop_view_class view_class;
    bool has_parent;
    node_id parent;
    node_vec children;
    bool has_layer_of;
    window_id layer_of;
    rect frame;
    pam_desktop_decoration decoration;
    pam_desktop_layer_state layer;
    w32_text_state *text;
    bool has_text_wrap;
    float text_wrap;
    bool has_image;
    pam_desktop_image_content image;
    pam_desktop_draw_command *drawing;
    size_t drawing_count;
    w32_scroll *scroll;
    bool focusable;
    char *capture_keys;
    bool text_input;
    bool target_self;
    bool target_children;
    pam_desktop_cursor cursor;
    char *tooltip; /* NULL for None */
    pam_desktop_accessibility *accessibility;
    char *announced;
    w32_paint_cache *cache;
    w32_input *input;
    w32_media *media;
    w32_web *web;
};

float view_text_width(const w32_view *view, size2 size, insets in);
static inline size2 view_size(const w32_view *v) { return rect_size(v->frame); }
static inline rect view_bounds(const w32_view *v) { return rect_from_size(rect_size(v->frame)); }
affine view_to_parent(const w32_view *v);
point view_content_offset(const w32_view *v);
bool view_clips(const w32_view *v);
static inline bool view_has_native(const w32_view *v) { return v->input || v->web; }
/* malloc'ed, NULL when the view shows no text. */
char *view_plain_text(const w32_view *v);

typedef struct w32_placement {
    window_id window;
    rect r;
    bool has_clip;
    rect clip;
    bool visible;
    float scale;
} w32_placement;

typedef enum damage_kind { DAMAGE_CLEAN, DAMAGE_REGION, DAMAGE_ALL } damage_kind;
typedef struct w32_damage {
    damage_kind kind;
    rect region;
} w32_damage;

typedef struct w32_click {
    int32_t time, x, y;
    pam_desktop_pointer_button button;
    uint8_t count;
} w32_click;

struct w32_window {
    window_id id;
    HWND hwnd;
    w32_surface *surface;
    uint32_t dpi;
    size2 size;
    uint32_t pixel_width, pixel_height;
    bool has_root;
    node_id root;
    node_vec overlays;
    bool presented;
    w32_damage dirty;
    bool natives_dirty;
    bool decorated;
    bool resizable;
    bool has_min_size;
    size2 min_size;
    HWND modal_owner; /* NULL for None */
    bool fullscreen;
    LONG_PTR saved_style;
    WINDOWPLACEMENT saved_placement;
    bool active;
    pam_desktop_window_state state;
    bool has_hover;
    node_id hover;
    pam_desktop_cursor cursor;
    bool has_tooltip_node;
    node_id tooltip_node;
    HWND tooltip;
    point pointer;
    bool tracking_leave;
    uint8_t buttons;
    bool has_last_click;
    w32_click last_click;
    uint8_t press_count;
    bool has_bar_drag;
    w32_bar_drag bar_drag;
    bool has_scrub;
    node_id scrub;
    node_vec path;
    HWND focus_restore;
    double gesture_start;
    bool has_pan_from;
    int32_t pan_from_x, pan_from_y;
    void *automation; /* IRawElementProviderSimple* */
};

static inline float window_scale(const w32_window *w) { return (float)w->dpi / 96.0f; }
void window_damage(w32_window *w, const rect *region);

typedef struct w32_scene {
    w32_map views; /* node_id → w32_view* */
    VEC(w32_window *) windows;
    bool has_focus;
    node_id focus;
    bool focus_visible;
    node_vec natives;
    node_vec active_scrolls;
    node_vec players;
} w32_scene;

static inline w32_view *scene_view(const w32_scene *s, node_id id) { return map_get(&s->views, id); }
w32_window *scene_window(const w32_scene *s, window_id id);
w32_window *scene_window_by_hwnd(const w32_scene *s, HWND hwnd);
void scene_free(w32_scene *s);
bool scene_captures_key(const w32_scene *s, node_id id, const char *key);
void scene_create(w32_scene *s, node_id id, pam_desktop_view_class view_class);
/* Unlinks the view; the caller releases it with view_free. */
w32_view *scene_destroy(w32_scene *s, node_id id);
void view_free(w32_view *view);
void scene_set_children(w32_scene *s, node_id parent, const node_id *children, size_t count);
/* `root`: NULL leaves it, else *root (has, id); `overlays` NULL leaves them. */
void scene_set_layers(w32_scene *s, window_id window, const bool *has_root, node_id root,
                      const node_id *overlays, size_t overlay_count, bool set_overlays);
bool scene_window_of(const w32_scene *s, node_id id, window_id *out);
bool scene_world_transform(const w32_scene *s, node_id id, window_id *window, affine *out);
bool scene_is_shown(const w32_scene *s, node_id id);
void scene_damage_all(w32_scene *s, window_id window);
void scene_damage_view(w32_scene *s, node_id id);
void scene_touch_natives(w32_scene *s, node_id id);
void scene_damage_content(w32_scene *s, node_id id);
void scene_damage_subtree(w32_scene *s, node_id id);
void scene_hit_path(const w32_scene *s, window_id window, point p, node_vec *path);
rect scene_subtree_bounds(const w32_scene *s, node_id id, size_t depth, bool exact);
bool scene_placement(const w32_scene *s, node_id id, w32_placement *out);

/* ---- images.rs ------------------------------------------------------------- */

typedef struct w32_pixels {
    uint32_t width, height, stride;
    uint8_t *data;
    size_t len;
} w32_pixels;

/* `Arc<[u8]>`: the core's bytes, shared by an entry and its decode jobs. */
typedef struct w32_shared_bytes {
    volatile LONG refs;
    pam_desktop_bytes bytes;
} w32_shared_bytes;
w32_shared_bytes *shared_bytes_retain(w32_shared_bytes *shared);
void shared_bytes_release(w32_shared_bytes *shared);

typedef struct w32_image_source {
    pam_desktop_image_source_kind kind;
    w32_shared_bytes *bytes; /* BYTES */
    char *path;              /* FILE, UTF-8 */
} w32_image_source;
void image_source_copy(w32_image_source *dst, const w32_image_source *src);
void image_source_clear(w32_image_source *source);

typedef struct w32_images w32_images;
w32_images *images_new(void);
void images_free(w32_images *images);
bool images_load(w32_app *app, w32_images *images, pam_desktop_image_key key,
                 const pam_desktop_image_source *source, bool has_max, uint32_t max_dimension);
void images_release(w32_images *images, pam_desktop_image_key key);
ID2D1Bitmap1 *images_bitmap(const w32_images *images, pam_desktop_image_key key);
void images_device_lost(w32_app *app, w32_images *images);
typedef struct w32_decoded w32_decoded;
void images_decoded(w32_app *app, w32_decoded *decoded);
/* Decodes on the calling thread (svg.rs too); `error` malloc'ed on failure. */
bool images_decode(IWICImagingFactory *factory, const w32_image_source *source, bool has_max, uint32_t max,
                   w32_pixels *out, char **error);
void pixels_free(w32_pixels *pixels);

/* svg.rs */
bool svg_is_svg(const w32_image_source *source);
bool svg_rasterize(IWICImagingFactory *factory, const uint8_t *document, size_t len, bool has_max, uint32_t max,
                   w32_pixels *out, char **error);
/* `read`: the document bytes; `*owned` set when they were read from a file
 * (free it). */
bool svg_read(const w32_image_source *source, const uint8_t **data, size_t *len, uint8_t **owned, char **error);
void svg_natural_size(const uint8_t *bytes, size_t len, float *width, float *height);
uint32_t svg_raster_side(float longest, bool has_limit, uint32_t limit);

/* ---- app.rs ------------------------------------------------------------------ */

#define WM_APP_WAKE (WM_APP + 1)
#define WM_APP_FRAME (WM_APP + 2)
#define WM_APP_TASKS (WM_APP + 3)
#define WM_APP_MAIL (WM_APP + 4)
#define WM_APP_PUMP (WM_APP + 5)
#define WM_APP_TRAY (WM_APP + 6)

typedef struct w32_theme {
    bool dark;
    color window, text, highlight, highlight_text, accent;
} w32_theme;
w32_theme theme_new(bool dark);

typedef void (*w32_task_fn)(w32_app *app, void *data);
typedef struct w32_task {
    w32_task_fn run;
    void *data;
    void (*drop)(void *data); /* NULL: free() */
} w32_task;

typedef enum mail_kind { MAIL_IMAGE, MAIL_NOTIFICATION, MAIL_MEDIA, MAIL_PRINTED } mail_kind;
typedef struct w32_mail {
    mail_kind kind;
    w32_decoded *image;
    char *id, *action; /* notification (action NULL for None) */
    uint64_t player;   /* media */
    uint32_t event;
    uintptr_t first;
    uint32_t second;
    void *data; /* MAIL_PRINTED: a completion to run on the UI thread */
} w32_mail;

typedef struct w32_mailbox {
    CRITICAL_SECTION lock;
    VEC(w32_mail) queue;
    HWND hwnd;
} w32_mailbox;
void mailbox_post(w32_mailbox *mailbox, w32_mail mail);
void mailbox_wake(w32_mailbox *mailbox);

typedef struct w32_clock {
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE signal;
    bool requested, stopped;
    HWND hwnd;
    HANDLE thread;
} w32_clock;

typedef struct w32_shell w32_shell;     /* shell.rs ShellState */
typedef struct w32_media_shared w32_media_shared;

struct w32_app {
    /* Outbox */
    pam_desktop_event_queue *queue;
    bool pending;
    /* State */
    int borrowed;
    w32_graphics graphics;
    w32_text_engine text;
    w32_scene scene;
    w32_images *images;
    w32_shadow_cache shadows;
    w32_shell *shell;
    w32_media_shared *media;
    w32_theme theme;
    bool system_dark;
    int8_t forced_dark; /* PAM_DESKTOP_UNSET, 0, 1 */
    bool reduced_motion;
    float text_scale;
    bool content_protected;
    bool core_frame_requested;
    bool tick_pending;
    uint64_t last_tick_ms;
    w32_clock clock;
    LARGE_INTEGER started, frequency;
    /* App */
    w32_mailbox mailbox;
    HINSTANCE instance;
    char *application_id;
    HWND message_window;
    VEC(w32_task) tasks;
    size_t tasks_head;
    bool tasks_posted;
    bool pump_posted;
    bool repaint_pending;
    bool draining;
    bool quitting;
    bool menus_dark;
    /* Replay (no runtime): the pump only collects events. */
    void (*pump_hook)(w32_app *app);
};

/* The application of the UI thread. */
w32_app *app_current(void);
HRESULT app_install(HINSTANCE instance, const char *application_id, pam_desktop_event_queue *events,
                    w32_app **out);
void app_uninstall(w32_app *app);
void app_free(w32_app *app);
/* `with_state`: false when the state is borrowed up the stack. */
bool app_borrow(w32_app *app);
void app_release(w32_app *app);
uint64_t app_now_ms(w32_app *app);
void app_emit(w32_app *app, const pam_desktop_backend_event *event);
void app_emit_later(w32_app *app, const pam_desktop_backend_event *event);
void app_post_pump(w32_app *app);
void app_post_pump_if_pending(w32_app *app);
void app_mark_pending(w32_app *app);
void app_pump(w32_app *app);
void app_note_missed_paint(w32_app *app);
void app_defer(w32_app *app, w32_task task);
void app_schedule_wake(w32_app *app, uint32_t delay_ms);
/* State helpers. */
void app_request_tick(w32_app *app);
void app_resume_frames(w32_app *app);
w32_scroll_context app_scrolling(w32_app *app);
void app_schedule_scroll_work(w32_app *app);
bool app_dark(const w32_app *app);
void app_device_lost(w32_app *app);
bool app_any_window_visible(const w32_app *app);
/* Outbox push without a pump (`state.events.push`). */
void app_outbox_push(w32_app *app, const pam_desktop_backend_event *event);

/* ---- events.rs ----------------------------------------------------------------- */

pam_desktop_modifiers events_modifiers(void);
bool events_is_modifier(uint32_t key);
/* W3C key name (malloc'ed). */
char *events_key_name(uint32_t key, uint32_t scan_code);
/* 0 for None. */
bool events_virtual_key(const char *name, uint16_t *out);
char *events_accelerator_label(const pam_desktop_accelerator *accelerator);
/* `char::to_uppercase`: up to three code points in `out`, their count returned. */
size_t upper_char(uint32_t cp, uint32_t out[3]);

/* ---- window.rs -------------------------------------------------------------- */

void window_register_class(w32_app *app);
void window_open(w32_app *app, window_id window, const pam_desktop_window_config *config);
void window_close(w32_app *app, window_id window);
void window_metrics(w32_app *app, window_id window, pam_desktop_window_metrics *out);
void window_present(w32_app *app, window_id window);
pam_desktop_window_state window_state_of(w32_app *app, window_id window);
void window_command(w32_app *app, window_id window, const pam_desktop_window_command *command);
void window_begin_drag(w32_app *app, window_id window);
bool window_set_content_protection(w32_app *app, bool enabled);
void window_close_all(w32_app *app);
bool window_capture_message(w32_app *app, const MSG *message);
void window_pointer_from_child(w32_app *app, HWND child, pam_desktop_pointer_phase phase,
                               pam_desktop_pointer_button button, LPARAM lparam);
void window_pointer_left_child(w32_app *app, HWND child);
void window_key_from_child(w32_app *app, HWND child, bool pressed, WPARAM wparam, LPARAM lparam);
LPCWSTR window_system_cursor(pam_desktop_cursor cursor);
/* Draws a window now (WM_PAINT). */
void window_paint(w32_app *app, HWND hwnd, window_id window);

/* ---- render.rs ---------------------------------------------------------------- */

typedef enum render_outcome { OUTCOME_PRESENTED, OUTCOME_SKIPPED, OUTCOME_DEVICE_LOST } render_outcome;
render_outcome render_window(w32_app *app, window_id window);
/* Premultiplied BGRA (malloc'ed) of a view and its subtree. */
bool render_snapshot_view(w32_app *app, node_id id, uint8_t **pixels, uint32_t *width, uint32_t *height);
/* The window's content as it is painted, at its own scale, without
 * presenting: premultiplied BGRA, top row first (capture for replays). */
bool render_capture_window(w32_app *app, window_id window, uint8_t **pixels, uint32_t *width, uint32_t *height);

/* ---- focus.rs ------------------------------------------------------------------ */

void focus_set(w32_app *app, bool has_id, node_id id);
void focus_native_changed(w32_app *app, node_id id, bool focused);
bool focus_advance(w32_app *app, window_id window, bool forward);

/* ---- native.rs -------------------------------------------------------------- */

void native_sync(w32_app *app, window_id window);
void native_parent_destroyed(w32_app *app, HWND parent);

/* ---- input.rs (EDIT text inputs) ----------------------------------------- */

w32_input *input_host_new(bool multiline);
void input_release(w32_app *app, w32_input *input);
bool input_is_enabled(const w32_input *input);
HWND input_hwnd(const w32_input *input);
void input_cancel_focus(w32_input *input);
void input_configure(w32_app *app, node_id id, const pam_desktop_input_config *config);
void input_set_text(w32_app *app, node_id id, pam_desktop_str text, bool has_selection, uint32_t start,
                    uint32_t end);
void input_set_selection(w32_app *app, node_id id, uint32_t start, uint32_t end);
bool input_focus(w32_app *app, node_id id);
void input_place(w32_app *app, node_id id, const w32_placement *placement);
void input_detach(w32_app *app, node_id id, HWND parent);
void input_parent_destroyed(w32_input *input, HWND parent);
void input_notification(w32_app *app, HWND control, uint32_t code);
bool input_control_colors(w32_app *app, HWND control, WPARAM wparam, LRESULT *result);
void input_edit_command(UINT message);

/* ---- media.rs, webview.rs ---------------------------------------------------- */

w32_media *media_player_new(void);
void media_release(w32_app *app, w32_media *media);
void media_apply(w32_app *app, node_id id, const pam_desktop_media_state *state);
bool media_position(w32_app *app, node_id id, double *position, double *duration);
bool media_tick(w32_app *app);
void media_device_lost(w32_app *app);
void media_recover(w32_app *app);
void media_shutdown(w32_app *app);
void media_on_engine_event(w32_app *app, uint64_t player, uint32_t event, uintptr_t first, uint32_t second);
typedef enum media_press { MEDIA_MISSED, MEDIA_TAKEN, MEDIA_SCRUB } media_press;
media_press media_press_at(w32_app *app, const node_id *path, size_t count, point p, node_id *scrub);
void media_hover(w32_app *app, window_id window, point p);
void media_scrub(w32_app *app, node_id id, const point *p, bool done);
bool media_paint_video(w32_media *media, ID2D1DeviceContext *context, w32_device *device, size2 size);
void media_paint_controls(w32_media *media, ID2D1DeviceContext *context, w32_device *device,
                          w32_graphics *graphics, w32_text_engine *text, size2 size);

w32_web *web_host_new(node_id id);
void web_release(w32_app *app, w32_web *web);
void web_apply(w32_app *app, node_id id, const pam_desktop_web_view_state *state);
bool web_focus(w32_app *app, node_id id);
void web_place(w32_app *app, node_id id, const w32_placement *placement);
void web_detach(w32_app *app, node_id id, HWND parent);
void web_parent_destroyed(w32_web *web, HWND parent);
void web_window_moved(w32_app *app, window_id window);
void web_close_retired(void);
void web_shutdown(void);

/* ---- shell.rs, menu_theme.rs, instance.rs, share.rs, printing.rs ---------- */

w32_shell *shell_new(void);
void shell_free(w32_shell *shell);
bool shell_system_prefers_dark(void);
bool shell_reduced_motion(void);
float shell_text_scale(void);
float shell_refresh_rate(HWND hwnd);
void shell_apply_title_bar_theme(HWND hwnd, bool dark);
void shell_set_appearance(w32_app *app, int8_t dark);
void shell_system_appearance_changed(w32_app *app);
void shell_system_metrics_changed(w32_app *app);
void shell_clipboard_set_text(w32_app *app, pam_desktop_str text);
void shell_clipboard_text(w32_app *app, pam_desktop_clipboard_done done, void *context);
void shell_show_alert(w32_app *app, window_id window, const pam_desktop_alert_config *alert,
                      pam_desktop_alert_done done, void *context);
void shell_set_menu_bar(w32_app *app, pam_desktop_menu menu);
void shell_popup_menu(w32_app *app, window_id window, point position, pam_desktop_menu menu,
                      pam_desktop_menu_done done, void *context);
void shell_set_tray(w32_app *app, const pam_desktop_tray_config *tray);
void shell_pick_files(w32_app *app, window_id window, const pam_desktop_file_dialog_config *config,
                      pam_desktop_files_done done, void *context);
void shell_notify(w32_app *app, const pam_desktop_notification_config *notification);
void shell_set_shortcuts(w32_app *app, const pam_desktop_shortcut *shortcuts, size_t count);
void shell_menu_command(w32_app *app, window_id window, uint32_t command);
void shell_hot_key(w32_app *app, int32_t id);
bool shell_translate_accelerator(w32_app *app, const MSG *message);
void shell_taskbar_progress(HWND hwnd, bool has_value, float progress);
void shell_taskbar_badge(w32_app *app, bool has_value, uint32_t count);
void shell_shutdown(w32_app *app);

#define WM_UAHDRAWMENU 0x0091
#define WM_UAHDRAWMENUITEM 0x0092
void menu_theme_apply(w32_app *app, bool dark, const HWND *windows, size_t count);
bool menu_theme_draw_bar(HWND hwnd, UINT message, LPARAM lparam);
void menu_theme_paint_bar_edge(HWND hwnd);

typedef struct w32_instance_lock w32_instance_lock;
/* True: handed over to the first instance (exit). */
bool instance_acquire(const char *application_id, const char *launch_url, w32_instance_lock **lock);
HWND instance_listen(w32_app *app);
void instance_stop(HWND window);
void instance_release(w32_instance_lock *lock);

bool share_share(w32_app *app, window_id window, const pam_desktop_share_request *request);
void share_shutdown(void);

void printing_print(HWND parent, const pam_desktop_print_document *document, pam_desktop_print_done done,
                    void *context);

/* ---- accessibility.rs, dragdrop.rs ------------------------------------------- */

bool accessibility_get_object(w32_app *app, HWND hwnd, window_id window, WPARAM wparam, LPARAM lparam,
                              LRESULT *result);
void accessibility_view_destroyed(w32_app *app, node_id id);
void accessibility_control_created(w32_app *app, node_id id, HWND control);
void accessibility_content_changed(w32_app *app, node_id id);
void accessibility_state_changed(w32_app *app, node_id id, const pam_desktop_accessibility *previous);
void accessibility_focus_changed(w32_app *app, node_id id);
bool accessibility_announce(w32_app *app, pam_desktop_str message, bool assertive);
bool accessibility_screen_reader_active(void);
void accessibility_window_destroyed(HWND hwnd);

void dragdrop_register(w32_app *app, HWND hwnd, window_id window);
void dragdrop_revoke(HWND hwnd);
void dragdrop_begin_text_drag(w32_app *app, window_id window, node_id source, pam_desktop_str text);

/* ---- backend.c ------------------------------------------------------------------ */

extern const pam_desktop_backend_vtable W32_VTABLE;
void backend_prepare_process(const char *application_id);

#endif

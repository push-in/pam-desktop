/* Internal declarations of the GTK backend (one section per Rust module of
   crates/pam-desktop-gtk). */
#ifndef PGTK_GTK_BACKEND_H
#define PGTK_GTK_BACKEND_H

#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdint.h>

/* The core helpers backends call on core values (docs/backend-abi.md):
   gradients, styles, backdrop, inline boxes and spacers, web view
   navigation, i18n, and system.rs locale_tag. */
#include "pam_desktop_backend.h"
#include "pd_backend_helpers.h"
#include "pd_core_modules.h"
#include "pd_i18n.h"
#include "../include/pam_desktop_gtk.h"

/* ---- Rust numeric casts (`as`: saturating, NaN to 0) -------------------- */

static inline int32_t pgtk_f64_to_i32(double v)
{
    if (v != v)
        return 0;
    if (v >= 2147483647.0)
        return INT32_MAX;
    if (v <= -2147483648.0)
        return INT32_MIN;
    return (int32_t)v;
}
static inline int32_t pgtk_f32_to_i32(float v) { return pgtk_f64_to_i32((double)v); }
static inline int64_t pgtk_f64_to_i64(double v)
{
    if (v != v)
        return 0;
    if (v >= 9223372036854775807.0)
        return INT64_MAX;
    if (v <= -9223372036854775808.0)
        return INT64_MIN;
    return (int64_t)v;
}
static inline uint32_t pgtk_f64_to_u32(double v)
{
    if (v != v || v <= 0.0)
        return 0;
    if (v >= 4294967295.0)
        return UINT32_MAX;
    return (uint32_t)v;
}
static inline uint32_t pgtk_f32_to_u32(float v) { return pgtk_f64_to_u32((double)v); }
static inline uint8_t pgtk_f64_to_u8(double v)
{
    if (v != v || v <= 0.0)
        return 0;
    if (v >= 255.0)
        return 255;
    return (uint8_t)v;
}
static inline uint8_t pgtk_f32_to_u8(float v) { return pgtk_f64_to_u8((double)v); }
static inline uint16_t pgtk_f64_to_u16(double v)
{
    if (v != v || v <= 0.0)
        return 0;
    if (v >= 65535.0)
        return 65535;
    return (uint16_t)v;
}
/* Rust f32::clamp / f64::clamp (min <= max). */
static inline float pgtk_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline double pgtk_clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Rust's `Display` of an f32/f64 (shortest round trip, no exponent):
   10.0 -> "10", 6.5 -> "6.5". Returns `buffer`. */
char *pgtk_fmt_f32(float value, char buffer[64]);
char *pgtk_fmt_f64(double value, char buffer[64]);

/* A copy of `text` without leading and trailing whitespace (g_free). */
char *pgtk_trim_dup(const char *text);

/* glib::timeout_add_local_once / idle_add_local_full(.., Break) for GLib
   2.72 (no g_timeout_add_once). */
guint pgtk_timeout_once(guint ms, void (*function)(gpointer data), gpointer data);
guint pgtk_idle_once(gint priority, void (*function)(gpointer data), gpointer data);
/* With `destroy` called on `data` after the run (or when removed unrun). */
guint pgtk_timeout_once_full(guint ms, void (*function)(gpointer data), gpointer data, GDestroyNotify destroy);
guint pgtk_idle_once_full(gint priority, void (*function)(gpointer data), gpointer data, GDestroyNotify destroy);

/* ---- events -------------------------------------------------------------- */

static inline void pgtk_push(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event)
{
    pam_desktop_event_queue_push(queue, event);
}
/* `emit`: pushes a copy of `event` from an idle source of `priority`. */
void pgtk_push_later(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event, gint priority);
pam_desktop_backend_event *pgtk_event_copy(const pam_desktop_backend_event *event);
void pgtk_event_free(pam_desktop_backend_event *event);

/* ---- fonts.rs ------------------------------------------------------------ */

void pgtk_invalidate_map(PangoFontMap *map);
/* "hintnone".."hintfull" from Fontconfig's defaults; NULL when unset. */
const char *pgtk_default_hint_style(void);
void pgtk_fonts_set_root(const char *root);
/* The canonical file of an asset:// font inside `root`; NULL if refused. */
char *pgtk_asset_path(const char *root, const char *source);
/* The font's family ("" when not loadable) and whether the map changed. */
char *pgtk_font_family(const char *source, bool *changed);
/* A CSS font-family list as a Pango family list. */
char *pgtk_font_stack(const char *list, bool *changed);
/* A resolved Pango family list as a GTK CSS font-family list. */
char *pgtk_css_list(const char *pango);

/* ---- core value predicates (style.rs, color.rs) ------------------------- */

static inline bool pgtk_radii_is_zero(pam_desktop_radii radii)
{
    return radii.top_left == 0.0f && radii.top_right == 0.0f && radii.bottom_right == 0.0f &&
           radii.bottom_left == 0.0f;
}
static inline bool pgtk_border_has_width(const pam_desktop_border *border)
{
    return border->widths[0] > 0.0f || border->widths[1] > 0.0f || border->widths[2] > 0.0f ||
           border->widths[3] > 0.0f;
}
static inline bool pgtk_border_is_visible(const pam_desktop_border *border)
{
    for (int i = 0; i < 4; i++)
        if (border->widths[i] > 0.0f && border->colors[i].a != 0)
            return true;
    return false;
}

/* ---- paint.rs ------------------------------------------------------------ */

GdkRGBA pgtk_rgba(pam_desktop_color color);
graphene_rect_t pgtk_bounds(pam_desktop_size size);
GskRoundedRect pgtk_rounded(pam_desktop_size size, pam_desktop_radii radii, pam_desktop_insets insets);
void pgtk_note_renderer(GtkWidget *widget);
void pgtk_paint_background(GtkSnapshot *snapshot, pam_desktop_size size,
                           const pam_desktop_decoration *decoration);
void pgtk_paint_border(GtkSnapshot *snapshot, pam_desktop_size size,
                       const pam_desktop_decoration *decoration);
void pgtk_paint_drawing(cairo_t *context, const pam_desktop_draw_command *commands, size_t count,
                        double hairline);

/* ---- text.rs ------------------------------------------------------------- */

/* An inline box fragment of a laid out paragraph (text::box_fragments). */
typedef struct {
    pam_desktop_rect rect;
    pam_desktop_decoration decoration; /* no gradients, shadows or boxes */
} PgtkFragment;

float pgtk_text_line_height(float value);
PangoWeight pgtk_text_weight(uint16_t weight);
double pgtk_text_face_size(float size);
float pgtk_text_baseline_shift(PangoLayout *layout, const pam_desktop_text_block *block);
void pgtk_text_configure(PangoLayout *layout, const pam_desktop_text_block *block);
void pgtk_text_use_subpixel_positions(PangoLayout *layout);
bool pgtk_text_nowrap(const pam_desktop_text_block *block);
float pgtk_text_alignment_shift(const pam_desktop_text_block *block);
void pgtk_text_set_width(PangoLayout *layout, float width);
pam_desktop_text_metrics pgtk_text_measure(PangoLayout *layout, const pam_desktop_text_block *block,
                                           float max_width);
bool pgtk_text_control_metrics(PangoLayout *layout, const pam_desktop_text_block *block,
                               pam_desktop_char_metrics *out);
float pgtk_text_height(PangoLayout *layout);
size_t pgtk_text_byte_offset(const char *text, size_t len, uint32_t utf16);
void pgtk_text_set_selection(PangoLayout *layout, const pam_desktop_text_block *block, bool has_range,
                             uint32_t start, uint32_t end);
uint32_t pgtk_text_index_at(PangoLayout *layout, const pam_desktop_spacer_map *map, float x, float y);
/* GArray of PgtkFragment (g_array_unref). */
GArray *pgtk_text_box_fragments(PangoLayout *layout, const pam_desktop_text_block *block);

/* ---- values (owned copies of ABI values) ---------------------------------- */

pam_desktop_str pgtk_str_dup(pam_desktop_str text);
void pgtk_str_clear(pam_desktop_str *text);
bool pgtk_str_eq(pam_desktop_str a, pam_desktop_str b);

/* capture_png.c */
bool pgtk_save_capture_png(GdkTexture *texture, const char *path);
/* A borrowed view of a C string ("" for NULL). */
pam_desktop_str pgtk_str_from(const char *text);
void pgtk_decoration_copy(pam_desktop_decoration *dst, const pam_desktop_decoration *src);
void pgtk_decoration_clear(pam_desktop_decoration *decoration);
void pgtk_text_block_copy(pam_desktop_text_block *dst, const pam_desktop_text_block *src);
void pgtk_text_block_clear(pam_desktop_text_block *block);
pam_desktop_draw_command *pgtk_draw_commands_copy(const pam_desktop_draw_command *commands, size_t count);
void pgtk_draw_commands_free(pam_desktop_draw_command *commands, size_t count);
bool pgtk_backdrop_box_eq(const pam_desktop_backdrop_box *a, const pam_desktop_backdrop_box *b);

/* ---- view.rs ------------------------------------------------------------- */

/* Where a parent places a child widget. */
typedef struct {
    pam_desktop_rect frame;
    pam_desktop_affine transform;
    bool pointer_targetable;
    /* The child takes exactly its frame width and clips what does not fit. */
    bool clip_width;
} PgtkChildLayout;

bool pgtk_layout_of(GtkWidget *widget, PgtkChildLayout *out);
/* `set_layout`: the widget's layout, created with the defaults if needed,
   for the caller to update. */
PgtkChildLayout *pgtk_layout_entry(GtkWidget *widget);
void pgtk_forget_layout(GtkWidget *widget);

static inline bool pgtk_affine_is_identity(pam_desktop_affine t)
{
    return t.a == 1.0f && t.b == 0.0f && t.c == 0.0f && t.d == 1.0f && t.tx == 0.0f && t.ty == 0.0f;
}
static inline bool pgtk_affine_is_translation(pam_desktop_affine t)
{
    return t.a == 1.0f && t.b == 0.0f && t.c == 0.0f && t.d == 1.0f;
}

typedef struct {
    pam_desktop_text_content content; /* owned */
    PangoLayout *layout;
    float wrapped_to;
    bool has_selection;
    uint32_t selection_start, selection_end;
    pam_desktop_spacer_map spacers;
    GArray *boxes; /* PgtkFragment */
    float baseline_shift;
    float line_phase;
} PgtkTextState;

typedef void (*PgtkResize)(void *data, float width, float height);

typedef struct {
    bool pointer_passthrough;
    bool has_image;
    pam_desktop_image_content image;
    GdkTexture *texture;
    pam_desktop_draw_command *drawing;
    size_t drawing_count;
    pam_desktop_size size;
    bool has_text_geometry;
    pam_desktop_text_geometry text_geometry;
    pam_desktop_decoration decoration; /* owned */
    PgtkTextState *text;
    bool has_content_size;
    pam_desktop_size content_size;
    PgtkResize on_resize;
    void *on_resize_data;
    GDestroyNotify on_resize_destroy;
    float blur;
} PgtkViewState;

#define PAM_TYPE_VIEW (pam_view_get_type())
G_DECLARE_FINAL_TYPE(PamView, pam_view, PAM, VIEW, GtkWidget)

PamView *pam_view_new(void);
PgtkViewState *pam_view_state(PamView *view);
void pam_view_set_text_geometry(PamView *view, pam_desktop_text_geometry geometry);
void pam_view_set_size(PamView *view, pam_desktop_size size);
void pam_view_set_decoration(PamView *view, const pam_desktop_decoration *decoration);
void pam_view_set_text(PamView *view, const pam_desktop_text_content *content);
void pam_view_set_text_selection(PamView *view, bool has_range, uint32_t start, uint32_t end);
bool pam_view_text_index_at(PamView *view, float x, float y, uint32_t *out);
/* Takes a reference to `texture`; NULL clears the image. */
void pam_view_set_image(PamView *view, const pam_desktop_image_content *content, GdkTexture *texture);
void pam_view_set_drawing(PamView *view, const pam_desktop_draw_command *commands, size_t count);
void pam_view_cache_rows(PamView *view, GtkScrolledWindow *scrolled);
void pam_view_set_content_size(PamView *view, bool has_size, pam_desktop_size size);
void pam_view_set_on_resize(PamView *view, PgtkResize on_resize, void *data, GDestroyNotify destroy);
bool pgtk_view_backdrop_inside(GtkWidget *widget);
float pgtk_snap_text_top(float top);
/* `subtract(area, holes)`: GArray of pam_desktop_rect. */
GArray *pgtk_subtract(pam_desktop_rect area, const pam_desktop_rect *holes, size_t count);
void pgtk_skia_over_matrix(pam_desktop_color fill, graphene_matrix_t *matrix, graphene_vec4_t *offset);

/* ---- prof.rs ------------------------------------------------------------- */

typedef struct {
    const char *name;
    gint64 started;
} PgtkSpan;

bool pgtk_prof_enabled(void);
PgtkSpan pgtk_span_new(const char *name);
void pgtk_span_drop(PgtkSpan *span);
/* The calls since the last report, heaviest first, when they add up to
   2 ms; NULL otherwise (g_free). */
char *pgtk_prof_report(void);
#define PGTK_SPAN(name)                                                          \
    PgtkSpan pgtk_span_ __attribute__((cleanup(pgtk_span_drop))) = pgtk_span_new(name)

/* ---- trim.rs --------------------------------------------------------- */

void pgtk_trim_watch(GtkWidget *window);

/* ---- x11.rs ---------------------------------------------------------- */

bool pgtk_x11_center(GtkWindow *window);
void pgtk_x11_set_always_on_top(GtkWindow *window, bool enabled);
/* 1 managed, 0 not managed, -1 not X11. */
int pgtk_x11_xsettings_managed(GdkDisplay *display);

/* ---- compat.rs --------------------------------------------------------- */

bool pgtk_scrolls_in_wheel_steps(GtkEventControllerScroll *controller);
void pgtk_set_content_fit(GtkPicture *picture, pam_desktop_image_fit fit);
GdkContentProvider *pgtk_file_list(const char *const *paths, size_t len);
GdkRGBA pgtk_widget_color(GtkWidget *widget);
bool pgtk_push_alpha_mask(GtkSnapshot *snapshot);
void pgtk_append_scaled_texture(GtkSnapshot *snapshot, GdkTexture *texture, GskScalingFilter filter,
                                const graphene_rect_t *bounds);
bool pgtk_stroke_rounded_rect(GtkSnapshot *snapshot, const GskRoundedRect *rect, float width,
                              const float *dash, size_t dash_len, bool round, const GdkRGBA *color);
void pgtk_load_css(GtkCssProvider *provider, const char *css);
bool pgtk_announce(GtkWidget *widget, const char *message, bool assertive);
void pgtk_launch_uri(GtkWindow *parent, const char *uri);
void pgtk_open_with(GtkWindow *parent, GFile *file);
void pgtk_show_in_folder(GtkWindow *parent, GFile *file);

typedef struct {
    const char *message;
    const char *detail;
    const char *const *buttons;
    size_t buttons_len;
    bool has_cancel;
    size_t cancel;
    size_t default_button;
} PgtkAlert;

void pgtk_choose(GtkWindow *parent, const PgtkAlert *alert, pam_desktop_alert_done done, void *data);

typedef enum { PGTK_PICK_OPEN, PGTK_PICK_OPEN_MULTIPLE, PGTK_PICK_SAVE, PGTK_PICK_FOLDER } PgtkPick;

typedef struct {
    PgtkPick pick;
    const char *title;
    const char *initial_name;
    GFile *initial_folder; /* NULL = None */
    GtkFileFilter **filters;
    size_t filters_len;
} PgtkFileDialog;

/* The chosen files (empty when cancelled); borrowed for the call. */
typedef void (*PgtkFilesDone)(void *data, GFile **files, size_t len);
void pgtk_pick_files(GtkWindow *parent, const PgtkFileDialog *config, PgtkFilesDone done, void *data);

/* ---- raster.rs ---------------------------------------------------------- */

#define PGTK_ROWS_KEPT_US ((gint64)1000 * 1000)

typedef struct {
    GHashTable *entries; /* GtkWidget* -> entry */
    bool scrolled;
    gint64 scrolled_at;
} PgtkRowCache;

bool pgtk_software_rendered(GtkWidget *widget);
void pgtk_row_cache_init(PgtkRowCache *cache);
void pgtk_row_cache_clear(PgtkRowCache *cache);
bool pgtk_row_cache_active(const PgtkRowCache *cache);
bool pgtk_row_cache_scrolled(PgtkRowCache *cache);
/* -1 when released (or idle), else the microseconds still to wait. */
gint64 pgtk_row_cache_release(PgtkRowCache *cache);
bool pgtk_row_cache_snapshot_children(PgtkRowCache *cache, GtkWidget *view, GtkSnapshot *snapshot);
void pgtk_keep_pace(GtkWidget *view);

/* ---- glyphs.rs (Raster) -------------------------------------------------- */

bool pgtk_raster_append(GtkWidget *widget, GtkSnapshot *snapshot, PangoLayout *layout,
                        const GdkRGBA *color, double origin_x, double origin_y, double phase,
                        int scale);
void pgtk_raster_clear(void);

/* ---- input.rs ------------------------------------------------------------ */

typedef struct PgtkInputHost PgtkInputHost;
uint32_t pgtk_char_to_utf16(const char *text, uint32_t chars);
uint32_t pgtk_utf16_to_char(const char *text, uint32_t offset);
PgtkInputHost *pgtk_input_host_new(pam_desktop_node_id id, bool multiline, PamView *container,
                                   pam_desktop_event_queue *events);
void pgtk_input_host_free(PgtkInputHost *host);
GtkWidget *pgtk_input_host_focus_target(PgtkInputHost *host);
void pgtk_input_host_layout(PgtkInputHost *host, pam_desktop_size size, PamView *container);
void pgtk_input_host_configure(PgtkInputHost *host, const pam_desktop_input_config *config, PamView *container);
void pgtk_input_host_set_text(PgtkInputHost *host, const char *value, bool has_selection, uint32_t start,
                              uint32_t end);
void pgtk_input_host_set_selection(PgtkInputHost *host, uint32_t start, uint32_t end);
void pgtk_input_host_destroy(PgtkInputHost *host);
void pgtk_input_show_placeholder(PamView *container, const pam_desktop_input_config *config, bool empty);

/* ---- system.rs ----------------------------------------------------------- */

bool pgtk_unwrap_number(GVariant *value, uint32_t *out);
int8_t pgtk_scheme_is_dark(uint32_t scheme);
bool pgtk_prefers_dark(bool forced);
float pgtk_font_scale(void);
bool pgtk_reduced_motion(void);
typedef struct PgtkSystemWatch PgtkSystemWatch;
PgtkSystemWatch *pgtk_system_watch_new(pam_desktop_event_queue *events);
void pgtk_system_watch_free(PgtkSystemWatch *watch);

/* ---- shell.rs ------------------------------------------------------------ */

char *pgtk_accelerator_string(const pam_desktop_accelerator *accelerator);
typedef struct PgtkShell PgtkShell;
/* `id` NULL: dismissed. */
typedef void (*PgtkMenuChosen)(void *data, const char *id);
typedef void (*PgtkPathsDone)(void *data, const char *const *paths, size_t count);
typedef void (*PgtkStateChanged)(void *data, pam_desktop_window_state state);
PgtkShell *pgtk_shell_new(GtkApplication *application, pam_desktop_event_queue *events);
void pgtk_shell_free(PgtkShell *shell);
void pgtk_shell_set_menu_bar(PgtkShell *shell, const pam_desktop_menu_node *menu, size_t count, GtkWindow *window,
                             pam_desktop_window_id main);
void pgtk_shell_popup_menu(PgtkShell *shell, PamView *host, pam_desktop_point position,
                           const pam_desktop_menu_node *menu, size_t count, PgtkMenuChosen done, void *data,
                           GDestroyNotify destroy);
void pgtk_shell_pick_files(PgtkShell *shell, GtkWindow *parent, const pam_desktop_file_dialog_config *config,
                           PgtkPathsDone done, void *data);
void pgtk_shell_notify(PgtkShell *shell, const pam_desktop_notification_config *notification);
void pgtk_window_command(GtkWindow *window, PamView *host, const pam_desktop_window_command *command);
pam_desktop_window_state pgtk_window_state(GtkWindow *window);
void pgtk_watch_toplevel_state(GtkWindow *window, PgtkStateChanged changed, void *data, GDestroyNotify destroy);
void pgtk_watch_window_state(GtkWindow *window, pam_desktop_window_id id, pam_desktop_event_queue *events);
void pgtk_accept_file_drops(PamView *host, pam_desktop_window_id window, pam_desktop_event_queue *events);
void pgtk_accept_text_drops(PamView *host, pam_desktop_window_id window, pam_desktop_event_queue *events);
const char *pgtk_cursor_name(pam_desktop_cursor cursor);

/* ---- share.rs ------------------------------------------------------------ */

bool pgtk_share_is_link(const char *text);
pam_desktop_menu_node *pgtk_share_entries(const pam_desktop_share_request *request, bool attachments, size_t *count);
bool pgtk_share_open(PgtkShell *shell, GtkWindow *window, PamView *host, const pam_desktop_share_request *request);

/* ---- hotkeys.rs ---------------------------------------------------------- */

uint32_t pgtk_keysym(const char *key);
char *pgtk_portal_trigger(const pam_desktop_accelerator *accelerator);
typedef struct PgtkHotkeys PgtkHotkeys;
PgtkHotkeys *pgtk_hotkeys_new(pam_desktop_event_queue *events);
void pgtk_hotkeys_set(PgtkHotkeys *hotkeys, const pam_desktop_shortcut *shortcuts, size_t count);
void pgtk_hotkeys_free(PgtkHotkeys *hotkeys);

/* ---- accessibility.rs ------------------------------------------------------ */

void pgtk_accessibility_apply(GtkWidget *widget, const pam_desktop_accessibility *accessibility, const char *text,
                              char **announced, bool native);
bool pgtk_screen_reader_active(void);

/* ---- printing.rs ----------------------------------------------------------- */

void pgtk_print(GtkWindow *parent, const pam_desktop_print_document *document, pam_desktop_print_done done,
                void *context);

/* ---- tray.rs --------------------------------------------------------------- */

typedef struct PgtkTrayHost PgtkTrayHost;
PgtkTrayHost *pgtk_tray_new(const char *application_id, const char *title, pam_desktop_event_queue *events);
void pgtk_tray_set(PgtkTrayHost *tray, const pam_desktop_tray_config *config);
void pgtk_tray_free(PgtkTrayHost *tray);

/* ---- media.rs -------------------------------------------------------------- */

typedef struct PgtkMediaHost PgtkMediaHost;
PgtkMediaHost *pgtk_media_new(pam_desktop_node_id id, PamView *container, pam_desktop_event_queue *events);
GtkWidget *pgtk_media_widget(PgtkMediaHost *host);
void pgtk_media_apply(PgtkMediaHost *host, const pam_desktop_media_state *state);
bool pgtk_media_position(PgtkMediaHost *host, double *position, double *duration);
void pgtk_media_destroy(PgtkMediaHost *host);

/* ---- webview.rs ------------------------------------------------------------ */

extern const char PGTK_WEBVIEW_UNAVAILABLE[];
typedef struct PgtkWebHost PgtkWebHost;
PgtkWebHost *pgtk_web_new(pam_desktop_node_id id, PamView *container, pam_desktop_event_queue *events);
GtkWidget *pgtk_web_widget(PgtkWebHost *host);
void pgtk_web_apply(PgtkWebHost *host, const pam_desktop_web_view_state *state);
void pgtk_web_destroy(PgtkWebHost *host);
/* The token of a view's bridge: 16 random bytes (getrandom), in hex. */
#define PGTK_WEB_TOKEN_LEN 32
bool pgtk_web_token(char token[PGTK_WEB_TOKEN_LEN + 1]);
/* The top-frame bridge script for `token` (g_free). */
char *pgtk_web_bridge(const char *token);
/* The message without its token, or NULL when it does not start with it. */
const char *pgtk_web_unwrap(const char *token, const char *message);


/* ---- backend.rs -------------------------------------------------------- */

/* GDK key symbol to the W3C UI Events `key` value (g_free). */
char *pgtk_key_name(guint key);
/* The widget opacity of a layer: 0 becomes the lowest pickable alpha step. */
float pgtk_pickable_opacity(float opacity);
/* `decode_side(longest, limit, vector)`: `limit` <= 0 is none; 0 is none. */
int pgtk_decode_side(int longest, int limit, bool vector);
void pgtk_style_scrollbar(GtkScrolledWindow *scrolled, const pam_desktop_scroll_config *config);
void pgtk_style_gutter(GtkScrolledWindow *scrolled, const pam_desktop_decoration *decoration);
void pgtk_prepare_display(void);
/* Whether a device renders (a DRM render node other than vgem, or NVIDIA). */
bool pgtk_gpu_device(void);
/* Before gtk_init: without a GPU, keeps GTK off Mesa's software GL and
   Vulkan (the switches of GTK `gtk_minor`), unless the user chose a renderer. */
void pgtk_skip_gpu_stacks(unsigned gtk_minor, bool gpu);

#endif

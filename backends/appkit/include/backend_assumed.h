/* AppKit copy: from pam-desktop-s9-win32 backends/win32/include/backend_assumed.h (stage 9,
   commit 5907ac0), plus the "AppKit additions" at the end. The lead keeps one copy. */
/*
 * backend_assumed.h: core helpers the GTK backend calls that are not part of
 * pam_desktop_backend.h (docs/backend-abi.md, "Helpers that backends call on
 * core values"). They belong to the C core headers of stages 5a/5e/5f/5h
 * and to the engine header (stage 1); until those land, these are the
 * signatures assumed here, and shim/core_shim.c implements them from the
 * Rust originals. Reconcile when the real headers exist.
 */
#ifndef PAM_DESKTOP_BACKEND_ASSUMED_H
#define PAM_DESKTOP_BACKEND_ASSUMED_H

#include "pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- i18n.rs (stage 5h) ------------------------------------------------ */

/* `i18n::Text`, in its declaration order. */
typedef enum pam_desktop_text_id {
    PAM_DESKTOP_TEXT_OK, PAM_DESKTOP_TEXT_SEARCH, PAM_DESKTOP_TEXT_OPEN_LINK,
    PAM_DESKTOP_TEXT_COPY, PAM_DESKTOP_TEXT_COPY_TEXT, PAM_DESKTOP_TEXT_COPY_FILE,
    PAM_DESKTOP_TEXT_COPY_FILES, PAM_DESKTOP_TEXT_SEND_BY_EMAIL, PAM_DESKTOP_TEXT_OPEN_WITH,
    PAM_DESKTOP_TEXT_SHOW_IN_FOLDER, PAM_DESKTOP_TEXT_ERROR_TITLE, PAM_DESKTOP_TEXT_ERROR_MESSAGE,
    PAM_DESKTOP_TEXT_TRY_AGAIN, PAM_DESKTOP_TEXT_ABOUT, PAM_DESKTOP_TEXT_ABOUT_APP,
    PAM_DESKTOP_TEXT_HIDE, PAM_DESKTOP_TEXT_HIDE_APP, PAM_DESKTOP_TEXT_HIDE_OTHERS,
    PAM_DESKTOP_TEXT_SHOW_ALL, PAM_DESKTOP_TEXT_QUIT, PAM_DESKTOP_TEXT_QUIT_APP,
    PAM_DESKTOP_TEXT_UNDO, PAM_DESKTOP_TEXT_REDO, PAM_DESKTOP_TEXT_CUT, PAM_DESKTOP_TEXT_PASTE,
    PAM_DESKTOP_TEXT_SELECT_ALL, PAM_DESKTOP_TEXT_MINIMIZE, PAM_DESKTOP_TEXT_ZOOM,
    PAM_DESKTOP_TEXT_ENTER_FULL_SCREEN, PAM_DESKTOP_TEXT_CLOSE, PAM_DESKTOP_TEXT_WINDOW,
    PAM_DESKTOP_TEXT_EDIT, PAM_DESKTOP_TEXT_SERVICES, PAM_DESKTOP_TEXT_SETTINGS
} pam_desktop_text_id;

/* `i18n::text`: static UTF-8. */
const char *pam_desktop_i18n_text(pam_desktop_text_id text);
/* `i18n::menu_label(label, role, app)`: `role` is PAM_DESKTOP_UNSET or a
 * pam_desktop_menu_role, `app` NULL for None. malloc'ed (free()). */
char *pam_desktop_i18n_menu_label(const char *label, int8_t role, const char *app);

/* ---- engine font_family.rs (stage 1) ------------------------------------ */

typedef enum pam_desktop_family_kind {
    PAM_DESKTOP_FAMILY_ASSET,     /* asset://fonts/Inter.ttf */
    PAM_DESKTOP_FAMILY_SYSTEM_UI, /* system-ui, system, sans-serif */
    PAM_DESKTOP_FAMILY_MONOSPACE,
    PAM_DESKTOP_FAMILY_SERIF,
    PAM_DESKTOP_FAMILY_ROUNDED,
    PAM_DESKTOP_FAMILY_NAMED
} pam_desktop_family_kind;

/* `font_family::families(list)`: `each` for every entry of a CSS
 * font-family list, in order, empty ones skipped; `name`/`len` is the
 * trimmed, unquoted entry. */
void pam_desktop_font_families(const char *list,
                               void (*each)(void *data, pam_desktop_family_kind kind,
                                            const char *name, size_t len),
                               void *data);

/* ---- color.rs, style.rs (stage 5a) ---------------------------------------- */

/* `Color::lerp` (premultiplied) and `Color::with_alpha`. */
pam_desktop_color pam_desktop_color_lerp(pam_desktop_color from, pam_desktop_color to, float t);
pam_desktop_color pam_desktop_color_with_alpha(pam_desktop_color color, float alpha);
/* `Radii::clamped(size)` and `Radii::outset(amount)`. */
pam_desktop_radii pam_desktop_radii_clamped(pam_desktop_radii radii, pam_desktop_size size);
pam_desktop_radii pam_desktop_radii_outset(pam_desktop_radii radii, float amount);
/* `Gradient::line(size)`: false for radial and conic gradients. */
bool pam_desktop_gradient_line(const pam_desktop_gradient *gradient, pam_desktop_size size,
                               pam_desktop_point *start, pam_desktop_point *end);
/* `Gradient::radii(size)`: false unless radial. */
bool pam_desktop_gradient_radii(const pam_desktop_gradient *gradient, pam_desktop_size size,
                                float *horizontal, float *vertical);
/* `Gradient::color_at(offset)`. */
pam_desktop_color pam_desktop_gradient_color_at(const pam_desktop_gradient *gradient, float offset);
/* `Shadow::bounds(rect)`. */
pam_desktop_rect pam_desktop_shadow_bounds(const pam_desktop_shadow *shadow, pam_desktop_rect rect);

/* ---- backdrop.rs (stage 5a, over pam_desktop_pixels of stage 2) ---------- */

/* `backdrop::skia_over(source, under)`: Skia's 8-bit blend, opaque result. */
pam_desktop_color pam_desktop_backdrop_skia_over(pam_desktop_color source, pam_desktop_color under);
/* `backdrop::backdrop_fill(decoration)`: false when there is none. */
bool pam_desktop_backdrop_fill(const pam_desktop_decoration *decoration, pam_desktop_color *fill);
/* `backdrop::composite(pixels, width, height, stride, sigma, fill, boxes,
 * scale)` (`fill` NULL for None); pixels are 4-byte, `stride` per row. */
void pam_desktop_backdrop_composite(uint8_t *pixels, size_t width, size_t height, size_t stride,
                                    float sigma, const pam_desktop_color *fill,
                                    const pam_desktop_backdrop_box *boxes, size_t box_count,
                                    float scale);

/* ---- text.rs (stage 5a): inline boxes ------------------------------------ */

/* `SPACER_OPEN` '(' and `SPACER_CLOSE` U+2060 (WORD JOINER). */
#define PAM_DESKTOP_SPACER_OPEN 0x28u
#define PAM_DESKTOP_SPACER_CLOSE 0x2060u

/* `InlineBox::{edge_above, edge_below, line_box_height, leading, trailing}`. */
float pam_desktop_inline_box_edge_above(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_edge_below(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_line_box_height(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_leading(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_trailing(const pam_desktop_inline_box *inline_box);

/* `text::Spacer`. */
typedef struct pam_desktop_spacer {
    size_t run;         /* inserted before this run (run_count: the end) */
    uint32_t character; /* PAM_DESKTOP_SPACER_OPEN or _CLOSE */
    float width;
    size_t box_index;
} pam_desktop_spacer;

/* `TextBlock::spacers()`: writes at most `2 * box_count` spacers to `out`,
 * returns how many. */
size_t pam_desktop_text_block_spacers(const pam_desktop_text_block *block, pam_desktop_spacer *out);

/* `text::SpacerMap`. */
typedef struct pam_desktop_spacer_map {
    uint32_t *offsets;
    size_t count;
} pam_desktop_spacer_map;

/* `TextBlock::spacer_map()`; free with pam_desktop_spacer_map_free. */
pam_desktop_spacer_map pam_desktop_text_block_spacer_map(const pam_desktop_text_block *block);
void pam_desktop_spacer_map_free(pam_desktop_spacer_map *map);
uint32_t pam_desktop_spacer_map_layout_index(const pam_desktop_spacer_map *map, uint32_t offset,
                                             bool after);
uint32_t pam_desktop_spacer_map_paragraph_index(const pam_desktop_spacer_map *map, uint32_t layout);

/* ---- webview.rs (stage 5a) ------------------------------------------------ */

/* `webview::BRIDGE_SCRIPT`, with `__PAM_POST__` where the platform's post
   function goes. */
extern const char PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT[];
/* `webview::navigation_allowed(allowed_hosts, url)`. */
bool pam_desktop_webview_navigation_allowed(const pam_desktop_str_list *allowed_hosts, const char *url);
/* `page_covered(allowed_hosts, url, inline_source)`: whether the page gets
   the app's injected script (the rule of who may post). */
bool pam_desktop_webview_page_covered(const pam_desktop_str_list *allowed_hosts, const char *url, bool inline_source);


/* ---- AppKit additions (stage 8) ------------------------------------------- */

/* `pam_desktop_ui::runtime`: whether the runtime is draining right now (the
 * AppKit backend's `Events::set_busy_probe`, backend.rs `run`). Until the
 * backend learns the runtime exists every event waits for the next turn of
 * the run loop; afterwards this probe decides. The replay answers false. */
bool pam_desktop_runtime_busy(void);

/* Engine `layout.rs` SCROLLBAR_GUTTER_THIN (stage 1), its macOS value: the
 * gutter of `scrollbar-width: thin`. */
#define PAM_DESKTOP_SCROLLBAR_GUTTER_THIN 11.0f

/* Assumed of pam_desktop_event_queue_push and _push_deferred: they copy every
 * string and list the event points at before returning (the AppKit backend
 * builds events on the stack from autoreleased UTF-8). */

#ifdef __cplusplus
}
#endif

#endif

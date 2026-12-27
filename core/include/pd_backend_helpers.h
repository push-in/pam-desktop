/* The core helpers a backend calls on the ABI types of
 * pam_desktop_backend.h (color.rs, style.rs, text.rs, backdrop.rs,
 * webview.rs), with the exact signatures the GTK backend assumed in
 * backends/gtk/include/backend_assumed.h, so its shim can go. Each one is a
 * thin adapter over the pd_ implementation; the declarations below replace
 * the matching block of backend_assumed.h (i18n and font families are not
 * here: they belong to other stages). */
#ifndef PD_BACKEND_HELPERS_H
#define PD_BACKEND_HELPERS_H

#include "pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- color.rs -------------------------------------------------------------------------- */

pam_desktop_color pam_desktop_color_lerp(pam_desktop_color from, pam_desktop_color to, float t);
pam_desktop_color pam_desktop_color_with_alpha(pam_desktop_color color, float alpha);

/* ---- style.rs -------------------------------------------------------------------------- */

pam_desktop_radii pam_desktop_radii_clamped(pam_desktop_radii radii, pam_desktop_size size);
pam_desktop_radii pam_desktop_radii_outset(pam_desktop_radii radii, float amount);
/* Start and end of a linear gradient line for a box of `size`; false when not linear. */
bool pam_desktop_gradient_line(const pam_desktop_gradient *gradient, pam_desktop_size size,
                               pam_desktop_point *start, pam_desktop_point *end);
/* Radii of a radial gradient's ending shape; false when not radial. */
bool pam_desktop_gradient_radii(const pam_desktop_gradient *gradient, pam_desktop_size size,
                                float *horizontal, float *vertical);
pam_desktop_color pam_desktop_gradient_color_at(const pam_desktop_gradient *gradient, float offset);
pam_desktop_rect pam_desktop_shadow_bounds(const pam_desktop_shadow *shadow, pam_desktop_rect rect);

/* ---- backdrop.rs ------------------------------------------------------------------------ */

pam_desktop_color pam_desktop_backdrop_skia_over(pam_desktop_color source, pam_desktop_color under);
/* `backdrop_fill(decoration)`: false when there is none. */
bool pam_desktop_backdrop_fill(const pam_desktop_decoration *decoration, pam_desktop_color *fill);
/* `composite(...)` on `stride * (height - 1) + width * 4` bytes (`fill` NULL
 * for None). */
void pam_desktop_backdrop_composite(uint8_t *pixels, size_t width, size_t height, size_t stride,
                                    float sigma, const pam_desktop_color *fill,
                                    const pam_desktop_backdrop_box *boxes, size_t box_count,
                                    float scale);

/* ---- text.rs: inline boxes and spacers ------------------------------------------------ */

#define PAM_DESKTOP_SPACER_OPEN 0x28u
#define PAM_DESKTOP_SPACER_CLOSE 0x2060u

float pam_desktop_inline_box_edge_above(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_edge_below(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_line_box_height(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_leading(const pam_desktop_inline_box *inline_box);
float pam_desktop_inline_box_trailing(const pam_desktop_inline_box *inline_box);

typedef struct pam_desktop_spacer {
    size_t run;         /* inserted before this run (run_count: the end) */
    uint32_t character; /* PAM_DESKTOP_SPACER_OPEN or _CLOSE */
    float width;
    size_t box_index;
} pam_desktop_spacer;

/* `TextBlock::spacers()`: writes at most `2 * box_count` spacers to `out`,
 * returns how many. */
size_t pam_desktop_text_block_spacers(const pam_desktop_text_block *block, pam_desktop_spacer *out);

typedef struct pam_desktop_spacer_map {
    uint32_t *offsets;
    size_t count;
} pam_desktop_spacer_map;

/* `TextBlock::spacer_map()`; free with pam_desktop_spacer_map_free. */
pam_desktop_spacer_map pam_desktop_text_block_spacer_map(const pam_desktop_text_block *block);
void pam_desktop_spacer_map_free(pam_desktop_spacer_map *map);
uint32_t pam_desktop_spacer_map_layout_index(const pam_desktop_spacer_map *map, uint32_t offset, bool after);
uint32_t pam_desktop_spacer_map_paragraph_index(const pam_desktop_spacer_map *map, uint32_t layout);

/* ---- webview.rs ------------------------------------------------------------------------- */

/* The page bridge, with `__PAM_POST__` where the platform's post function goes. */
extern const char PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT[];
/* `navigation_allowed(allowed_hosts, url)` (`url` NUL-terminated). */
bool pam_desktop_webview_navigation_allowed(const pam_desktop_str_list *allowed_hosts, const char *url);
/* Whether the main-frame page at `url` gets the app's injected script
 * (`url` NUL-terminated; `inline_source`: the view shows inline HTML). The
 * rule of who may post (pd_webview_message_allowed): a page that may not
 * post, of another host or a `blob:`/`data:` page a listed site opened,
 * does not run the app's script either, as in pam-native-webview 0.3.0. */
bool pam_desktop_webview_page_covered(const pam_desktop_str_list *allowed_hosts, const char *url, bool inline_source);

#ifdef __cplusplus
}
#endif

#endif

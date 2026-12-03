/* Building blocks of the host's own chrome (chrome.rs): small trees of
 * synthetic nodes laid out by hand (error reports, toasts, the inspector),
 * with text measured by the platform so paragraphs wrap exactly as they are
 * drawn. Also Rust's `{}` (Display) of floats, which the chrome prints. */
#ifndef PD_CHROME_H
#define PD_CHROME_H

#include "pd_base.h"
#include "pd_context_5h_assumed.h"
#include "pd_props.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `chrome::MONOSPACE`: the fixed-pitch family of each system. */
#if defined(__APPLE__)
#define PD_MONOSPACE "Menlo"
#elif defined(_WIN32)
#define PD_MONOSPACE "Consolas"
#else
#define PD_MONOSPACE "monospace"
#endif

/* `TextStyle`; `family` is borrowed (empty keeps the system's). */
typedef struct pd_text_style {
    float size;
    int64_t weight;
    int64_t color;
    bool mono;
    int64_t max_lines;
    bool centered;
    pd_str family;
} pd_text_style;

static inline pd_text_style pd_text_style_new(float size, int64_t weight, int64_t color) {
    pd_text_style style = {size, weight, color, false, 0, false, {"", 0}};
    return style;
}
static inline pd_text_style pd_text_style_mono(pd_text_style style) {
    style.mono = true;
    return style;
}
static inline pd_text_style pd_text_style_lines(pd_text_style style, int64_t lines) {
    style.max_lines = lines;
    return style;
}
static inline pd_text_style pd_text_style_centered(pd_text_style style) {
    style.centered = true;
    return style;
}

/* `Builder`: synthetic nodes with frames in window coordinates. */
typedef struct pd_builder {
    pd_ctx *ctx;
    pd_measure *measure;
    uint32_t order;
} pd_builder;

void pd_builder_init(pd_builder *builder, pd_ctx *ctx, pd_measure *measure);
void pd_builder_set_frame(pd_builder *builder, pd_node_id id, pd_rect frame);
/* Height of a paragraph wrapped to `width`, without adding it. */
float pd_builder_text_height(pd_builder *builder, float width, pd_str content, const pd_text_style *style);
/* Width a single-line paragraph needs, without adding it. */
float pd_builder_text_width(pd_builder *builder, pd_str content, const pd_text_style *style);
/* Takes `props` (left empty). `command < 0`: no chrome action. */
pd_node_id pd_builder_view(pd_builder *builder, pd_node_id parent, uint8_t kind, pd_rect frame, pd_propmap *props,
                           int32_t command);
/* A paragraph at (x, y) wrapped to `width`; returns its height. */
float pd_builder_text(pd_builder *builder, pd_node_id parent, float x, float y, float width, pd_str content,
                      const pd_text_style *style);
/* A push button with a centered label; a border only when `has_border`. */
void pd_builder_button(pd_builder *builder, pd_node_id parent, pd_rect frame, pd_str label, int64_t background,
                       int64_t color, bool has_border, int64_t border, uint16_t command);

/* Property bag helpers (the `&[(PropKey, PropValue)]` literals). */
void pd_props_put_int(pd_propmap *map, uint16_t key, int64_t value);
void pd_props_put_float(pd_propmap *map, uint16_t key, double value);
void pd_props_put_str(pd_propmap *map, uint16_t key, pd_str value);

/* `format!("{}", value)` of an f32 / f64: shortest round-trip digits, never
 * an exponent, `-0`, `NaN`, `inf`. Independent of the C locale. */
void pd_display_f32(pd_string *out, float value);
void pd_display_f64(pd_string *out, double value);

#ifdef __cplusplus
}
#endif

#endif

/*
 * pam_desktop_backend.h: the contract between the PAM Desktop render core and
 * a platform backend (GTK 4, AppKit, Win32), in C.
 *
 * A C translation of `crates/pam-desktop-ui/src/backend.rs` (the `Backend`
 * trait, 62 methods, and `BackendEvent`, 32 variants) and of the value types
 * its methods take (`style.rs`, `text.rs`, `shell.rs`, `accessibility.rs`,
 * `printing.rs`, `geometry.rs`, `color.rs`). Field order, enum order and
 * defaults follow the Rust declarations one to one, so a `.pdt` trace line
 * (docs/trace-format.md) names the same values on both sides.
 *
 * Rules (see docs/backend-abi.md):
 * - Everything runs on the UI thread unless a comment says otherwise.
 * - Every pointer handed to a backend method is borrowed for the duration of
 *   the call only: a backend copies what it keeps. The one exception is the
 *   `pam_desktop_bytes` of `load_image`, of which the backend owns one
 *   reference.
 * - Every pointer inside an event handed to the core is borrowed for the
 *   duration of the push only: the core copies what it keeps.
 * - Strings are `pam_desktop_str`: `ptr` is never NULL, always followed by a
 *   NUL byte (`ptr[len] == 0`), and `len` excludes it. Text is UTF-8; paths
 *   are the platform's bytes (UTF-8 on macOS and Windows).
 * - `Option<T>` is `bool has_x` + `x`, or a NULL pointer for a borrowed
 *   aggregate, or an `int8_t` tristate (`PAM_DESKTOP_UNSET`, 0, 1) for
 *   `Option<bool>`.
 * - A NULL method in the vtable means the trait's default (documented on the
 *   method). The methods without a default must be set.
 *
 * Portable C11. No platform headers.
 */
#ifndef PAM_DESKTOP_BACKEND_H
#define PAM_DESKTOP_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped on any incompatible change of this header. */
#define PAM_DESKTOP_BACKEND_ABI_VERSION 1u

/* ------------------------------------------------------------------------ */
/* Basic values                                                              */
/* ------------------------------------------------------------------------ */

typedef uint64_t pam_desktop_node_id;
typedef uint32_t pam_desktop_window_id;
/* Identifies a decoded image owned by the backend. */
typedef uint64_t pam_desktop_image_key;

/* The main application window. */
#define PAM_DESKTOP_MAIN_WINDOW ((pam_desktop_window_id)1)

/* `Option<bool>` and other tristates. */
#define PAM_DESKTOP_UNSET ((int8_t)-1)

/* UTF-8 (or path) bytes: never NULL, NUL-terminated, `len` excludes the NUL. */
typedef struct pam_desktop_str {
    const char *ptr;
    size_t len;
} pam_desktop_str;

/* A list of strings. */
typedef struct pam_desktop_str_list {
    const pam_desktop_str *items;
    size_t count;
} pam_desktop_str_list;

/* sRGB, straight (not premultiplied) alpha. */
typedef struct pam_desktop_color {
    uint8_t r, g, b, a;
} pam_desktop_color;

typedef struct pam_desktop_point {
    float x, y;
} pam_desktop_point;

typedef struct pam_desktop_size {
    float width, height;
} pam_desktop_size;

typedef struct pam_desktop_rect {
    float x, y, width, height;
} pam_desktop_rect;

typedef struct pam_desktop_insets {
    float left, top, right, bottom;
} pam_desktop_insets;

/* 2D affine transform `[a c tx; b d ty]`, applied to column vectors. */
typedef struct pam_desktop_affine {
    float a, b, c, d, tx, ty;
} pam_desktop_affine;

typedef struct pam_desktop_modifiers {
    bool shift;
    bool control;
    bool alt;
    /* Command on macOS, the Windows/Super key elsewhere. */
    bool meta;
} pam_desktop_modifiers;

/* ------------------------------------------------------------------------ */
/* Views                                                                     */
/* ------------------------------------------------------------------------ */

/* What kind of native object backs a node (`ViewClass`). */
typedef enum pam_desktop_view_class {
    /* Decorated box with optional text and image content, and children. */
    PAM_DESKTOP_VIEW_BOX = 0,
    /* Scrolling viewport; its children live in content coordinates. */
    PAM_DESKTOP_VIEW_SCROLL = 1,
    /* Native single-line text field. */
    PAM_DESKTOP_VIEW_INPUT = 2,
    /* Native multi-line text editor. */
    PAM_DESKTOP_VIEW_TEXT_AREA = 3,
    /* Pixels painted by the core (canvas, drawing surface). */
    PAM_DESKTOP_VIEW_SURFACE = 4,
    /* A video or audio player; the box may also show a poster image. */
    PAM_DESKTOP_VIEW_MEDIA = 5,
    /* An embedded web page. */
    PAM_DESKTOP_VIEW_WEB_VIEW = 6
} pam_desktop_view_class;

typedef enum pam_desktop_vertical_align {
    PAM_DESKTOP_VERTICAL_TOP = 0, /* default */
    PAM_DESKTOP_VERTICAL_CENTER = 1,
    PAM_DESKTOP_VERTICAL_BOTTOM = 2
} pam_desktop_vertical_align;

/* ------------------------------------------------------------------------ */
/* Decoration (style.rs)                                                     */
/* ------------------------------------------------------------------------ */

/* Corner radii in logical units. */
typedef struct pam_desktop_radii {
    float top_left, top_right, bottom_right, bottom_left;
} pam_desktop_radii;

typedef enum pam_desktop_border_style {
    PAM_DESKTOP_BORDER_SOLID = 0, /* default */
    PAM_DESKTOP_BORDER_DASHED = 1,
    PAM_DESKTOP_BORDER_DOTTED = 2
} pam_desktop_border_style;

/* Border edges in the wire order: left, top, right, bottom. */
typedef struct pam_desktop_border {
    float widths[4];
    pam_desktop_color colors[4];
    pam_desktop_border_style style;
} pam_desktop_border;

typedef struct pam_desktop_gradient_stop {
    pam_desktop_color color;
    /* Position along the gradient line in 0..=1. */
    float offset;
} pam_desktop_gradient_stop;

typedef enum pam_desktop_gradient_shape {
    /* `angle`: CSS degrees, 0 points up, 180 points down. */
    PAM_DESKTOP_GRADIENT_LINEAR = 0,
    /* `start`, `end`: explicit line in fractions of the box (0..1). */
    PAM_DESKTOP_GRADIENT_LINEAR_POINTS = 1,
    /* `center` (fractions of the box), `circle`, `extent`. */
    PAM_DESKTOP_GRADIENT_RADIAL = 2,
    /* `center`, `angle`. */
    PAM_DESKTOP_GRADIENT_CONIC = 3
} pam_desktop_gradient_shape;

/* CSS `radial-gradient()` ending-shape size. */
typedef enum pam_desktop_radial_extent {
    PAM_DESKTOP_RADIAL_CLOSEST_SIDE = 0,
    PAM_DESKTOP_RADIAL_CLOSEST_CORNER = 1,
    PAM_DESKTOP_RADIAL_FARTHEST_SIDE = 2,
    PAM_DESKTOP_RADIAL_FARTHEST_CORNER = 3,
    /* `explicit_horizontal`/`explicit_vertical`: `(value, is_fraction)`; a
     * fraction is of the box width (horizontal) or height (vertical). */
    PAM_DESKTOP_RADIAL_EXPLICIT = 4
} pam_desktop_radial_extent;

typedef struct pam_desktop_gradient {
    pam_desktop_gradient_shape shape;
    /* LINEAR and CONIC. */
    float angle;
    /* LINEAR_POINTS. */
    pam_desktop_point start;
    pam_desktop_point end;
    /* RADIAL and CONIC. */
    pam_desktop_point center;
    /* RADIAL. */
    bool circle;
    pam_desktop_radial_extent extent;
    float explicit_horizontal;
    bool explicit_horizontal_fraction;
    float explicit_vertical;
    bool explicit_vertical_fraction;
    const pam_desktop_gradient_stop *stops;
    size_t stop_count;
    bool repeating;
} pam_desktop_gradient;

typedef struct pam_desktop_shadow {
    pam_desktop_point offset;
    float blur;
    float spread;
    pam_desktop_color color;
    bool inset;
} pam_desktop_shadow;

/* A box painted right over a backdrop (in the backdrop view's coordinates):
 * its outer shadow and translucent background, composited into the
 * backdrop. The first box of a list is the dialog. */
typedef struct pam_desktop_backdrop_box {
    pam_desktop_rect rect;
    pam_desktop_radii radii;
    bool has_shadow;
    pam_desktop_shadow shadow;
    bool has_fill;
    pam_desktop_color fill;
    bool has_clip;
    pam_desktop_rect clip;
} pam_desktop_backdrop_box;

/* Everything painted for a box behind and around its content. */
typedef struct pam_desktop_decoration {
    pam_desktop_color background;
    /* Painted over `background`, last layer first (CSS order: first is topmost). */
    const pam_desktop_gradient *gradients;
    size_t gradient_count;
    pam_desktop_radii radii;
    pam_desktop_border border;
    /* NULL when there is none. */
    const pam_desktop_gradient *border_gradient;
    const pam_desktop_shadow *shadows;
    size_t shadow_count;
    /* `overflow: hidden`: children are clipped to the rounded padding box. */
    bool clip;
    /* Gaussian blur applied to the view and its children. */
    float blur;
    /* 4x5 color matrix applied to the view and its children. */
    bool has_color_matrix;
    float color_matrix[20];
    /* Blur of whatever is behind the view (frosted glass). */
    float backdrop_blur;
    const pam_desktop_backdrop_box *backdrop_boxes;
    size_t backdrop_box_count;
    /* The translucent background is composited by the backdrop under the
     * box: the backend paints no fill. */
    bool fill_composited;
} pam_desktop_decoration;

/* Compositing state that changes during animations. */
typedef struct pam_desktop_layer_state {
    float opacity;
    /* Around the view's own origin (its frame's top-left corner). */
    pam_desktop_affine transform;
    bool visible;
} pam_desktop_layer_state;

/* ------------------------------------------------------------------------ */
/* Text (text.rs)                                                            */
/* ------------------------------------------------------------------------ */

typedef struct pam_desktop_font_spec {
    /* Empty selects the platform UI font. */
    pam_desktop_str family;
    /* Logical size, accessibility scale already applied. */
    float size;
    /* CSS weight 1..=1000. */
    uint16_t weight;
    bool italic;
    /* OpenType feature settings (`"tnum", "liga" 0`), empty when unset. */
    pam_desktop_str features;
} pam_desktop_font_spec;

typedef struct pam_desktop_text_run {
    pam_desktop_str text;
    pam_desktop_font_spec font;
    /* Without one, the platform's label color. */
    bool has_color;
    pam_desktop_color color;
    bool has_background;
    pam_desktop_color background;
    bool underline;
    bool strikethrough;
    float letter_spacing;
    /* Slot reported by `SpanPress` when the run is pressable. */
    bool has_press;
    uint32_t press;
} pam_desktop_text_run;

typedef enum pam_desktop_text_align {
    PAM_DESKTOP_TEXT_ALIGN_START = 0, /* default */
    PAM_DESKTOP_TEXT_ALIGN_CENTER = 1,
    PAM_DESKTOP_TEXT_ALIGN_END = 2,
    PAM_DESKTOP_TEXT_ALIGN_JUSTIFY = 3
} pam_desktop_text_align;

typedef enum pam_desktop_text_wrap {
    PAM_DESKTOP_TEXT_WRAP_WORD = 0, /* default */
    PAM_DESKTOP_TEXT_WRAP_WORD_CHAR = 1,
    PAM_DESKTOP_TEXT_WRAP_CHAR = 2
} pam_desktop_text_wrap;

typedef enum pam_desktop_ellipsize {
    PAM_DESKTOP_ELLIPSIZE_TAIL = 0, /* default */
    PAM_DESKTOP_ELLIPSIZE_HEAD = 1,
    PAM_DESKTOP_ELLIPSIZE_MIDDLE = 2,
    PAM_DESKTOP_ELLIPSIZE_CLIP = 3
} pam_desktop_ellipsize;

typedef struct pam_desktop_text_shadow {
    pam_desktop_point offset;
    float radius;
    pam_desktop_color color;
} pam_desktop_text_shadow;

/* The CSS inline box of a nested text. */
typedef struct pam_desktop_inline_box {
    /* The runs of the block the box wraps: `run_start..run_end`. */
    size_t run_start;
    size_t run_end;
    /* Top, right, bottom, left. */
    float padding[4];
    /* Top, right, bottom, left. */
    float border[4];
    bool has_border_color;
    pam_desktop_color border_color;
    float radius;
    bool has_background;
    pam_desktop_color background;
    /* Height of the content box; 0 uses the font's ascent plus descent. */
    float line_height;
    /* CSS `display: inline-block`. */
    bool inline_block;
} pam_desktop_inline_box;

typedef struct pam_desktop_text_block {
    const pam_desktop_text_run *runs;
    size_t run_count;
    /* Outer boxes come before the boxes they hold. */
    const pam_desktop_inline_box *boxes;
    size_t box_count;
    pam_desktop_text_wrap wrap;
    /* CSS `hyphens`. */
    bool hyphens;
    pam_desktop_text_align align;
    /* 0 means unlimited. */
    uint32_t max_lines;
    pam_desktop_ellipsize ellipsize;
    /* Fixed line box height in logical units; 0 keeps the font's own. */
    float line_height;
    bool has_shadow;
    pam_desktop_text_shadow shadow;
    bool selectable;
    /* CSS `-webkit-font-smoothing: antialiased`. */
    bool antialiased;
} pam_desktop_text_block;

typedef struct pam_desktop_text_metrics {
    float width;
    float height;
    /* Distance from the top of the box to the first baseline. */
    float first_baseline;
    uint32_t line_count;
} pam_desktop_text_metrics;

/* Chromium's `AvgCharWidth`/`MaxCharWidth` of the primary font. */
typedef struct pam_desktop_char_metrics {
    float average;
    float maximum;
} pam_desktop_char_metrics;

/* Text painted inside a box. */
typedef struct pam_desktop_text_content {
    pam_desktop_text_block block;
    /* Space between the box edges and the text (padding plus borders). */
    pam_desktop_insets insets;
    pam_desktop_vertical_align vertical;
    /* A CSS inline box (`display: inline`), see backend.rs `TextContent`. */
    bool is_inline;
} pam_desktop_text_content;

/* Exact geometry of a text view before its frame was snapped. */
typedef struct pam_desktop_text_geometry {
    float wrap_width;
    float offset_x;
    float offset_y;
    float height;
} pam_desktop_text_geometry;

/* ------------------------------------------------------------------------ */
/* Text input                                                                */
/* ------------------------------------------------------------------------ */

typedef enum pam_desktop_input_purpose {
    PAM_DESKTOP_INPUT_PURPOSE_TEXT = 0, /* default */
    PAM_DESKTOP_INPUT_PURPOSE_EMAIL = 1,
    PAM_DESKTOP_INPUT_PURPOSE_NUMBER = 2,
    PAM_DESKTOP_INPUT_PURPOSE_DECIMAL = 3,
    PAM_DESKTOP_INPUT_PURPOSE_PHONE = 4,
    PAM_DESKTOP_INPUT_PURPOSE_URL = 5,
    PAM_DESKTOP_INPUT_PURPOSE_SEARCH = 6
} pam_desktop_input_purpose;

typedef enum pam_desktop_capitalization {
    PAM_DESKTOP_CAPITALIZATION_NONE = 0,
    PAM_DESKTOP_CAPITALIZATION_SENTENCES = 1, /* default */
    PAM_DESKTOP_CAPITALIZATION_WORDS = 2,
    PAM_DESKTOP_CAPITALIZATION_CHARACTERS = 3
} pam_desktop_capitalization;

typedef struct pam_desktop_input_config {
    pam_desktop_str placeholder;
    bool has_placeholder_color;
    pam_desktop_color placeholder_color;
    pam_desktop_font_spec font;
    /* Without one, the platform's text color. */
    bool has_color;
    pam_desktop_color color;
    pam_desktop_text_align align;
    pam_desktop_vertical_align vertical;
    pam_desktop_insets insets;
    float letter_spacing;
    /* CSS `line-height` in logical px; unset is the font's own (normal). */
    bool has_line_height;
    float line_height;
    bool antialiased;
    /* Password masking (single-line only). */
    bool secure;
    /* `false` is read-only: focusable and selectable, never modified. */
    bool editable;
    bool enabled;
    /* Maximum length in UTF-16 code units. */
    bool has_max_length;
    uint32_t max_length;
    pam_desktop_input_purpose purpose;
    pam_desktop_capitalization capitalization;
    bool spellcheck;
    bool has_selection_color;
    pam_desktop_color selection_color;
    bool has_caret_color;
    pam_desktop_color caret_color;
    bool caret_hidden;
    bool context_menu_hidden;
    bool select_on_focus;
    /* Enter submits instead of inserting a line break (editors only). */
    bool submit_on_enter;
} pam_desktop_input_config;

/* ------------------------------------------------------------------------ */
/* Accessibility (accessibility.rs)                                          */
/* ------------------------------------------------------------------------ */

typedef enum pam_desktop_role {
    PAM_DESKTOP_ROLE_GENERIC = 0, /* default */
    PAM_DESKTOP_ROLE_BUTTON,
    PAM_DESKTOP_ROLE_TEXT_INPUT,
    PAM_DESKTOP_ROLE_IMAGE,
    PAM_DESKTOP_ROLE_SWITCH,
    PAM_DESKTOP_ROLE_SLIDER,
    PAM_DESKTOP_ROLE_ALERT,
    PAM_DESKTOP_ROLE_CHECKBOX,
    PAM_DESKTOP_ROLE_COMBO_BOX,
    PAM_DESKTOP_ROLE_HEADING,
    PAM_DESKTOP_ROLE_LINK,
    PAM_DESKTOP_ROLE_MENU,
    PAM_DESKTOP_ROLE_MENU_BAR,
    PAM_DESKTOP_ROLE_MENU_ITEM,
    PAM_DESKTOP_ROLE_PROGRESS_BAR,
    PAM_DESKTOP_ROLE_RADIO,
    PAM_DESKTOP_ROLE_RADIO_GROUP,
    PAM_DESKTOP_ROLE_SCROLL_BAR,
    PAM_DESKTOP_ROLE_SEARCH,
    PAM_DESKTOP_ROLE_SPIN_BUTTON,
    PAM_DESKTOP_ROLE_SUMMARY,
    PAM_DESKTOP_ROLE_TAB,
    PAM_DESKTOP_ROLE_TAB_LIST,
    PAM_DESKTOP_ROLE_TEXT,
    PAM_DESKTOP_ROLE_TIMER,
    PAM_DESKTOP_ROLE_TOGGLE_BUTTON,
    PAM_DESKTOP_ROLE_TOOLBAR,
    PAM_DESKTOP_ROLE_GRID,
    PAM_DESKTOP_ROLE_LIST,
    PAM_DESKTOP_ROLE_LIST_ITEM,
    PAM_DESKTOP_ROLE_DIALOG
} pam_desktop_role;

/* `checked`: PAM_DESKTOP_UNSET or one of these. */
typedef enum pam_desktop_checked {
    PAM_DESKTOP_CHECKED_UNCHECKED = 0,
    PAM_DESKTOP_CHECKED_CHECKED = 1,
    PAM_DESKTOP_CHECKED_MIXED = 2
} pam_desktop_checked;

typedef enum pam_desktop_live_region {
    PAM_DESKTOP_LIVE_OFF = 0, /* default */
    PAM_DESKTOP_LIVE_POLITE = 1,
    PAM_DESKTOP_LIVE_ASSERTIVE = 2
} pam_desktop_live_region;

typedef struct pam_desktop_accessibility_action {
    /* Reported back in the ACCESSIBILITY_ACTION event. */
    pam_desktop_str name;
    pam_desktop_str label;
} pam_desktop_accessibility_action;

typedef struct pam_desktop_accessibility {
    pam_desktop_role role;
    bool hidden;
    bool hide_descendants;
    /* Empty on a view that shows text means "the text". */
    pam_desktop_str label;
    pam_desktop_str hint;
    pam_desktop_str identifier;
    pam_desktop_str value_text;
    /* Minimum, maximum and current value of a range. */
    bool has_range;
    float range[3];
    int8_t checked;  /* PAM_DESKTOP_UNSET or pam_desktop_checked */
    int8_t selected; /* PAM_DESKTOP_UNSET, 0, 1 */
    int8_t expanded; /* PAM_DESKTOP_UNSET, 0, 1 */
    bool disabled;
    bool busy;
    pam_desktop_live_region live;
    const pam_desktop_accessibility_action *actions;
    size_t action_count;
} pam_desktop_accessibility;

/* ------------------------------------------------------------------------ */
/* Images, media, web views                                                  */
/* ------------------------------------------------------------------------ */

/* A reference-counted byte buffer. The receiver of a `pam_desktop_bytes`
 * owns one reference and calls `release(owner)` exactly once when done,
 * from any thread. `release` may be NULL (static data). */
typedef struct pam_desktop_bytes {
    const uint8_t *data;
    size_t len;
    void *owner;
    void (*release)(void *owner);
} pam_desktop_bytes;

typedef enum pam_desktop_image_source_kind {
    /* Encoded bytes (PNG, JPEG, WebP, GIF, SVG… whatever the platform decodes). */
    PAM_DESKTOP_IMAGE_SOURCE_BYTES = 0,
    PAM_DESKTOP_IMAGE_SOURCE_FILE = 1
} pam_desktop_image_source_kind;

typedef struct pam_desktop_image_source {
    pam_desktop_image_source_kind kind;
    pam_desktop_bytes bytes; /* BYTES: owned, see pam_desktop_bytes */
    pam_desktop_str path;    /* FILE: borrowed */
} pam_desktop_image_source;

typedef enum pam_desktop_image_fit {
    PAM_DESKTOP_IMAGE_FIT_COVER = 0, /* default */
    PAM_DESKTOP_IMAGE_FIT_CONTAIN = 1,
    PAM_DESKTOP_IMAGE_FIT_FILL = 2,
    PAM_DESKTOP_IMAGE_FIT_CENTER = 3,
    PAM_DESKTOP_IMAGE_FIT_REPEAT = 4
} pam_desktop_image_fit;

/* An image painted inside a box, above its background and below its text. */
typedef struct pam_desktop_image_content {
    pam_desktop_image_key key;
    pam_desktop_image_fit fit;
    /* Replaces every opaque pixel with this color. */
    bool has_tint;
    pam_desktop_color tint;
    /* Painted over the image. */
    bool has_overlay;
    pam_desktop_color overlay;
    /* Space between the box edges and the image (borders). */
    pam_desktop_insets insets;
    /* 0..1, used for fade-in. */
    float opacity;
} pam_desktop_image_content;

typedef enum pam_desktop_media_source_kind {
    PAM_DESKTOP_MEDIA_SOURCE_NONE = 0,
    /* An `http://` or `https://` stream. */
    PAM_DESKTOP_MEDIA_SOURCE_URL = 1,
    PAM_DESKTOP_MEDIA_SOURCE_FILE = 2
} pam_desktop_media_source_kind;

/* Everything a media view should be doing (see backend.rs `MediaState`). */
typedef struct pam_desktop_media_state {
    pam_desktop_media_source_kind source_kind;
    pam_desktop_str source; /* URL or path; empty for NONE */
    bool playing;
    /* Serial of the last seek request and its position in seconds. */
    uint32_t seek_serial;
    double seek_position;
    bool controls;
    bool looping;
    bool muted;
    float volume; /* 0..1 */
    float rate;   /* 0.25..4 */
    pam_desktop_image_fit fit;
} pam_desktop_media_state;

typedef enum pam_desktop_web_source_kind {
    /* Nothing new to load; the page on screen stays. */
    PAM_DESKTOP_WEB_SOURCE_NONE = 0, /* default */
    PAM_DESKTOP_WEB_SOURCE_URL = 1,
    /* Inline HTML, loaded with an `about:blank` origin. */
    PAM_DESKTOP_WEB_SOURCE_HTML = 2
} pam_desktop_web_source_kind;

typedef struct pam_desktop_web_view_state {
    pam_desktop_web_source_kind source_kind;
    pam_desktop_str source; /* URL or HTML; empty for NONE */
    uint32_t stop;
    bool javascript;
    bool dom_storage;
    /* Empty keeps the engine's own. */
    pam_desktop_str user_agent;
    pam_desktop_str injected_script;
    bool inline_media;
    /* Lower-cased hosts main-frame navigations are limited to; empty allows
     * everything. */
    pam_desktop_str_list allowed_hosts;
    bool scroll_enabled;
} pam_desktop_web_view_state;

/* ------------------------------------------------------------------------ */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------ */

typedef enum pam_desktop_path_segment_kind {
    PAM_DESKTOP_SEGMENT_MOVE = 0,  /* points[0] */
    PAM_DESKTOP_SEGMENT_LINE = 1,  /* points[0] */
    PAM_DESKTOP_SEGMENT_CUBIC = 2, /* control1, control2, to */
    PAM_DESKTOP_SEGMENT_CLOSE = 3
} pam_desktop_path_segment_kind;

typedef struct pam_desktop_path_segment {
    pam_desktop_path_segment_kind kind;
    pam_desktop_point points[3];
} pam_desktop_path_segment;

typedef enum pam_desktop_paint_kind {
    PAM_DESKTOP_PAINT_SOLID = 0,          /* start */
    PAM_DESKTOP_PAINT_LINEAR_GRADIENT = 1 /* from, to, start, end */
} pam_desktop_paint_kind;

typedef struct pam_desktop_paint {
    pam_desktop_paint_kind kind;
    pam_desktop_point from;
    pam_desktop_point to;
    pam_desktop_color start; /* the color of SOLID */
    pam_desktop_color end;
} pam_desktop_paint;

typedef enum pam_desktop_draw_kind {
    PAM_DESKTOP_DRAW_PATH = 0,
    PAM_DESKTOP_DRAW_TEXT = 1,
    PAM_DESKTOP_DRAW_RECT = 2,
    PAM_DESKTOP_DRAW_CIRCLE = 3,
    PAM_DESKTOP_DRAW_LINE = 4,
    PAM_DESKTOP_DRAW_STROKE = 5,
    PAM_DESKTOP_DRAW_PUSH_GROUP = 6,
    PAM_DESKTOP_DRAW_POP_GROUP = 7,
    PAM_DESKTOP_DRAW_BITMAP = 8
} pam_desktop_draw_kind;

/* One primitive of a drawing surface (see backend.rs `DrawCommand`). */
typedef struct pam_desktop_draw_command {
    pam_desktop_draw_kind kind;
    union {
        struct {
            const pam_desktop_path_segment *segments;
            size_t segment_count;
            bool has_fill;
            pam_desktop_paint fill;
            bool has_stroke;
            pam_desktop_color stroke;
            float width;
        } path;
        struct {
            pam_desktop_str text;
            pam_desktop_point baseline;
            pam_desktop_font_spec font;
            pam_desktop_color color;
            pam_desktop_text_align align;
        } text;
        struct {
            pam_desktop_rect rect;
            float radius;
            pam_desktop_color color;
        } rect;
        struct {
            pam_desktop_point center;
            float radius;
            pam_desktop_color color;
        } circle;
        struct {
            pam_desktop_point from;
            pam_desktop_point to;
            float width;
            pam_desktop_color color;
        } line;
        struct {
            const pam_desktop_point *points;
            size_t point_count;
            float width;
            pam_desktop_color color;
            bool erase;
        } stroke;
        struct {
            pam_desktop_rect clip;
        } push_group;
        struct {
            pam_desktop_size size;
            float scale_x;
            float scale_y;
        } bitmap;
    } u;
} pam_desktop_draw_command;

/* ------------------------------------------------------------------------ */
/* Dialogs, scrolling, windows                                               */
/* ------------------------------------------------------------------------ */

typedef enum pam_desktop_alert_button_style {
    PAM_DESKTOP_ALERT_BUTTON_DEFAULT = 0,
    PAM_DESKTOP_ALERT_BUTTON_CANCEL = 1,
    PAM_DESKTOP_ALERT_BUTTON_DESTRUCTIVE = 2
} pam_desktop_alert_button_style;

typedef struct pam_desktop_alert_button {
    pam_desktop_str label;
    pam_desktop_alert_button_style style;
} pam_desktop_alert_button;

typedef struct pam_desktop_alert_config {
    pam_desktop_str title;
    pam_desktop_str message;
    /* Empty means a single "OK" button. */
    const pam_desktop_alert_button *buttons;
    size_t button_count;
} pam_desktop_alert_config;

typedef struct pam_desktop_scroll_config {
    bool horizontal;
    /* `overflow: auto`: both axes scroll (`horizontal` is then false). */
    bool both;
    bool enabled;
    bool shows_indicators;
    /* CSS `scrollbar-width` as a bar thickness; unset keeps the platform's. */
    bool has_scrollbar_thickness;
    float scrollbar_thickness;
    bool has_scrollbar_color;
    pam_desktop_color scrollbar_color;
    bool has_scrollbar_track;
    pam_desktop_color scrollbar_track;
    bool reserved_gutter;
    float thumb_inset;
} pam_desktop_scroll_config;

typedef struct pam_desktop_window_config {
    pam_desktop_str title;
    pam_desktop_size size;
    bool has_min_size;
    pam_desktop_size min_size;
    bool resizable;
    bool decorated;
    bool has_parent;
    pam_desktop_window_id parent;
    bool modal;
    bool remember;
} pam_desktop_window_config;

typedef enum pam_desktop_gesture_phase {
    PAM_DESKTOP_GESTURE_BEGIN = 0,
    PAM_DESKTOP_GESTURE_UPDATE = 1,
    PAM_DESKTOP_GESTURE_END = 2,
    PAM_DESKTOP_GESTURE_CANCEL = 3
} pam_desktop_gesture_phase;

/* Display and accessibility environment of a window. Defaults: 960 x 640,
 * scale 1, font scale 1, light, 60 Hz, motion allowed. */
typedef struct pam_desktop_window_metrics {
    pam_desktop_size size;
    float scale;
    float font_scale;
    bool dark;
    float refresh_rate;
    bool reduced_motion;
} pam_desktop_window_metrics;

typedef enum pam_desktop_backdrop_boxes {
    PAM_DESKTOP_BACKDROP_BOXES_NONE = 0, /* default */
    PAM_DESKTOP_BACKDROP_BOXES_TOPMOST = 1,
    PAM_DESKTOP_BACKDROP_BOXES_ALL = 2
} pam_desktop_backdrop_boxes;

/* ------------------------------------------------------------------------ */
/* Desktop shell (shell.rs)                                                  */
/* ------------------------------------------------------------------------ */

typedef struct pam_desktop_accelerator {
    pam_desktop_modifiers modifiers;
    /* A W3C `key` value, letters lower-case. */
    pam_desktop_str key;
} pam_desktop_accelerator;

/* `role` of a menu item: PAM_DESKTOP_UNSET or one of these. */
typedef enum pam_desktop_menu_role {
    PAM_DESKTOP_MENU_ROLE_QUIT = 0,
    PAM_DESKTOP_MENU_ROLE_ABOUT,
    PAM_DESKTOP_MENU_ROLE_PREFERENCES,
    PAM_DESKTOP_MENU_ROLE_UNDO,
    PAM_DESKTOP_MENU_ROLE_REDO,
    PAM_DESKTOP_MENU_ROLE_CUT,
    PAM_DESKTOP_MENU_ROLE_COPY,
    PAM_DESKTOP_MENU_ROLE_PASTE,
    PAM_DESKTOP_MENU_ROLE_SELECT_ALL,
    PAM_DESKTOP_MENU_ROLE_MINIMIZE,
    PAM_DESKTOP_MENU_ROLE_ZOOM,
    PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN,
    PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW,
    PAM_DESKTOP_MENU_ROLE_HIDE,
    PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS,
    PAM_DESKTOP_MENU_ROLE_SHOW_ALL
} pam_desktop_menu_role;

typedef enum pam_desktop_menu_node_kind {
    PAM_DESKTOP_MENU_ITEM = 0,
    PAM_DESKTOP_MENU_SEPARATOR = 1,
    PAM_DESKTOP_MENU_SUBMENU = 2
} pam_desktop_menu_node_kind;

typedef struct pam_desktop_menu_node pam_desktop_menu_node;
struct pam_desktop_menu_node {
    pam_desktop_menu_node_kind kind;
    /* ITEM: reported back when chosen. */
    pam_desktop_str id;
    /* ITEM and SUBMENU. */
    pam_desktop_str label;
    /* ITEM. */
    bool has_accelerator;
    pam_desktop_accelerator accelerator;
    /* ITEM and SUBMENU. */
    bool enabled;
    /* ITEM: PAM_DESKTOP_UNSET (not a check item), 0 or 1. */
    int8_t checked;
    /* ITEM: PAM_DESKTOP_UNSET or pam_desktop_menu_role. */
    int8_t role;
    /* ITEM. */
    bool destructive;
    /* SUBMENU. */
    const pam_desktop_menu_node *children;
    size_t child_count;
};

typedef struct pam_desktop_menu {
    const pam_desktop_menu_node *nodes;
    size_t count;
} pam_desktop_menu;

typedef enum pam_desktop_file_dialog_kind {
    PAM_DESKTOP_FILE_DIALOG_OPEN = 0,
    PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE = 1,
    PAM_DESKTOP_FILE_DIALOG_SAVE = 2,
    PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER = 3
} pam_desktop_file_dialog_kind;

typedef struct pam_desktop_file_filter {
    pam_desktop_str name;
    /* Extensions without the dot (`png`); `*` accepts everything. */
    pam_desktop_str_list extensions;
} pam_desktop_file_filter;

typedef struct pam_desktop_file_dialog_config {
    pam_desktop_file_dialog_kind kind;
    pam_desktop_str title;
    pam_desktop_str default_name;
    bool has_directory;
    pam_desktop_str directory;
    const pam_desktop_file_filter *filters;
    size_t filter_count;
} pam_desktop_file_dialog_config;

typedef struct pam_desktop_tray_config {
    /* A PNG file; the application icon when unset. */
    bool has_icon;
    pam_desktop_str icon;
    pam_desktop_str tooltip;
    pam_desktop_menu menu;
} pam_desktop_tray_config;

typedef struct pam_desktop_notification_action {
    pam_desktop_str id;
    pam_desktop_str label;
} pam_desktop_notification_action;

typedef struct pam_desktop_notification_config {
    pam_desktop_str id;
    pam_desktop_str title;
    pam_desktop_str body;
    const pam_desktop_notification_action *actions;
    size_t action_count;
} pam_desktop_notification_config;

typedef struct pam_desktop_shortcut {
    pam_desktop_str id;
    pam_desktop_accelerator accelerator;
    bool global;
} pam_desktop_shortcut;

typedef enum pam_desktop_window_command_kind {
    PAM_DESKTOP_WINDOW_SET_TITLE = 0,      /* text */
    PAM_DESKTOP_WINDOW_SET_SIZE = 1,       /* size */
    PAM_DESKTOP_WINDOW_SET_MIN_SIZE = 2,   /* has_value, size */
    PAM_DESKTOP_WINDOW_SET_RESIZABLE = 3,  /* flag */
    PAM_DESKTOP_WINDOW_MINIMIZE = 4,
    PAM_DESKTOP_WINDOW_MAXIMIZE = 5,
    PAM_DESKTOP_WINDOW_RESTORE = 6,
    PAM_DESKTOP_WINDOW_SET_FULL_SCREEN = 7, /* flag */
    PAM_DESKTOP_WINDOW_FOCUS = 8,
    PAM_DESKTOP_WINDOW_CENTER = 9,
    PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP = 10, /* flag */
    PAM_DESKTOP_WINDOW_SHOW = 11,
    PAM_DESKTOP_WINDOW_HIDE = 12,
    PAM_DESKTOP_WINDOW_CLOSE = 13,
    PAM_DESKTOP_WINDOW_SET_PROGRESS = 14, /* has_value, progress */
    PAM_DESKTOP_WINDOW_SET_BADGE = 15     /* has_value, badge */
} pam_desktop_window_command_kind;

typedef struct pam_desktop_window_command {
    pam_desktop_window_command_kind kind;
    pam_desktop_str text;
    pam_desktop_size size;
    bool flag;
    bool has_value;
    float progress;
    uint32_t badge;
} pam_desktop_window_command;

typedef struct pam_desktop_share_request {
    pam_desktop_str text;
    pam_desktop_str title;
    pam_desktop_str_list files;
} pam_desktop_share_request;

typedef struct pam_desktop_window_state {
    bool maximized;
    bool minimized;
    bool full_screen;
    bool focused;
} pam_desktop_window_state;

typedef enum pam_desktop_cursor {
    PAM_DESKTOP_CURSOR_DEFAULT = 0,
    PAM_DESKTOP_CURSOR_POINTER,
    PAM_DESKTOP_CURSOR_TEXT,
    PAM_DESKTOP_CURSOR_GRAB,
    PAM_DESKTOP_CURSOR_GRABBING,
    PAM_DESKTOP_CURSOR_NOT_ALLOWED,
    PAM_DESKTOP_CURSOR_CROSSHAIR,
    PAM_DESKTOP_CURSOR_WAIT,
    PAM_DESKTOP_CURSOR_MOVE,
    PAM_DESKTOP_CURSOR_RESIZE_HORIZONTAL,
    PAM_DESKTOP_CURSOR_RESIZE_VERTICAL
} pam_desktop_cursor;

/* ------------------------------------------------------------------------ */
/* Printing (printing.rs)                                                    */
/* ------------------------------------------------------------------------ */

typedef struct pam_desktop_print_block {
    pam_desktop_str text;
    double x, y, width, height;
    double size;
    bool bold;
    /* 1 left, 2 center, 3 right. */
    uint8_t align;
} pam_desktop_print_block;

typedef struct pam_desktop_print_page {
    const pam_desktop_print_block *blocks;
    size_t block_count;
} pam_desktop_print_page;

/* Bounded text documents in typographic points. */
typedef struct pam_desktop_print_document {
    pam_desktop_str title;
    double width;
    double height;
    const pam_desktop_print_page *pages;
    size_t page_count;
} pam_desktop_print_document;

/* ------------------------------------------------------------------------ */
/* Completions (Rust `Box<dyn FnOnce>`): each is called exactly once, on the */
/* UI thread unless noted, possibly before the method returns.              */
/* ------------------------------------------------------------------------ */

/* `text` NULL: no text on the clipboard. */
typedef void (*pam_desktop_clipboard_done)(void *context, const pam_desktop_str *text);
/* `has_index` false: dismissed another way. */
typedef void (*pam_desktop_alert_done)(void *context, bool has_index, size_t index);
/* `id` NULL: dismissed. */
typedef void (*pam_desktop_menu_done)(void *context, const pam_desktop_str *id);
/* Empty when cancelled. */
typedef void (*pam_desktop_files_done)(void *context, const pam_desktop_str *paths, size_t count);

typedef enum pam_desktop_print_status {
    PAM_DESKTOP_PRINT_CANCELLED = 0, /* Ok(false) */
    PAM_DESKTOP_PRINT_ACCEPTED = 1,  /* Ok(true): accepted by the spooler */
    PAM_DESKTOP_PRINT_FAILED = 2     /* Err(error) */
} pam_desktop_print_status;
/* May be called from any thread (Rust `+ Send`). `error` is empty unless
 * FAILED. */
typedef void (*pam_desktop_print_done)(void *context, pam_desktop_print_status status,
                                       pam_desktop_str error);

/* ------------------------------------------------------------------------ */
/* The backend vtable (trait `Backend`, 62 methods, same order)              */
/* ------------------------------------------------------------------------ */

typedef struct pam_desktop_backend_vtable {
    /* PAM_DESKTOP_BACKEND_ABI_VERSION and sizeof(pam_desktop_backend_vtable). */
    uint32_t abi_version;
    uint32_t size;

    /* Root of packaged assets; font loaders must never escape it.
     * Default: nothing. */
    void (*set_asset_root)(void *self, pam_desktop_str root);

    /* ---- windows ---- */

    /* Creates (or reconfigures) a native window. It becomes visible when its
     * first root is attached. */
    void (*open_window)(void *self, pam_desktop_window_id window,
                        const pam_desktop_window_config *config);
    void (*close_window)(void *self, pam_desktop_window_id window);
    void (*window_metrics)(void *self, pam_desktop_window_id window,
                           pam_desktop_window_metrics *out);
    /* Attaches the root view of a window's content (`has_root` false: none). */
    void (*set_window_root)(void *self, pam_desktop_window_id window, bool has_root,
                            pam_desktop_node_id root);
    /* Views stacked above the root, back to front. Non-empty overlays must
     * present an unshown window even without an application root. */
    void (*set_window_overlays)(void *self, pam_desktop_window_id window,
                                const pam_desktop_node_id *overlays, size_t count);

    /* ---- views ---- */

    void (*create_view)(void *self, pam_desktop_node_id id, pam_desktop_view_class view_class);
    void (*destroy_view)(void *self, pam_desktop_node_id id);
    /* Replaces the ordered children of a view (back to front). */
    void (*set_children)(void *self, pam_desktop_node_id parent,
                         const pam_desktop_node_id *children, size_t count);
    /* Frame relative to the parent view (content coordinates under a scroll view). */
    void (*set_frame)(void *self, pam_desktop_node_id id, pam_desktop_rect frame);
    void (*set_decoration)(void *self, pam_desktop_node_id id,
                           const pam_desktop_decoration *decoration);
    void (*set_layer)(void *self, pam_desktop_node_id id, const pam_desktop_layer_state *layer);
    /* `text` NULL: the view shows no text. */
    void (*set_text)(void *self, pam_desktop_node_id id, const pam_desktop_text_content *text);
    /* Default: nothing. */
    void (*set_text_geometry)(void *self, pam_desktop_node_id id,
                              pam_desktop_text_geometry geometry);
    void (*set_focusable)(void *self, pam_desktop_node_id id, bool focusable);
    /* Comma-separated W3C key names (`Space` for the space key). Default: nothing. */
    void (*set_key_capture)(void *self, pam_desktop_node_id id, pam_desktop_str keys);
    /* Default: nothing (keys then arrive as KEY events). */
    void (*set_text_input)(void *self, pam_desktop_node_id id, bool enabled);
    /* Default: nothing. */
    void (*set_pointer_events)(void *self, pam_desktop_node_id id, bool target_self,
                               bool target_children);
    /* NULL restores the plain defaults. */
    void (*set_accessibility)(void *self, pam_desktop_node_id id,
                              const pam_desktop_accessibility *accessibility);
    /* Moves keyboard focus to a view, or clears it (`has_id` false). */
    void (*focus)(void *self, bool has_id, pam_desktop_node_id id);

    /* ---- text input ---- */

    void (*set_input_config)(void *self, pam_desktop_node_id id,
                             const pam_desktop_input_config *config);
    /* Replaces the text (and optionally the selection, UTF-16 offsets)
     * without reporting an edit back. */
    void (*set_input_text)(void *self, pam_desktop_node_id id, pam_desktop_str text,
                           bool has_selection, uint32_t selection_start,
                           uint32_t selection_end);
    void (*set_input_selection)(void *self, pam_desktop_node_id id, uint32_t start,
                                uint32_t end);

    /* ---- images ---- */

    /* Decodes off the UI thread and reports IMAGE_LOADED or IMAGE_FAILED for
     * `key`. `has_max_dimension`: the longest side is decoded down to it.
     * The backend owns `source->bytes` (see pam_desktop_bytes). */
    void (*load_image)(void *self, pam_desktop_image_key key,
                       const pam_desktop_image_source *source, bool has_max_dimension,
                       uint32_t max_dimension);
    void (*release_image)(void *self, pam_desktop_image_key key);
    /* `image` NULL: no image. */
    void (*set_image)(void *self, pam_desktop_node_id id, const pam_desktop_image_content *image);
    /* The UTF-16 offset nearest to `point` (view coordinates); false when the
     * view shows no text. */
    bool (*text_index_at)(void *self, pam_desktop_node_id id, pam_desktop_point point,
                          uint32_t *out);
    /* `has_range` false clears it; `start <= end`, UTF-16 offsets. */
    void (*set_text_selection)(void *self, pam_desktop_node_id id, bool has_range,
                               uint32_t start, uint32_t end);
    /* Reports DRAG_FINISHED when the drag ends. */
    void (*begin_text_drag)(void *self, pam_desktop_window_id window,
                            pam_desktop_node_id source, pam_desktop_str text);
    /* Answers whether it was handed over. Default: false. */
    bool (*announce)(void *self, pam_desktop_str message, bool assertive);
    /* Default: `done(context, PAM_DESKTOP_PRINT_FAILED,
     * "Native printing is unavailable on this backend")`. */
    void (*print_document)(void *self, pam_desktop_window_id window,
                           const pam_desktop_print_document *document,
                           pam_desktop_print_done done, void *context);
    /* Answers whether a sheet opened. Default: false. */
    bool (*share)(void *self, pam_desktop_window_id window,
                  const pam_desktop_share_request *request);
    /* Answers whether the system enforces it. Default: false. */
    bool (*set_content_protection)(void *self, bool enabled);
    /* Default: false. */
    bool (*screen_reader_active)(void *self);
    /* Default: PAM_DESKTOP_BACKDROP_BOXES_NONE. */
    pam_desktop_backdrop_boxes (*composites_backdrop_boxes)(void *self);
    void (*set_media)(void *self, pam_desktop_node_id id, const pam_desktop_media_state *state);
    /* Position and duration in seconds; false when not prepared. */
    bool (*media_position)(void *self, pam_desktop_node_id id, double *position,
                           double *duration);
    void (*set_web_view)(void *self, pam_desktop_node_id id,
                         const pam_desktop_web_view_state *state);
    void (*set_drawing)(void *self, pam_desktop_node_id id,
                        const pam_desktop_draw_command *commands, size_t count);

    /* ---- scrolling ---- */

    void (*set_scroll_content)(void *self, pam_desktop_node_id id, pam_desktop_size size);
    void (*set_scroll_config)(void *self, pam_desktop_node_id id,
                              const pam_desktop_scroll_config *config);
    void (*scroll_to)(void *self, pam_desktop_node_id id, pam_desktop_point offset,
                      bool animated);

    /* ---- text ---- */

    /* `max_width` is +infinity when unconstrained. */
    void (*measure_text)(void *self, const pam_desktop_text_block *block, float max_width,
                         pam_desktop_text_metrics *out);
    /* False when the platform cannot tell. Default: false. */
    bool (*text_control_metrics)(void *self, const pam_desktop_text_block *block,
                                 pam_desktop_char_metrics *out);

    /* ---- frames ---- */

    /* One FRAME event on the next display refresh. */
    void (*request_frame)(void *self);
    /* One WAKE event after `delay_ms`; a newer request replaces a pending one. */
    void (*schedule_wake)(void *self, uint32_t delay_ms);

    /* ---- system services ---- */

    void (*clipboard_set_text)(void *self, pam_desktop_str text);
    void (*clipboard_text)(void *self, pam_desktop_clipboard_done done, void *context);
    void (*show_alert)(void *self, pam_desktop_window_id window,
                       const pam_desktop_alert_config *alert, pam_desktop_alert_done done,
                       void *context);
    /* `dark`: PAM_DESKTOP_UNSET follows the system, 0 light, 1 dark. */
    void (*set_appearance)(void *self, int8_t dark);

    /* ---- desktop shell ---- */

    /* Empty removes it. */
    void (*set_menu_bar)(void *self, pam_desktop_menu menu);
    void (*popup_menu)(void *self, pam_desktop_window_id window, pam_desktop_point position,
                       pam_desktop_menu menu, pam_desktop_menu_done done, void *context);
    /* NULL removes the icon. */
    void (*set_tray)(void *self, const pam_desktop_tray_config *tray);
    void (*pick_files)(void *self, pam_desktop_window_id window,
                       const pam_desktop_file_dialog_config *config, pam_desktop_files_done done,
                       void *context);
    void (*notify)(void *self, const pam_desktop_notification_config *notification);
    void (*window_command)(void *self, pam_desktop_window_id window,
                           const pam_desktop_window_command *command);
    void (*window_state)(void *self, pam_desktop_window_id window,
                         pam_desktop_window_state *out);
    /* Replaces the registered shortcuts. */
    void (*set_shortcuts)(void *self, const pam_desktop_shortcut *shortcuts, size_t count);
    void (*set_cursor)(void *self, pam_desktop_node_id id, pam_desktop_cursor cursor);
    /* `text` NULL removes it. */
    void (*set_tooltip)(void *self, pam_desktop_node_id id, const pam_desktop_str *text);
    void (*begin_window_drag)(void *self, pam_desktop_window_id window);

    /* ---- application ---- */

    /* Closes every window and leaves the platform's main loop. */
    void (*quit)(void *self);
} pam_desktop_backend_vtable;

/* A backend instance: its vtable and its state. */
typedef struct pam_desktop_backend {
    const pam_desktop_backend_vtable *vtable;
    void *self;
} pam_desktop_backend;

/* ------------------------------------------------------------------------ */
/* Events (enum `BackendEvent`, 32 variants, same order)                     */
/* ------------------------------------------------------------------------ */

typedef enum pam_desktop_pointer_button {
    PAM_DESKTOP_POINTER_PRIMARY = 0,
    PAM_DESKTOP_POINTER_SECONDARY = 1,
    PAM_DESKTOP_POINTER_MIDDLE = 2
} pam_desktop_pointer_button;

typedef enum pam_desktop_pointer_phase {
    PAM_DESKTOP_POINTER_DOWN = 0,
    PAM_DESKTOP_POINTER_UP = 1,
    PAM_DESKTOP_POINTER_MOVE = 2,
    /* The pointer left the window or the gesture was taken by the system. */
    PAM_DESKTOP_POINTER_CANCEL = 3,
    PAM_DESKTOP_POINTER_LEAVE = 4
} pam_desktop_pointer_phase;

typedef struct pam_desktop_pointer_event {
    pam_desktop_window_id window;
    pam_desktop_pointer_phase phase;
    /* Window content area, logical units. */
    pam_desktop_point position;
    pam_desktop_pointer_button button;
    pam_desktop_modifiers modifiers;
    uint8_t click_count;
    /* Monotonic milliseconds. */
    uint64_t time_ms;
} pam_desktop_pointer_event;

typedef struct pam_desktop_key_event {
    pam_desktop_window_id window;
    bool pressed;
    /* W3C UI Events `key`: "Enter", "Escape", "ArrowLeft", " ", "a", "F5"… */
    pam_desktop_str key;
    pam_desktop_modifiers modifiers;
    bool repeat;
} pam_desktop_key_event;

typedef enum pam_desktop_input_event_kind {
    /* `text`, `start`/`end` (the selection). Never for `set_input_text`. */
    PAM_DESKTOP_INPUT_EDITED = 0,
    /* `start`, `end`. */
    PAM_DESKTOP_INPUT_SELECTION_CHANGED = 1,
    /* `text`: "Enter", "Backspace" or the inserted text. */
    PAM_DESKTOP_INPUT_KEY_PRESSED = 2,
    PAM_DESKTOP_INPUT_SUBMITTED = 3,
    /* `size`. */
    PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED = 4
} pam_desktop_input_event_kind;

/* What the user did in a native text control. Offsets are UTF-16 units. */
typedef struct pam_desktop_input_event {
    pam_desktop_input_event_kind kind;
    pam_desktop_str text;
    uint32_t start;
    uint32_t end;
    pam_desktop_size size;
} pam_desktop_input_event;

typedef enum pam_desktop_media_event_kind {
    /* `width`, `height` (0 for audio), `duration` (0 when unknown). */
    PAM_DESKTOP_MEDIA_READY = 0,
    PAM_DESKTOP_MEDIA_RENDERED = 1,
    /* `flag`: stalled (true) or resumed. */
    PAM_DESKTOP_MEDIA_BUFFERING = 2,
    PAM_DESKTOP_MEDIA_ENDED = 3,
    /* `message`. */
    PAM_DESKTOP_MEDIA_FAILED = 4,
    /* `flag`: started (true) or paused by itself. */
    PAM_DESKTOP_MEDIA_PLAYING = 5
} pam_desktop_media_event_kind;

typedef struct pam_desktop_media_event {
    pam_desktop_media_event_kind kind;
    uint32_t width;
    uint32_t height;
    double duration;
    bool flag;
    pam_desktop_str message;
} pam_desktop_media_event;

typedef enum pam_desktop_web_view_event_kind {
    PAM_DESKTOP_WEB_VIEW_LOADED = 0,  /* url */
    PAM_DESKTOP_WEB_VIEW_FAILED = 1,  /* message */
    PAM_DESKTOP_WEB_VIEW_BLOCKED = 2, /* url */
    PAM_DESKTOP_WEB_VIEW_MESSAGE = 3  /* message, url */
} pam_desktop_web_view_event_kind;

typedef struct pam_desktop_web_view_event {
    pam_desktop_web_view_event_kind kind;
    pam_desktop_str message;
    pam_desktop_str url;
} pam_desktop_web_view_event;

typedef enum pam_desktop_backend_event_kind {
    PAM_DESKTOP_EVENT_POINTER = 0,
    PAM_DESKTOP_EVENT_KEY = 1,
    PAM_DESKTOP_EVENT_BACK_REQUESTED = 2,
    PAM_DESKTOP_EVENT_FOCUS_CHANGED = 3,
    PAM_DESKTOP_EVENT_INPUT = 4,
    PAM_DESKTOP_EVENT_TEXT_COMMITTED = 5,
    PAM_DESKTOP_EVENT_MENU_ACTION = 6,
    PAM_DESKTOP_EVENT_SHORTCUT = 7,
    PAM_DESKTOP_EVENT_TRAY_ACTIVATED = 8,
    PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED = 9,
    PAM_DESKTOP_EVENT_FILES_DROPPED = 10,
    PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED = 11,
    PAM_DESKTOP_EVENT_WINDOW_RESIZED = 12,
    PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED = 13,
    PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED = 14,
    PAM_DESKTOP_EVENT_APPEARANCE_CHANGED = 15,
    PAM_DESKTOP_EVENT_METRICS_CHANGED = 16,
    PAM_DESKTOP_EVENT_OPEN_URL = 17,
    PAM_DESKTOP_EVENT_FRAME = 18,
    PAM_DESKTOP_EVENT_WAKE = 19,
    PAM_DESKTOP_EVENT_SCROLL_CHANGED = 20,
    PAM_DESKTOP_EVENT_WHEEL = 21,
    PAM_DESKTOP_EVENT_MAGNIFY = 22,
    PAM_DESKTOP_EVENT_ROTATE = 23,
    PAM_DESKTOP_EVENT_DRAG_MOTION = 24,
    PAM_DESKTOP_EVENT_TEXT_DROPPED = 25,
    PAM_DESKTOP_EVENT_DRAG_FINISHED = 26,
    PAM_DESKTOP_EVENT_MEDIA = 27,
    PAM_DESKTOP_EVENT_WEB_VIEW = 28,
    PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION = 29,
    PAM_DESKTOP_EVENT_IMAGE_LOADED = 30,
    PAM_DESKTOP_EVENT_IMAGE_FAILED = 31
} pam_desktop_backend_event_kind;

/* Everything a backend reports to the core. */
typedef struct pam_desktop_backend_event {
    pam_desktop_backend_event_kind kind;
    union {
        pam_desktop_pointer_event pointer;
        pam_desktop_key_event key;
        struct {
            pam_desktop_window_id window;
        } back_requested, window_close_requested;
        struct {
            pam_desktop_node_id id;
            bool focused;
        } focus_changed;
        struct {
            pam_desktop_node_id id;
            pam_desktop_input_event event;
        } input;
        struct {
            pam_desktop_node_id id;
            pam_desktop_str text;
        } text_committed;
        struct {
            pam_desktop_str id;
        } menu_action, shortcut;
        /* TRAY_ACTIVATED, METRICS_CHANGED and WAKE carry nothing. */
        struct {
            pam_desktop_str id;
            /* NULL: the notification itself was clicked. */
            const pam_desktop_str *action;
        } notification_activated;
        struct {
            pam_desktop_window_id window;
            pam_desktop_point position;
            pam_desktop_str_list paths;
        } files_dropped;
        struct {
            pam_desktop_window_id window;
            pam_desktop_window_state state;
        } window_state_changed;
        struct {
            pam_desktop_window_id window;
            pam_desktop_size size;
            float scale;
        } window_resized;
        struct {
            pam_desktop_window_id window;
            bool focused;
        } window_focus_changed;
        struct {
            bool dark;
        } appearance_changed;
        struct {
            pam_desktop_str url;
        } open_url;
        struct {
            uint64_t time_ms;
        } frame;
        struct {
            pam_desktop_node_id id;
            pam_desktop_point offset;
        } scroll_changed;
        struct {
            pam_desktop_window_id window;
            pam_desktop_point position;
            pam_desktop_point delta;
            pam_desktop_modifiers modifiers;
        } wheel;
        struct {
            pam_desktop_window_id window;
            pam_desktop_point position;
            pam_desktop_gesture_phase phase;
            /* MAGNIFY: scale relative to the start (1 = none); ROTATE:
             * radians since the start (positive is clockwise). */
            float value;
        } magnify, rotate;
        struct {
            pam_desktop_window_id window;
            bool has_position;
            pam_desktop_point position;
        } drag_motion;
        struct {
            pam_desktop_window_id window;
            pam_desktop_point position;
            pam_desktop_str text;
        } text_dropped;
        struct {
            pam_desktop_node_id source;
            bool dropped;
        } drag_finished;
        struct {
            pam_desktop_node_id id;
            pam_desktop_media_event event;
        } media;
        struct {
            pam_desktop_node_id id;
            pam_desktop_web_view_event event;
        } web_view;
        struct {
            pam_desktop_node_id id;
            pam_desktop_str name;
        } accessibility_action;
        struct {
            pam_desktop_image_key key;
            /* In image pixels. */
            pam_desktop_size size;
        } image_loaded;
        struct {
            pam_desktop_image_key key;
            pam_desktop_str message;
        } image_failed;
    } u;
} pam_desktop_backend_event;

/* ------------------------------------------------------------------------ */
/* Core services a backend calls (implemented by the C render core, stage 5) */
/* ------------------------------------------------------------------------ */

/* The UI thread's queue of backend events (`runtime::EventQueue`). */
typedef struct pam_desktop_event_queue pam_desktop_event_queue;

pam_desktop_event_queue *pam_desktop_event_queue_new(void);
void pam_desktop_event_queue_free(pam_desktop_event_queue *queue);
/* Queues an event and drains the runtime's backend events unless it is
 * already draining (`EventQueue::push`). UI thread only. */
void pam_desktop_event_queue_push(pam_desktop_event_queue *queue,
                                  const pam_desktop_backend_event *event);
/* Queues without draining; the caller pumps later. UI thread only. */
void pam_desktop_event_queue_push_deferred(pam_desktop_event_queue *queue,
                                           const pam_desktop_backend_event *event);
/* Drains the runtime of the calling (UI) thread; re-entrant safe
 * (`runtime::pump`). */
void pam_desktop_pump(void);

/* Schedules `pam_desktop_pump()` on the UI thread at idle priority, never in
 * place (GTK: `g_idle_add_full(G_PRIORITY_DEFAULT, …)`). Called from any
 * thread. */
typedef void (*pam_desktop_waker)(void *context);

/* Built by the host (`RuntimeConfig`); opaque to backends. */
typedef struct pam_desktop_runtime_config pam_desktop_runtime_config;
typedef struct pam_desktop_runtime pam_desktop_runtime;

/* What `run` reads from the configuration before starting the runtime. */
const char *pam_desktop_runtime_config_launch_url(const pam_desktop_runtime_config *config);
bool pam_desktop_runtime_config_single_instance(const pam_desktop_runtime_config *config);

/* Starts the runtime on the UI thread (`Runtime::new` + `Shared::install`):
 * opens the main window through `backend`, spawns the PHP worker and
 * installs the pump. Consumes `config`. NULL on failure, with a message in
 * `error` (NUL-terminated, truncated to `error_capacity`). */
pam_desktop_runtime *pam_desktop_runtime_start(pam_desktop_backend backend,
                                               pam_desktop_event_queue *events,
                                               pam_desktop_runtime_config *config,
                                               pam_desktop_waker waker, void *waker_context,
                                               char *error, size_t error_capacity);
/* The worker exited or the window closed: the host should quit. */
bool pam_desktop_runtime_finished(const pam_desktop_runtime *runtime);
/* Uninstalls the pump and frees the runtime (after the main loop ended). */
void pam_desktop_runtime_free(pam_desktop_runtime *runtime);

/* Each backend exposes its entry point (`run(application_id, config)`):
 *   int pam_desktop_gtk_run(const char *application_id,
 *                           pam_desktop_runtime_config *config);
 *   int pam_desktop_appkit_run(...);  int pam_desktop_win32_run(...);
 * returning a process exit code (0 success). */

#ifdef __cplusplus
}
#endif

#endif /* PAM_DESKTOP_BACKEND_H */

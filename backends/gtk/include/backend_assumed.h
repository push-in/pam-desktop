/*
 * backend_assumed.h: the C contract the GTK backend is written against
 * until stage 3 lands `pam_desktop_backend.h` (the C vtable of the 57
 * `Backend` methods and the `BackendEvent` union) and stages 5a/5b/5h land
 * the core data types, the runtime and i18n in C.
 *
 * Everything here mirrors crates/pam-desktop-ui/src/{backend,style,text,
 * geometry,color,shell,accessibility,printing,i18n,runtime}.rs one to one:
 * same field order, same enum order (Rust declaration order, from 0), same
 * semantics. Conventions:
 *   - strings are NUL-terminated UTF-8, borrowed for the duration of a call;
 *   - `Option<T>` is `bool has_x; T x;` (or a NULL pointer for strings and
 *     slices);
 *   - slices are `const T *items; size_t len;`;
 *   - `Box<dyn FnOnce(..)>` completions are a C function plus a user pointer,
 *     called exactly once, on the UI thread.
 *
 * The lead reconciles this file with the real header at merge time: the
 * backend only uses the names below, so the merge is a rename at most.
 */
#ifndef PAM_DESKTOP_BACKEND_ASSUMED_H
#define PAM_DESKTOP_BACKEND_ASSUMED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t pam_desktop_node_id;
typedef uint32_t pam_desktop_window_id;
typedef uint64_t pam_desktop_image_key;

#define PAM_DESKTOP_MAIN_WINDOW 1u

/* ---- geometry / color (pam-desktop-ui geometry.rs, color.rs) ---------- */

typedef struct { uint8_t r, g, b, a; } pam_desktop_color;
typedef struct { float x, y; } pam_desktop_point;
typedef struct { float width, height; } pam_desktop_size;
typedef struct { float x, y, width, height; } pam_desktop_rect;
typedef struct { float left, top, right, bottom; } pam_desktop_insets;
/* [a c tx; b d ty] applied to column vectors. */
typedef struct { float a, b, c, d, tx, ty; } pam_desktop_affine;

/* ---- style.rs ---------------------------------------------------------- */

typedef struct { float top_left, top_right, bottom_right, bottom_left; } pam_desktop_radii;

typedef enum {
    PAM_DESKTOP_BORDER_SOLID,
    PAM_DESKTOP_BORDER_DASHED,
    PAM_DESKTOP_BORDER_DOTTED,
} pam_desktop_border_style;

/* Edges in wire order: left, top, right, bottom. */
typedef struct {
    float widths[4];
    pam_desktop_color colors[4];
    pam_desktop_border_style style;
} pam_desktop_border;

typedef struct { pam_desktop_color color; float offset; } pam_desktop_gradient_stop;

typedef enum {
    PAM_DESKTOP_GRADIENT_LINEAR,
    PAM_DESKTOP_GRADIENT_LINEAR_POINTS,
    PAM_DESKTOP_GRADIENT_RADIAL,
    PAM_DESKTOP_GRADIENT_CONIC,
} pam_desktop_gradient_kind;

typedef enum {
    PAM_DESKTOP_RADIAL_CLOSEST_SIDE,
    PAM_DESKTOP_RADIAL_CLOSEST_CORNER,
    PAM_DESKTOP_RADIAL_FARTHEST_SIDE,
    PAM_DESKTOP_RADIAL_FARTHEST_CORNER,
    PAM_DESKTOP_RADIAL_EXPLICIT,
} pam_desktop_radial_extent_kind;

typedef struct {
    pam_desktop_radial_extent_kind kind;
    /* Explicit only: (value, is_fraction). */
    float horizontal;
    bool horizontal_fraction;
    float vertical;
    bool vertical_fraction;
} pam_desktop_radial_extent;

typedef struct {
    pam_desktop_gradient_kind kind;
    float angle;                    /* Linear, Conic */
    pam_desktop_point start, end;   /* LinearPoints */
    pam_desktop_point center;       /* Radial, Conic */
    bool circle;                    /* Radial */
    pam_desktop_radial_extent extent; /* Radial */
    const pam_desktop_gradient_stop *stops;
    size_t stops_len;
    bool repeating;
} pam_desktop_gradient;

typedef struct {
    pam_desktop_point offset;
    float blur;
    float spread;
    pam_desktop_color color;
    bool inset;
} pam_desktop_shadow;

typedef struct {
    pam_desktop_rect rect;
    pam_desktop_radii radii;
    bool has_shadow;
    pam_desktop_shadow shadow;
    bool has_fill;
    pam_desktop_color fill;
    bool has_clip;
    pam_desktop_rect clip;
} pam_desktop_backdrop_box;

typedef struct {
    pam_desktop_color background;
    const pam_desktop_gradient *gradients;
    size_t gradients_len;
    pam_desktop_radii radii;
    pam_desktop_border border;
    const pam_desktop_gradient *border_gradient; /* NULL = None */
    const pam_desktop_shadow *shadows;
    size_t shadows_len;
    bool clip;
    float blur;
    bool has_color_matrix;
    float color_matrix[20];
    float backdrop_blur;
    const pam_desktop_backdrop_box *backdrop_boxes;
    size_t backdrop_boxes_len;
    bool fill_composited;
} pam_desktop_decoration;

typedef struct {
    float opacity;
    pam_desktop_affine transform;
    bool visible;
} pam_desktop_layer_state;

/* ---- text.rs ----------------------------------------------------------- */

typedef struct {
    const char *family; /* "" selects the platform UI font */
    float size;
    uint16_t weight;
    bool italic;
    const char *features;
} pam_desktop_font_spec;

typedef struct {
    const char *text;
    pam_desktop_font_spec font;
    bool has_color;
    pam_desktop_color color;
    bool has_background;
    pam_desktop_color background;
    bool underline;
    bool strikethrough;
    float letter_spacing;
    bool has_press;
    uint32_t press;
} pam_desktop_text_run;

typedef enum {
    PAM_DESKTOP_TEXT_ALIGN_START,
    PAM_DESKTOP_TEXT_ALIGN_CENTER,
    PAM_DESKTOP_TEXT_ALIGN_END,
    PAM_DESKTOP_TEXT_ALIGN_JUSTIFY,
} pam_desktop_text_align;

typedef enum {
    PAM_DESKTOP_TEXT_WRAP_WORD,
    PAM_DESKTOP_TEXT_WRAP_WORD_CHAR,
    PAM_DESKTOP_TEXT_WRAP_CHAR,
} pam_desktop_text_wrap;

typedef enum {
    PAM_DESKTOP_ELLIPSIZE_TAIL,
    PAM_DESKTOP_ELLIPSIZE_HEAD,
    PAM_DESKTOP_ELLIPSIZE_MIDDLE,
    PAM_DESKTOP_ELLIPSIZE_CLIP,
} pam_desktop_ellipsize;

typedef struct {
    pam_desktop_point offset;
    float radius;
    pam_desktop_color color;
} pam_desktop_text_shadow;

typedef struct {
    size_t runs_start, runs_end; /* Range<usize> */
    float padding[4];            /* top, right, bottom, left */
    float border[4];             /* top, right, bottom, left */
    bool has_border_color;
    pam_desktop_color border_color;
    float radius;
    bool has_background;
    pam_desktop_color background;
    float line_height;
    bool inline_block;
} pam_desktop_inline_box;

/* SPACER_OPEN '(' and SPACER_CLOSE U+2060. */
#define PAM_DESKTOP_SPACER_OPEN 0x28u
#define PAM_DESKTOP_SPACER_CLOSE 0x2060u

typedef struct {
    const pam_desktop_text_run *runs;
    size_t runs_len;
    const pam_desktop_inline_box *boxes;
    size_t boxes_len;
    pam_desktop_text_wrap wrap;
    bool hyphens;
    pam_desktop_text_align align;
    uint32_t max_lines;
    pam_desktop_ellipsize ellipsize;
    float line_height;
    bool has_shadow;
    pam_desktop_text_shadow shadow;
    bool selectable;
    bool antialiased;
} pam_desktop_text_block;

typedef struct {
    float width, height, first_baseline;
    uint32_t line_count;
} pam_desktop_text_metrics;

typedef struct { float average, maximum; } pam_desktop_char_metrics;

/* ---- accessibility.rs -------------------------------------------------- */

typedef enum {
    PAM_DESKTOP_ROLE_GENERIC, PAM_DESKTOP_ROLE_BUTTON, PAM_DESKTOP_ROLE_TEXT_INPUT,
    PAM_DESKTOP_ROLE_IMAGE, PAM_DESKTOP_ROLE_SWITCH, PAM_DESKTOP_ROLE_SLIDER,
    PAM_DESKTOP_ROLE_ALERT, PAM_DESKTOP_ROLE_CHECKBOX, PAM_DESKTOP_ROLE_COMBO_BOX,
    PAM_DESKTOP_ROLE_HEADING, PAM_DESKTOP_ROLE_LINK, PAM_DESKTOP_ROLE_MENU,
    PAM_DESKTOP_ROLE_MENU_BAR, PAM_DESKTOP_ROLE_MENU_ITEM, PAM_DESKTOP_ROLE_PROGRESS_BAR,
    PAM_DESKTOP_ROLE_RADIO, PAM_DESKTOP_ROLE_RADIO_GROUP, PAM_DESKTOP_ROLE_SCROLL_BAR,
    PAM_DESKTOP_ROLE_SEARCH, PAM_DESKTOP_ROLE_SPIN_BUTTON, PAM_DESKTOP_ROLE_SUMMARY,
    PAM_DESKTOP_ROLE_TAB, PAM_DESKTOP_ROLE_TAB_LIST, PAM_DESKTOP_ROLE_TEXT,
    PAM_DESKTOP_ROLE_TIMER, PAM_DESKTOP_ROLE_TOGGLE_BUTTON, PAM_DESKTOP_ROLE_TOOLBAR,
    PAM_DESKTOP_ROLE_GRID, PAM_DESKTOP_ROLE_LIST, PAM_DESKTOP_ROLE_LIST_ITEM,
    PAM_DESKTOP_ROLE_DIALOG,
} pam_desktop_role;

typedef enum {
    PAM_DESKTOP_CHECKED_UNCHECKED,
    PAM_DESKTOP_CHECKED_CHECKED,
    PAM_DESKTOP_CHECKED_MIXED,
} pam_desktop_checked;

typedef enum {
    PAM_DESKTOP_LIVE_OFF,
    PAM_DESKTOP_LIVE_POLITE,
    PAM_DESKTOP_LIVE_ASSERTIVE,
} pam_desktop_live_region;

typedef struct { const char *name; const char *label; } pam_desktop_a11y_action;

typedef struct {
    pam_desktop_role role;
    bool hidden;
    bool hide_descendants;
    const char *label;
    const char *hint;
    const char *identifier;
    const char *value_text;
    bool has_range;
    float range_min, range_max, range_now;
    bool has_checked;
    pam_desktop_checked checked;
    bool has_selected;
    bool selected;
    bool has_expanded;
    bool expanded;
    bool disabled;
    bool busy;
    pam_desktop_live_region live;
    const pam_desktop_a11y_action *actions;
    size_t actions_len;
} pam_desktop_accessibility;

/* ---- backend.rs -------------------------------------------------------- */

typedef enum {
    PAM_DESKTOP_VIEW_BOX,
    PAM_DESKTOP_VIEW_SCROLL,
    PAM_DESKTOP_VIEW_INPUT,
    PAM_DESKTOP_VIEW_TEXT_AREA,
    PAM_DESKTOP_VIEW_SURFACE,
    PAM_DESKTOP_VIEW_MEDIA,
    PAM_DESKTOP_VIEW_WEB_VIEW,
} pam_desktop_view_class;

typedef enum {
    PAM_DESKTOP_VALIGN_TOP,
    PAM_DESKTOP_VALIGN_CENTER,
    PAM_DESKTOP_VALIGN_BOTTOM,
} pam_desktop_vertical_align;

typedef struct {
    pam_desktop_text_block block;
    pam_desktop_insets insets;
    pam_desktop_vertical_align vertical;
    bool is_inline; /* Rust field `inline` */
} pam_desktop_text_content;

typedef enum {
    PAM_DESKTOP_POINTER_PRIMARY,
    PAM_DESKTOP_POINTER_SECONDARY,
    PAM_DESKTOP_POINTER_MIDDLE,
} pam_desktop_pointer_button;

typedef struct { bool shift, control, alt, meta; } pam_desktop_modifiers;

typedef enum {
    PAM_DESKTOP_PHASE_DOWN,
    PAM_DESKTOP_PHASE_UP,
    PAM_DESKTOP_PHASE_MOVE,
    PAM_DESKTOP_PHASE_CANCEL,
    PAM_DESKTOP_PHASE_LEAVE,
} pam_desktop_pointer_phase;

typedef enum {
    PAM_DESKTOP_GESTURE_BEGIN,
    PAM_DESKTOP_GESTURE_UPDATE,
    PAM_DESKTOP_GESTURE_END,
    PAM_DESKTOP_GESTURE_CANCEL,
} pam_desktop_gesture_phase;

typedef enum {
    PAM_DESKTOP_INPUT_PURPOSE_TEXT, PAM_DESKTOP_INPUT_PURPOSE_EMAIL,
    PAM_DESKTOP_INPUT_PURPOSE_NUMBER, PAM_DESKTOP_INPUT_PURPOSE_DECIMAL,
    PAM_DESKTOP_INPUT_PURPOSE_PHONE, PAM_DESKTOP_INPUT_PURPOSE_URL,
    PAM_DESKTOP_INPUT_PURPOSE_SEARCH,
} pam_desktop_input_purpose;

typedef enum {
    PAM_DESKTOP_CAPITALIZATION_NONE, PAM_DESKTOP_CAPITALIZATION_SENTENCES,
    PAM_DESKTOP_CAPITALIZATION_WORDS, PAM_DESKTOP_CAPITALIZATION_CHARACTERS,
} pam_desktop_capitalization;

typedef struct {
    const char *placeholder;
    bool has_placeholder_color;
    pam_desktop_color placeholder_color;
    pam_desktop_font_spec font;
    bool has_color;
    pam_desktop_color color;
    pam_desktop_text_align align;
    pam_desktop_vertical_align vertical;
    pam_desktop_insets insets;
    float letter_spacing;
    bool has_line_height;
    float line_height;
    bool antialiased;
    bool secure;
    bool editable;
    bool enabled;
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
    bool submit_on_enter;
} pam_desktop_input_config;

typedef enum {
    PAM_DESKTOP_IMAGE_SOURCE_BYTES,
    PAM_DESKTOP_IMAGE_SOURCE_FILE,
} pam_desktop_image_source_kind;

typedef struct {
    pam_desktop_image_source_kind kind;
    const uint8_t *bytes; /* Bytes: copied by the backend if kept */
    size_t bytes_len;
    const char *path;     /* File */
} pam_desktop_image_source;

typedef enum {
    PAM_DESKTOP_FIT_COVER,
    PAM_DESKTOP_FIT_CONTAIN,
    PAM_DESKTOP_FIT_FILL,
    PAM_DESKTOP_FIT_CENTER,
    PAM_DESKTOP_FIT_REPEAT,
} pam_desktop_image_fit;

typedef enum {
    PAM_DESKTOP_MEDIA_SOURCE_NONE,
    PAM_DESKTOP_MEDIA_SOURCE_URL,
    PAM_DESKTOP_MEDIA_SOURCE_FILE,
} pam_desktop_media_source_kind;

typedef struct {
    pam_desktop_media_source_kind source_kind;
    const char *source; /* URL or path */
    bool playing;
    uint32_t seek_serial;
    double seek_position;
    bool controls;
    bool looping;
    bool muted;
    float volume;
    float rate;
    pam_desktop_image_fit fit;
} pam_desktop_media_state;

typedef enum {
    PAM_DESKTOP_MEDIA_READY,
    PAM_DESKTOP_MEDIA_RENDERED,
    PAM_DESKTOP_MEDIA_BUFFERING,
    PAM_DESKTOP_MEDIA_ENDED,
    PAM_DESKTOP_MEDIA_FAILED,
    PAM_DESKTOP_MEDIA_PLAYING,
} pam_desktop_media_event_kind;

typedef struct {
    pam_desktop_media_event_kind kind;
    uint32_t width, height; /* Ready */
    double duration;        /* Ready */
    bool flag;              /* Buffering, Playing */
    const char *message;    /* Failed */
} pam_desktop_media_event;

typedef enum {
    PAM_DESKTOP_WEB_SOURCE_NONE,
    PAM_DESKTOP_WEB_SOURCE_URL,
    PAM_DESKTOP_WEB_SOURCE_HTML,
} pam_desktop_web_source_kind;

typedef struct {
    pam_desktop_web_source_kind source_kind;
    const char *source;
    uint32_t stop;
    bool javascript;
    bool dom_storage;
    const char *user_agent;
    const char *injected_script;
    bool inline_media;
    const char *const *allowed_hosts;
    size_t allowed_hosts_len;
    bool scroll_enabled;
} pam_desktop_web_view_state;

typedef enum {
    PAM_DESKTOP_WEB_LOADED,
    PAM_DESKTOP_WEB_FAILED,
    PAM_DESKTOP_WEB_BLOCKED,
    PAM_DESKTOP_WEB_MESSAGE,
} pam_desktop_web_view_event_kind;

typedef struct {
    pam_desktop_web_view_event_kind kind;
    const char *url;     /* Loaded, Blocked, Message */
    const char *message; /* Failed, Message */
} pam_desktop_web_view_event;

typedef enum {
    PAM_DESKTOP_SEGMENT_MOVE,
    PAM_DESKTOP_SEGMENT_LINE,
    PAM_DESKTOP_SEGMENT_CUBIC,
    PAM_DESKTOP_SEGMENT_CLOSE,
} pam_desktop_path_segment_kind;

typedef struct {
    pam_desktop_path_segment_kind kind;
    pam_desktop_point control1, control2; /* Cubic */
    pam_desktop_point to;                 /* Move, Line, Cubic */
} pam_desktop_path_segment;

typedef enum {
    PAM_DESKTOP_PAINT_SOLID,
    PAM_DESKTOP_PAINT_LINEAR_GRADIENT,
} pam_desktop_draw_paint_kind;

typedef struct {
    pam_desktop_draw_paint_kind kind;
    pam_desktop_color color;            /* Solid */
    pam_desktop_point from, to;         /* LinearGradient */
    pam_desktop_color start, end;       /* LinearGradient */
} pam_desktop_draw_paint;

typedef enum {
    PAM_DESKTOP_DRAW_PATH,
    PAM_DESKTOP_DRAW_TEXT,
    PAM_DESKTOP_DRAW_RECT,
    PAM_DESKTOP_DRAW_CIRCLE,
    PAM_DESKTOP_DRAW_LINE,
    PAM_DESKTOP_DRAW_STROKE,
    PAM_DESKTOP_DRAW_PUSH_GROUP,
    PAM_DESKTOP_DRAW_POP_GROUP,
    PAM_DESKTOP_DRAW_BITMAP,
} pam_desktop_draw_command_kind;

typedef struct {
    pam_desktop_draw_command_kind kind;
    /* Path */
    const pam_desktop_path_segment *segments;
    size_t segments_len;
    bool has_fill;
    pam_desktop_draw_paint fill;
    bool has_stroke;
    pam_desktop_color stroke;
    /* Path, Line, Stroke */
    float width;
    /* Text */
    const char *text;
    pam_desktop_point baseline;
    pam_desktop_font_spec font;
    pam_desktop_text_align align;
    /* Text, Rect, Circle, Line, Stroke */
    pam_desktop_color color;
    /* Rect; PushGroup clip */
    pam_desktop_rect rect;
    /* Rect, Circle */
    float radius;
    /* Circle */
    pam_desktop_point center;
    /* Line */
    pam_desktop_point from, to;
    /* Stroke */
    const pam_desktop_point *points;
    size_t points_len;
    bool erase;
    /* Bitmap */
    pam_desktop_size size;
    float scale_x, scale_y;
} pam_desktop_draw_command;

typedef struct {
    pam_desktop_image_key key;
    pam_desktop_image_fit fit;
    bool has_tint;
    pam_desktop_color tint;
    bool has_overlay;
    pam_desktop_color overlay;
    pam_desktop_insets insets;
    float opacity;
} pam_desktop_image_content;

typedef enum {
    PAM_DESKTOP_ALERT_BUTTON_DEFAULT,
    PAM_DESKTOP_ALERT_BUTTON_CANCEL,
    PAM_DESKTOP_ALERT_BUTTON_DESTRUCTIVE,
} pam_desktop_alert_button_style;

typedef struct { const char *label; pam_desktop_alert_button_style style; } pam_desktop_alert_button;

typedef struct {
    const char *title;
    const char *message;
    const pam_desktop_alert_button *buttons;
    size_t buttons_len;
} pam_desktop_alert_config;

typedef struct {
    bool horizontal;
    bool both;
    bool enabled;
    bool shows_indicators;
    bool has_scrollbar_thickness;
    float scrollbar_thickness;
    bool has_scrollbar_color;
    pam_desktop_color scrollbar_color;
    bool has_scrollbar_track;
    pam_desktop_color scrollbar_track;
    bool reserved_gutter;
    float thumb_inset;
} pam_desktop_scroll_config;

typedef struct {
    const char *title;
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

typedef struct {
    pam_desktop_size size;
    float scale;
    float font_scale;
    bool dark;
    float refresh_rate;
    bool reduced_motion;
} pam_desktop_window_metrics;

typedef struct {
    float wrap_width, offset_x, offset_y, height;
} pam_desktop_text_geometry;

typedef enum {
    PAM_DESKTOP_BACKDROP_BOXES_NONE,
    PAM_DESKTOP_BACKDROP_BOXES_TOPMOST,
    PAM_DESKTOP_BACKDROP_BOXES_ALL,
} pam_desktop_backdrop_boxes;

/* ---- shell.rs ---------------------------------------------------------- */

typedef struct { pam_desktop_modifiers modifiers; const char *key; } pam_desktop_accelerator;

typedef enum {
    PAM_DESKTOP_MENU_ROLE_QUIT, PAM_DESKTOP_MENU_ROLE_ABOUT, PAM_DESKTOP_MENU_ROLE_PREFERENCES,
    PAM_DESKTOP_MENU_ROLE_UNDO, PAM_DESKTOP_MENU_ROLE_REDO, PAM_DESKTOP_MENU_ROLE_CUT,
    PAM_DESKTOP_MENU_ROLE_COPY, PAM_DESKTOP_MENU_ROLE_PASTE, PAM_DESKTOP_MENU_ROLE_SELECT_ALL,
    PAM_DESKTOP_MENU_ROLE_MINIMIZE, PAM_DESKTOP_MENU_ROLE_ZOOM,
    PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN, PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW,
    PAM_DESKTOP_MENU_ROLE_HIDE, PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS, PAM_DESKTOP_MENU_ROLE_SHOW_ALL,
} pam_desktop_menu_role;

typedef enum {
    PAM_DESKTOP_MENU_ITEM,
    PAM_DESKTOP_MENU_SEPARATOR,
    PAM_DESKTOP_MENU_SUBMENU,
} pam_desktop_menu_node_kind;

typedef struct pam_desktop_menu_node pam_desktop_menu_node;
struct pam_desktop_menu_node {
    pam_desktop_menu_node_kind kind;
    const char *id;     /* Item */
    const char *label;  /* Item, Submenu */
    bool has_accelerator;
    pam_desktop_accelerator accelerator;
    bool enabled;       /* Item, Submenu */
    bool has_checked;
    bool checked;
    bool has_role;
    pam_desktop_menu_role role;
    bool destructive;
    const pam_desktop_menu_node *children; /* Submenu */
    size_t children_len;
};

typedef enum {
    PAM_DESKTOP_FILE_DIALOG_OPEN,
    PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE,
    PAM_DESKTOP_FILE_DIALOG_SAVE,
    PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER,
} pam_desktop_file_dialog_kind;

typedef struct {
    const char *name;
    const char *const *extensions;
    size_t extensions_len;
} pam_desktop_file_filter;

typedef struct {
    pam_desktop_file_dialog_kind kind;
    const char *title;
    const char *default_name;
    const char *directory; /* NULL = None */
    const pam_desktop_file_filter *filters;
    size_t filters_len;
} pam_desktop_file_dialog_config;

typedef struct {
    const char *icon; /* NULL = application icon */
    const char *tooltip;
    const pam_desktop_menu_node *menu;
    size_t menu_len;
} pam_desktop_tray_config;

typedef struct { const char *id; const char *label; } pam_desktop_notification_action;

typedef struct {
    const char *id;
    const char *title;
    const char *body;
    const pam_desktop_notification_action *actions;
    size_t actions_len;
} pam_desktop_notification_config;

typedef struct {
    const char *id;
    pam_desktop_accelerator accelerator;
    bool global;
} pam_desktop_shortcut;

typedef enum {
    PAM_DESKTOP_WINDOW_SET_TITLE, PAM_DESKTOP_WINDOW_SET_SIZE, PAM_DESKTOP_WINDOW_SET_MIN_SIZE,
    PAM_DESKTOP_WINDOW_SET_RESIZABLE, PAM_DESKTOP_WINDOW_MINIMIZE, PAM_DESKTOP_WINDOW_MAXIMIZE,
    PAM_DESKTOP_WINDOW_RESTORE, PAM_DESKTOP_WINDOW_SET_FULL_SCREEN, PAM_DESKTOP_WINDOW_FOCUS,
    PAM_DESKTOP_WINDOW_CENTER, PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP, PAM_DESKTOP_WINDOW_SHOW,
    PAM_DESKTOP_WINDOW_HIDE, PAM_DESKTOP_WINDOW_CLOSE, PAM_DESKTOP_WINDOW_SET_PROGRESS,
    PAM_DESKTOP_WINDOW_SET_BADGE,
} pam_desktop_window_command_kind;

typedef struct {
    pam_desktop_window_command_kind kind;
    const char *title;      /* SetTitle */
    bool has_size;          /* SetMinSize (Option) */
    pam_desktop_size size;  /* SetSize, SetMinSize */
    bool flag;              /* SetResizable, SetFullScreen, SetAlwaysOnTop */
    bool has_value;         /* SetProgress, SetBadge */
    float progress;
    uint32_t badge;
} pam_desktop_window_command;

typedef struct {
    const char *text;
    const char *title;
    const char *const *files;
    size_t files_len;
} pam_desktop_share_request;

typedef struct { bool maximized, minimized, full_screen, focused; } pam_desktop_window_state;

typedef enum {
    PAM_DESKTOP_CURSOR_DEFAULT, PAM_DESKTOP_CURSOR_POINTER, PAM_DESKTOP_CURSOR_TEXT,
    PAM_DESKTOP_CURSOR_GRAB, PAM_DESKTOP_CURSOR_GRABBING, PAM_DESKTOP_CURSOR_NOT_ALLOWED,
    PAM_DESKTOP_CURSOR_CROSSHAIR, PAM_DESKTOP_CURSOR_WAIT, PAM_DESKTOP_CURSOR_MOVE,
    PAM_DESKTOP_CURSOR_RESIZE_HORIZONTAL, PAM_DESKTOP_CURSOR_RESIZE_VERTICAL,
} pam_desktop_cursor;

/* ---- printing.rs ------------------------------------------------------- */

typedef struct {
    const char *text;
    double x, y, width, height, size;
    bool bold;
    uint8_t align; /* 1 left, 2 center, 3 right */
} pam_desktop_print_block;

typedef struct {
    const pam_desktop_print_block *blocks;
    size_t blocks_len;
} pam_desktop_print_page;

typedef struct {
    const char *title;
    double width, height;
    const pam_desktop_print_page *pages;
    size_t pages_len;
} pam_desktop_print_document;

/* ---- BackendEvent ------------------------------------------------------ */

typedef enum {
    PAM_DESKTOP_EVENT_POINTER,
    PAM_DESKTOP_EVENT_KEY,
    PAM_DESKTOP_EVENT_BACK_REQUESTED,
    PAM_DESKTOP_EVENT_FOCUS_CHANGED,
    PAM_DESKTOP_EVENT_INPUT,
    PAM_DESKTOP_EVENT_TEXT_COMMITTED,
    PAM_DESKTOP_EVENT_MENU_ACTION,
    PAM_DESKTOP_EVENT_SHORTCUT,
    PAM_DESKTOP_EVENT_TRAY_ACTIVATED,
    PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED,
    PAM_DESKTOP_EVENT_FILES_DROPPED,
    PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED,
    PAM_DESKTOP_EVENT_WINDOW_RESIZED,
    PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED,
    PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED,
    PAM_DESKTOP_EVENT_APPEARANCE_CHANGED,
    PAM_DESKTOP_EVENT_METRICS_CHANGED,
    PAM_DESKTOP_EVENT_OPEN_URL,
    PAM_DESKTOP_EVENT_FRAME,
    PAM_DESKTOP_EVENT_WAKE,
    PAM_DESKTOP_EVENT_SCROLL_CHANGED,
    PAM_DESKTOP_EVENT_WHEEL,
    PAM_DESKTOP_EVENT_MAGNIFY,
    PAM_DESKTOP_EVENT_ROTATE,
    PAM_DESKTOP_EVENT_DRAG_MOTION,
    PAM_DESKTOP_EVENT_TEXT_DROPPED,
    PAM_DESKTOP_EVENT_DRAG_FINISHED,
    PAM_DESKTOP_EVENT_MEDIA,
    PAM_DESKTOP_EVENT_WEB_VIEW,
    PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION,
    PAM_DESKTOP_EVENT_IMAGE_LOADED,
    PAM_DESKTOP_EVENT_IMAGE_FAILED,
} pam_desktop_event_kind;

typedef enum {
    PAM_DESKTOP_INPUT_EDITED,
    PAM_DESKTOP_INPUT_SELECTION_CHANGED,
    PAM_DESKTOP_INPUT_KEY_PRESSED,
    PAM_DESKTOP_INPUT_SUBMITTED,
    PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED,
} pam_desktop_input_event_kind;

typedef struct {
    pam_desktop_input_event_kind kind;
    const char *text;           /* Edited; KeyPressed key */
    uint32_t start, end;        /* Edited selection; SelectionChanged */
    pam_desktop_size size;      /* ContentSizeChanged */
} pam_desktop_input_event;

/*
 * One event. Only the fields of `kind` are meaningful; strings are
 * borrowed for the duration of the push (the queue copies them).
 */
typedef struct {
    pam_desktop_event_kind kind;
    pam_desktop_window_id window;
    pam_desktop_node_id id;          /* FocusChanged, Input, TextCommitted,
                                        ScrollChanged, Media, WebView,
                                        AccessibilityAction; DragFinished source */
    pam_desktop_image_key key;       /* ImageLoaded, ImageFailed */
    /* Pointer */
    pam_desktop_pointer_phase phase;
    pam_desktop_pointer_button button;
    uint8_t click_count;
    /* Pointer, Key, Wheel */
    pam_desktop_modifiers modifiers;
    /* Pointer, FilesDropped, Wheel, Magnify, Rotate, DragMotion, TextDropped */
    bool has_position;               /* DragMotion: Option<Point> */
    pam_desktop_point position;
    /* Pointer (time_ms), Frame (time_ms) */
    uint64_t time_ms;
    /* Key */
    bool pressed;
    bool repeat;
    /* Key (key), TextCommitted, MenuAction (id), Shortcut (id),
       NotificationActivated (id), OpenUrl, TextDropped, AccessibilityAction
       (name), ImageFailed (message) */
    const char *text;
    const char *action;              /* NotificationActivated: NULL = None */
    /* FocusChanged, WindowFocusChanged (focused), AppearanceChanged (dark),
       DragFinished (dropped) */
    bool flag;
    pam_desktop_input_event input;
    const char *const *paths;        /* FilesDropped */
    size_t paths_len;
    pam_desktop_window_state state;  /* WindowStateChanged */
    pam_desktop_size size;           /* WindowResized, ImageLoaded */
    float scale;                     /* WindowResized, Magnify */
    pam_desktop_point offset;        /* ScrollChanged */
    pam_desktop_point delta;         /* Wheel */
    pam_desktop_gesture_phase gesture; /* Magnify, Rotate */
    float radians;                   /* Rotate */
    pam_desktop_media_event media;
    pam_desktop_web_view_event web;
} pam_desktop_backend_event;

/* ---- runtime.rs: EventQueue, Inbox, Runtime (stage 5b) ----------------- */

typedef struct pam_desktop_event_queue pam_desktop_event_queue;
typedef struct pam_desktop_inbox pam_desktop_inbox;
typedef struct pam_desktop_runtime pam_desktop_runtime;
typedef struct pam_desktop_runtime_config pam_desktop_runtime_config;

/* Queues an event (copied) and drains the runtime unless it already drains
   (`EventQueue::push`). */
void pam_desktop_event_queue_push(pam_desktop_event_queue *queue,
                                  const pam_desktop_backend_event *event);
pam_desktop_event_queue *pam_desktop_event_queue_new(void);
void pam_desktop_event_queue_free(pam_desktop_event_queue *queue);

/* `Inbox::new(waker)`; the waker may run on any thread. */
pam_desktop_inbox *pam_desktop_inbox_new(void (*waker)(void *data), void *data);

bool pam_desktop_runtime_config_single_instance(const pam_desktop_runtime_config *config);
/* NULL when launched without a URL. */
const char *pam_desktop_runtime_config_launch_url(const pam_desktop_runtime_config *config);

struct pam_desktop_backend;
/* `Runtime::new(backend, inbox, events, config)` + `Shared::install`:
   takes ownership of inbox and config; NULL with *error (malloc'ed) set on
   failure. */
pam_desktop_runtime *pam_desktop_runtime_start(struct pam_desktop_backend *backend,
                                               pam_desktop_inbox *inbox,
                                               pam_desktop_event_queue *events,
                                               pam_desktop_runtime_config *config,
                                               char **error);
/* `runtime::pump()` of the UI thread. */
void pam_desktop_runtime_pump(void);
/* `runtime::set_pump(None)` and drop of the shared runtime. */
void pam_desktop_runtime_stop(pam_desktop_runtime *runtime);

/* ---- i18n.rs (stage 5h) ------------------------------------------------ */

typedef enum {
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
    PAM_DESKTOP_TEXT_EDIT, PAM_DESKTOP_TEXT_SERVICES, PAM_DESKTOP_TEXT_SETTINGS,
} pam_desktop_text_id;

const char *pam_desktop_i18n_text(pam_desktop_text_id text);
/* `menu_label(label, role, app)`: a newly allocated string (free()). */
char *pam_desktop_i18n_menu_label(const char *label, bool has_role, pam_desktop_menu_role role,
                                  const char *app);

/* ---- engine font_family (stage 1) -------------------------------------- */

typedef enum {
    PAM_DESKTOP_FAMILY_ASSET,     /* asset://fonts/Inter.ttf */
    PAM_DESKTOP_FAMILY_SYSTEM_UI, /* system-ui, system, sans-serif */
    PAM_DESKTOP_FAMILY_MONOSPACE,
    PAM_DESKTOP_FAMILY_SERIF,
    PAM_DESKTOP_FAMILY_ROUNDED,
    PAM_DESKTOP_FAMILY_NAMED,
} pam_desktop_family_kind;

/* `font_family::families(list)`: calls `each` for every entry of a CSS
   font-family list in order (empty ones skipped); `name`/`len` is the
   trimmed, unquoted entry. */
void pam_desktop_font_families(const char *list,
                               void (*each)(void *data, pam_desktop_family_kind kind,
                                            const char *name, size_t len),
                               void *data);

/* ---- the Backend vtable ------------------------------------------------- */

typedef void (*pam_desktop_text_done)(void *data, const char *text /* NULL = None */);
typedef void (*pam_desktop_index_done)(void *data, bool has_index, size_t index);
typedef void (*pam_desktop_paths_done)(void *data, const char *const *paths, size_t len);
typedef void (*pam_desktop_print_done)(void *data, bool ok, bool accepted, const char *error);

typedef struct pam_desktop_backend_vtable {
    void (*set_asset_root)(void *self, const char *root);
    void (*open_window)(void *self, pam_desktop_window_id window, const pam_desktop_window_config *config);
    void (*close_window)(void *self, pam_desktop_window_id window);
    pam_desktop_window_metrics (*window_metrics)(void *self, pam_desktop_window_id window);
    void (*set_window_root)(void *self, pam_desktop_window_id window, bool has_root, pam_desktop_node_id root);
    void (*set_window_overlays)(void *self, pam_desktop_window_id window, const pam_desktop_node_id *overlays, size_t len);
    void (*create_view)(void *self, pam_desktop_node_id id, pam_desktop_view_class class_);
    void (*destroy_view)(void *self, pam_desktop_node_id id);
    void (*set_children)(void *self, pam_desktop_node_id parent, const pam_desktop_node_id *children, size_t len);
    void (*set_frame)(void *self, pam_desktop_node_id id, pam_desktop_rect frame);
    void (*set_decoration)(void *self, pam_desktop_node_id id, const pam_desktop_decoration *decoration);
    void (*set_layer)(void *self, pam_desktop_node_id id, const pam_desktop_layer_state *layer);
    void (*set_text)(void *self, pam_desktop_node_id id, const pam_desktop_text_content *text /* NULL */);
    void (*set_text_geometry)(void *self, pam_desktop_node_id id, pam_desktop_text_geometry geometry);
    void (*set_focusable)(void *self, pam_desktop_node_id id, bool focusable);
    void (*set_key_capture)(void *self, pam_desktop_node_id id, const char *keys);
    void (*set_text_input)(void *self, pam_desktop_node_id id, bool enabled);
    void (*set_pointer_events)(void *self, pam_desktop_node_id id, bool target_self, bool target_children);
    void (*set_accessibility)(void *self, pam_desktop_node_id id, const pam_desktop_accessibility *a11y /* NULL */);
    void (*focus)(void *self, bool has_id, pam_desktop_node_id id);
    void (*set_input_config)(void *self, pam_desktop_node_id id, const pam_desktop_input_config *config);
    void (*set_input_text)(void *self, pam_desktop_node_id id, const char *text, bool has_selection, uint32_t start, uint32_t end);
    void (*set_input_selection)(void *self, pam_desktop_node_id id, uint32_t start, uint32_t end);
    void (*load_image)(void *self, pam_desktop_image_key key, const pam_desktop_image_source *source, bool has_max, uint32_t max_dimension);
    void (*release_image)(void *self, pam_desktop_image_key key);
    void (*set_image)(void *self, pam_desktop_node_id id, const pam_desktop_image_content *image /* NULL */);
    bool (*text_index_at)(void *self, pam_desktop_node_id id, pam_desktop_point point, uint32_t *index);
    void (*set_text_selection)(void *self, pam_desktop_node_id id, bool has_range, uint32_t start, uint32_t end);
    void (*begin_text_drag)(void *self, pam_desktop_window_id window, pam_desktop_node_id source, const char *text);
    bool (*announce)(void *self, const char *message, bool assertive);
    void (*print_document)(void *self, pam_desktop_window_id window, const pam_desktop_print_document *document, pam_desktop_print_done done, void *data);
    bool (*share)(void *self, pam_desktop_window_id window, const pam_desktop_share_request *request);
    bool (*set_content_protection)(void *self, bool enabled);
    bool (*screen_reader_active)(void *self);
    pam_desktop_backdrop_boxes (*composites_backdrop_boxes)(void *self);
    void (*set_media)(void *self, pam_desktop_node_id id, const pam_desktop_media_state *state);
    bool (*media_position)(void *self, pam_desktop_node_id id, double *position, double *duration);
    void (*set_web_view)(void *self, pam_desktop_node_id id, const pam_desktop_web_view_state *state);
    void (*set_drawing)(void *self, pam_desktop_node_id id, const pam_desktop_draw_command *commands, size_t len);
    void (*set_scroll_content)(void *self, pam_desktop_node_id id, pam_desktop_size size);
    void (*set_scroll_config)(void *self, pam_desktop_node_id id, const pam_desktop_scroll_config *config);
    void (*scroll_to)(void *self, pam_desktop_node_id id, pam_desktop_point offset, bool animated);
    pam_desktop_text_metrics (*measure_text)(void *self, const pam_desktop_text_block *block, float max_width);
    bool (*text_control_metrics)(void *self, const pam_desktop_text_block *block, pam_desktop_char_metrics *metrics);
    void (*request_frame)(void *self);
    void (*schedule_wake)(void *self, uint32_t delay_ms);
    void (*clipboard_set_text)(void *self, const char *text);
    void (*clipboard_text)(void *self, pam_desktop_text_done done, void *data);
    void (*show_alert)(void *self, pam_desktop_window_id window, const pam_desktop_alert_config *alert, pam_desktop_index_done done, void *data);
    void (*set_appearance)(void *self, bool has_dark, bool dark);
    void (*set_menu_bar)(void *self, const pam_desktop_menu_node *menu, size_t len);
    void (*popup_menu)(void *self, pam_desktop_window_id window, pam_desktop_point position, const pam_desktop_menu_node *menu, size_t len, pam_desktop_text_done done, void *data);
    void (*set_tray)(void *self, const pam_desktop_tray_config *tray /* NULL */);
    void (*pick_files)(void *self, pam_desktop_window_id window, const pam_desktop_file_dialog_config *config, pam_desktop_paths_done done, void *data);
    void (*notify)(void *self, const pam_desktop_notification_config *notification);
    void (*window_command)(void *self, pam_desktop_window_id window, const pam_desktop_window_command *command);
    pam_desktop_window_state (*window_state)(void *self, pam_desktop_window_id window);
    void (*set_shortcuts)(void *self, const pam_desktop_shortcut *shortcuts, size_t len);
    void (*set_cursor)(void *self, pam_desktop_node_id id, pam_desktop_cursor cursor);
    void (*set_tooltip)(void *self, pam_desktop_node_id id, const char *text /* NULL */);
    void (*begin_window_drag)(void *self, pam_desktop_window_id window);
    void (*quit)(void *self);
} pam_desktop_backend_vtable;

typedef struct pam_desktop_backend {
    const pam_desktop_backend_vtable *vtable;
    void *self;
} pam_desktop_backend;

#ifdef __cplusplus
}
#endif

#endif

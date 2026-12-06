/* The terminal emulator of the `Terminal` element (stage 5g): the C port of
 * what crates/pam-desktop-ui/src/terminal.rs gets from alacritty_terminal
 * 0.26 (Term, Grid, Storage, Row, Cell, Selection, the semantic and line
 * searches) and from vte 0.15 (the ansi Processor and Performer), with the
 * byte-level parser of libvterm 0.3.3 (core/vendor/libvterm, in its patched
 * vte mode) underneath.
 *
 * Names follow the Rust ones: `pd_vt_<method>` is `Term::<method>`,
 * `pd_vt_grid_<method>` is `Grid::<method>`. Lines are alacritty `Line`s:
 * 0 is the top of the screen, negative lines are the scrollback (history),
 * `-history_size` the oldest. A pd_vt is not thread safe: its owner locks.
 *
 * docs/terminal.md describes the design and the parity proof. */
#ifndef PD_TERMINAL_H
#define PD_TERMINAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- colours (vte::ansi::Color) ----------------------------------------------------- */

/* Named (tag 0, the NamedColor value), Indexed (tag 1, 0..=255) or Spec
 * (tag 2, 0xRRGGBB). Named(Red) and Indexed(1) are different values, as in
 * Rust. */
typedef uint32_t pd_vt_color;

#define PD_VT_COLOR_TAG(color) ((uint32_t)(color) >> 24)
#define PD_VT_COLOR_VALUE(color) ((uint32_t)(color) & 0xFFFFFFu)
#define PD_VT_NAMED(index) ((pd_vt_color)(index))
#define PD_VT_INDEXED(index) ((pd_vt_color)(0x01000000u | (uint32_t)(uint8_t)(index)))
#define PD_VT_SPEC(r, g, b) \
    ((pd_vt_color)(0x02000000u | ((uint32_t)(uint8_t)(r) << 16) | ((uint32_t)(uint8_t)(g) << 8) | (uint8_t)(b)))

enum {
    PD_VT_TAG_NAMED = 0,
    PD_VT_TAG_INDEXED = 1,
    PD_VT_TAG_SPEC = 2
};

/* NamedColor beyond the 16 palette entries. */
enum {
    PD_VT_FOREGROUND = 256,
    PD_VT_BACKGROUND = 257,
    PD_VT_CURSOR_COLOR = 258,
    PD_VT_DIM_BLACK = 259, /* … DimWhite = 266 */
    PD_VT_BRIGHT_FOREGROUND = 267,
    PD_VT_DIM_FOREGROUND = 268,
    PD_VT_COLOR_COUNT = 269 /* term::color::COUNT */
};

/* ---- cells (term::cell) ------------------------------------------------------------- */

enum {
    PD_VT_INVERSE = 1u << 0,
    PD_VT_BOLD = 1u << 1,
    PD_VT_ITALIC = 1u << 2,
    PD_VT_UNDERLINE = 1u << 3,
    PD_VT_WRAPLINE = 1u << 4,
    PD_VT_WIDE_CHAR = 1u << 5,
    PD_VT_WIDE_CHAR_SPACER = 1u << 6,
    PD_VT_DIM = 1u << 7,
    PD_VT_HIDDEN = 1u << 8,
    PD_VT_STRIKEOUT = 1u << 9,
    PD_VT_LEADING_WIDE_CHAR_SPACER = 1u << 10,
    PD_VT_DOUBLE_UNDERLINE = 1u << 11,
    PD_VT_UNDERCURL = 1u << 12,
    PD_VT_DOTTED_UNDERLINE = 1u << 13,
    PD_VT_DASHED_UNDERLINE = 1u << 14,
    PD_VT_ALL_UNDERLINES = PD_VT_UNDERLINE | PD_VT_DOUBLE_UNDERLINE | PD_VT_UNDERCURL |
                           PD_VT_DOTTED_UNDERLINE | PD_VT_DASHED_UNDERLINE
};

/* Hyperlink of OSC 8 (shared, reference counted). */
typedef struct pd_vt_link {
    uint32_t refs;
    char *id;
    char *uri;
} pd_vt_link;

/* CellExtra: shared between cells (Arc), copied on write. */
typedef struct pd_vt_extra {
    uint32_t refs;
    uint32_t zerowidth_len, zerowidth_cap;
    uint32_t *zerowidth;
    bool has_underline_color;
    pd_vt_color underline_color;
    pd_vt_link *hyperlink;
} pd_vt_extra;

typedef struct pd_vt_cell {
    uint32_t c;
    pd_vt_color fg, bg;
    uint16_t flags;
    pd_vt_extra *extra; /* NULL when the cell has none */
} pd_vt_cell;

/* Combining characters kept per cell. alacritty keeps any number; a cell
 * stops taking them at this bound (docs/terminal.md, "Deliberate
 * differences"). */
#define PD_VT_MAX_ZEROWIDTH 64

/* ---- points and selections (index.rs, selection.rs) ------------------------------- */

typedef struct pd_vt_point {
    int32_t line;
    uint32_t column;
} pd_vt_point;

typedef enum pd_vt_side { PD_VT_LEFT = 0, PD_VT_RIGHT } pd_vt_side;

typedef enum pd_vt_selection_type {
    PD_VT_SELECTION_SIMPLE = 0,
    PD_VT_SELECTION_BLOCK,
    PD_VT_SELECTION_SEMANTIC,
    PD_VT_SELECTION_LINES
} pd_vt_selection_type;

typedef struct pd_vt_anchor {
    pd_vt_point point;
    pd_vt_side side;
} pd_vt_anchor;

typedef struct pd_vt_selection {
    pd_vt_selection_type ty;
    pd_vt_anchor start, end; /* region */
} pd_vt_selection;

typedef struct pd_vt_range {
    pd_vt_point start, end;
    bool is_block;
} pd_vt_range;

/* ---- modes, cursor style ------------------------------------------------------------- */

enum {
    PD_VT_MODE_SHOW_CURSOR = 1u << 0,
    PD_VT_MODE_APP_CURSOR = 1u << 1,
    PD_VT_MODE_APP_KEYPAD = 1u << 2,
    PD_VT_MODE_MOUSE_REPORT_CLICK = 1u << 3,
    PD_VT_MODE_BRACKETED_PASTE = 1u << 4,
    PD_VT_MODE_SGR_MOUSE = 1u << 5,
    PD_VT_MODE_MOUSE_MOTION = 1u << 6,
    PD_VT_MODE_LINE_WRAP = 1u << 7,
    PD_VT_MODE_LINE_FEED_NEW_LINE = 1u << 8,
    PD_VT_MODE_ORIGIN = 1u << 9,
    PD_VT_MODE_INSERT = 1u << 10,
    PD_VT_MODE_FOCUS_IN_OUT = 1u << 11,
    PD_VT_MODE_ALT_SCREEN = 1u << 12,
    PD_VT_MODE_MOUSE_DRAG = 1u << 13,
    PD_VT_MODE_UTF8_MOUSE = 1u << 14,
    PD_VT_MODE_ALTERNATE_SCROLL = 1u << 15,
    PD_VT_MODE_VI = 1u << 16,
    PD_VT_MODE_URGENCY_HINTS = 1u << 17,
    PD_VT_MODE_MOUSE_MODE = PD_VT_MODE_MOUSE_REPORT_CLICK | PD_VT_MODE_MOUSE_MOTION | PD_VT_MODE_MOUSE_DRAG,
    PD_VT_MODE_DEFAULT = PD_VT_MODE_SHOW_CURSOR | PD_VT_MODE_LINE_WRAP | PD_VT_MODE_ALTERNATE_SCROLL |
                         PD_VT_MODE_URGENCY_HINTS
};

typedef enum pd_vt_cursor_shape {
    PD_VT_CURSOR_BLOCK = 0,
    PD_VT_CURSOR_UNDERLINE,
    PD_VT_CURSOR_BEAM,
    PD_VT_CURSOR_HOLLOW_BLOCK,
    PD_VT_CURSOR_HIDDEN
} pd_vt_cursor_shape;

typedef struct pd_vt_cursor_style {
    pd_vt_cursor_shape shape;
    bool blinking;
} pd_vt_cursor_style;

/* ---- events (event::Event, the ones the element listens to) ------------------------- */

typedef enum pd_vt_event_kind {
    PD_VT_EVENT_PTY_WRITE = 0, /* bytes */
    PD_VT_EVENT_TITLE,         /* bytes: UTF-8 */
    PD_VT_EVENT_RESET_TITLE,
    PD_VT_EVENT_BELL,
    PD_VT_EVENT_TEXT_AREA_SIZE_REQUEST, /* answer "\x1b[4;{lines*cell_h};{cols*cell_w}t" */
    PD_VT_EVENT_COLOR_REQUEST,          /* index, prefix, terminator */
    PD_VT_EVENT_CLIPBOARD_STORE,        /* clipboard, bytes: UTF-8 text (OSC 52) */
    PD_VT_EVENT_CURSOR_BLINKING_CHANGE,
    PD_VT_EVENT_MOUSE_CURSOR_DIRTY
} pd_vt_event_kind;

typedef struct pd_vt_event {
    pd_vt_event_kind kind;
    const uint8_t *bytes;
    size_t len;
    uint32_t index;          /* COLOR_REQUEST */
    const char *prefix;      /* COLOR_REQUEST: "4;1", "10", … */
    const char *terminator;  /* COLOR_REQUEST: "\x07" or "\x1b\\" */
    uint8_t clipboard;       /* CLIPBOARD_STORE: 'c' or 's' */
} pd_vt_event;

typedef void (*pd_vt_listener)(void *context, const pd_vt_event *event);

/* The answer to a COLOR_REQUEST for `rgb` (vte's `dynamic_color_sequence`
 * formatter). Writes at most `capacity` bytes, returns the length. */
size_t pd_vt_color_reply(const pd_vt_event *event, uint8_t r, uint8_t g, uint8_t b, char *out, size_t capacity);
/* The answer to a TEXT_AREA_SIZE_REQUEST (u16 arithmetic, as Rust in
 * release builds). */
size_t pd_vt_text_area_reply(uint16_t lines, uint16_t cols, uint16_t cell_width, uint16_t cell_height,
                             char *out, size_t capacity);

/* ---- the terminal --------------------------------------------------------------------- */

typedef struct pd_vt pd_vt;

/* Term::new(Config { scrolling_history, ..Default }, (cols, lines)). cols and
 * lines are at least 1. NULL when out of memory. */
pd_vt *pd_vt_new(size_t columns, size_t lines, size_t scrolling_history, pd_vt_listener listener,
                 void *context);
void pd_vt_free(pd_vt *term);

/* Processor::advance: parses `bytes` (any split) and applies them. */
void pd_vt_advance(pd_vt *term, const uint8_t *bytes, size_t len);

/* Term::resize; nothing when the size is unchanged. */
void pd_vt_resize(pd_vt *term, size_t columns, size_t lines);
/* Term::set_options with a new scrolling history (sends the title event,
 * as Rust does). */
void pd_vt_set_scrolling_history(pd_vt *term, size_t scrolling_history);

typedef enum pd_vt_scroll_kind {
    PD_VT_SCROLL_DELTA = 0,
    PD_VT_SCROLL_PAGE_UP,
    PD_VT_SCROLL_PAGE_DOWN,
    PD_VT_SCROLL_TOP,
    PD_VT_SCROLL_BOTTOM
} pd_vt_scroll_kind;
/* Term::scroll_display. */
void pd_vt_scroll_display(pd_vt *term, pd_vt_scroll_kind kind, int32_t delta);

void pd_vt_set_focused(pd_vt *term, bool focused); /* Term::is_focused */

size_t pd_vt_columns(const pd_vt *term);
size_t pd_vt_screen_lines(const pd_vt *term);
size_t pd_vt_history_size(const pd_vt *term);
size_t pd_vt_display_offset(const pd_vt *term);
uint32_t pd_vt_mode(const pd_vt *term);
pd_vt_point pd_vt_cursor_point(const pd_vt *term);
bool pd_vt_cursor_needs_wrap(const pd_vt *term);
pd_vt_cursor_style pd_vt_get_cursor_style(const pd_vt *term);
/* Colours set by the remote end (OSC 4, 10, 11, 12): false when unset. */
bool pd_vt_remote_color(const pd_vt *term, size_t index, uint8_t rgb[3]);
/* The cell at (line, column) of the active grid; line in
 * -history_size..screen_lines, column < columns. */
const pd_vt_cell *pd_vt_cell_at(const pd_vt *term, int32_t line, size_t column);

/* Selection (Term::selection). */
const pd_vt_selection *pd_vt_get_selection(const pd_vt *term);
void pd_vt_set_selection(pd_vt *term, const pd_vt_selection *selection); /* NULL clears */
/* Selection::new / Selection::update */
pd_vt_selection pd_vt_selection_new(pd_vt_selection_type ty, pd_vt_point point, pd_vt_side side);
void pd_vt_selection_update(pd_vt_selection *selection, pd_vt_point point, pd_vt_side side);
/* Selection::to_range of the current selection. */
bool pd_vt_selection_range(const pd_vt *term, pd_vt_range *out);
/* SelectionRange::contains */
bool pd_vt_range_contains(const pd_vt_range *range, pd_vt_point point);
/* Term::selection_to_string: malloc'd UTF-8 (NUL-terminated), NULL when
 * there is no selection range. */
char *pd_vt_selection_to_string(const pd_vt *term, size_t *len);

/* unicode-width 0.2 `char::width`: -1 for None. */
int pd_vt_char_width(uint32_t c);

/* ---- painting and keys (crates/pam-desktop-ui/src/terminal.rs) --------------------------- */

/* The `DrawCommand`s the core paints with (backend.rs; a Rect or a Text).
 * Defined by the backend ABI (pam_desktop_backend.h); the terminal keeps
 * its own copy so the emulator builds without it. */
typedef struct pd_vt_rgba {
    uint8_t r, g, b, a;
} pd_vt_rgba;

typedef struct pd_vt_theme {
    pd_vt_rgba background, foreground, cursor, selection;
    pd_vt_rgba palette[16];
} pd_vt_theme;

#define PD_VT_DEFAULT_BACKGROUND 0xFF1B1D23u
#define PD_VT_DEFAULT_FOREGROUND 0xFFD0D4DCu
#define PD_VT_DEFAULT_CURSOR 0xFFE8E8E8u
#define PD_VT_DEFAULT_SELECTION 0xFF3E4A5Eu
#define PD_VT_DEFAULT_FONT_FAMILY \
    "'JetBrains Mono', 'DejaVu Sans Mono', 'Cascadia Mono', Menlo, Consolas, monospace"
#define PD_VT_DEFAULT_FONT_SIZE 13.0f
#define PD_VT_DEFAULT_SCROLLBACK 5000u
#define PD_VT_MAX_SCROLLBACK 100000u
#define PD_VT_MAX_COLS 1000u
#define PD_VT_MAX_ROWS 1000u
#define PD_VT_MAX_PASTE (1024u * 1024u)
#define PD_VT_CAPTURED_KEYS                                                                       \
    "Tab,Escape,Enter,Backspace,Delete,Insert,ArrowUp,ArrowDown,ArrowLeft,ArrowRight,Home,End," \
    "PageUp,PageDown,F1,F2,F3,F4,F5,F6,F7,F8,F9,F10,F11,F12"

pd_vt_rgba pd_vt_rgba_from_argb(uint32_t argb);
uint32_t pd_vt_rgba_to_argb(pd_vt_rgba color);
void pd_vt_theme_default(pd_vt_theme *theme);
/* parse_palette: `#rrggbb`/`#rgb`/`#aarrggbb` entries separated by commas;
 * entries that do not parse keep the default. */
void pd_vt_parse_palette(const char *text, size_t len, pd_vt_rgba palette[16]);

typedef struct pd_vt_font {
    const char *family; /* borrowed */
    float size;
    uint16_t weight;
    bool italic;
    const char *features; /* borrowed */
} pd_vt_font;

typedef enum pd_vt_draw_kind { PD_VT_DRAW_RECT = 0, PD_VT_DRAW_TEXT } pd_vt_draw_kind;

typedef struct pd_vt_draw {
    pd_vt_draw_kind kind;
    float x, y, width, height, radius; /* RECT */
    char *text;                        /* TEXT: owned UTF-8 */
    size_t text_len;
    float baseline_x, baseline_y; /* TEXT */
    uint16_t weight;              /* TEXT: the font is the look's, with this weight… */
    bool italic;                  /* … and this style */
    pd_vt_rgba color;
} pd_vt_draw;

typedef struct pd_vt_draws {
    pd_vt_draw *items;
    size_t len, cap;
} pd_vt_draws;

void pd_vt_draws_clear(pd_vt_draws *draws);
void pd_vt_draws_free(pd_vt_draws *draws);
/* Appends a rectangle (the element's background). */
bool pd_vt_draws_rect(pd_vt_draws *draws, float x, float y, float width, float height, pd_vt_rgba color);

/* How a grid is painted (terminal.rs `Look`). */
typedef struct pd_vt_look {
    float origin_x, origin_y; /* the padding */
    const pd_vt_theme *theme;
    pd_vt_font font;
    float cell_width, cell_height;
    float baseline;
    bool focused;
} pd_vt_look;

/* paint_grid: appends the visible grid's commands. False when out of
 * memory (the list then holds what fitted). */
bool pd_vt_paint_grid(const pd_vt *term, const pd_vt_look *look, pd_vt_draws *draws);

typedef struct pd_vt_modifiers {
    bool shift, control, alt, meta;
} pd_vt_modifiers;

/* encode_key: false when the key sends nothing. `out` holds at least 16
 * bytes. */
bool pd_vt_encode_key(const char *key, size_t key_len, pd_vt_modifiers modifiers, bool application_cursor,
                      uint8_t *out, size_t *out_len);
/* paste_bytes: malloc'd bytes. */
uint8_t *pd_vt_paste_bytes(const char *text, size_t len, bool bracketed, size_t *out_len);
/* grid_size: the columns and rows that fit. */
void pd_vt_grid_size(float width, float height, float cell_width, float cell_height, size_t *cols,
                     size_t *rows);

#ifdef __cplusplus
}
#endif

#endif

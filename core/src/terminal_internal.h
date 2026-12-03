/* Internals of the terminal emulator (pd_terminal.h): the grid storage and
 * the term state, ports of alacritty_terminal 0.26 (grid/row.rs,
 * grid/storage.rs, grid/mod.rs, grid/resize.rs, term/mod.rs) and of the vte
 * 0.15 Processor state. */
#ifndef PD_TERMINAL_INTERNAL_H
#define PD_TERMINAL_INTERNAL_H

#include "pd_terminal.h"

#include <stdlib.h>
#include <string.h>

struct VTerm;

/* ---- cells -------------------------------------------------------------------------- */

static inline pd_vt_cell pd_vt_cell_default(void) {
    pd_vt_cell cell = {' ', PD_VT_NAMED(PD_VT_FOREGROUND), PD_VT_NAMED(PD_VT_BACKGROUND), 0, NULL};
    return cell;
}

void pd_vt_extra_release(pd_vt_extra *extra);
static inline pd_vt_extra *pd_vt_extra_retain(pd_vt_extra *extra) {
    if (extra)
        extra->refs++;
    return extra;
}
void pd_vt_link_release(pd_vt_link *link);

/* `*dst = src.clone()` */
static inline void pd_vt_cell_assign(pd_vt_cell *dst, const pd_vt_cell *src) {
    pd_vt_extra *old = dst->extra;
    *dst = *src;
    pd_vt_extra_retain(dst->extra);
    pd_vt_extra_release(old);
}
/* `*cell = Cell { bg, ..Default }` (GridCell::reset with a template). */
static inline void pd_vt_cell_reset(pd_vt_cell *cell, pd_vt_color bg) {
    pd_vt_extra_release(cell->extra);
    *cell = pd_vt_cell_default();
    cell->bg = bg;
}
static inline void pd_vt_cell_drop(pd_vt_cell *cell) {
    pd_vt_extra_release(cell->extra);
    cell->extra = NULL;
}
/* GridCell::is_empty */
bool pd_vt_cell_is_empty(const pd_vt_cell *cell);
/* Cell::push_zerowidth (copy on write; bounded by PD_VT_MAX_ZEROWIDTH). */
void pd_vt_cell_push_zerowidth(pd_vt_cell *cell, uint32_t c);
/* Cell::clear_wide */
void pd_vt_cell_clear_wide(pd_vt_cell *cell);
void pd_vt_cell_set_underline_color(pd_vt_cell *cell, bool has, pd_vt_color color);
void pd_vt_cell_set_hyperlink(pd_vt_cell *cell, pd_vt_link *link);
static inline uint32_t pd_vt_cell_zerowidth_len(const pd_vt_cell *cell) {
    return cell->extra ? cell->extra->zerowidth_len : 0;
}

/* ---- rows (grid/row.rs) ------------------------------------------------------------- */

typedef struct pd_vt_row {
    pd_vt_cell *inner;
    size_t len, cap;
    size_t occ;
} pd_vt_row;

bool pd_vt_row_init(pd_vt_row *row, size_t columns);
void pd_vt_row_free(pd_vt_row *row);
/* Row::reset */
void pd_vt_row_reset(pd_vt_row *row, const pd_vt_cell *template_cell);
/* IndexMut: marks the cell occupied. */
static inline pd_vt_cell *pd_vt_row_mut(pd_vt_row *row, size_t column) {
    if (row->occ < column + 1)
        row->occ = column + 1;
    return &row->inner[column];
}
/* IndexMut<RangeFull> / RangeFrom: occupies the whole row. */
static inline pd_vt_cell *pd_vt_row_all_mut(pd_vt_row *row) {
    row->occ = row->len;
    return row->inner;
}
/* IndexMut<Range<Column>> up to `end` (exclusive). */
static inline pd_vt_cell *pd_vt_row_to_mut(pd_vt_row *row, size_t end) {
    if (row->occ < end)
        row->occ = end;
    return row->inner;
}
bool pd_vt_row_is_clear(const pd_vt_row *row);

/* ---- storage (grid/storage.rs) ------------------------------------------------------- */

typedef struct pd_vt_storage {
    pd_vt_row *inner;
    size_t inner_len, inner_cap;
    size_t zero;
    size_t visible_lines;
    size_t len;
} pd_vt_storage;

pd_vt_row *pd_vt_storage_row(pd_vt_storage *storage, int32_t line);
const pd_vt_row *pd_vt_storage_row_const(const pd_vt_storage *storage, int32_t line);
void pd_vt_storage_swap(pd_vt_storage *storage, int32_t a, int32_t b);

/* ---- grid (grid/mod.rs) ---------------------------------------------------------------- */

typedef struct pd_vt_cursor {
    pd_vt_point point;
    pd_vt_cell template_cell;
    uint8_t charsets[4]; /* 0 Ascii, 1 SpecialCharacterAndLineDrawing */
    bool input_needs_wrap;
} pd_vt_cursor;

typedef struct pd_vt_grid {
    pd_vt_cursor cursor;
    pd_vt_cursor saved_cursor;
    pd_vt_storage raw;
    size_t columns;
    size_t lines;
    size_t display_offset;
    size_t max_scroll_limit;
} pd_vt_grid;

bool pd_vt_grid_init(pd_vt_grid *grid, size_t lines, size_t columns, size_t max_scroll_limit);
void pd_vt_grid_free(pd_vt_grid *grid);
void pd_vt_cursor_assign(pd_vt_cursor *dst, const pd_vt_cursor *src);
void pd_vt_cursor_reset(pd_vt_cursor *cursor); /* Cursor::default() */

static inline size_t pd_vt_grid_total_lines(const pd_vt_grid *grid) { return grid->raw.len; }
static inline size_t pd_vt_grid_history_size(const pd_vt_grid *grid) {
    return grid->raw.len > grid->lines ? grid->raw.len - grid->lines : 0;
}
static inline int32_t pd_vt_grid_topmost_line(const pd_vt_grid *grid) {
    return -(int32_t)pd_vt_grid_history_size(grid);
}
static inline int32_t pd_vt_grid_bottommost_line(const pd_vt_grid *grid) { return (int32_t)grid->lines - 1; }
static inline size_t pd_vt_grid_last_column(const pd_vt_grid *grid) { return grid->columns - 1; }

static inline pd_vt_row *pd_vt_grid_row(pd_vt_grid *grid, int32_t line) {
    return pd_vt_storage_row(&grid->raw, line);
}
static inline const pd_vt_row *pd_vt_grid_row_const(const pd_vt_grid *grid, int32_t line) {
    return pd_vt_storage_row_const(&grid->raw, line);
}
static inline const pd_vt_cell *pd_vt_grid_cell(const pd_vt_grid *grid, pd_vt_point point) {
    return &pd_vt_grid_row_const(grid, point.line)->inner[point.column];
}
static inline pd_vt_cell *pd_vt_grid_cell_mut(pd_vt_grid *grid, pd_vt_point point) {
    return pd_vt_row_mut(pd_vt_grid_row(grid, point.line), point.column);
}
static inline pd_vt_cell *pd_vt_grid_cursor_cell(pd_vt_grid *grid) {
    return pd_vt_grid_cell_mut(grid, grid->cursor.point);
}

void pd_vt_grid_update_history(pd_vt_grid *grid, size_t history_size);
void pd_vt_grid_scroll_display(pd_vt_grid *grid, pd_vt_scroll_kind kind, int32_t delta);
void pd_vt_grid_scroll_down(pd_vt_grid *grid, int32_t start, int32_t end, size_t positions);
void pd_vt_grid_scroll_up(pd_vt_grid *grid, int32_t start, int32_t end, size_t positions);
void pd_vt_grid_clear_viewport(pd_vt_grid *grid);
void pd_vt_grid_reset(pd_vt_grid *grid);
void pd_vt_grid_reset_region(pd_vt_grid *grid, int32_t start, int32_t end);
void pd_vt_grid_clear_history(pd_vt_grid *grid);
/* grid/resize.rs */
void pd_vt_grid_resize(pd_vt_grid *grid, bool reflow, size_t lines, size_t columns);

/* Point::sub / add / grid_clamp, Line::grid_clamp (index.rs). The
 * dimensions are those of `grid`. */
typedef enum pd_vt_boundary { PD_VT_BOUNDARY_CURSOR = 0, PD_VT_BOUNDARY_GRID, PD_VT_BOUNDARY_NONE } pd_vt_boundary;
pd_vt_point pd_vt_point_sub(const pd_vt_grid *grid, pd_vt_point point, pd_vt_boundary boundary, size_t rhs);
pd_vt_point pd_vt_point_add(const pd_vt_grid *grid, pd_vt_point point, pd_vt_boundary boundary, size_t rhs);
pd_vt_point pd_vt_point_grid_clamp(const pd_vt_grid *grid, pd_vt_point point, pd_vt_boundary boundary);
static inline int pd_vt_point_cmp(pd_vt_point a, pd_vt_point b) {
    if (a.line != b.line)
        return a.line < b.line ? -1 : 1;
    if (a.column != b.column)
        return a.column < b.column ? -1 : 1;
    return 0;
}

/* GridIterator */
typedef struct pd_vt_iter {
    const pd_vt_grid *grid;
    pd_vt_point point, end;
} pd_vt_iter;
pd_vt_iter pd_vt_grid_iter_from(const pd_vt_grid *grid, pd_vt_point point);
bool pd_vt_iter_next(pd_vt_iter *iter);
bool pd_vt_iter_prev(pd_vt_iter *iter);

/* ---- the term -------------------------------------------------------------------------- */

#define PD_VT_TITLE_STACK_MAX_DEPTH 4096
#define PD_VT_SYNC_BUFFER_SIZE 0x200000u
#define PD_VT_OSC_MAX (64u * 1024u)

struct pd_vt {
    pd_vt_grid grid;          /* active */
    pd_vt_grid inactive_grid; /* the other screen */
    size_t active_charset;
    bool *tabs;
    size_t tabs_len;
    uint32_t mode;
    int32_t scroll_start, scroll_end; /* scroll_region */
    bool color_set[PD_VT_COLOR_COUNT];
    uint8_t colors[PD_VT_COLOR_COUNT][3];
    bool has_cursor_style;
    pd_vt_cursor_style cursor_style;
    bool has_title;
    char *title;
    size_t title_len;
    struct pd_vt_title {
        bool has;
        char *text;
        size_t len;
    } *title_stack;
    size_t title_stack_len, title_stack_cap;
    bool has_selection;
    pd_vt_selection selection;
    bool is_focused;
    size_t scrolling_history; /* config */

    pd_vt_listener listener;
    void *listener_context;

    /* vte Processor / Performer state */
    struct VTerm *vterm;
    uint8_t partial_utf8[4];
    size_t partial_utf8_len;
    bool has_preceding_char;
    uint32_t preceding_char;
    bool sync_pending; /* the sync timeout is armed */
    uint8_t *sync_buffer;
    size_t sync_len, sync_cap;
    bool terminated; /* Performer::terminated */
    uint8_t *osc;    /* the OSC string being collected */
    size_t osc_len, osc_cap;
    bool osc_overflow;
};

void pd_vt_emit(pd_vt *term, pd_vt_event_kind kind, const void *bytes, size_t len);

/* Handler methods (term/mod.rs `impl Handler for Term`). */
void pd_vt_input(pd_vt *term, uint32_t c);
void pd_vt_decaln(pd_vt *term);
void pd_vt_goto(pd_vt *term, int32_t line, size_t col);
void pd_vt_goto_line(pd_vt *term, int32_t line);
void pd_vt_goto_col(pd_vt *term, size_t col);
void pd_vt_insert_blank(pd_vt *term, size_t count);
void pd_vt_move_up(pd_vt *term, size_t lines);
void pd_vt_move_down(pd_vt *term, size_t lines);
void pd_vt_identify_terminal(pd_vt *term, char intermediate);
void pd_vt_device_status(pd_vt *term, size_t arg);
void pd_vt_move_forward(pd_vt *term, size_t cols);
void pd_vt_move_backward(pd_vt *term, size_t cols);
void pd_vt_move_down_and_cr(pd_vt *term, size_t lines);
void pd_vt_move_up_and_cr(pd_vt *term, size_t lines);
void pd_vt_put_tab(pd_vt *term, uint16_t count);
void pd_vt_backspace(pd_vt *term);
void pd_vt_carriage_return(pd_vt *term);
void pd_vt_linefeed(pd_vt *term);
void pd_vt_bell(pd_vt *term);
void pd_vt_newline(pd_vt *term);
void pd_vt_set_horizontal_tabstop(pd_vt *term);
void pd_vt_scroll_up(pd_vt *term, size_t lines);
void pd_vt_scroll_down(pd_vt *term, size_t lines);
void pd_vt_insert_blank_lines(pd_vt *term, size_t lines);
void pd_vt_delete_lines(pd_vt *term, size_t lines);
void pd_vt_erase_chars(pd_vt *term, size_t count);
void pd_vt_delete_chars(pd_vt *term, size_t count);
void pd_vt_move_backward_tabs(pd_vt *term, uint16_t count);
void pd_vt_move_forward_tabs(pd_vt *term, uint16_t count);
void pd_vt_save_cursor_position(pd_vt *term);
void pd_vt_restore_cursor_position(pd_vt *term);
void pd_vt_clear_line(pd_vt *term, int mode);   /* 0 right, 1 left, 2 all */
void pd_vt_clear_screen(pd_vt *term, int mode); /* 0 below, 1 above, 2 all, 3 saved */
void pd_vt_clear_tabs(pd_vt *term, int mode);   /* 0 current, 1 all */
void pd_vt_reset_state(pd_vt *term);
void pd_vt_reverse_index(pd_vt *term);
void pd_vt_set_hyperlink(pd_vt *term, const char *id, size_t id_len, bool has_id, const char *uri, size_t uri_len,
                         bool has);
void pd_vt_set_color(pd_vt *term, size_t index, uint8_t r, uint8_t g, uint8_t b);
void pd_vt_dynamic_color_sequence(pd_vt *term, const char *prefix, size_t index, const char *terminator);
void pd_vt_reset_color(pd_vt *term, size_t index);
void pd_vt_clipboard_store(pd_vt *term, uint8_t clipboard, const uint8_t *base64, size_t len);
void pd_vt_set_private_mode(pd_vt *term, uint16_t mode);
void pd_vt_unset_private_mode(pd_vt *term, uint16_t mode);
void pd_vt_report_private_mode(pd_vt *term, uint16_t mode);
void pd_vt_set_mode(pd_vt *term, uint16_t mode);
void pd_vt_unset_mode(pd_vt *term, uint16_t mode);
void pd_vt_report_mode(pd_vt *term, uint16_t mode);
void pd_vt_set_scrolling_region(pd_vt *term, size_t top, bool has_bottom, size_t bottom);
void pd_vt_set_keypad_application_mode(pd_vt *term, bool on);
void pd_vt_configure_charset(pd_vt *term, size_t index, uint8_t charset);
void pd_vt_set_active_charset(pd_vt *term, size_t index);
void pd_vt_set_cursor_style(pd_vt *term, bool has, pd_vt_cursor_style style);
void pd_vt_set_cursor_shape(pd_vt *term, pd_vt_cursor_shape shape);
void pd_vt_set_title(pd_vt *term, bool has, const char *title, size_t len);
void pd_vt_push_title(pd_vt *term);
void pd_vt_pop_title(pd_vt *term);
void pd_vt_text_area_size_pixels(pd_vt *term);
void pd_vt_text_area_size_chars(pd_vt *term);
/* terminal_attribute: the SGR attribute codes of vte's `Attr`. */
enum pd_vt_attr {
    PD_VT_ATTR_RESET = 0,
    PD_VT_ATTR_BOLD,
    PD_VT_ATTR_DIM,
    PD_VT_ATTR_ITALIC,
    PD_VT_ATTR_UNDERLINE,
    PD_VT_ATTR_DOUBLE_UNDERLINE,
    PD_VT_ATTR_UNDERCURL,
    PD_VT_ATTR_DOTTED_UNDERLINE,
    PD_VT_ATTR_DASHED_UNDERLINE,
    PD_VT_ATTR_BLINK_SLOW,
    PD_VT_ATTR_BLINK_FAST,
    PD_VT_ATTR_REVERSE,
    PD_VT_ATTR_HIDDEN,
    PD_VT_ATTR_STRIKE,
    PD_VT_ATTR_CANCEL_BOLD,
    PD_VT_ATTR_CANCEL_BOLD_DIM,
    PD_VT_ATTR_CANCEL_ITALIC,
    PD_VT_ATTR_CANCEL_UNDERLINE,
    PD_VT_ATTR_CANCEL_BLINK,
    PD_VT_ATTR_CANCEL_REVERSE,
    PD_VT_ATTR_CANCEL_HIDDEN,
    PD_VT_ATTR_CANCEL_STRIKE,
    PD_VT_ATTR_FOREGROUND,
    PD_VT_ATTR_BACKGROUND,
    PD_VT_ATTR_UNDERLINE_COLOR /* has + color */
};
void pd_vt_terminal_attribute(pd_vt *term, int attr, bool has_color, pd_vt_color color);

/* terminal_input.c */
bool pd_vt_parser_init(pd_vt *term);
void pd_vt_parser_free(pd_vt *term);

#endif

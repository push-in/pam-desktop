/* The terminal state machine: a port of alacritty_terminal 0.26 term/mod.rs
 * (`Term` and its `Handler` implementation), selection.rs and the parts of
 * term/search.rs the selection uses. Damage tracking and vi mode are left
 * out: the element repaints the whole grid and never enters vi mode. */
#include "terminal_internal.h"

#include <stdio.h>

#define INITIAL_TABSTOPS 8
#define ALACRITTY_VERSION 2600 /* version_number("0.26.0") */

/* SEMANTIC_ESCAPE_CHARS ",│`|:\"' ()[]{}<>\t": is_escape_char below. */

static void *xrealloc(void *ptr, size_t size) {
    void *out = realloc(ptr, size ? size : 1);
    if (!out) {
        fputs("pam-desktop: terminal out of memory\n", stderr);
        abort();
    }
    return out;
}

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
static int32_t min_i32(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t max_i32(int32_t a, int32_t b) { return a > b ? a : b; }

void pd_vt_emit(pd_vt *term, pd_vt_event_kind kind, const void *bytes, size_t len) {
    if (!term->listener)
        return;
    pd_vt_event event;
    memset(&event, 0, sizeof event);
    event.kind = kind;
    event.bytes = bytes;
    event.len = len;
    term->listener(term->listener_context, &event);
}

static void emit_text(pd_vt *term, const char *text) {
    pd_vt_emit(term, PD_VT_EVENT_PTY_WRITE, text, strlen(text));
}

/* ---- tabs ------------------------------------------------------------------------------ */

static void tabs_resize(pd_vt *term, size_t columns) {
    term->tabs = xrealloc(term->tabs, columns * sizeof(bool));
    for (size_t index = term->tabs_len; index < columns; index++)
        term->tabs[index] = index % INITIAL_TABSTOPS == 0;
    term->tabs_len = columns;
}

static void tabs_new(pd_vt *term, size_t columns) {
    term->tabs_len = 0;
    tabs_resize(term, columns);
}

/* ---- selection (selection.rs) ------------------------------------------------------------ */

static int anchor_cmp(pd_vt_anchor a, pd_vt_anchor b) { return pd_vt_point_cmp(a.point, b.point); }
static bool anchor_eq(pd_vt_anchor a, pd_vt_anchor b) {
    return pd_vt_point_cmp(a.point, b.point) == 0 && a.side == b.side;
}

pd_vt_selection pd_vt_selection_new(pd_vt_selection_type ty, pd_vt_point point, pd_vt_side side) {
    pd_vt_selection selection = {ty, {point, side}, {point, side}};
    return selection;
}

void pd_vt_selection_update(pd_vt_selection *selection, pd_vt_point point, pd_vt_side side) {
    selection->end.point = point;
    selection->end.side = side;
}

/* Selection::rotate: false when the selection is gone. */
static bool selection_rotate(const pd_vt *term, pd_vt_selection *selection, int32_t range_top,
                             int32_t range_bottom, int32_t delta) {
    const pd_vt_grid *grid = &term->grid;
    int32_t bottommost = pd_vt_grid_bottommost_line(grid);
    pd_vt_anchor *start = &selection->start, *end = &selection->end;
    if (pd_vt_point_cmp(start->point, end->point) > 0) {
        pd_vt_anchor *tmp = start;
        start = end;
        end = tmp;
    }

    if ((start->point.line >= range_top || range_top == 0) && start->point.line < range_bottom) {
        start->point.line = min_i32(start->point.line - delta, bottommost);
        if (start->point.line >= range_bottom && end->point.line < range_bottom)
            return false;
        if (start->point.line < range_top && range_top != 0) {
            if (selection->ty != PD_VT_SELECTION_BLOCK) {
                start->point.column = 0;
                start->side = PD_VT_LEFT;
            }
            start->point.line = range_top;
        }
    }

    if ((end->point.line >= range_top || range_top == 0) && end->point.line < range_bottom) {
        end->point.line = min_i32(end->point.line - delta, bottommost);
        if (end->point.line < start->point.line)
            return false;
        if (end->point.line >= range_bottom) {
            if (selection->ty != PD_VT_SELECTION_BLOCK) {
                end->point.column = (uint32_t)pd_vt_grid_last_column(grid);
                end->side = PD_VT_RIGHT;
            }
            end->point.line = range_bottom - 1;
        }
    }
    return true;
}

static void rotate_selection(pd_vt *term, int32_t top, int32_t bottom, int32_t delta) {
    if (term->has_selection && !selection_rotate(term, &term->selection, top, bottom, delta))
        term->has_selection = false;
}

static bool selection_is_empty(const pd_vt_selection *selection) {
    switch (selection->ty) {
    case PD_VT_SELECTION_SIMPLE: {
        pd_vt_anchor start = selection->start, end = selection->end;
        if (anchor_cmp(start, end) > 0) {
            pd_vt_anchor tmp = start;
            start = end;
            end = tmp;
        }
        return anchor_eq(start, end) ||
               (start.side == PD_VT_RIGHT && end.side == PD_VT_LEFT && start.point.line == end.point.line &&
                start.point.column + 1 == end.point.column);
    }
    case PD_VT_SELECTION_BLOCK: {
        pd_vt_anchor start = selection->start, end = selection->end;
        return (start.point.column == end.point.column && start.side == end.side) ||
               (start.point.column + 1 == end.point.column && start.side == PD_VT_RIGHT &&
                end.side == PD_VT_LEFT) ||
               (end.point.column + 1 == start.point.column && start.side == PD_VT_LEFT &&
                end.side == PD_VT_RIGHT);
    }
    default:
        return false;
    }
}

/* Selection::intersects_range over lines top..=bottom. */
static bool selection_intersects(const pd_vt_selection *selection, int32_t top, int32_t bottom) {
    int32_t start = selection->start.point.line, end = selection->end.point.line;
    if (start > end) {
        int32_t tmp = start;
        start = end;
        end = tmp;
    }
    return bottom >= start && top <= end;
}

static void filter_selection(pd_vt *term, int32_t top, int32_t bottom) {
    if (term->has_selection && selection_intersects(&term->selection, top, bottom))
        term->has_selection = false;
}

/* ---- searches (term/search.rs) ------------------------------------------------------------- */

static bool is_escape_char(uint32_t c) {
    switch (c) {
    case ',':
    case 0x2502:
    case '`':
    case '|':
    case ':':
    case '"':
    case '\'':
    case ' ':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '<':
    case '>':
    case '\t':
        return true;
    default:
        return false;
    }
}

static bool bracket_search(const pd_vt *term, pd_vt_point point, pd_vt_point *out) {
    static const uint32_t pairs[4][2] = {{'(', ')'}, {'[', ']'}, {'{', '}'}, {'<', '>'}};
    const pd_vt_grid *grid = &term->grid;
    uint32_t start_char = pd_vt_grid_cell(grid, point)->c;
    bool forward = false, found = false;
    uint32_t end_char = 0;
    for (size_t index = 0; index < 4 && !found; index++) {
        if (pairs[index][0] == start_char) {
            forward = true;
            end_char = pairs[index][1];
            found = true;
        } else if (pairs[index][1] == start_char) {
            forward = false;
            end_char = pairs[index][0];
            found = true;
        }
    }
    if (!found)
        return false;
    pd_vt_iter iter = pd_vt_grid_iter_from(grid, point);
    int64_t skip_pairs = 0;
    for (;;) {
        bool more = forward ? pd_vt_iter_next(&iter) : pd_vt_iter_prev(&iter);
        if (!more)
            break;
        uint32_t c = pd_vt_grid_cell(grid, iter.point)->c;
        if (c == end_char && skip_pairs == 0) {
            *out = iter.point;
            return true;
        } else if (c == start_char) {
            skip_pairs++;
        } else if (c == end_char) {
            skip_pairs--;
        }
    }
    return false;
}

#define WIDE_SPACERS (PD_VT_WIDE_CHAR_SPACER | PD_VT_LEADING_WIDE_CHAR_SPACER)

static bool inline_search_left(const pd_vt *term, pd_vt_point *point) {
    const pd_vt_grid *grid = &term->grid;
    point->line = max_i32(point->line, pd_vt_grid_topmost_line(grid));
    pd_vt_iter iter = pd_vt_grid_iter_from(grid, *point);
    size_t last_column = grid->columns - 1;
    while (pd_vt_iter_prev(&iter)) {
        const pd_vt_cell *cell = pd_vt_grid_cell(grid, iter.point);
        if (iter.point.column == last_column && !(cell->flags & PD_VT_WRAPLINE))
            break;
        *point = iter.point;
        if (!(cell->flags & WIDE_SPACERS) && is_escape_char(cell->c))
            return true;
    }
    return false;
}

static bool inline_search_right(const pd_vt *term, pd_vt_point *point) {
    const pd_vt_grid *grid = &term->grid;
    point->line = max_i32(point->line, pd_vt_grid_topmost_line(grid));
    size_t last_column = grid->columns - 1;
    if (point->column == last_column && !(pd_vt_grid_cell(grid, *point)->flags & PD_VT_WRAPLINE))
        return false;
    pd_vt_iter iter = pd_vt_grid_iter_from(grid, *point);
    while (pd_vt_iter_next(&iter)) {
        const pd_vt_cell *cell = pd_vt_grid_cell(grid, iter.point);
        *point = iter.point;
        if (!(cell->flags & WIDE_SPACERS) && is_escape_char(cell->c))
            return true;
        if (iter.point.column == last_column && !(cell->flags & PD_VT_WRAPLINE))
            break;
    }
    return false;
}

static pd_vt_point semantic_search_left(const pd_vt *term, pd_vt_point point) {
    if (!inline_search_left(term, &point))
        return point;
    pd_vt_iter iter = pd_vt_grid_iter_from(&term->grid, point);
    while (pd_vt_iter_next(&iter)) {
        if (!(pd_vt_grid_cell(&term->grid, iter.point)->flags & WIDE_SPACERS))
            return iter.point;
    }
    return point;
}

static pd_vt_point semantic_search_right(const pd_vt *term, pd_vt_point point) {
    if (!inline_search_right(term, &point))
        return point;
    pd_vt_iter iter = pd_vt_grid_iter_from(&term->grid, point);
    return pd_vt_iter_prev(&iter) ? iter.point : point;
}

static pd_vt_point line_search_left(const pd_vt *term, pd_vt_point point) {
    const pd_vt_grid *grid = &term->grid;
    size_t last = pd_vt_grid_last_column(grid);
    while (point.line > pd_vt_grid_topmost_line(grid) &&
           (pd_vt_grid_row_const(grid, point.line - 1)->inner[last].flags & PD_VT_WRAPLINE))
        point.line--;
    point.column = 0;
    return point;
}

static pd_vt_point line_search_right(const pd_vt *term, pd_vt_point point) {
    const pd_vt_grid *grid = &term->grid;
    size_t last = pd_vt_grid_last_column(grid);
    while ((int64_t)point.line + 1 < (int64_t)grid->lines &&
           (pd_vt_grid_row_const(grid, point.line)->inner[last].flags & PD_VT_WRAPLINE))
        point.line++;
    point.column = (uint32_t)last;
    return point;
}

/* Selection::to_range */
static bool selection_to_range(const pd_vt *term, const pd_vt_selection *selection, pd_vt_range *out) {
    const pd_vt_grid *grid = &term->grid;
    size_t columns = grid->columns;
    pd_vt_anchor start = selection->start, end = selection->end;
    if (pd_vt_point_cmp(start.point, end.point) > 0) {
        pd_vt_anchor tmp = start;
        start = end;
        end = tmp;
    }
    if (end.point.line < pd_vt_grid_topmost_line(grid))
        return false;
    start.point = pd_vt_point_grid_clamp(grid, start.point, PD_VT_BOUNDARY_GRID);
    end.point = pd_vt_point_grid_clamp(grid, end.point, PD_VT_BOUNDARY_GRID);

    switch (selection->ty) {
    case PD_VT_SELECTION_SIMPLE:
        if (selection_is_empty(selection))
            return false;
        if (end.side == PD_VT_LEFT && pd_vt_point_cmp(start.point, end.point) != 0) {
            if (end.point.column == 0) {
                end.point.column = (uint32_t)(columns - 1);
                end.point.line -= 1;
            } else {
                end.point.column -= 1;
            }
        }
        if (start.side == PD_VT_RIGHT && pd_vt_point_cmp(start.point, end.point) != 0) {
            start.point.column += 1;
            if (start.point.column == columns) {
                start.point.column = 0;
                start.point.line += 1;
            }
        }
        *out = (pd_vt_range){start.point, end.point, false};
        return true;
    case PD_VT_SELECTION_BLOCK:
        if (selection_is_empty(selection))
            return false;
        if (start.point.column > end.point.column) {
            pd_vt_side side = start.side;
            start.side = end.side;
            end.side = side;
            uint32_t column = start.point.column;
            start.point.column = end.point.column;
            end.point.column = column;
        }
        if (end.side == PD_VT_LEFT && pd_vt_point_cmp(start.point, end.point) != 0 && end.point.column > 0)
            end.point.column -= 1;
        if (start.side == PD_VT_RIGHT && pd_vt_point_cmp(start.point, end.point) != 0)
            start.point.column += 1;
        /* Deviation: a block starting on the right half of the last column
         * starts past the grid and alacritty's selection_to_string panics
         * (term/mod.rs:584). The Rust element never makes block selections;
         * here it selects nothing. */
        if (start.point.column >= columns)
            return false;
        *out = (pd_vt_range){start.point, end.point, true};
        return true;
    case PD_VT_SELECTION_SEMANTIC: {
        pd_vt_point s = start.point, e = end.point, matching;
        if (pd_vt_point_cmp(s, e) == 0 && bracket_search(term, s, &matching)) {
            if ((matching.line == s.line && matching.column < s.column) || matching.line < s.line)
                s = matching;
            else
                e = matching;
            *out = (pd_vt_range){s, e, false};
            return true;
        }
        *out = (pd_vt_range){semantic_search_left(term, s), semantic_search_right(term, e), false};
        return true;
    }
    case PD_VT_SELECTION_LINES:
        *out = (pd_vt_range){line_search_left(term, start.point), line_search_right(term, end.point), false};
        return true;
    }
    return false;
}

bool pd_vt_range_contains(const pd_vt_range *range, pd_vt_point point) {
    return range->start.line <= point.line && range->end.line >= point.line &&
           (range->start.column <= point.column || (range->start.line != point.line && !range->is_block)) &&
           (range->end.column >= point.column || (range->end.line != point.line && !range->is_block));
}

const pd_vt_selection *pd_vt_get_selection(const pd_vt *term) {
    return term->has_selection ? &term->selection : NULL;
}

static void clamp_anchor(const pd_vt_grid *grid, pd_vt_anchor *anchor) {
    /* Lines above the history are fine: to_range clamps them later. */
    int32_t bottom = pd_vt_grid_bottommost_line(grid);
    if (anchor->point.line > bottom)
        anchor->point.line = bottom;
    if (anchor->point.column >= grid->columns)
        anchor->point.column = grid->columns ? grid->columns - 1 : 0;
}

void pd_vt_set_selection(pd_vt *term, const pd_vt_selection *selection) {
    term->has_selection = selection != NULL;
    if (selection) {
        /* Deviation: alacritty panics (index out of bounds) on points outside
         * the grid; the Rust element never makes them (grid_point clamps).
         * Here they are clamped. */
        term->selection = *selection;
        clamp_anchor(&term->grid, &term->selection.start);
        clamp_anchor(&term->grid, &term->selection.end);
    }
}

bool pd_vt_selection_range(const pd_vt *term, pd_vt_range *out) {
    return term->has_selection && selection_to_range(term, &term->selection, out);
}

/* ---- text extraction ----------------------------------------------------------------------- */

typedef struct text_buf {
    char *data;
    size_t len, cap;
} text_buf;

static void buf_reserve(text_buf *buf, size_t more) {
    if (buf->len + more + 1 <= buf->cap)
        return;
    size_t cap = buf->cap ? buf->cap * 2 : 64;
    while (cap < buf->len + more + 1)
        cap *= 2;
    buf->data = xrealloc(buf->data, cap);
    buf->cap = cap;
}

static void buf_push_bytes(text_buf *buf, const char *bytes, size_t len) {
    buf_reserve(buf, len);
    memcpy(buf->data + buf->len, bytes, len);
    buf->len += len;
    buf->data[buf->len] = 0;
}

static size_t utf8_encode(uint32_t c, char out[4]) {
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

static void buf_push_char(text_buf *buf, uint32_t c) {
    char bytes[4];
    buf_push_bytes(buf, bytes, utf8_encode(c, bytes));
}

/* LineLength for Row<Cell> (term/cell.rs) */
static size_t line_length(const pd_vt_row *row) {
    if (row->inner[row->len - 1].flags & PD_VT_WRAPLINE)
        return row->len;
    for (size_t index = row->len; index-- > 0;) {
        if (row->inner[index].c != ' ' || pd_vt_cell_zerowidth_len(&row->inner[index]) != 0)
            return index + 1;
    }
    return 0;
}

static void line_to_string(const pd_vt *term, text_buf *text, int32_t line, size_t start, size_t end,
                           bool include_wrapped_wide) {
    const pd_vt_grid *grid = &term->grid;
    const pd_vt_row *row = pd_vt_grid_row_const(grid, line);
    size_t length = min_size(line_length(row), end + 1);

    if (row->inner[start].flags & PD_VT_WIDE_CHAR_SPACER)
        start -= 1;

    bool tab_mode = false;
    for (size_t column = start; column < length; column++) {
        const pd_vt_cell *cell = &row->inner[column];
        if (tab_mode) {
            if (term->tabs[column] || cell->c != ' ')
                tab_mode = false;
            else
                continue;
        }
        if (cell->c == '\t')
            tab_mode = true;
        if (!(cell->flags & WIDE_SPACERS)) {
            buf_push_char(text, cell->c);
            for (uint32_t index = 0; index < pd_vt_cell_zerowidth_len(cell); index++)
                buf_push_char(text, cell->extra->zerowidth[index]);
        }
    }

    if (end >= grid->columns - 1 && (length == 0 || !(row->inner[length - 1].flags & PD_VT_WRAPLINE)))
        buf_push_bytes(text, "\n", 1);

    if (length == grid->columns && length >= 2 &&
        (row->inner[length - 1].flags & PD_VT_LEADING_WIDE_CHAR_SPACER) && include_wrapped_wide)
        buf_push_char(text, pd_vt_grid_row_const(grid, line - 1)->inner[0].c);
}

static bool is_rust_whitespace(uint32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

/* The start of the last character before `end` in valid UTF-8. */
static size_t utf8_prev(const char *text, size_t end, uint32_t *c) {
    size_t start = end - 1;
    while (start > 0 && ((unsigned char)text[start] & 0xC0) == 0x80)
        start--;
    const unsigned char *s = (const unsigned char *)text + start;
    size_t len = end - start;
    if (len == 1)
        *c = s[0];
    else if (len == 2)
        *c = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
    else if (len == 3)
        *c = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    else
        *c = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) |
             (s[3] & 0x3F);
    return start;
}

/* str::trim_end, in place. */
static void trim_end(text_buf *buf, size_t from) {
    while (buf->len > from) {
        uint32_t c;
        size_t start = utf8_prev(buf->data, buf->len, &c);
        if (!is_rust_whitespace(c))
            break;
        buf->len = start;
    }
    if (buf->data)
        buf->data[buf->len] = 0;
}

static void bounds_to_string(const pd_vt *term, text_buf *res, pd_vt_point start, pd_vt_point end) {
    size_t from = res->len;
    for (int32_t line = start.line; line <= end.line; line++) {
        size_t start_col = line == start.line ? start.column : 0;
        size_t end_col = line == end.line ? end.column : pd_vt_grid_last_column(&term->grid);
        line_to_string(term, res, line, start_col, end_col, line == end.line);
    }
    if (res->len > from && res->data[res->len - 1] == '\n') {
        res->len--;
        res->data[res->len] = 0;
    }
}

char *pd_vt_selection_to_string(const pd_vt *term, size_t *len) {
    pd_vt_range range;
    if (!pd_vt_selection_range(term, &range))
        return NULL;
    text_buf res = {0};
    buf_reserve(&res, 0);
    res.data[0] = 0;
    if (term->selection.ty == PD_VT_SELECTION_BLOCK) {
        for (int32_t line = range.start.line; line < range.end.line; line++) {
            size_t from = res.len;
            line_to_string(term, &res, line, range.start.column, range.end.column, range.start.column != 0);
            trim_end(&res, from);
            buf_push_bytes(&res, "\n", 1);
        }
        size_t from = res.len;
        line_to_string(term, &res, range.end.line, range.start.column, range.end.column, true);
        trim_end(&res, from);
    } else if (term->selection.ty == PD_VT_SELECTION_LINES) {
        bounds_to_string(term, &res, range.start, range.end);
        buf_push_bytes(&res, "\n", 1);
    } else {
        bounds_to_string(term, &res, range.start, range.end);
    }
    if (len)
        *len = res.len;
    return res.data;
}

/* ---- the term --------------------------------------------------------------------------------- */

pd_vt *pd_vt_new(size_t columns, size_t lines, size_t scrolling_history, pd_vt_listener listener,
                 void *context) {
    if (columns == 0 || lines == 0)
        return NULL;
    pd_vt *term = calloc(1, sizeof *term);
    if (!term)
        return NULL;
    pd_vt_grid_init(&term->grid, lines, columns, scrolling_history);
    pd_vt_grid_init(&term->inactive_grid, lines, columns, 0);
    tabs_new(term, columns);
    term->scroll_start = 0;
    term->scroll_end = (int32_t)lines;
    term->mode = PD_VT_MODE_DEFAULT;
    term->scrolling_history = scrolling_history;
    term->listener = listener;
    term->listener_context = context;
    if (!pd_vt_parser_init(term)) {
        pd_vt_free(term);
        return NULL;
    }
    return term;
}

static void title_stack_clear(pd_vt *term) {
    for (size_t index = 0; index < term->title_stack_len; index++)
        free(term->title_stack[index].text);
    term->title_stack_len = 0;
}

void pd_vt_free(pd_vt *term) {
    if (!term)
        return;
    pd_vt_parser_free(term);
    pd_vt_grid_free(&term->grid);
    pd_vt_grid_free(&term->inactive_grid);
    free(term->tabs);
    free(term->title);
    title_stack_clear(term);
    free(term->title_stack);
    free(term);
}

size_t pd_vt_columns(const pd_vt *term) { return term->grid.columns; }
size_t pd_vt_screen_lines(const pd_vt *term) { return term->grid.lines; }
size_t pd_vt_history_size(const pd_vt *term) { return pd_vt_grid_history_size(&term->grid); }
size_t pd_vt_display_offset(const pd_vt *term) { return term->grid.display_offset; }
uint32_t pd_vt_mode(const pd_vt *term) { return term->mode; }
pd_vt_point pd_vt_cursor_point(const pd_vt *term) { return term->grid.cursor.point; }
bool pd_vt_cursor_needs_wrap(const pd_vt *term) { return term->grid.cursor.input_needs_wrap; }

pd_vt_cursor_style pd_vt_get_cursor_style(const pd_vt *term) {
    if (term->has_cursor_style)
        return term->cursor_style;
    pd_vt_cursor_style style = {PD_VT_CURSOR_BLOCK, false};
    return style;
}

bool pd_vt_remote_color(const pd_vt *term, size_t index, uint8_t rgb[3]) {
    if (index >= PD_VT_COLOR_COUNT || !term->color_set[index])
        return false;
    memcpy(rgb, term->colors[index], 3);
    return true;
}

const pd_vt_cell *pd_vt_cell_at(const pd_vt *term, int32_t line, size_t column) {
    return &pd_vt_grid_row_const(&term->grid, line)->inner[column];
}

void pd_vt_set_focused(pd_vt *term, bool focused) { term->is_focused = focused; }

void pd_vt_scroll_display(pd_vt *term, pd_vt_scroll_kind kind, int32_t delta) {
    pd_vt_grid_scroll_display(&term->grid, kind, delta);
    pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
}

void pd_vt_set_scrolling_history(pd_vt *term, size_t scrolling_history) {
    term->scrolling_history = scrolling_history;
    if (term->has_title)
        pd_vt_emit(term, PD_VT_EVENT_TITLE, term->title, term->title_len);
    else
        pd_vt_emit(term, PD_VT_EVENT_RESET_TITLE, NULL, 0);
    if (term->mode & PD_VT_MODE_ALT_SCREEN)
        pd_vt_grid_update_history(&term->inactive_grid, scrolling_history);
    else
        pd_vt_grid_update_history(&term->grid, scrolling_history);
}

void pd_vt_resize(pd_vt *term, size_t columns, size_t lines) {
    if (columns == 0)
        columns = 1;
    if (lines == 0)
        lines = 1;
    size_t old_cols = term->grid.columns, old_lines = term->grid.lines;
    if (old_cols == columns && old_lines == lines)
        return;

    size_t history_size = pd_vt_grid_history_size(&term->grid);
    int32_t delta = (int32_t)lines - (int32_t)old_lines;
    int32_t min_delta = min_i32(0, (int32_t)lines - term->grid.cursor.point.line - 1);
    delta = min_i32(max_i32(delta, min_delta), (int32_t)history_size);

    bool is_alt = (term->mode & PD_VT_MODE_ALT_SCREEN) != 0;
    pd_vt_grid_resize(&term->grid, !is_alt, lines, columns);
    pd_vt_grid_resize(&term->inactive_grid, is_alt, lines, columns);

    if (old_cols != columns) {
        term->has_selection = false;
        tabs_resize(term, columns);
    } else if (term->has_selection) {
        int32_t max_lines = (int32_t)(lines > old_lines ? lines : old_lines);
        rotate_selection(term, 0, max_lines, -delta);
    }

    term->scroll_start = 0;
    term->scroll_end = (int32_t)lines;
}

static void swap_grids(pd_vt *term) {
    pd_vt_grid tmp = term->grid;
    term->grid = term->inactive_grid;
    term->inactive_grid = tmp;
}

static void swap_alt(pd_vt *term) {
    if (!(term->mode & PD_VT_MODE_ALT_SCREEN)) {
        pd_vt_cursor_assign(&term->inactive_grid.cursor, &term->grid.cursor);
        pd_vt_cursor_assign(&term->grid.saved_cursor, &term->grid.cursor);
        pd_vt_grid_reset_region(&term->inactive_grid, 0, (int32_t)term->inactive_grid.lines);
    }
    swap_grids(term);
    term->mode ^= PD_VT_MODE_ALT_SCREEN;
    term->has_selection = false;
}

static void scroll_down_relative(pd_vt *term, int32_t origin, size_t lines) {
    lines = min_size(lines, (size_t)(term->scroll_end - term->scroll_start));
    lines = min_size(lines, (size_t)(term->scroll_end - origin));
    rotate_selection(term, origin, term->scroll_end, -(int32_t)lines);
    pd_vt_grid_scroll_down(&term->grid, origin, term->scroll_end, lines);
}

static void scroll_up_relative(pd_vt *term, int32_t origin, size_t lines) {
    lines = min_size(lines, (size_t)(term->scroll_end - term->scroll_start));
    rotate_selection(term, origin, term->scroll_end, (int32_t)lines);
    pd_vt_grid_scroll_up(&term->grid, origin, term->scroll_end, lines);
}

static void deccolm(pd_vt *term) {
    pd_vt_set_scrolling_region(term, 1, false, 0);
    pd_vt_grid_reset_region(&term->grid, 0, (int32_t)term->grid.lines);
}

static void wrapline(pd_vt *term) {
    if (!(term->mode & PD_VT_MODE_LINE_WRAP))
        return;
    pd_vt_grid_cursor_cell(&term->grid)->flags |= PD_VT_WRAPLINE;
    if (term->grid.cursor.point.line + 1 >= term->scroll_end)
        pd_vt_linefeed(term);
    else
        term->grid.cursor.point.line += 1;
    term->grid.cursor.point.column = 0;
    term->grid.cursor.input_needs_wrap = false;
}

static uint32_t charset_map(uint8_t charset, uint32_t c) {
    static const uint16_t special[] = {
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, /* ` a b c d e f g */
        0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA, /* h i j k l m n o */
        0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C, /* p q r s t u v w */
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7          /* x y z { | } ~ */
    };
    if (charset == 0)
        return c;
    if (c == '_')
        return ' ';
    if (c >= '`' && c <= '~')
        return special[c - '`'];
    return c;
}

static void write_at_cursor(pd_vt *term, uint32_t c) {
    pd_vt_grid *grid = &term->grid;
    c = charset_map(grid->cursor.charsets[term->active_charset], c);
    pd_vt_cell *cursor_cell = pd_vt_grid_cursor_cell(grid);

    if (cursor_cell->flags & (PD_VT_WIDE_CHAR | PD_VT_WIDE_CHAR_SPACER)) {
        bool wide = (cursor_cell->flags & PD_VT_WIDE_CHAR) != 0;
        pd_vt_point point = grid->cursor.point;
        if (wide && point.column < pd_vt_grid_last_column(grid))
            pd_vt_row_mut(pd_vt_grid_row(grid, point.line), point.column + 1)->flags &=
                (uint16_t)~PD_VT_WIDE_CHAR_SPACER;
        else if (point.column > 0)
            pd_vt_cell_clear_wide(pd_vt_row_mut(pd_vt_grid_row(grid, point.line), point.column - 1));

        if (point.column <= 1 && point.line != pd_vt_grid_topmost_line(grid))
            pd_vt_row_mut(pd_vt_grid_row(grid, point.line - 1), pd_vt_grid_last_column(grid))->flags &=
                (uint16_t)~PD_VT_LEADING_WIDE_CHAR_SPACER;

        cursor_cell = pd_vt_grid_cursor_cell(grid);
    }

    pd_vt_extra *old = cursor_cell->extra;
    cursor_cell->c = c;
    cursor_cell->fg = grid->cursor.template_cell.fg;
    cursor_cell->bg = grid->cursor.template_cell.bg;
    cursor_cell->flags = grid->cursor.template_cell.flags;
    cursor_cell->extra = pd_vt_extra_retain(grid->cursor.template_cell.extra);
    pd_vt_extra_release(old);
}

static void swap_cells(pd_vt_cell *row, size_t a, size_t b) {
    pd_vt_cell tmp = row[a];
    row[a] = row[b];
    row[b] = tmp;
}

void pd_vt_input(pd_vt *term, uint32_t c) {
    int width = pd_vt_char_width(c);
    if (width < 0)
        return;
    pd_vt_grid *grid = &term->grid;

    if (width == 0) {
        size_t column = grid->cursor.point.column;
        if (!grid->cursor.input_needs_wrap)
            column = column ? column - 1 : 0;
        int32_t line = grid->cursor.point.line;
        pd_vt_row *row = pd_vt_grid_row(grid, line);
        if (row->inner[column].flags & PD_VT_WIDE_CHAR_SPACER)
            column = column ? column - 1 : 0;
        pd_vt_cell_push_zerowidth(pd_vt_row_mut(row, column), c);
        return;
    }

    if (grid->cursor.input_needs_wrap)
        wrapline(term);

    size_t columns = grid->columns;
    if ((term->mode & PD_VT_MODE_INSERT) && grid->cursor.point.column + (size_t)width < columns) {
        pd_vt_cell *row = pd_vt_row_all_mut(pd_vt_grid_row(grid, grid->cursor.point.line));
        for (size_t col = columns - (size_t)width; col-- > grid->cursor.point.column;)
            swap_cells(row, col + (size_t)width, col);
    }

    if (width == 1) {
        write_at_cursor(term, c);
    } else {
        if (grid->cursor.point.column + 1 >= columns) {
            if (term->mode & PD_VT_MODE_LINE_WRAP) {
                grid->cursor.template_cell.flags |= PD_VT_LEADING_WIDE_CHAR_SPACER;
                write_at_cursor(term, ' ');
                grid->cursor.template_cell.flags &= (uint16_t)~PD_VT_LEADING_WIDE_CHAR_SPACER;
                wrapline(term);
                /* Deviation: on a one-column grid alacritty writes the
                 * spacer past the row and panics (term/mod.rs:1129 through
                 * grid/mod.rs:439). The character is dropped instead. */
                if (grid->cursor.point.column + 1 >= columns) {
                    grid->cursor.input_needs_wrap = true;
                    return;
                }
            } else {
                grid->cursor.input_needs_wrap = true;
                return;
            }
        }
        grid->cursor.template_cell.flags |= PD_VT_WIDE_CHAR;
        write_at_cursor(term, c);
        grid->cursor.template_cell.flags &= (uint16_t)~PD_VT_WIDE_CHAR;

        grid->cursor.point.column += 1;
        grid->cursor.template_cell.flags |= PD_VT_WIDE_CHAR_SPACER;
        write_at_cursor(term, ' ');
        grid->cursor.template_cell.flags &= (uint16_t)~PD_VT_WIDE_CHAR_SPACER;
    }

    if (grid->cursor.point.column + 1 < columns)
        grid->cursor.point.column += 1;
    else
        grid->cursor.input_needs_wrap = true;
}

void pd_vt_decaln(pd_vt *term) {
    for (size_t line = 0; line < term->grid.lines; line++) {
        pd_vt_row *row = pd_vt_grid_row(&term->grid, (int32_t)line);
        for (size_t column = 0; column < term->grid.columns; column++) {
            pd_vt_cell *cell = pd_vt_row_mut(row, column);
            pd_vt_cell_drop(cell);
            *cell = pd_vt_cell_default();
            cell->c = 'E';
        }
    }
}

void pd_vt_goto(pd_vt *term, int32_t line, size_t col) {
    int32_t y_offset, max_y;
    if (term->mode & PD_VT_MODE_ORIGIN) {
        y_offset = term->scroll_start;
        max_y = term->scroll_end - 1;
    } else {
        y_offset = 0;
        max_y = pd_vt_grid_bottommost_line(&term->grid);
    }
    term->grid.cursor.point.line = max_i32(min_i32(line + y_offset, max_y), 0);
    term->grid.cursor.point.column = (uint32_t)min_size(col, pd_vt_grid_last_column(&term->grid));
    term->grid.cursor.input_needs_wrap = false;
}

void pd_vt_goto_line(pd_vt *term, int32_t line) { pd_vt_goto(term, line, term->grid.cursor.point.column); }
void pd_vt_goto_col(pd_vt *term, size_t col) { pd_vt_goto(term, term->grid.cursor.point.line, col); }

void pd_vt_insert_blank(pd_vt *term, size_t count) {
    pd_vt_grid *grid = &term->grid;
    pd_vt_color bg = grid->cursor.template_cell.bg;
    size_t columns = grid->columns;
    count = min_size(count, columns - grid->cursor.point.column);
    size_t source = grid->cursor.point.column;
    size_t destination = source + count;
    size_t num_cells = columns - destination;
    pd_vt_cell *row = pd_vt_row_all_mut(pd_vt_grid_row(grid, grid->cursor.point.line));
    for (size_t offset = num_cells; offset-- > 0;)
        swap_cells(row, destination + offset, source + offset);
    for (size_t index = source; index < destination; index++)
        pd_vt_cell_reset(&row[index], bg);
}

void pd_vt_move_up(pd_vt *term, size_t lines) {
    pd_vt_goto(term, term->grid.cursor.point.line - (int32_t)lines, term->grid.cursor.point.column);
}

void pd_vt_move_down(pd_vt *term, size_t lines) {
    pd_vt_goto(term, term->grid.cursor.point.line + (int32_t)lines, term->grid.cursor.point.column);
}

void pd_vt_move_forward(pd_vt *term, size_t cols) {
    term->grid.cursor.point.column =
        (uint32_t)min_size(term->grid.cursor.point.column + cols, pd_vt_grid_last_column(&term->grid));
    term->grid.cursor.input_needs_wrap = false;
}

void pd_vt_move_backward(pd_vt *term, size_t cols) {
    size_t column = term->grid.cursor.point.column;
    term->grid.cursor.point.column = (uint32_t)(column > cols ? column - cols : 0);
    term->grid.cursor.input_needs_wrap = false;
}

void pd_vt_identify_terminal(pd_vt *term, char intermediate) {
    if (intermediate == 0) {
        emit_text(term, "\x1b[?6c");
    } else if (intermediate == '>') {
        char text[32];
        snprintf(text, sizeof text, "\x1b[>0;%d;1c", ALACRITTY_VERSION);
        emit_text(term, text);
    }
}

void pd_vt_device_status(pd_vt *term, size_t arg) {
    if (arg == 5) {
        emit_text(term, "\x1b[0n");
    } else if (arg == 6) {
        char text[48];
        snprintf(text, sizeof text, "\x1b[%d;%uR", (int)(term->grid.cursor.point.line + 1),
                 (unsigned)(term->grid.cursor.point.column + 1));
        emit_text(term, text);
    }
}

void pd_vt_move_down_and_cr(pd_vt *term, size_t lines) {
    pd_vt_goto(term, term->grid.cursor.point.line + (int32_t)lines, 0);
}

void pd_vt_move_up_and_cr(pd_vt *term, size_t lines) {
    pd_vt_goto(term, term->grid.cursor.point.line - (int32_t)lines, 0);
}

void pd_vt_put_tab(pd_vt *term, uint16_t count) {
    pd_vt_grid *grid = &term->grid;
    if (grid->cursor.input_needs_wrap) {
        wrapline(term);
        return;
    }
    while (grid->cursor.point.column < grid->columns && count != 0) {
        count--;
        uint32_t c = charset_map(grid->cursor.charsets[term->active_charset], '\t');
        pd_vt_cell *cell = pd_vt_grid_cursor_cell(grid);
        if (cell->c == ' ')
            cell->c = c;
        for (;;) {
            if (grid->cursor.point.column + 1 == grid->columns)
                break;
            grid->cursor.point.column += 1;
            if (term->tabs[grid->cursor.point.column])
                break;
        }
    }
}

void pd_vt_backspace(pd_vt *term) {
    if (term->grid.cursor.point.column > 0) {
        term->grid.cursor.point.column -= 1;
        term->grid.cursor.input_needs_wrap = false;
    }
}

void pd_vt_carriage_return(pd_vt *term) {
    term->grid.cursor.point.column = 0;
    term->grid.cursor.input_needs_wrap = false;
}

void pd_vt_linefeed(pd_vt *term) {
    int32_t next = term->grid.cursor.point.line + 1;
    if (next == term->scroll_end)
        pd_vt_scroll_up(term, 1);
    else if (next < (int32_t)term->grid.lines)
        term->grid.cursor.point.line += 1;
}

void pd_vt_bell(pd_vt *term) { pd_vt_emit(term, PD_VT_EVENT_BELL, NULL, 0); }

void pd_vt_newline(pd_vt *term) {
    pd_vt_linefeed(term);
    if (term->mode & PD_VT_MODE_LINE_FEED_NEW_LINE)
        pd_vt_carriage_return(term);
}

void pd_vt_set_horizontal_tabstop(pd_vt *term) { term->tabs[term->grid.cursor.point.column] = true; }

void pd_vt_scroll_up(pd_vt *term, size_t lines) { scroll_up_relative(term, term->scroll_start, lines); }
void pd_vt_scroll_down(pd_vt *term, size_t lines) { scroll_down_relative(term, term->scroll_start, lines); }

void pd_vt_insert_blank_lines(pd_vt *term, size_t lines) {
    int32_t origin = term->grid.cursor.point.line;
    if (origin >= term->scroll_start && origin < term->scroll_end)
        scroll_down_relative(term, origin, lines);
}

void pd_vt_delete_lines(pd_vt *term, size_t lines) {
    int32_t origin = term->grid.cursor.point.line;
    lines = min_size(term->grid.lines - (size_t)origin, lines);
    if (lines > 0 && origin >= term->scroll_start && origin < term->scroll_end)
        scroll_up_relative(term, origin, lines);
}

void pd_vt_erase_chars(pd_vt *term, size_t count) {
    pd_vt_grid *grid = &term->grid;
    size_t start = grid->cursor.point.column;
    size_t end = min_size(start + count, grid->columns);
    pd_vt_color bg = grid->cursor.template_cell.bg;
    pd_vt_cell *row = pd_vt_row_to_mut(pd_vt_grid_row(grid, grid->cursor.point.line), end);
    for (size_t index = start; index < end; index++)
        pd_vt_cell_reset(&row[index], bg);
}

void pd_vt_delete_chars(pd_vt *term, size_t count) {
    pd_vt_grid *grid = &term->grid;
    size_t columns = grid->columns;
    pd_vt_color bg = grid->cursor.template_cell.bg;
    count = min_size(count, columns);
    size_t start = grid->cursor.point.column;
    size_t end = min_size(start + count, columns - 1);
    size_t num_cells = columns - end;
    pd_vt_cell *row = pd_vt_row_all_mut(pd_vt_grid_row(grid, grid->cursor.point.line));
    for (size_t offset = 0; offset < num_cells; offset++)
        swap_cells(row, start + offset, end + offset);
    for (size_t index = columns - count; index < columns; index++)
        pd_vt_cell_reset(&row[index], bg);
}

void pd_vt_move_backward_tabs(pd_vt *term, uint16_t count) {
    for (uint16_t n = 0; n < count; n++) {
        size_t col = term->grid.cursor.point.column;
        if (col == 0)
            break;
        for (size_t i = col; i-- > 0;) {
            if (term->tabs[i]) {
                col = i;
                break;
            }
        }
        term->grid.cursor.point.column = (uint32_t)col;
    }
}

void pd_vt_move_forward_tabs(pd_vt *term, uint16_t count) {
    size_t num_cols = term->grid.columns;
    for (uint16_t n = 0; n < count; n++) {
        size_t col = term->grid.cursor.point.column;
        if (col == num_cols - 1)
            break;
        for (size_t i = col + 1; i < num_cols; i++) {
            col = i;
            if (term->tabs[col])
                break;
        }
        term->grid.cursor.point.column = (uint32_t)col;
    }
}

void pd_vt_save_cursor_position(pd_vt *term) {
    pd_vt_cursor_assign(&term->grid.saved_cursor, &term->grid.cursor);
}

void pd_vt_restore_cursor_position(pd_vt *term) {
    pd_vt_cursor_assign(&term->grid.cursor, &term->grid.saved_cursor);
}

void pd_vt_clear_line(pd_vt *term, int mode) {
    pd_vt_grid *grid = &term->grid;
    pd_vt_color bg = grid->cursor.template_cell.bg;
    pd_vt_point point = grid->cursor.point;
    size_t left, right;
    switch (mode) {
    case 0:
        if (grid->cursor.input_needs_wrap)
            return;
        left = point.column;
        right = grid->columns;
        break;
    case 1:
        left = 0;
        right = point.column + 1;
        break;
    default:
        left = 0;
        right = grid->columns;
        break;
    }
    pd_vt_cell *row = pd_vt_row_to_mut(pd_vt_grid_row(grid, point.line), right);
    for (size_t index = left; index < right; index++)
        pd_vt_cell_reset(&row[index], bg);
    filter_selection(term, point.line, point.line);
}

void pd_vt_clear_screen(pd_vt *term, int mode) {
    pd_vt_grid *grid = &term->grid;
    pd_vt_color bg = grid->cursor.template_cell.bg;
    size_t screen_lines = grid->lines;
    pd_vt_point cursor = grid->cursor.point;
    switch (mode) {
    case 1: {
        if (cursor.line > 1)
            pd_vt_grid_reset_region(grid, 0, cursor.line);
        size_t end = min_size(cursor.column + 1, grid->columns);
        pd_vt_cell *row = pd_vt_row_to_mut(pd_vt_grid_row(grid, cursor.line), end);
        for (size_t index = 0; index < end; index++)
            pd_vt_cell_reset(&row[index], bg);
        filter_selection(term, 0, cursor.line);
        break;
    }
    case 0: {
        pd_vt_row *row = pd_vt_grid_row(grid, cursor.line);
        pd_vt_cell *cells = pd_vt_row_all_mut(row);
        for (size_t index = cursor.column; index < grid->columns; index++)
            pd_vt_cell_reset(&cells[index], bg);
        if ((size_t)cursor.line < screen_lines - 1)
            pd_vt_grid_reset_region(grid, cursor.line + 1, (int32_t)screen_lines);
        filter_selection(term, cursor.line, (int32_t)screen_lines - 1);
        break;
    }
    case 2:
        if (term->mode & PD_VT_MODE_ALT_SCREEN)
            pd_vt_grid_reset_region(grid, 0, (int32_t)grid->lines);
        else
            pd_vt_grid_clear_viewport(grid);
        term->has_selection = false;
        break;
    case 3:
        if (pd_vt_grid_history_size(grid) > 0) {
            pd_vt_grid_clear_history(grid);
            filter_selection(term, INT32_MIN, -1);
        }
        break;
    }
}

void pd_vt_clear_tabs(pd_vt *term, int mode) {
    if (mode == 0)
        term->tabs[term->grid.cursor.point.column] = false;
    else
        memset(term->tabs, 0, term->tabs_len * sizeof(bool));
}

void pd_vt_reset_state(pd_vt *term) {
    if (term->mode & PD_VT_MODE_ALT_SCREEN)
        swap_grids(term);
    term->active_charset = 0;
    term->has_cursor_style = false;
    pd_vt_grid_reset(&term->grid);
    pd_vt_grid_reset(&term->inactive_grid);
    term->scroll_start = 0;
    term->scroll_end = (int32_t)term->grid.lines;
    tabs_new(term, term->grid.columns);
    title_stack_clear(term);
    free(term->title);
    term->title = NULL;
    term->title_len = 0;
    term->has_title = false;
    term->has_selection = false;
    term->mode &= PD_VT_MODE_VI;
    term->mode |= PD_VT_MODE_DEFAULT;
    pd_vt_emit(term, PD_VT_EVENT_CURSOR_BLINKING_CHANGE, NULL, 0);
}

void pd_vt_reverse_index(pd_vt *term) {
    if (term->grid.cursor.point.line == term->scroll_start)
        pd_vt_scroll_down(term, 1);
    else
        term->grid.cursor.point.line = max_i32(term->grid.cursor.point.line - 1, 0);
}

static char *dup_bytes(const char *bytes, size_t len) {
    char *out = xrealloc(NULL, len + 1);
    if (len)
        memcpy(out, bytes, len);
    out[len] = 0;
    return out;
}

void pd_vt_set_hyperlink(pd_vt *term, const char *id, size_t id_len, bool has_id, const char *uri, size_t uri_len,
                         bool has) {
    pd_vt_link *link = NULL;
    if (has) {
        link = xrealloc(NULL, sizeof *link);
        link->refs = 1;
        /* Hyperlink::from: no id gets a unique one; the element never reads
         * it, so an empty id stands for "generated". */
        link->id = has_id ? dup_bytes(id, id_len) : NULL;
        link->uri = dup_bytes(uri, uri_len);
    }
    pd_vt_cell_set_hyperlink(&term->grid.cursor.template_cell, link);
    pd_vt_link_release(link);
}

void pd_vt_set_color(pd_vt *term, size_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (index >= PD_VT_COLOR_COUNT)
        return;
    term->color_set[index] = true;
    term->colors[index][0] = r;
    term->colors[index][1] = g;
    term->colors[index][2] = b;
}

void pd_vt_reset_color(pd_vt *term, size_t index) {
    if (index < PD_VT_COLOR_COUNT)
        term->color_set[index] = false;
}

void pd_vt_dynamic_color_sequence(pd_vt *term, const char *prefix, size_t index, const char *terminator) {
    if (!term->listener)
        return;
    pd_vt_event event;
    memset(&event, 0, sizeof event);
    event.kind = PD_VT_EVENT_COLOR_REQUEST;
    event.index = (uint32_t)index;
    event.prefix = prefix;
    event.terminator = terminator;
    term->listener(term->listener_context, &event);
}

size_t pd_vt_color_reply(const pd_vt_event *event, uint8_t r, uint8_t g, uint8_t b, char *out, size_t capacity) {
    int n = snprintf(out, capacity, "\x1b]%s;rgb:%02x%02x/%02x%02x/%02x%02x%s", event->prefix, r, r, g, g, b, b,
                     event->terminator);
    if (n < 0)
        return 0;
    return (size_t)n < capacity ? (size_t)n : capacity ? capacity - 1 : 0;
}

size_t pd_vt_text_area_reply(uint16_t lines, uint16_t cols, uint16_t cell_width, uint16_t cell_height, char *out,
                             size_t capacity) {
    uint16_t height = (uint16_t)(lines * cell_height);
    uint16_t width = (uint16_t)(cols * cell_width);
    int n = snprintf(out, capacity, "\x1b[4;%u;%ut", (unsigned)height, (unsigned)width);
    if (n < 0)
        return 0;
    return (size_t)n < capacity ? (size_t)n : capacity ? capacity - 1 : 0;
}

void pd_vt_set_private_mode(pd_vt *term, uint16_t mode) {
    switch (mode) {
    case 1042: term->mode |= PD_VT_MODE_URGENCY_HINTS; break;
    case 1049:
        if (!(term->mode & PD_VT_MODE_ALT_SCREEN))
            swap_alt(term);
        break;
    case 25: term->mode |= PD_VT_MODE_SHOW_CURSOR; break;
    case 1: term->mode |= PD_VT_MODE_APP_CURSOR; break;
    case 1000:
        term->mode &= ~(uint32_t)PD_VT_MODE_MOUSE_MODE;
        term->mode |= PD_VT_MODE_MOUSE_REPORT_CLICK;
        pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
        break;
    case 1002:
        term->mode &= ~(uint32_t)PD_VT_MODE_MOUSE_MODE;
        term->mode |= PD_VT_MODE_MOUSE_DRAG;
        pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
        break;
    case 1003:
        term->mode &= ~(uint32_t)PD_VT_MODE_MOUSE_MODE;
        term->mode |= PD_VT_MODE_MOUSE_MOTION;
        pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
        break;
    case 1004: term->mode |= PD_VT_MODE_FOCUS_IN_OUT; break;
    case 2004: term->mode |= PD_VT_MODE_BRACKETED_PASTE; break;
    case 1006:
        term->mode &= ~(uint32_t)PD_VT_MODE_UTF8_MOUSE;
        term->mode |= PD_VT_MODE_SGR_MOUSE;
        break;
    case 1005:
        term->mode &= ~(uint32_t)PD_VT_MODE_SGR_MOUSE;
        term->mode |= PD_VT_MODE_UTF8_MOUSE;
        break;
    case 1007: term->mode |= PD_VT_MODE_ALTERNATE_SCROLL; break;
    case 7: term->mode |= PD_VT_MODE_LINE_WRAP; break;
    case 6:
        term->mode |= PD_VT_MODE_ORIGIN;
        pd_vt_goto(term, 0, 0);
        break;
    case 3: deccolm(term); break;
    case 12:
        if (!term->has_cursor_style) {
            term->has_cursor_style = true;
            term->cursor_style = (pd_vt_cursor_style){PD_VT_CURSOR_BLOCK, false};
        }
        term->cursor_style.blinking = true;
        pd_vt_emit(term, PD_VT_EVENT_CURSOR_BLINKING_CHANGE, NULL, 0);
        break;
    default: break; /* 2026 (SyncUpdate) and unknown modes */
    }
}

void pd_vt_unset_private_mode(pd_vt *term, uint16_t mode) {
    switch (mode) {
    case 1042: term->mode &= ~(uint32_t)PD_VT_MODE_URGENCY_HINTS; break;
    case 1049:
        if (term->mode & PD_VT_MODE_ALT_SCREEN)
            swap_alt(term);
        break;
    case 25: term->mode &= ~(uint32_t)PD_VT_MODE_SHOW_CURSOR; break;
    case 1: term->mode &= ~(uint32_t)PD_VT_MODE_APP_CURSOR; break;
    case 1000:
        term->mode &= ~(uint32_t)PD_VT_MODE_MOUSE_REPORT_CLICK;
        pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
        break;
    case 1002:
        term->mode &= ~(uint32_t)PD_VT_MODE_MOUSE_DRAG;
        pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
        break;
    case 1003:
        term->mode &= ~(uint32_t)PD_VT_MODE_MOUSE_MOTION;
        pd_vt_emit(term, PD_VT_EVENT_MOUSE_CURSOR_DIRTY, NULL, 0);
        break;
    case 1004: term->mode &= ~(uint32_t)PD_VT_MODE_FOCUS_IN_OUT; break;
    case 2004: term->mode &= ~(uint32_t)PD_VT_MODE_BRACKETED_PASTE; break;
    case 1006: term->mode &= ~(uint32_t)PD_VT_MODE_SGR_MOUSE; break;
    case 1005: term->mode &= ~(uint32_t)PD_VT_MODE_UTF8_MOUSE; break;
    case 1007: term->mode &= ~(uint32_t)PD_VT_MODE_ALTERNATE_SCROLL; break;
    case 7: term->mode &= ~(uint32_t)PD_VT_MODE_LINE_WRAP; break;
    case 6: term->mode &= ~(uint32_t)PD_VT_MODE_ORIGIN; break;
    case 3: deccolm(term); break;
    case 12:
        if (!term->has_cursor_style) {
            term->has_cursor_style = true;
            term->cursor_style = (pd_vt_cursor_style){PD_VT_CURSOR_BLOCK, false};
        }
        term->cursor_style.blinking = false;
        pd_vt_emit(term, PD_VT_EVENT_CURSOR_BLINKING_CHANGE, NULL, 0);
        break;
    default: break;
    }
}

static void report(pd_vt *term, bool private_mode, uint16_t mode, int state) {
    char text[32];
    snprintf(text, sizeof text, private_mode ? "\x1b[?%u;%d$y" : "\x1b[%u;%d$y", (unsigned)mode, state);
    emit_text(term, text);
}

#define MODE_STATE(flag) ((term->mode & (flag)) ? 1 : 2)

void pd_vt_report_private_mode(pd_vt *term, uint16_t mode) {
    int state;
    switch (mode) {
    case 1: state = MODE_STATE(PD_VT_MODE_APP_CURSOR); break;
    case 6: state = MODE_STATE(PD_VT_MODE_ORIGIN); break;
    case 7: state = MODE_STATE(PD_VT_MODE_LINE_WRAP); break;
    case 12:
        if (!term->has_cursor_style) {
            term->has_cursor_style = true;
            term->cursor_style = (pd_vt_cursor_style){PD_VT_CURSOR_BLOCK, false};
        }
        state = term->cursor_style.blinking ? 1 : 2;
        break;
    case 25: state = MODE_STATE(PD_VT_MODE_SHOW_CURSOR); break;
    case 1000: state = MODE_STATE(PD_VT_MODE_MOUSE_REPORT_CLICK); break;
    case 1002: state = MODE_STATE(PD_VT_MODE_MOUSE_DRAG); break;
    case 1003: state = MODE_STATE(PD_VT_MODE_MOUSE_MOTION); break;
    case 1004: state = MODE_STATE(PD_VT_MODE_FOCUS_IN_OUT); break;
    case 1005: state = MODE_STATE(PD_VT_MODE_UTF8_MOUSE); break;
    case 1006: state = MODE_STATE(PD_VT_MODE_SGR_MOUSE); break;
    case 1007: state = MODE_STATE(PD_VT_MODE_ALTERNATE_SCROLL); break;
    case 1042: state = MODE_STATE(PD_VT_MODE_URGENCY_HINTS); break;
    case 1049: state = MODE_STATE(PD_VT_MODE_ALT_SCREEN); break;
    case 2004: state = MODE_STATE(PD_VT_MODE_BRACKETED_PASTE); break;
    case 2026: state = 2; break;
    default: state = 0; break; /* ColumnMode and unknown: NotSupported */
    }
    report(term, true, mode, state);
}

void pd_vt_set_mode(pd_vt *term, uint16_t mode) {
    if (mode == 4)
        term->mode |= PD_VT_MODE_INSERT;
    else if (mode == 20)
        term->mode |= PD_VT_MODE_LINE_FEED_NEW_LINE;
}

void pd_vt_unset_mode(pd_vt *term, uint16_t mode) {
    if (mode == 4)
        term->mode &= ~(uint32_t)PD_VT_MODE_INSERT;
    else if (mode == 20)
        term->mode &= ~(uint32_t)PD_VT_MODE_LINE_FEED_NEW_LINE;
}

void pd_vt_report_mode(pd_vt *term, uint16_t mode) {
    int state = mode == 4 ? MODE_STATE(PD_VT_MODE_INSERT) : mode == 20 ? MODE_STATE(PD_VT_MODE_LINE_FEED_NEW_LINE) : 0;
    report(term, false, mode, state);
}

void pd_vt_set_scrolling_region(pd_vt *term, size_t top, bool has_bottom, size_t bottom) {
    if (!has_bottom)
        bottom = term->grid.lines;
    if (top >= bottom)
        return;
    int32_t start = (int32_t)top - 1;
    int32_t end = (int32_t)bottom;
    int32_t screen_lines = (int32_t)term->grid.lines;
    term->scroll_start = min_i32(start, screen_lines);
    term->scroll_end = min_i32(end, screen_lines);
    pd_vt_goto(term, 0, 0);
}

void pd_vt_set_keypad_application_mode(pd_vt *term, bool on) {
    if (on)
        term->mode |= PD_VT_MODE_APP_KEYPAD;
    else
        term->mode &= ~(uint32_t)PD_VT_MODE_APP_KEYPAD;
}

void pd_vt_configure_charset(pd_vt *term, size_t index, uint8_t charset) {
    term->grid.cursor.charsets[index] = charset;
}

void pd_vt_set_active_charset(pd_vt *term, size_t index) { term->active_charset = index; }

void pd_vt_set_cursor_style(pd_vt *term, bool has, pd_vt_cursor_style style) {
    term->has_cursor_style = has;
    term->cursor_style = style;
    pd_vt_emit(term, PD_VT_EVENT_CURSOR_BLINKING_CHANGE, NULL, 0);
}

void pd_vt_set_cursor_shape(pd_vt *term, pd_vt_cursor_shape shape) {
    if (!term->has_cursor_style) {
        term->has_cursor_style = true;
        term->cursor_style = (pd_vt_cursor_style){PD_VT_CURSOR_BLOCK, false};
    }
    term->cursor_style.shape = shape;
}

void pd_vt_set_title(pd_vt *term, bool has, const char *title, size_t len) {
    char *copy = has ? dup_bytes(title, len) : NULL;
    free(term->title);
    term->title = copy;
    term->title_len = has ? len : 0;
    term->has_title = has;
    if (has)
        pd_vt_emit(term, PD_VT_EVENT_TITLE, term->title, term->title_len);
    else
        pd_vt_emit(term, PD_VT_EVENT_RESET_TITLE, NULL, 0);
}

void pd_vt_push_title(pd_vt *term) {
    if (term->title_stack_len >= PD_VT_TITLE_STACK_MAX_DEPTH) {
        free(term->title_stack[0].text);
        memmove(term->title_stack, term->title_stack + 1, (term->title_stack_len - 1) * sizeof *term->title_stack);
        term->title_stack_len--;
    }
    if (term->title_stack_len == term->title_stack_cap) {
        term->title_stack_cap = term->title_stack_cap ? term->title_stack_cap * 2 : 4;
        term->title_stack = xrealloc(term->title_stack, term->title_stack_cap * sizeof *term->title_stack);
    }
    struct pd_vt_title *entry = &term->title_stack[term->title_stack_len++];
    entry->has = term->has_title;
    entry->text = term->has_title ? dup_bytes(term->title, term->title_len) : NULL;
    entry->len = term->title_len;
}

void pd_vt_pop_title(pd_vt *term) {
    if (term->title_stack_len == 0)
        return;
    struct pd_vt_title entry = term->title_stack[--term->title_stack_len];
    pd_vt_set_title(term, entry.has, entry.text, entry.len);
    free(entry.text);
}

void pd_vt_text_area_size_pixels(pd_vt *term) { pd_vt_emit(term, PD_VT_EVENT_TEXT_AREA_SIZE_REQUEST, NULL, 0); }

void pd_vt_text_area_size_chars(pd_vt *term) {
    char text[48];
    snprintf(text, sizeof text, "\x1b[8;%zu;%zut", term->grid.lines, term->grid.columns);
    emit_text(term, text);
}

void pd_vt_terminal_attribute(pd_vt *term, int attr, bool has_color, pd_vt_color color) {
    pd_vt_cell *t = &term->grid.cursor.template_cell;
    switch (attr) {
    case PD_VT_ATTR_FOREGROUND: t->fg = color; break;
    case PD_VT_ATTR_BACKGROUND: t->bg = color; break;
    case PD_VT_ATTR_UNDERLINE_COLOR: pd_vt_cell_set_underline_color(t, has_color, color); break;
    case PD_VT_ATTR_RESET:
        t->fg = PD_VT_NAMED(PD_VT_FOREGROUND);
        t->bg = PD_VT_NAMED(PD_VT_BACKGROUND);
        t->flags = 0;
        pd_vt_cell_set_underline_color(t, false, 0);
        break;
    case PD_VT_ATTR_REVERSE: t->flags |= PD_VT_INVERSE; break;
    case PD_VT_ATTR_CANCEL_REVERSE: t->flags &= (uint16_t)~PD_VT_INVERSE; break;
    case PD_VT_ATTR_BOLD: t->flags |= PD_VT_BOLD; break;
    case PD_VT_ATTR_CANCEL_BOLD: t->flags &= (uint16_t)~PD_VT_BOLD; break;
    case PD_VT_ATTR_DIM: t->flags |= PD_VT_DIM; break;
    case PD_VT_ATTR_CANCEL_BOLD_DIM: t->flags &= (uint16_t)~(PD_VT_BOLD | PD_VT_DIM); break;
    case PD_VT_ATTR_ITALIC: t->flags |= PD_VT_ITALIC; break;
    case PD_VT_ATTR_CANCEL_ITALIC: t->flags &= (uint16_t)~PD_VT_ITALIC; break;
    case PD_VT_ATTR_UNDERLINE:
        t->flags = (uint16_t)((t->flags & ~PD_VT_ALL_UNDERLINES) | PD_VT_UNDERLINE);
        break;
    case PD_VT_ATTR_DOUBLE_UNDERLINE:
        t->flags = (uint16_t)((t->flags & ~PD_VT_ALL_UNDERLINES) | PD_VT_DOUBLE_UNDERLINE);
        break;
    case PD_VT_ATTR_UNDERCURL:
        t->flags = (uint16_t)((t->flags & ~PD_VT_ALL_UNDERLINES) | PD_VT_UNDERCURL);
        break;
    case PD_VT_ATTR_DOTTED_UNDERLINE:
        t->flags = (uint16_t)((t->flags & ~PD_VT_ALL_UNDERLINES) | PD_VT_DOTTED_UNDERLINE);
        break;
    case PD_VT_ATTR_DASHED_UNDERLINE:
        t->flags = (uint16_t)((t->flags & ~PD_VT_ALL_UNDERLINES) | PD_VT_DASHED_UNDERLINE);
        break;
    case PD_VT_ATTR_CANCEL_UNDERLINE: t->flags &= (uint16_t)~PD_VT_ALL_UNDERLINES; break;
    case PD_VT_ATTR_HIDDEN: t->flags |= PD_VT_HIDDEN; break;
    case PD_VT_ATTR_CANCEL_HIDDEN: t->flags &= (uint16_t)~PD_VT_HIDDEN; break;
    case PD_VT_ATTR_STRIKE: t->flags |= PD_VT_STRIKEOUT; break;
    case PD_VT_ATTR_CANCEL_STRIKE: t->flags &= (uint16_t)~PD_VT_STRIKEOUT; break;
    default: break; /* blink */
    }
}

/* ---- widths ------------------------------------------------------------------------------- */

#include "terminal_width.inc"

int pd_vt_char_width(uint32_t c) {
    if (c >= 0x20 && c < 0x7F)
        return 1;
    size_t lo = 0, hi = sizeof PD_VT_WIDTHS / sizeof PD_VT_WIDTHS[0];
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (PD_VT_WIDTHS[mid].start <= c)
            lo = mid;
        else
            hi = mid;
    }
    uint8_t width = PD_VT_WIDTHS[lo].width;
    return width == 255 ? -1 : width;
}

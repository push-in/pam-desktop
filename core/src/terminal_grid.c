/* Cells, rows, storage and grid of the terminal: a line-for-line port of
 * alacritty_terminal 0.26 term/cell.rs, grid/row.rs, grid/storage.rs,
 * grid/mod.rs, grid/resize.rs and index.rs. Allocation failure aborts, as
 * a Rust allocation failure does. */
#include "terminal_internal.h"

#include <stdio.h>

#define MAX_CACHE_SIZE 1000u

static void *xrealloc(void *ptr, size_t size) {
    void *out = realloc(ptr, size ? size : 1);
    if (!out) {
        fputs("pam-desktop: terminal out of memory\n", stderr);
        abort();
    }
    return out;
}

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }
static size_t max_size(size_t a, size_t b) { return a > b ? a : b; }

/* ---- cells -------------------------------------------------------------------------- */

void pd_vt_link_release(pd_vt_link *link) {
    if (!link || --link->refs)
        return;
    free(link->id);
    free(link->uri);
    free(link);
}

void pd_vt_extra_release(pd_vt_extra *extra) {
    if (!extra || --extra->refs)
        return;
    free(extra->zerowidth);
    pd_vt_link_release(extra->hyperlink);
    free(extra);
}

/* Arc::make_mut on `cell.extra` (created when absent). */
static pd_vt_extra *extra_make_mut(pd_vt_cell *cell) {
    pd_vt_extra *extra = cell->extra;
    if (extra && extra->refs == 1)
        return extra;
    pd_vt_extra *copy = xrealloc(NULL, sizeof *copy);
    memset(copy, 0, sizeof *copy);
    copy->refs = 1;
    if (extra) {
        copy->has_underline_color = extra->has_underline_color;
        copy->underline_color = extra->underline_color;
        copy->hyperlink = extra->hyperlink;
        if (copy->hyperlink)
            copy->hyperlink->refs++;
        if (extra->zerowidth_len) {
            copy->zerowidth = xrealloc(NULL, extra->zerowidth_len * sizeof(uint32_t));
            memcpy(copy->zerowidth, extra->zerowidth, extra->zerowidth_len * sizeof(uint32_t));
            copy->zerowidth_len = copy->zerowidth_cap = extra->zerowidth_len;
        }
        pd_vt_extra_release(extra);
    }
    cell->extra = copy;
    return copy;
}

bool pd_vt_cell_is_empty(const pd_vt_cell *cell) {
    return (cell->c == ' ' || cell->c == '\t') && cell->bg == PD_VT_NAMED(PD_VT_BACKGROUND) &&
           cell->fg == PD_VT_NAMED(PD_VT_FOREGROUND) &&
           !(cell->flags & (PD_VT_INVERSE | PD_VT_ALL_UNDERLINES | PD_VT_STRIKEOUT | PD_VT_WRAPLINE |
                            PD_VT_WIDE_CHAR_SPACER | PD_VT_LEADING_WIDE_CHAR_SPACER)) &&
           pd_vt_cell_zerowidth_len(cell) == 0;
}

void pd_vt_cell_push_zerowidth(pd_vt_cell *cell, uint32_t c) {
    if (pd_vt_cell_zerowidth_len(cell) >= PD_VT_MAX_ZEROWIDTH)
        return;
    pd_vt_extra *extra = extra_make_mut(cell);
    if (extra->zerowidth_len == extra->zerowidth_cap) {
        extra->zerowidth_cap = extra->zerowidth_cap ? extra->zerowidth_cap * 2 : 4;
        extra->zerowidth = xrealloc(extra->zerowidth, extra->zerowidth_cap * sizeof(uint32_t));
    }
    extra->zerowidth[extra->zerowidth_len++] = c;
}

void pd_vt_cell_clear_wide(pd_vt_cell *cell) {
    cell->flags &= (uint16_t)~PD_VT_WIDE_CHAR;
    if (cell->extra) {
        pd_vt_extra *extra = extra_make_mut(cell);
        free(extra->zerowidth);
        extra->zerowidth = NULL;
        extra->zerowidth_len = extra->zerowidth_cap = 0;
    }
    cell->c = ' ';
}

void pd_vt_cell_set_underline_color(pd_vt_cell *cell, bool has, pd_vt_color color) {
    const pd_vt_extra *extra = cell->extra;
    if (!has && (!extra || (extra->zerowidth_len == 0 && !extra->hyperlink))) {
        pd_vt_extra_release(cell->extra);
        cell->extra = NULL;
        return;
    }
    pd_vt_extra *mut = extra_make_mut(cell);
    mut->has_underline_color = has;
    mut->underline_color = has ? color : 0;
}

void pd_vt_cell_set_hyperlink(pd_vt_cell *cell, pd_vt_link *link) {
    const pd_vt_extra *extra = cell->extra;
    if (!link && (!extra || (extra->zerowidth_len == 0 && !extra->has_underline_color))) {
        pd_vt_extra_release(cell->extra);
        cell->extra = NULL;
        return;
    }
    pd_vt_extra *mut = extra_make_mut(cell);
    if (link)
        link->refs++;
    pd_vt_link_release(mut->hyperlink);
    mut->hyperlink = link;
}

/* ---- cell vectors and rows ------------------------------------------------------------ */

typedef struct cells {
    pd_vt_cell *items;
    size_t len, cap;
} cells;

static void cells_reserve(cells *vec, size_t len) {
    if (len <= vec->cap)
        return;
    size_t cap = max_size(len, vec->cap * 2);
    vec->items = xrealloc(vec->items, cap * sizeof(pd_vt_cell));
    vec->cap = cap;
}

static void cells_push(cells *vec, pd_vt_cell cell) {
    cells_reserve(vec, vec->len + 1);
    vec->items[vec->len++] = cell;
}

static void cells_truncate(cells *vec, size_t len) {
    while (vec->len > len)
        pd_vt_cell_drop(&vec->items[--vec->len]);
}

static void cells_free(cells *vec) {
    cells_truncate(vec, 0);
    free(vec->items);
    vec->items = NULL;
    vec->cap = 0;
}

static void cells_resize_default(cells *vec, size_t len) {
    cells_reserve(vec, len);
    while (vec->len < len)
        vec->items[vec->len++] = pd_vt_cell_default();
}

/* Vec::split_off(at): the tail moves out. */
static cells cells_split_off(cells *vec, size_t at) {
    cells tail = {0};
    if (at < vec->len) {
        cells_reserve(&tail, vec->len - at);
        memcpy(tail.items, vec->items + at, (vec->len - at) * sizeof(pd_vt_cell));
        tail.len = vec->len - at;
        vec->len = at;
    }
    return tail;
}

static void cells_insert_front(cells *vec, pd_vt_cell cell) {
    cells_reserve(vec, vec->len + 1);
    memmove(vec->items + 1, vec->items, vec->len * sizeof(pd_vt_cell));
    vec->items[0] = cell;
    vec->len++;
}

/* A row and a `cells` share their layout. */
static cells *row_cells(pd_vt_row *row) { return (cells *)(void *)row; }

_Static_assert(offsetof(pd_vt_row, inner) == offsetof(cells, items), "row layout");
_Static_assert(offsetof(pd_vt_row, len) == offsetof(cells, len), "row layout");
_Static_assert(offsetof(pd_vt_row, cap) == offsetof(cells, cap), "row layout");

bool pd_vt_row_init(pd_vt_row *row, size_t columns) {
    memset(row, 0, sizeof *row);
    cells_resize_default(row_cells(row), columns);
    row->occ = 0;
    return true;
}

void pd_vt_row_free(pd_vt_row *row) {
    cells_free(row_cells(row));
    row->occ = 0;
}

static void row_grow(pd_vt_row *row, size_t columns) {
    if (row->len >= columns)
        return;
    cells_resize_default(row_cells(row), columns);
}

/* Row::shrink: the cells past `columns`, trailing empty cells removed;
 * has_tail false for None. */
static cells row_shrink(pd_vt_row *row, size_t columns, bool *has_tail) {
    *has_tail = false;
    cells tail = {0};
    if (row->len <= columns)
        return tail;
    tail = cells_split_off(row_cells(row), columns);
    size_t keep = 0;
    for (size_t index = tail.len; index > 0; index--) {
        if (!pd_vt_cell_is_empty(&tail.items[index - 1])) {
            keep = index;
            break;
        }
    }
    cells_truncate(&tail, keep);
    row->occ = min_size(row->occ, columns);
    if (tail.len == 0) {
        cells_free(&tail);
        return tail;
    }
    *has_tail = true;
    return tail;
}

void pd_vt_row_reset(pd_vt_row *row, const pd_vt_cell *template_cell) {
    size_t len = row->len;
    if (len == 0)
        return;
    if (row->inner[len - 1].bg != template_cell->bg)
        row->occ = len;
    size_t occ = min_size(row->occ, len);
    for (size_t index = 0; index < occ; index++)
        pd_vt_cell_reset(&row->inner[index], template_cell->bg);
    row->occ = 0;
}

static pd_vt_cell *row_last_mut(pd_vt_row *row) {
    row->occ = row->len;
    return row->len ? &row->inner[row->len - 1] : NULL;
}

/* Row::append */
static void row_append(pd_vt_row *row, cells *vec) {
    row->occ += vec->len;
    cells *mine = row_cells(row);
    cells_reserve(mine, mine->len + vec->len);
    memcpy(mine->items + mine->len, vec->items, vec->len * sizeof(pd_vt_cell));
    mine->len += vec->len;
    vec->len = 0;
    cells_free(vec);
}

/* Row::append_front */
static void row_append_front(pd_vt_row *row, cells *vec) {
    row->occ += vec->len;
    cells *mine = row_cells(row);
    cells_reserve(vec, vec->len + mine->len);
    memcpy(vec->items + vec->len, mine->items, mine->len * sizeof(pd_vt_cell));
    vec->len += mine->len;
    free(mine->items);
    mine->items = vec->items;
    mine->len = vec->len;
    mine->cap = vec->cap;
    vec->items = NULL;
    vec->len = vec->cap = 0;
}

/* Row::front_split_off */
static cells row_front_split_off(pd_vt_row *row, size_t at) {
    row->occ = row->occ > at ? row->occ - at : 0;
    cells *mine = row_cells(row);
    cells split = cells_split_off(mine, at);
    /* swap: the row keeps the tail, the head is returned */
    cells head = *mine;
    *mine = split;
    return head;
}

bool pd_vt_row_is_clear(const pd_vt_row *row) {
    for (size_t index = 0; index < row->len; index++)
        if (!pd_vt_cell_is_empty(&row->inner[index]))
            return false;
    return true;
}

/* ---- storage ------------------------------------------------------------------------- */

typedef struct rows {
    pd_vt_row *items;
    size_t len, cap;
} rows;

static void rows_push(rows *vec, pd_vt_row row) {
    if (vec->len == vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 16;
        vec->items = xrealloc(vec->items, vec->cap * sizeof(pd_vt_row));
    }
    vec->items[vec->len++] = row;
}

static void storage_init(pd_vt_storage *storage, size_t visible_lines, size_t columns) {
    memset(storage, 0, sizeof *storage);
    storage->inner = xrealloc(NULL, visible_lines * sizeof(pd_vt_row));
    storage->inner_cap = visible_lines;
    for (size_t index = 0; index < visible_lines; index++)
        pd_vt_row_init(&storage->inner[index], columns);
    storage->inner_len = visible_lines;
    storage->visible_lines = visible_lines;
    storage->len = visible_lines;
}

static void storage_free(pd_vt_storage *storage) {
    for (size_t index = 0; index < storage->inner_len; index++)
        pd_vt_row_free(&storage->inner[index]);
    free(storage->inner);
    memset(storage, 0, sizeof *storage);
}

static void storage_rezero(pd_vt_storage *storage) {
    if (storage->zero == 0)
        return;
    /* inner.rotate_left(zero) */
    size_t count = storage->inner_len, zero = storage->zero;
    pd_vt_row *copy = xrealloc(NULL, count * sizeof(pd_vt_row));
    memcpy(copy, storage->inner + zero, (count - zero) * sizeof(pd_vt_row));
    memcpy(copy + (count - zero), storage->inner, zero * sizeof(pd_vt_row));
    memcpy(storage->inner, copy, count * sizeof(pd_vt_row));
    free(copy);
    storage->zero = 0;
}

static void storage_truncate(pd_vt_storage *storage) {
    storage_rezero(storage);
    while (storage->inner_len > storage->len)
        pd_vt_row_free(&storage->inner[--storage->inner_len]);
}

static void storage_shrink_lines(pd_vt_storage *storage, size_t shrinkage) {
    storage->len -= shrinkage;
    if (storage->inner_len > storage->len + MAX_CACHE_SIZE)
        storage_truncate(storage);
}

static void storage_initialize(pd_vt_storage *storage, size_t additional, size_t columns) {
    if (storage->len + additional > storage->inner_len) {
        storage_rezero(storage);
        size_t size = storage->inner_len + max_size(additional, MAX_CACHE_SIZE);
        if (size > storage->inner_cap) {
            storage->inner = xrealloc(storage->inner, size * sizeof(pd_vt_row));
            storage->inner_cap = size;
        }
        while (storage->inner_len < size)
            pd_vt_row_init(&storage->inner[storage->inner_len++], columns);
    }
    storage->len += additional;
}

static void storage_grow_visible_lines(pd_vt_storage *storage, size_t next) {
    size_t additional = next - storage->visible_lines;
    size_t columns = pd_vt_storage_row(storage, 0)->len;
    storage_initialize(storage, additional, columns);
    storage->visible_lines = next;
}

static void storage_shrink_visible_lines(pd_vt_storage *storage, size_t next) {
    storage_shrink_lines(storage, storage->visible_lines - next);
    storage->visible_lines = next;
}

static size_t storage_index(const pd_vt_storage *storage, int32_t line) {
    size_t positive = (size_t)((int64_t)storage->visible_lines - (int64_t)line - 1);
    size_t zeroed = storage->zero + positive;
    return zeroed >= storage->inner_len ? zeroed - storage->inner_len : zeroed;
}

pd_vt_row *pd_vt_storage_row(pd_vt_storage *storage, int32_t line) {
    return &storage->inner[storage_index(storage, line)];
}

const pd_vt_row *pd_vt_storage_row_const(const pd_vt_storage *storage, int32_t line) {
    return &storage->inner[storage_index(storage, line)];
}

void pd_vt_storage_swap(pd_vt_storage *storage, int32_t a, int32_t b) {
    size_t ia = storage_index(storage, a), ib = storage_index(storage, b);
    pd_vt_row tmp = storage->inner[ia];
    storage->inner[ia] = storage->inner[ib];
    storage->inner[ib] = tmp;
}

static void storage_rotate(pd_vt_storage *storage, int64_t count) {
    int64_t len = (int64_t)storage->inner_len;
    storage->zero = (size_t)((uint64_t)((int64_t)storage->zero + count + len) % (uint64_t)len);
}

static void storage_rotate_down(pd_vt_storage *storage, size_t count) {
    storage->zero = (storage->zero + count) % storage->inner_len;
}

/* take_all: the rows (positive index order), the storage left empty. */
static rows storage_take_all(pd_vt_storage *storage) {
    storage_truncate(storage);
    rows out = {storage->inner, storage->inner_len, storage->inner_cap};
    storage->inner = NULL;
    storage->inner_len = storage->inner_cap = 0;
    storage->len = 0;
    return out;
}

static void storage_replace_inner(pd_vt_storage *storage, rows vec) {
    for (size_t index = 0; index < storage->inner_len; index++)
        pd_vt_row_free(&storage->inner[index]);
    free(storage->inner);
    storage->len = vec.len;
    storage->inner = vec.items;
    storage->inner_len = vec.len;
    storage->inner_cap = vec.cap;
    storage->zero = 0;
}

/* ---- cursor and grid ------------------------------------------------------------------ */

void pd_vt_cursor_reset(pd_vt_cursor *cursor) {
    pd_vt_cell_drop(&cursor->template_cell);
    memset(cursor, 0, sizeof *cursor);
    cursor->template_cell = pd_vt_cell_default();
}

void pd_vt_cursor_assign(pd_vt_cursor *dst, const pd_vt_cursor *src) {
    pd_vt_cell template_cell = dst->template_cell;
    *dst = *src;
    dst->template_cell = template_cell;
    pd_vt_cell_assign(&dst->template_cell, &src->template_cell);
}

bool pd_vt_grid_init(pd_vt_grid *grid, size_t lines, size_t columns, size_t max_scroll_limit) {
    memset(grid, 0, sizeof *grid);
    storage_init(&grid->raw, lines, columns);
    grid->max_scroll_limit = max_scroll_limit;
    grid->lines = lines;
    grid->columns = columns;
    pd_vt_cursor_reset(&grid->cursor);
    pd_vt_cursor_reset(&grid->saved_cursor);
    return true;
}

void pd_vt_grid_free(pd_vt_grid *grid) {
    storage_free(&grid->raw);
    pd_vt_cell_drop(&grid->cursor.template_cell);
    pd_vt_cell_drop(&grid->saved_cursor.template_cell);
}

void pd_vt_grid_update_history(pd_vt_grid *grid, size_t history_size) {
    size_t current = pd_vt_grid_history_size(grid);
    if (current > history_size)
        storage_shrink_lines(&grid->raw, current - history_size);
    grid->display_offset = min_size(grid->display_offset, history_size);
    grid->max_scroll_limit = history_size;
}

void pd_vt_grid_scroll_display(pd_vt_grid *grid, pd_vt_scroll_kind kind, int32_t delta) {
    size_t history = pd_vt_grid_history_size(grid);
    switch (kind) {
    case PD_VT_SCROLL_DELTA: {
        int64_t offset = (int64_t)grid->display_offset + delta;
        grid->display_offset = min_size(offset < 0 ? 0 : (size_t)offset, history);
        break;
    }
    case PD_VT_SCROLL_PAGE_UP:
        grid->display_offset = min_size(grid->display_offset + grid->lines, history);
        break;
    case PD_VT_SCROLL_PAGE_DOWN:
        grid->display_offset = grid->display_offset > grid->lines ? grid->display_offset - grid->lines : 0;
        break;
    case PD_VT_SCROLL_TOP:
        grid->display_offset = history;
        break;
    case PD_VT_SCROLL_BOTTOM:
        grid->display_offset = 0;
        break;
    }
}

static void increase_scroll_limit(pd_vt_grid *grid, size_t count) {
    count = min_size(count, grid->max_scroll_limit - pd_vt_grid_history_size(grid));
    if (count != 0)
        storage_initialize(&grid->raw, count, grid->columns);
}

static void decrease_scroll_limit(pd_vt_grid *grid, size_t count) {
    count = min_size(count, pd_vt_grid_history_size(grid));
    if (count != 0) {
        storage_shrink_lines(&grid->raw, min_size(count, pd_vt_grid_history_size(grid)));
        grid->display_offset = min_size(grid->display_offset, pd_vt_grid_history_size(grid));
    }
}

static void reset_line(pd_vt_grid *grid, int32_t line) {
    pd_vt_row_reset(pd_vt_grid_row(grid, line), &grid->cursor.template_cell);
}

void pd_vt_grid_scroll_down(pd_vt_grid *grid, int32_t start, int32_t end, size_t positions) {
    int32_t count = (int32_t)positions;
    if ((int64_t)end - start <= (int64_t)positions) {
        for (int32_t line = start; line < end; line++)
            reset_line(grid, line);
        return;
    }
    if (grid->max_scroll_limit == 0) {
        int32_t screen_lines = (int32_t)grid->lines;
        for (int32_t line = end; line < screen_lines; line++)
            pd_vt_storage_swap(&grid->raw, line, line - count);
        storage_rotate_down(&grid->raw, positions);
        for (int32_t line = 0; line < count; line++)
            reset_line(grid, line);
        for (int32_t line = 0; line < start; line++)
            pd_vt_storage_swap(&grid->raw, line, line + count);
    } else {
        for (int32_t line = end - 1; line >= start + count; line--)
            pd_vt_storage_swap(&grid->raw, line, line - count);
        for (int32_t line = start + count - 1; line >= start; line--)
            reset_line(grid, line);
    }
}

void pd_vt_grid_scroll_up(pd_vt_grid *grid, int32_t start, int32_t end, size_t positions) {
    int32_t count = (int32_t)positions;
    if ((int64_t)end - start <= (int64_t)positions && start != 0) {
        for (int32_t line = start; line < end; line++)
            reset_line(grid, line);
        return;
    }
    if (grid->display_offset != 0)
        grid->display_offset = min_size(grid->display_offset + positions, grid->max_scroll_limit);
    if (start == 0) {
        increase_scroll_limit(grid, positions);
        storage_rotate(&grid->raw, -(int64_t)positions);
        int32_t screen_lines = (int32_t)grid->lines;
        for (int32_t line = screen_lines - 1; line >= end; line--)
            pd_vt_storage_swap(&grid->raw, line, line - count);
    } else {
        for (int32_t line = start; line < end - count; line++)
            pd_vt_storage_swap(&grid->raw, line, line + count);
    }
    for (int32_t line = end - count; line < end; line++)
        reset_line(grid, line);
}

void pd_vt_grid_clear_viewport(pd_vt_grid *grid) {
    pd_vt_point end = {(int32_t)grid->lines - 1, (uint32_t)grid->columns};
    pd_vt_iter iter = pd_vt_grid_iter_from(grid, end);
    while (pd_vt_iter_prev(&iter)) {
        if (!pd_vt_cell_is_empty(pd_vt_grid_cell(grid, iter.point)) || iter.point.line < 0)
            break;
    }
    size_t positions = (size_t)(iter.point.line + 1);
    pd_vt_grid_scroll_up(grid, 0, (int32_t)grid->lines, positions);
    for (size_t line = 0; line < grid->lines - positions; line++)
        reset_line(grid, (int32_t)line);
}

void pd_vt_grid_clear_history(pd_vt_grid *grid) {
    storage_shrink_lines(&grid->raw, pd_vt_grid_history_size(grid));
    grid->display_offset = 0;
}

void pd_vt_grid_reset(pd_vt_grid *grid) {
    pd_vt_grid_clear_history(grid);
    pd_vt_cursor_reset(&grid->saved_cursor);
    pd_vt_cursor_reset(&grid->cursor);
    grid->display_offset = 0;
    for (int32_t line = pd_vt_grid_topmost_line(grid); line < (int32_t)grid->lines; line++)
        reset_line(grid, line);
}

void pd_vt_grid_reset_region(pd_vt_grid *grid, int32_t start, int32_t end) {
    for (int32_t line = start; line < end; line++)
        reset_line(grid, line);
}

/* ---- points and iteration -------------------------------------------------------------- */

pd_vt_point pd_vt_point_grid_clamp(const pd_vt_grid *grid, pd_vt_point point, pd_vt_boundary boundary) {
    size_t last_column = pd_vt_grid_last_column(grid);
    if (point.column > last_column)
        point.column = (uint32_t)last_column;
    int32_t topmost = pd_vt_grid_topmost_line(grid);
    int32_t bottommost = pd_vt_grid_bottommost_line(grid);
    switch (boundary) {
    case PD_VT_BOUNDARY_CURSOR:
        if (point.line < 0)
            return (pd_vt_point){0, 0};
        if (point.line > bottommost)
            return (pd_vt_point){bottommost, (uint32_t)last_column};
        return point;
    case PD_VT_BOUNDARY_GRID:
        if (point.line < topmost)
            return (pd_vt_point){topmost, 0};
        if (point.line > bottommost)
            return (pd_vt_point){bottommost, (uint32_t)last_column};
        return point;
    case PD_VT_BOUNDARY_NONE: {
        int32_t screen_lines = (int32_t)grid->lines;
        int32_t total = (int32_t)pd_vt_grid_total_lines(grid);
        if (total == 0)
            return point;
        if (point.line >= screen_lines)
            point.line = topmost + (point.line - screen_lines) % total;
        else
            point.line = bottommost + (point.line - screen_lines + 1) % total;
        return point;
    }
    }
    return point;
}

pd_vt_point pd_vt_point_sub(const pd_vt_grid *grid, pd_vt_point point, pd_vt_boundary boundary, size_t rhs) {
    size_t cols = grid->columns;
    size_t numerator = rhs + cols - 1;
    size_t line_changes = (numerator > point.column ? numerator - point.column : 0) / cols;
    point.line -= (int32_t)line_changes;
    point.column = (uint32_t)((cols + point.column - rhs % cols) % cols);
    return pd_vt_point_grid_clamp(grid, point, boundary);
}

pd_vt_point pd_vt_point_add(const pd_vt_grid *grid, pd_vt_point point, pd_vt_boundary boundary, size_t rhs) {
    size_t cols = grid->columns;
    point.line += (int32_t)((rhs + point.column) / cols);
    point.column = (uint32_t)((point.column + rhs) % cols);
    return pd_vt_point_grid_clamp(grid, point, boundary);
}

pd_vt_iter pd_vt_grid_iter_from(const pd_vt_grid *grid, pd_vt_point point) {
    pd_vt_iter iter = {grid, point, {pd_vt_grid_bottommost_line(grid), (uint32_t)pd_vt_grid_last_column(grid)}};
    return iter;
}

bool pd_vt_iter_next(pd_vt_iter *iter) {
    if (pd_vt_point_cmp(iter->point, iter->end) >= 0)
        return false;
    if (iter->point.column >= pd_vt_grid_last_column(iter->grid)) {
        iter->point.column = 0;
        iter->point.line++;
    } else {
        iter->point.column++;
    }
    return true;
}

bool pd_vt_iter_prev(pd_vt_iter *iter) {
    pd_vt_point top = {pd_vt_grid_topmost_line(iter->grid), 0};
    if (pd_vt_point_cmp(iter->point, top) <= 0)
        return false;
    if (iter->point.column == 0) {
        iter->point.column = (uint32_t)pd_vt_grid_last_column(iter->grid);
        iter->point.line--;
    } else {
        iter->point.column--;
    }
    return true;
}

/* ---- resize (grid/resize.rs) ------------------------------------------------------------ */

static void grow_lines(pd_vt_grid *grid, size_t target) {
    size_t lines_added = target - grid->lines;
    storage_grow_visible_lines(&grid->raw, target);
    grid->lines = target;
    size_t history_size = pd_vt_grid_history_size(grid);
    size_t from_history = min_size(history_size, lines_added);
    if (from_history != lines_added) {
        size_t delta = lines_added - from_history;
        pd_vt_grid_scroll_up(grid, 0, (int32_t)target, delta);
    }
    grid->saved_cursor.point.line += (int32_t)from_history;
    grid->cursor.point.line += (int32_t)from_history;
    grid->display_offset = grid->display_offset > lines_added ? grid->display_offset - lines_added : 0;
    decrease_scroll_limit(grid, lines_added);
}

static void shrink_lines(pd_vt_grid *grid, size_t target) {
    int64_t needed = (int64_t)grid->cursor.point.line + 1 - (int64_t)target;
    size_t required_scrolling = needed > 0 ? (size_t)needed : 0;
    if (required_scrolling > 0) {
        pd_vt_grid_scroll_up(grid, 0, (int32_t)grid->lines, required_scrolling);
        if (grid->cursor.point.line > (int32_t)target - 1)
            grid->cursor.point.line = (int32_t)target - 1;
    }
    if (grid->saved_cursor.point.line > (int32_t)target - 1)
        grid->saved_cursor.point.line = (int32_t)target - 1;
    storage_rotate(&grid->raw, (int64_t)(grid->lines - target));
    storage_shrink_visible_lines(&grid->raw, target);
    grid->lines = target;
}

static size_t cursor_buffer_line(const pd_vt_grid *grid) {
    return grid->lines - (size_t)grid->cursor.point.line - 1;
}

static bool should_reflow(const pd_vt_row *row, bool reflow, size_t columns) {
    size_t len = row->len;
    return reflow && len > 0 && len < columns && (row->inner[len - 1].flags & PD_VT_WRAPLINE);
}

static void grow_columns(pd_vt_grid *grid, bool reflow, size_t columns) {
    grid->columns = columns;
    rows reversed = {0};
    size_t cursor_line_delta = 0;

    if (grid->cursor.input_needs_wrap && reflow) {
        grid->cursor.input_needs_wrap = false;
        grid->cursor.point.column += 1;
    }

    rows all = storage_take_all(&grid->raw);
    for (size_t i = all.len; i-- > 0;) {
        pd_vt_row row = all.items[i];
        pd_vt_row *last_row = reversed.len ? &reversed.items[reversed.len - 1] : NULL;
        if (!last_row || !should_reflow(last_row, reflow, columns)) {
            rows_push(&reversed, row);
            continue;
        }

        pd_vt_cell *last_cell = row_last_mut(last_row);
        if (last_cell)
            last_cell->flags &= (uint16_t)~PD_VT_WRAPLINE;

        size_t last_len = last_row->len;
        if (last_len >= 1 && (last_row->inner[last_len - 1].flags & PD_VT_LEADING_WIDE_CHAR_SPACER)) {
            bool dropped;
            cells tail = row_shrink(last_row, last_len - 1, &dropped);
            cells_free(&tail);
            last_len -= 1;
        }

        size_t num_wrapped = columns - last_len;
        size_t len = min_size(row.len, num_wrapped);

        cells moved;
        if (len > 0 && (row.inner[len - 1].flags & PD_VT_WIDE_CHAR)) {
            num_wrapped -= 1;
            moved = row_front_split_off(&row, len - 1);
            pd_vt_cell spacer = pd_vt_cell_default();
            spacer.flags |= PD_VT_LEADING_WIDE_CHAR_SPACER;
            cells_push(&moved, spacer);
        } else {
            moved = row_front_split_off(&row, len);
        }
        row_append(last_row, &moved);

        size_t buffer_line = cursor_buffer_line(grid);
        if (i == buffer_line && reflow) {
            pd_vt_point target = pd_vt_point_sub(grid, grid->cursor.point, PD_VT_BOUNDARY_CURSOR, num_wrapped);
            if (target.column == 0 && pd_vt_row_is_clear(&row)) {
                grid->cursor.input_needs_wrap = true;
                target = pd_vt_point_sub(grid, target, PD_VT_BOUNDARY_CURSOR, 1);
            }
            grid->cursor.point.column = target.column;
            int32_t line_delta = grid->cursor.point.line - target.line;
            if (line_delta != 0 && pd_vt_row_is_clear(&row)) {
                pd_vt_row_free(&row);
                continue;
            }
            cursor_line_delta += (size_t)line_delta;
        } else if (pd_vt_row_is_clear(&row)) {
            if (i < grid->display_offset)
                grid->display_offset = grid->display_offset ? grid->display_offset - 1 : 0;
            if (i < buffer_line)
                grid->cursor.point.line += 1;
            pd_vt_row_free(&row);
            continue;
        }

        last_cell = row_last_mut(last_row);
        if (last_cell)
            last_cell->flags |= PD_VT_WRAPLINE;
        rows_push(&reversed, row);
    }
    free(all.items);

    if (reversed.len < grid->lines) {
        int32_t delta = (int32_t)(grid->lines - reversed.len);
        grid->cursor.point.line = grid->cursor.point.line - delta < 0 ? 0 : grid->cursor.point.line - delta;
        while (reversed.len < grid->lines) {
            pd_vt_row row;
            pd_vt_row_init(&row, columns);
            rows_push(&reversed, row);
        }
    }

    if (cursor_line_delta != 0) {
        size_t buffer_line = cursor_buffer_line(grid);
        size_t available = min_size(buffer_line, reversed.len - grid->lines);
        size_t overflow = cursor_line_delta > available ? cursor_line_delta - available : 0;
        size_t keep = reversed.len + overflow - cursor_line_delta;
        while (reversed.len > keep)
            pd_vt_row_free(&reversed.items[--reversed.len]);
        int32_t line = grid->cursor.point.line - (int32_t)overflow;
        grid->cursor.point.line = line < 0 ? 0 : line;
    }

    rows new_raw = {0};
    new_raw.items = xrealloc(NULL, (reversed.len ? reversed.len : 1) * sizeof(pd_vt_row));
    new_raw.cap = reversed.len ? reversed.len : 1;
    for (size_t index = reversed.len; index-- > 0;) {
        pd_vt_row row = reversed.items[index];
        if (row.len < columns)
            row_grow(&row, columns);
        new_raw.items[new_raw.len++] = row;
    }
    free(reversed.items);
    storage_replace_inner(&grid->raw, new_raw);
    grid->display_offset = min_size(grid->display_offset, pd_vt_grid_history_size(grid));
}

static void shrink_columns(pd_vt_grid *grid, bool reflow, size_t columns) {
    grid->columns = columns;

    if (grid->cursor.input_needs_wrap && reflow) {
        grid->cursor.input_needs_wrap = false;
        grid->cursor.point.column += 1;
    }

    rows new_raw = {0};
    bool has_buffered = false;
    cells buffered = {0};

    rows all = storage_take_all(&grid->raw);
    for (size_t i = all.len; i-- > 0;) {
        pd_vt_row row = all.items[i];
        if (has_buffered) {
            has_buffered = false;
            if (i == cursor_buffer_line(grid))
                grid->cursor.point.column += (uint32_t)buffered.len;
            row_append_front(&row, &buffered);
        }

        for (;;) {
            bool has_tail;
            cells wrapped = row_shrink(&row, columns, &has_tail);
            if (!(has_tail && reflow)) {
                cells_free(&wrapped);
                if (reflow && i == cursor_buffer_line(grid) && grid->cursor.point.column > columns) {
                    wrapped = (cells){0};
                } else {
                    rows_push(&new_raw, row);
                    break;
                }
            }

            /* Deviation: on a one-column grid alacritty moves the wide
             * character to the next row forever (grid/resize.rs:290, an
             * endless loop that allocates rows until memory runs out). Here
             * it stays in the single column. */
            if (columns > 1 && row.len >= columns && (row.inner[columns - 1].flags & PD_VT_WIDE_CHAR)) {
                pd_vt_cell spacer = pd_vt_cell_default();
                spacer.flags |= PD_VT_LEADING_WIDE_CHAR_SPACER;
                pd_vt_cell *slot = pd_vt_row_mut(&row, columns - 1);
                pd_vt_cell wide_char = *slot;
                *slot = spacer;
                cells_insert_front(&wrapped, wide_char);
            }

            size_t len = wrapped.len;
            if (len > 0 && (wrapped.items[len - 1].flags & PD_VT_LEADING_WIDE_CHAR_SPACER)) {
                if (len == 1) {
                    pd_vt_row_mut(&row, columns - 1)->flags |= PD_VT_WRAPLINE;
                    rows_push(&new_raw, row);
                    cells_free(&wrapped);
                    break;
                }
                wrapped.items[len - 2].flags |= PD_VT_WRAPLINE;
                cells_truncate(&wrapped, len - 1);
            }

            rows_push(&new_raw, row);
            pd_vt_cell *last = row_last_mut(&new_raw.items[new_raw.len - 1]);
            if (last)
                last->flags |= PD_VT_WRAPLINE;

            if (wrapped.len > 0 && (wrapped.items[wrapped.len - 1].flags & PD_VT_WRAPLINE) && i >= 1 &&
                wrapped.len < columns) {
                wrapped.items[wrapped.len - 1].flags &= (uint16_t)~PD_VT_WRAPLINE;
                buffered = wrapped;
                has_buffered = true;
                break;
            }

            size_t buffer_line = cursor_buffer_line(grid);
            if ((i == buffer_line && grid->cursor.point.column < columns) || i < buffer_line)
                grid->cursor.point.line = grid->cursor.point.line - 1 < 0 ? 0 : grid->cursor.point.line - 1;
            if (i == buffer_line && grid->cursor.point.column >= columns)
                grid->cursor.point.column -= (uint32_t)columns;

            size_t occ = wrapped.len;
            if (occ < columns)
                cells_resize_default(&wrapped, columns);
            row = (pd_vt_row){wrapped.items, wrapped.len, wrapped.cap, occ};

            if (i < grid->display_offset)
                grid->display_offset += 1;
        }
    }
    free(all.items);
    if (has_buffered)
        cells_free(&buffered);

    /* reversed = new_raw reversed, truncated to max_scroll_limit + lines */
    size_t keep = min_size(new_raw.len, grid->max_scroll_limit + grid->lines);
    rows reversed = {0};
    reversed.items = xrealloc(NULL, (keep ? keep : 1) * sizeof(pd_vt_row));
    reversed.cap = keep ? keep : 1;
    for (size_t index = 0; index < new_raw.len; index++) {
        pd_vt_row *row = &new_raw.items[new_raw.len - 1 - index];
        if (index < keep)
            reversed.items[reversed.len++] = *row;
        else
            pd_vt_row_free(row);
    }
    free(new_raw.items);
    storage_replace_inner(&grid->raw, reversed);

    grid->display_offset = min_size(grid->display_offset, pd_vt_grid_history_size(grid));

    if (!reflow) {
        if (grid->cursor.point.column > columns - 1)
            grid->cursor.point.column = (uint32_t)(columns - 1);
    } else if (grid->cursor.point.column == columns &&
               !(pd_vt_grid_row(grid, grid->cursor.point.line)->inner[columns - 1].flags & PD_VT_WRAPLINE)) {
        grid->cursor.input_needs_wrap = true;
        grid->cursor.point.column -= 1;
    } else {
        grid->cursor.point = pd_vt_point_grid_clamp(grid, grid->cursor.point, PD_VT_BOUNDARY_CURSOR);
    }

    if (grid->saved_cursor.point.column > columns - 1)
        grid->saved_cursor.point.column = (uint32_t)(columns - 1);
}

void pd_vt_grid_resize(pd_vt_grid *grid, bool reflow, size_t lines, size_t columns) {
    /* mem::take(&mut self.cursor.template) */
    pd_vt_cell template_cell = grid->cursor.template_cell;
    grid->cursor.template_cell = pd_vt_cell_default();

    if (grid->lines < lines)
        grow_lines(grid, lines);
    else if (grid->lines > lines)
        shrink_lines(grid, lines);

    if (grid->columns < columns)
        grow_columns(grid, reflow, columns);
    else if (grid->columns > columns)
        shrink_columns(grid, reflow, columns);

    pd_vt_cell_drop(&grid->cursor.template_cell);
    grid->cursor.template_cell = template_cell;
}

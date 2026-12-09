/* Painting, keys and pastes of the `Terminal` element: the C port of
 * crates/pam-desktop-ui/src/terminal.rs (`Theme`, `parse_palette`,
 * `Palette`, `paint_grid`, `flush_run`, `encode_key`, `paste_bytes`,
 * `grid_size`). Float arithmetic follows the Rust expressions operation by
 * operation, in single precision and without contraction, so the commands
 * come out bit for bit the same. */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

#include "terminal_internal.h"

#include <math.h>
#include <stdio.h>

static const uint32_t DEFAULT_PALETTE[16] = {
    0x282C34, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xABB2BF,
    0x5C6370, 0xF0828B, 0xB5E08F, 0xF2D08F, 0x82C1F5, 0xD99BE8, 0x7CCFD9, 0xFFFFFF,
};

pd_vt_rgba pd_vt_rgba_from_argb(uint32_t argb) {
    pd_vt_rgba color = {(uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, (uint8_t)(argb >> 24)};
    return color;
}

uint32_t pd_vt_rgba_to_argb(pd_vt_rgba color) {
    return ((uint32_t)color.a << 24) | ((uint32_t)color.r << 16) | ((uint32_t)color.g << 8) | color.b;
}

static pd_vt_rgba rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    pd_vt_rgba color = {r, g, b, a};
    return color;
}

static bool rgba_eq(pd_vt_rgba a, pd_vt_rgba b) { return pd_vt_rgba_to_argb(a) == pd_vt_rgba_to_argb(b); }

void pd_vt_theme_default(pd_vt_theme *theme) {
    theme->background = pd_vt_rgba_from_argb(PD_VT_DEFAULT_BACKGROUND);
    theme->foreground = pd_vt_rgba_from_argb(PD_VT_DEFAULT_FOREGROUND);
    theme->cursor = pd_vt_rgba_from_argb(PD_VT_DEFAULT_CURSOR);
    theme->selection = pd_vt_rgba_from_argb(PD_VT_DEFAULT_SELECTION);
    for (size_t index = 0; index < 16; index++)
        theme->palette[index] = pd_vt_rgba_from_argb(0xFF000000u | DEFAULT_PALETTE[index]);
}

/* ---- UTF-8 helpers (input is valid UTF-8) ------------------------------------------------ */

static size_t utf8_decode(const uint8_t *s, size_t len, uint32_t *c) {
    uint8_t first = s[0];
    size_t n = first < 0x80 ? 1 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
    if (n > len)
        n = len;
    if (n == 1)
        *c = first;
    else if (n == 2)
        *c = ((uint32_t)(first & 0x1F) << 6) | (s[1] & 0x3F);
    else if (n == 3)
        *c = ((uint32_t)(first & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    else
        *c = ((uint32_t)(first & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) |
             (s[3] & 0x3F);
    return n;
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

static bool is_rust_whitespace(uint32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

/* The byte length of `text` without trailing white space (str::trim_end). */
static size_t trim_end_len(const char *text, size_t len) {
    while (len > 0) {
        size_t start = len - 1;
        while (start > 0 && ((uint8_t)text[start] & 0xC0) == 0x80)
            start--;
        uint32_t c;
        utf8_decode((const uint8_t *)text + start, len - start, &c);
        if (!is_rust_whitespace(c))
            break;
        len = start;
    }
    return len;
}

/* ---- palette ------------------------------------------------------------------------------- */

static bool parse_hex(const char *text, size_t len, pd_vt_rgba *out) {
    if (len == 0 || text[0] != '#')
        return false;
    const char *hex = text + 1;
    size_t n = len - 1;
    uint64_t value = 0;
    for (size_t i = 0; i < n; i++) {
        char c = hex[i];
        unsigned digit;
        if (c >= '0' && c <= '9')
            digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = (unsigned)(c - 'A' + 10);
        else
            return false;
        value = value * 16 + digit;
        if (value > 0xFFFFFFFFu)
            return false; /* u32 overflow */
    }
    if (n == 0)
        return false;
    uint32_t v = (uint32_t)value;
    if (n == 3) {
        uint32_t r = (v >> 8) & 0xF, g = (v >> 4) & 0xF, b = v & 0xF;
        *out = pd_vt_rgba_from_argb(0xFF000000u | ((r * 0x11) << 16) | ((g * 0x11) << 8) | (b * 0x11));
        return true;
    }
    if (n == 6) {
        *out = pd_vt_rgba_from_argb(0xFF000000u | v);
        return true;
    }
    if (n == 8) {
        *out = pd_vt_rgba_from_argb(v);
        return true;
    }
    return false;
}

void pd_vt_parse_palette(const char *text, size_t len, pd_vt_rgba palette[16]) {
    pd_vt_theme theme;
    pd_vt_theme_default(&theme);
    memcpy(palette, theme.palette, sizeof theme.palette);
    size_t start = 0, index = 0;
    for (size_t i = 0; i <= len && index < 16; i++) {
        if (i < len && text[i] != ',')
            continue;
        /* entry.trim() */
        size_t a = start, b = i;
        while (a < b) {
            uint32_t c;
            size_t n = utf8_decode((const uint8_t *)text + a, b - a, &c);
            if (!is_rust_whitespace(c))
                break;
            a += n;
        }
        b = a + trim_end_len(text + a, b - a);
        pd_vt_rgba color;
        if (parse_hex(text + a, b - a, &color))
            palette[index] = color;
        index++;
        start = i + 1;
    }
}

static pd_vt_rgba dim(pd_vt_rgba color) {
    return rgba((uint8_t)((uint32_t)color.r * 2 / 3), (uint8_t)((uint32_t)color.g * 2 / 3),
                (uint8_t)((uint32_t)color.b * 2 / 3), color.a);
}

static pd_vt_rgba indexed(uint8_t index) {
    if (index >= 16 && index <= 231) {
        uint8_t i = (uint8_t)(index - 16);
        uint8_t values[3] = {(uint8_t)(i / 36), (uint8_t)((i / 6) % 6), (uint8_t)(i % 6)};
        uint8_t levels[3];
        for (int k = 0; k < 3; k++)
            levels[k] = values[k] == 0 ? 0 : (uint8_t)(55 + values[k] * 40);
        return rgba(levels[0], levels[1], levels[2], 255);
    }
    if (index >= 232) {
        uint8_t gray = (uint8_t)(8 + (index - 232) * 10);
        return rgba(gray, gray, gray, 255);
    }
    return rgba(0, 0, 0, 255);
}

static pd_vt_rgba palette_index(const pd_vt *term, const pd_vt_theme *theme, size_t index) {
    uint8_t rgb[3];
    if (pd_vt_remote_color(term, index, rgb))
        return rgba(rgb[0], rgb[1], rgb[2], 255);
    if (index < 16)
        return theme->palette[index];
    if (index < 256)
        return indexed((uint8_t)index);
    if (index == 257)
        return theme->background;
    if (index == 258)
        return theme->cursor;
    return theme->foreground;
}

static pd_vt_rgba resolve(const pd_vt *term, const pd_vt_theme *theme, pd_vt_color color, bool bold) {
    uint32_t value = PD_VT_COLOR_VALUE(color);
    switch (PD_VT_COLOR_TAG(color)) {
    case PD_VT_TAG_SPEC:
        return rgba((uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value, 255);
    case PD_VT_TAG_INDEXED:
        if (bold && value < 8)
            return palette_index(term, theme, value + 8);
        return palette_index(term, theme, value);
    default:
        if (value < 8 && bold)
            return palette_index(term, theme, value + 8);
        if (value < 16)
            return palette_index(term, theme, value);
        if (value == PD_VT_FOREGROUND || value == PD_VT_BRIGHT_FOREGROUND)
            return palette_index(term, theme, 256);
        if (value == PD_VT_BACKGROUND)
            return palette_index(term, theme, 257);
        if (value == PD_VT_CURSOR_COLOR)
            return palette_index(term, theme, 258);
        if (value == PD_VT_DIM_FOREGROUND)
            return dim(palette_index(term, theme, 256));
        if (value >= 259 && value <= 266)
            return dim(palette_index(term, theme, value - 259));
        return palette_index(term, theme, 256);
    }
}

static void cell_colors(const pd_vt *term, const pd_vt_theme *theme, const pd_vt_cell *cell, pd_vt_rgba *fg,
                        pd_vt_rgba *bg) {
    bool bold = (cell->flags & PD_VT_BOLD) != 0;
    pd_vt_rgba foreground = resolve(term, theme, cell->fg, bold);
    pd_vt_rgba background = resolve(term, theme, cell->bg, false);
    if (cell->flags & PD_VT_DIM)
        foreground = dim(foreground);
    if (cell->flags & PD_VT_INVERSE) {
        pd_vt_rgba tmp = foreground;
        foreground = background;
        background = tmp;
    }
    if (cell->flags & PD_VT_HIDDEN)
        foreground = background;
    *fg = foreground;
    *bg = background;
}

/* ---- draw lists ---------------------------------------------------------------------------- */

void pd_vt_draws_clear(pd_vt_draws *draws) {
    for (size_t index = 0; index < draws->len; index++)
        free(draws->items[index].text);
    draws->len = 0;
}

void pd_vt_draws_free(pd_vt_draws *draws) {
    pd_vt_draws_clear(draws);
    free(draws->items);
    draws->items = NULL;
    draws->cap = 0;
}

static pd_vt_draw *draws_push(pd_vt_draws *draws) {
    if (draws->len == draws->cap) {
        size_t cap = draws->cap ? draws->cap * 2 : 64;
        pd_vt_draw *grown = realloc(draws->items, cap * sizeof *grown);
        if (!grown)
            return NULL;
        draws->items = grown;
        draws->cap = cap;
    }
    pd_vt_draw *draw = &draws->items[draws->len++];
    memset(draw, 0, sizeof *draw);
    return draw;
}

bool pd_vt_draws_rect(pd_vt_draws *draws, float x, float y, float width, float height, pd_vt_rgba color) {
    pd_vt_draw *draw = draws_push(draws);
    if (!draw)
        return false;
    draw->kind = PD_VT_DRAW_RECT;
    draw->x = x;
    draw->y = y;
    draw->width = width;
    draw->height = height;
    draw->radius = 0.0f;
    draw->color = color;
    return true;
}

/* ---- paint_grid ---------------------------------------------------------------------------- */

typedef struct run {
    bool open;
    char *text;
    size_t len, cap;
    size_t column;
    pd_vt_rgba color;
    bool bold, italic;
} run;

static bool run_push(run *r, const char *bytes, size_t len) {
    if (r->len + len > r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 64;
        while (cap < r->len + len)
            cap *= 2;
        char *grown = realloc(r->text, cap);
        if (!grown)
            return false;
        r->text = grown;
        r->cap = cap;
    }
    memcpy(r->text + r->len, bytes, len);
    r->len += len;
    return true;
}

static bool flush_run(run *r, float x, float row_y, const pd_vt_look *look, pd_vt_draws *draws) {
    if (!r->open)
        return true;
    r->open = false;
    size_t len = trim_end_len(r->text, r->len);
    r->len = 0;
    if (len == 0)
        return true;
    pd_vt_draw *draw = draws_push(draws);
    if (!draw)
        return false;
    draw->kind = PD_VT_DRAW_TEXT;
    draw->text = malloc(len + 1);
    if (!draw->text) {
        draws->len--;
        return false;
    }
    memcpy(draw->text, r->text, len);
    draw->text[len] = 0;
    draw->text_len = len;
    draw->baseline_x = x + (float)r->column * look->cell_width;
    draw->baseline_y = row_y + look->baseline;
    draw->weight = r->bold ? 700 : 400;
    draw->italic = r->italic;
    draw->color = r->color;
    return true;
}

static bool open_run(run *r, size_t column, pd_vt_rgba color, bool bold, bool italic) {
    r->open = true;
    r->len = 0;
    r->column = column;
    r->color = color;
    r->bold = bold;
    r->italic = italic;
    return true;
}

static bool push_rect(pd_vt_draws *draws, float x, float y, float width, float height, pd_vt_rgba color) {
    return pd_vt_draws_rect(draws, x, y, width, height, color);
}

bool pd_vt_paint_grid(const pd_vt *term, const pd_vt_look *look, pd_vt_draws *draws) {
    const pd_vt_grid *grid = &term->grid;
    const pd_vt_theme *theme = look->theme;
    float cw = look->cell_width, ch = look->cell_height;
    int32_t offset = (int32_t)grid->display_offset;
    size_t rows = grid->lines, cols = grid->columns;
    pd_vt_range selection;
    bool has_selection = pd_vt_selection_range(term, &selection);
    pd_vt_point cursor = grid->cursor.point;
    pd_vt_cursor_style style = pd_vt_get_cursor_style(term);
    bool show_cursor = (term->mode & PD_VT_MODE_SHOW_CURSOR) && style.shape != PD_VT_CURSOR_HIDDEN;
    bool ok = true;

    pd_vt_rgba *colors = malloc((cols ? cols : 1) * sizeof *colors);
    if (!colors)
        return false;
    run r = {0};

    for (size_t row = 0; row < rows && ok; row++) {
        int32_t line = (int32_t)row - offset;
        float y = look->origin_y + (float)row * ch;
        const pd_vt_row *grid_row = pd_vt_grid_row_const(grid, line);

        bool has_background = false;
        size_t bg_start = 0;
        pd_vt_rgba bg_color = {0, 0, 0, 0};
        for (size_t column = 0; column < cols && ok; column++) {
            const pd_vt_cell *cell = &grid_row->inner[column];
            pd_vt_rgba foreground, back;
            cell_colors(term, theme, cell, &foreground, &back);
            pd_vt_point point = {line, (uint32_t)column};
            if (has_selection && pd_vt_range_contains(&selection, point))
                back = theme->selection;
            colors[column] = foreground;
            if (has_background && rgba_eq(bg_color, back))
                continue;
            if (has_background && !rgba_eq(bg_color, theme->background))
                ok = push_rect(draws, look->origin_x + (float)bg_start * cw, y, (float)(column - bg_start) * cw, ch,
                               bg_color);
            has_background = true;
            bg_start = column;
            bg_color = back;
        }
        if (ok && has_background && !rgba_eq(bg_color, theme->background))
            ok = push_rect(draws, look->origin_x + (float)bg_start * cw, y, (float)(cols - bg_start) * cw, ch,
                           bg_color);

        r.open = false;
        for (size_t column = 0; column < cols && ok; column++) {
            const pd_vt_cell *cell = &grid_row->inner[column];
            uint16_t flags = cell->flags;
            if (flags & (PD_VT_WIDE_CHAR_SPACER | PD_VT_LEADING_WIDE_CHAR_SPACER)) {
                ok = flush_run(&r, look->origin_x, y, look, draws);
                continue;
            }
            pd_vt_rgba color = colors[column];
            bool bold = (flags & PD_VT_BOLD) != 0;
            bool italic = (flags & PD_VT_ITALIC) != 0;
            uint32_t character = cell->c;
            bool simple = character < 0x80 && cell->extra == NULL;
            if (simple) {
                bool same = r.open && rgba_eq(r.color, color) && r.bold == bold && r.italic == italic;
                if (!same) {
                    ok = flush_run(&r, look->origin_x, y, look, draws);
                    if (character != ' ')
                        open_run(&r, column, color, bold, italic);
                }
                if (ok && r.open) {
                    char c = (character < 0x20 || character == 0x7F) ? ' ' : (char)character;
                    ok = run_push(&r, &c, 1);
                }
            } else {
                ok = flush_run(&r, look->origin_x, y, look, draws);
                run single = {0};
                open_run(&single, column, color, bold, italic);
                char bytes[4];
                ok = ok && run_push(&single, bytes, utf8_encode(character, bytes));
                for (uint32_t index = 0; ok && index < pd_vt_cell_zerowidth_len(cell); index++)
                    ok = run_push(&single, bytes, utf8_encode(cell->extra->zerowidth[index], bytes));
                ok = ok && flush_run(&single, look->origin_x, y, look, draws);
                free(single.text);
            }
            if (ok && (flags & (PD_VT_ALL_UNDERLINES | PD_VT_STRIKEOUT))) {
                float width = ((flags & PD_VT_WIDE_CHAR) ? 2.0f : 1.0f) * cw;
                float x = look->origin_x + (float)column * cw;
                float thickness = fmaxf(look->font.size / 14.0f, 1.0f);
                if (flags & PD_VT_ALL_UNDERLINES) {
                    float underline_y = y + look->baseline + thickness * 1.5f;
                    ok = push_rect(draws, x, underline_y, width, thickness, color);
                }
                if (ok && (flags & PD_VT_STRIKEOUT))
                    ok = push_rect(draws, x, y + ch / 2.0f, width, thickness, color);
            }
        }
        if (ok)
            ok = flush_run(&r, look->origin_x, y, look, draws);
    }

    int32_t cursor_row = cursor.line + offset;
    if (ok && show_cursor && cursor_row >= 0 && cursor_row < (int32_t)rows) {
        size_t column = cursor.column < (cols ? cols - 1 : 0) ? cursor.column : (cols ? cols - 1 : 0);
        float x = look->origin_x + (float)column * cw;
        float y = look->origin_y + (float)cursor_row * ch;
        const pd_vt_cell *cell = &pd_vt_grid_row_const(grid, cursor.line)->inner[column];
        bool wide = (cell->flags & PD_VT_WIDE_CHAR) != 0;
        float width = cw * (wide ? 2.0f : 1.0f);
        float thin = fmaxf(cw / 8.0f, 1.0f);
        pd_vt_cursor_shape shape = style.shape;
        if (!look->focused || shape == PD_VT_CURSOR_HOLLOW_BLOCK) {
            ok = push_rect(draws, x, y, width, thin, theme->cursor) &&
                 push_rect(draws, x, y + ch - thin, width, thin, theme->cursor) &&
                 push_rect(draws, x, y, thin, ch, theme->cursor) &&
                 push_rect(draws, x + width - thin, y, thin, ch, theme->cursor);
        } else if (shape == PD_VT_CURSOR_UNDERLINE) {
            ok = push_rect(draws, x, y + ch - thin * 2.0f, width, thin * 2.0f, theme->cursor);
        } else if (shape == PD_VT_CURSOR_BEAM) {
            ok = push_rect(draws, x, y, thin * 2.0f, ch, theme->cursor);
        } else {
            ok = push_rect(draws, x, y, width, ch, theme->cursor);
            uint32_t character = cell->c;
            if (ok && character != ' ' && !(cell->flags & PD_VT_HIDDEN)) {
                run single = {0};
                open_run(&single, column, theme->background, (cell->flags & PD_VT_BOLD) != 0,
                         (cell->flags & PD_VT_ITALIC) != 0);
                char bytes[4];
                ok = run_push(&single, bytes, utf8_encode(character, bytes)) &&
                     flush_run(&single, look->origin_x, y, look, draws);
                free(single.text);
            }
        }
    }
    free(r.text);
    free(colors);
    return ok;
}

/* ---- keys, pastes, sizes ------------------------------------------------------------------------ */

static bool key_is(const char *key, size_t len, const char *name) {
    return strlen(name) == len && memcmp(key, name, len) == 0;
}

bool pd_vt_encode_key(const char *key, size_t key_len, pd_vt_modifiers modifiers, bool application_cursor,
                      uint8_t *out, size_t *out_len) {
    if (modifiers.meta)
        return false;
    unsigned parameter = 1 + (modifiers.shift ? 1 : 0) + 2 * (modifiers.alt ? 1 : 0) + 4 * (modifiers.control ? 1 : 0);
    bool modified = parameter > 1;
    char text[24];
    int n = -1;
    char letter = 0;
    int code = -1;
    bool alt_prefix = false;

    if (key_is(key, key_len, "Enter")) {
        text[0] = '\r';
        n = 1;
        alt_prefix = true;
    } else if (key_is(key, key_len, "Backspace")) {
        text[0] = modifiers.control ? 0x08 : 0x7f;
        n = 1;
        alt_prefix = true;
    } else if (key_is(key, key_len, "Tab") && modifiers.shift) {
        n = snprintf(text, sizeof text, "\x1b[Z");
    } else if (key_is(key, key_len, "Tab")) {
        text[0] = '\t';
        n = 1;
        alt_prefix = true;
    } else if (key_is(key, key_len, "Escape")) {
        text[0] = 0x1b;
        n = 1;
        alt_prefix = true;
    } else if (key_is(key, key_len, "ArrowUp")) {
        letter = 'A';
    } else if (key_is(key, key_len, "ArrowDown")) {
        letter = 'B';
    } else if (key_is(key, key_len, "ArrowRight")) {
        letter = 'C';
    } else if (key_is(key, key_len, "ArrowLeft")) {
        letter = 'D';
    } else if (key_is(key, key_len, "Home")) {
        letter = 'H';
    } else if (key_is(key, key_len, "End")) {
        letter = 'F';
    } else if (key_is(key, key_len, "Insert")) {
        code = 2;
    } else if (key_is(key, key_len, "Delete")) {
        code = 3;
    } else if (key_is(key, key_len, "PageUp")) {
        code = 5;
    } else if (key_is(key, key_len, "PageDown")) {
        code = 6;
    } else if (key_len == 2 && key[0] == 'F' && key[1] >= '1' && key[1] <= '4') {
        char f = (char)('P' + key[1] - '1');
        n = modified ? snprintf(text, sizeof text, "\x1b[1;%u%c", parameter, f) : snprintf(text, sizeof text, "\x1bO%c", f);
    } else if (key_is(key, key_len, "F5")) {
        code = 15;
    } else if (key_is(key, key_len, "F6")) {
        code = 17;
    } else if (key_is(key, key_len, "F7")) {
        code = 18;
    } else if (key_is(key, key_len, "F8")) {
        code = 19;
    } else if (key_is(key, key_len, "F9")) {
        code = 20;
    } else if (key_is(key, key_len, "F10")) {
        code = 21;
    } else if (key_is(key, key_len, "F11")) {
        code = 23;
    } else if (key_is(key, key_len, "F12")) {
        code = 24;
    } else {
        if (key_len == 0)
            return false;
        uint32_t character;
        size_t used = utf8_decode((const uint8_t *)key, key_len, &character);
        if (used != key_len)
            return false; /* a key name ("Shift", "Unidentified", …) */
        if (modifiers.control) {
            int control;
            if (character >= 'a' && character <= 'z')
                control = (int)(character - 'a' + 1);
            else if (character >= 'A' && character <= 'Z')
                control = (int)(character - 'A' + 1);
            else if (character == ' ' || character == '@' || character == '2')
                control = 0;
            else if (character == '[' || character == '3')
                control = 0x1b;
            else if (character == '\\' || character == '4')
                control = 0x1c;
            else if (character == ']' || character == '5')
                control = 0x1d;
            else if (character == '^' || character == '6')
                control = 0x1e;
            else if (character == '_' || character == '-' || character == '7')
                control = 0x1f;
            else if (character == '?' || character == '8')
                control = 0x7f;
            else
                return false;
            text[0] = (char)control;
            n = 1;
        } else {
            n = (int)utf8_encode(character, text);
        }
        alt_prefix = true;
    }

    if (letter) {
        if (modified)
            n = snprintf(text, sizeof text, "\x1b[1;%u%c", parameter, letter);
        else if (application_cursor)
            n = snprintf(text, sizeof text, "\x1bO%c", letter);
        else
            n = snprintf(text, sizeof text, "\x1b[%c", letter);
    } else if (code >= 0) {
        if (modified)
            n = snprintf(text, sizeof text, "\x1b[%d;%u~", code, parameter);
        else
            n = snprintf(text, sizeof text, "\x1b[%d~", code);
    }
    if (n < 0)
        return false;
    size_t len = 0;
    if (alt_prefix && modifiers.alt)
        out[len++] = 0x1b;
    memcpy(out + len, text, (size_t)n);
    *out_len = len + (size_t)n;
    return true;
}

uint8_t *pd_vt_paste_bytes(const char *text, size_t len, bool bracketed, size_t *out_len) {
    size_t cut = len < PD_VT_MAX_PASTE ? len : PD_VT_MAX_PASTE;
    while (cut > 0 && cut < len && ((uint8_t)text[cut] & 0xC0) == 0x80)
        cut--;
    uint8_t *out = malloc(cut + 13);
    if (!out)
        return NULL;
    size_t n = 0;
    if (bracketed) {
        memcpy(out, "\x1b[200~", 6);
        n = 6;
    }
    /* .replace("\r\n", "\r").replace('\n', "\r") */
    size_t body = n;
    for (size_t i = 0; i < cut; i++) {
        if (text[i] == '\r' && i + 1 < cut && text[i + 1] == '\n') {
            out[n++] = '\r';
            i++;
        } else if (text[i] == '\n') {
            out[n++] = '\r';
        } else {
            out[n++] = (uint8_t)text[i];
        }
    }
    if (bracketed) {
        /* No ESC and no ETX inside the paste (alacritty's `paste`): the text
         * cannot write the end marker, so the shell keeps all of it in the
         * paste. Removing only "\x1b[201~" rebuilt the marker from
         * "\x1b[20\x1b[201~1~", and what followed ran as typed, Enter
         * included. ETX: some shells end the paste on ^C. */
        size_t w = body;
        for (size_t i = body; i < n; i++) {
            if (out[i] != 0x1b && out[i] != 0x03)
                out[w++] = out[i];
        }
        n = w;
        memcpy(out + n, "\x1b[201~", 6);
        n += 6;
    }
    *out_len = n;
    return out;
}

void pd_vt_grid_size(float width, float height, float cell_width, float cell_height, size_t *cols, size_t *rows) {
    if (cell_width <= 0.0f || cell_height <= 0.0f) {
        *cols = 1;
        *rows = 1;
        return;
    }
    float c = fmaxf(floorf((width / cell_width) + 0.001f), 1.0f);
    float r = fmaxf(floorf((height / cell_height) + 0.001f), 1.0f);
    *cols = c >= (float)PD_VT_MAX_COLS ? PD_VT_MAX_COLS : (size_t)c;
    *rows = r >= (float)PD_VT_MAX_ROWS ? PD_VT_MAX_ROWS : (size_t)r;
}

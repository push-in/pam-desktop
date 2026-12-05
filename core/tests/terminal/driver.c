/* The C side of the terminal parity proof: reads the same case files as
 * tests/terminal/recorder (the Rust side) and prints the same normalized
 * snapshots, events and paint commands, byte for byte.
 *
 *   terminal_driver <case>...
 *
 * The case format is described in tests/terminal/README.md. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_terminal.h"
#include "../../src/terminal_internal.h"

#define CELL_W 8.0f
#define CELL_H 16.0f
#define BASELINE 12.0f

/* ---- output -------------------------------------------------------------------------- */

typedef struct out_buf {
    char *data;
    size_t len, cap;
} out_buf;

static void out_bytes(out_buf *out, const char *bytes, size_t len) {
    if (out->len + len + 1 > out->cap) {
        size_t cap = out->cap ? out->cap * 2 : 4096;
        while (cap < out->len + len + 1)
            cap *= 2;
        out->data = realloc(out->data, cap);
        if (!out->data)
            abort();
        out->cap = cap;
    }
    memcpy(out->data + out->len, bytes, len);
    out->len += len;
    out->data[out->len] = 0;
}

static void out_str(out_buf *out, const char *text) { out_bytes(out, text, strlen(text)); }

static void out_fmt(out_buf *out, const char *format, ...) __attribute__((format(printf, 2, 3)));
#include <stdarg.h>
static void out_fmt(out_buf *out, const char *format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    if (n < 0)
        return;
    if ((size_t)n < sizeof buffer) {
        out_bytes(out, buffer, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    va_start(args, format);
    vsnprintf(big, (size_t)n + 1, format, args);
    va_end(args);
    out_bytes(out, big, (size_t)n);
    free(big);
}

static void out_quoted_bytes(out_buf *out, const uint8_t *data, size_t len) {
    out_str(out, "\"");
    for (size_t i = 0; i < len; i++) {
        uint8_t byte = data[i];
        if (byte >= 0x20 && byte < 0x7f && byte != '\\' && byte != '"')
            out_bytes(out, (const char *)&byte, 1);
        else
            out_fmt(out, "\\x%02x", byte);
    }
    out_str(out, "\"");
}

static void push_char(out_buf *out, uint32_t c) {
    if (c >= ' ' && c <= '~' && c != '\\' && c != '"' && c != '[' && c != ']' && c != '+') {
        char byte = (char)c;
        out_bytes(out, &byte, 1);
    } else {
        out_fmt(out, "\\u%x;", (unsigned)c);
    }
}

static size_t decode(const uint8_t *s, size_t len, uint32_t *c) {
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

/* string(): valid UTF-8 text, quoted; at most `max_chars` characters. */
static void out_string(out_buf *out, const char *text, size_t len, size_t max_chars) {
    out_str(out, "\"");
    size_t i = 0, count = 0;
    while (i < len && count < max_chars) {
        uint32_t c;
        i += decode((const uint8_t *)text + i, len - i, &c);
        push_char(out, c);
        count++;
    }
    out_str(out, "\"");
}

/* ---- the listener (terminal.rs `Listener`) ------------------------------------------------ */

typedef struct session {
    out_buf log;
    size_t cols, rows;
    pd_vt *term;
    bool focused;
} session;

static void listener(void *context, const pd_vt_event *event) {
    session *s = context;
    char reply[128];
    switch (event->kind) {
    case PD_VT_EVENT_PTY_WRITE:
        out_str(&s->log, "ev write ");
        out_quoted_bytes(&s->log, event->bytes, event->len);
        out_str(&s->log, "\n");
        break;
    case PD_VT_EVENT_TITLE:
        out_str(&s->log, "ev title ");
        out_string(&s->log, (const char *)event->bytes, event->len, 256);
        out_str(&s->log, "\n");
        break;
    case PD_VT_EVENT_RESET_TITLE: out_str(&s->log, "ev resettitle\n"); break;
    case PD_VT_EVENT_BELL: out_str(&s->log, "ev bell\n"); break;
    case PD_VT_EVENT_TEXT_AREA_SIZE_REQUEST: {
        size_t n = pd_vt_text_area_reply((uint16_t)s->rows, (uint16_t)s->cols, (uint16_t)CELL_W, (uint16_t)CELL_H,
                                         reply, sizeof reply);
        out_str(&s->log, "ev write ");
        out_quoted_bytes(&s->log, (const uint8_t *)reply, n);
        out_str(&s->log, "\n");
        break;
    }
    case PD_VT_EVENT_COLOR_REQUEST: {
        pd_vt_theme theme;
        pd_vt_theme_default(&theme);
        pd_vt_rgba color;
        if (event->index == 256)
            color = theme.foreground;
        else if (event->index == 257)
            color = theme.background;
        else if (event->index == 258)
            color = theme.cursor;
        else
            break;
        size_t n = pd_vt_color_reply(event, color.r, color.g, color.b, reply, sizeof reply);
        out_str(&s->log, "ev write ");
        out_quoted_bytes(&s->log, (const uint8_t *)reply, n);
        out_str(&s->log, "\n");
        break;
    }
    default: break;
    }
}

static void flush(session *s, out_buf *out) {
    out_bytes(out, s->log.data ? s->log.data : "", s->log.len);
    s->log.len = 0;
}

/* ---- snapshots -------------------------------------------------------------------------------- */

static void out_color(out_buf *out, pd_vt_color color) {
    uint32_t value = PD_VT_COLOR_VALUE(color);
    switch (PD_VT_COLOR_TAG(color)) {
    case PD_VT_TAG_SPEC: out_fmt(out, "#%06x", value); break;
    case PD_VT_TAG_INDEXED: out_fmt(out, "%u", value); break;
    default:
        if (value == PD_VT_FOREGROUND)
            out_str(out, "f");
        else if (value == PD_VT_BACKGROUND)
            out_str(out, "b");
        else if (value < 16)
            out_fmt(out, "%u", value);
        else
            out_fmt(out, "n%u", value);
        break;
    }
}

static void out_flags(out_buf *out, uint16_t flags) {
    static const struct {
        uint16_t flag;
        char letter;
    } letters[] = {
        {PD_VT_INVERSE, 'r'},   {PD_VT_BOLD, 'b'},          {PD_VT_ITALIC, 'i'},
        {PD_VT_UNDERLINE, 'u'}, {PD_VT_WIDE_CHAR, 'W'},     {PD_VT_WIDE_CHAR_SPACER, 'w'},
        {PD_VT_DIM, 'd'},       {PD_VT_HIDDEN, 'h'},        {PD_VT_STRIKEOUT, 's'},
        {PD_VT_LEADING_WIDE_CHAR_SPACER, 'l'}, {PD_VT_DOUBLE_UNDERLINE, 'U'}, {PD_VT_UNDERCURL, 'c'},
        {PD_VT_DOTTED_UNDERLINE, 'o'}, {PD_VT_DASHED_UNDERLINE, 'a'},
    };
    bool any = false;
    for (size_t i = 0; i < sizeof letters / sizeof letters[0]; i++) {
        if (flags & letters[i].flag) {
            out_bytes(out, &letters[i].letter, 1);
            any = true;
        }
    }
    if (!any)
        out_str(out, "-");
}

static bool is_blank(const pd_vt_cell *cell) {
    return cell->c == ' ' && cell->fg == PD_VT_NAMED(PD_VT_FOREGROUND) && cell->bg == PD_VT_NAMED(PD_VT_BACKGROUND) &&
           (cell->flags & ~PD_VT_WRAPLINE) == 0 && pd_vt_cell_zerowidth_len(cell) == 0;
}

static const char *shape_name(pd_vt_cursor_shape shape) {
    switch (shape) {
    case PD_VT_CURSOR_UNDERLINE: return "underline";
    case PD_VT_CURSOR_BEAM: return "beam";
    case PD_VT_CURSOR_HOLLOW_BLOCK: return "hollow";
    case PD_VT_CURSOR_HIDDEN: return "hidden";
    default: return "block";
    }
}

static void snapshot(const pd_vt *term, out_buf *out) {
    size_t cols = pd_vt_columns(term), rows = pd_vt_screen_lines(term), history = pd_vt_history_size(term);
    out_fmt(out, "snap %zux%zu history=%zu offset=%zu\n", cols, rows, history, pd_vt_display_offset(term));
    pd_vt_point cursor = pd_vt_cursor_point(term);
    pd_vt_cursor_style style = pd_vt_get_cursor_style(term);
    out_fmt(out, "cursor %d %u wrap=%d shape=%s blink=%d\n", (int)cursor.line, (unsigned)cursor.column,
            pd_vt_cursor_needs_wrap(term) ? 1 : 0, shape_name(style.shape), style.blinking ? 1 : 0);
    out_fmt(out, "mode %08x\n", pd_vt_mode(term));
    bool any = false;
    for (size_t index = 0; index < PD_VT_COLOR_COUNT; index++) {
        uint8_t rgb[3];
        if (pd_vt_remote_color(term, index, rgb)) {
            if (!any)
                out_str(out, "colors");
            any = true;
            out_fmt(out, " %zu=#%02x%02x%02x", index, rgb[0], rgb[1], rgb[2]);
        }
    }
    if (any)
        out_str(out, "\n");
    for (int32_t line = -(int32_t)history; line < (int32_t)rows; line++) {
        bool wrapped = (pd_vt_cell_at(term, line, cols - 1)->flags & PD_VT_WRAPLINE) != 0;
        size_t end = cols;
        while (end > 0 && is_blank(pd_vt_cell_at(term, line, end - 1)))
            end--;
        out_fmt(out, "l %d%s: ", (int)line, wrapped ? " w" : "");
        out_buf key = {0}, attr = {0};
        out_str(&attr, "f b -");
        for (size_t column = 0; column < end; column++) {
            const pd_vt_cell *cell = pd_vt_cell_at(term, line, column);
            key.len = 0;
            out_color(&key, cell->fg);
            out_str(&key, " ");
            out_color(&key, cell->bg);
            out_str(&key, " ");
            out_flags(&key, (uint16_t)(cell->flags & ~PD_VT_WRAPLINE));
            if (key.len != attr.len || memcmp(key.data, attr.data, key.len) != 0) {
                out_str(out, "[");
                out_bytes(out, key.data, key.len);
                out_str(out, "]");
                attr.len = 0;
                out_bytes(&attr, key.data, key.len);
            }
            push_char(out, cell->c);
            for (uint32_t i = 0; i < pd_vt_cell_zerowidth_len(cell); i++) {
                out_str(out, "+");
                push_char(out, cell->extra->zerowidth[i]);
            }
        }
        free(key.data);
        free(attr.data);
        out_str(out, "\n");
    }
    pd_vt_range range;
    if (pd_vt_selection_range(term, &range)) {
        size_t len = 0;
        char *text = pd_vt_selection_to_string(term, &len);
        out_fmt(out, "sel %d %u %d %u block=%d ", (int)range.start.line, (unsigned)range.start.column,
                (int)range.end.line, (unsigned)range.end.column, range.is_block ? 1 : 0);
        out_string(out, text ? text : "", text ? len : 0, (size_t)-1);
        out_str(out, "\n");
        free(text);
    } else {
        out_str(out, "sel none\n");
    }
}

static void out_hex_float(out_buf *out, float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    out_fmt(out, "%08x", bits);
}

static void print_draws(const pd_vt_draws *draws, const pd_vt_look *look, out_buf *out) {
    for (size_t i = 0; i < draws->len; i++) {
        const pd_vt_draw *draw = &draws->items[i];
        if (draw->kind == PD_VT_DRAW_RECT) {
            out_str(out, "rect ");
            out_hex_float(out, draw->x);
            out_str(out, " ");
            out_hex_float(out, draw->y);
            out_str(out, " ");
            out_hex_float(out, draw->width);
            out_str(out, " ");
            out_hex_float(out, draw->height);
            out_str(out, " ");
            out_hex_float(out, draw->radius);
            out_fmt(out, " #%08x\n", pd_vt_rgba_to_argb(draw->color));
        } else {
            out_str(out, "text ");
            out_string(out, draw->text, draw->text_len, (size_t)-1);
            out_str(out, " ");
            out_hex_float(out, draw->baseline_x);
            out_str(out, " ");
            out_hex_float(out, draw->baseline_y);
            out_str(out, " ");
            out_string(out, look->font.family, strlen(look->font.family), (size_t)-1);
            out_str(out, " ");
            out_hex_float(out, look->font.size);
            out_fmt(out, " %u %d ", (unsigned)draw->weight, draw->italic ? 1 : 0);
            out_string(out, look->font.features, strlen(look->font.features), (size_t)-1);
            out_fmt(out, " #%08x start\n", pd_vt_rgba_to_argb(draw->color));
        }
    }
}

/* ---- case parsing ------------------------------------------------------------------------------ */

typedef struct bytes {
    uint8_t *data;
    size_t len;
} bytes;

static int hex_digit(int c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bytes unescape(const char *text) {
    size_t len = strlen(text);
    bytes out = {malloc(len + 1), 0};
    size_t i = 0;
    while (i < len) {
        uint8_t byte = (uint8_t)text[i];
        if (byte != '\\' || i + 1 >= len) {
            out.data[out.len++] = byte;
            i++;
            continue;
        }
        uint8_t next = (uint8_t)text[i + 1];
        i += 2;
        switch (next) {
        case 'e': out.data[out.len++] = 0x1b; break;
        case 'n': out.data[out.len++] = '\n'; break;
        case 'r': out.data[out.len++] = '\r'; break;
        case 't': out.data[out.len++] = '\t'; break;
        case 'a': out.data[out.len++] = 0x07; break;
        case 'b': out.data[out.len++] = 0x08; break;
        case '0': out.data[out.len++] = 0; break;
        case 's': out.data[out.len++] = ' '; break;
        case '\\': out.data[out.len++] = '\\'; break;
        case 'x':
            if (i + 2 <= len) {
                int hi = hex_digit(text[i]), lo = hex_digit(text[i + 1]);
                out.data[out.len++] = (hi < 0 || lo < 0) ? 0 : (uint8_t)(hi * 16 + lo);
                i += 2;
                break;
            }
            /* fall through */
        default:
            out.data[out.len++] = '\\';
            out.data[out.len++] = next;
            break;
        }
    }
    return out;
}

#define MAX_ARGS 16

static size_t number(char **args, size_t count, size_t index) {
    if (index >= count)
        return 0;
    char *end;
    errno = 0;
    const char *s = args[index];
    if (*s == '+')
        s++;
    if (*s < '0' || *s > '9')
        return 0;
    unsigned long long value = strtoull(s, &end, 10);
    if (*end || errno)
        return 0;
    return (size_t)value;
}

static int32_t number_i32(char **args, size_t count, size_t index) {
    if (index >= count)
        return 0;
    char *end;
    errno = 0;
    long value = strtol(args[index], &end, 10);
    if (*end || errno || value < INT32_MIN || value > INT32_MAX || end == args[index])
        return 0;
    return (int32_t)value;
}

static pd_vt_side side(const char *text) {
    return (text && (text[0] == 'r' || text[0] == 'R')) ? PD_VT_RIGHT : PD_VT_LEFT;
}

static void feed(session *s, const uint8_t *data, size_t len, size_t chunk, out_buf *out) {
    if (!s->term)
        return;
    if (chunk == 0)
        chunk = 1;
    for (size_t at = 0; at < len; at += chunk) {
        size_t n = len - at < chunk ? len - at : chunk;
        pd_vt_advance(s->term, data + at, n);
    }
    flush(s, out);
}

/* String::from_utf8_lossy */
static char *lossy(const uint8_t *data, size_t len, size_t *out_len) {
    char *out = malloc(len * 3 + 1);
    size_t n = 0, i = 0;
    while (i < len) {
        uint8_t b = data[i];
        size_t width = b < 0x80 ? 1 : (b >= 0xC2 && b <= 0xDF) ? 2 : (b >= 0xE0 && b <= 0xEF) ? 3
                                                              : (b >= 0xF0 && b <= 0xF4) ? 4
                                                                                         : 0;
        size_t good = 0;
        if (width > 0) {
            good = 1;
            for (size_t k = 1; k < width && i + k < len; k++) {
                uint8_t c = data[i + k];
                bool ok;
                if (k == 1 && b == 0xE0)
                    ok = c >= 0xA0 && c <= 0xBF;
                else if (k == 1 && b == 0xED)
                    ok = c >= 0x80 && c <= 0x9F;
                else if (k == 1 && b == 0xF0)
                    ok = c >= 0x90 && c <= 0xBF;
                else if (k == 1 && b == 0xF4)
                    ok = c >= 0x80 && c <= 0x8F;
                else
                    ok = (c & 0xC0) == 0x80;
                if (!ok)
                    break;
                good++;
            }
        }
        if (width > 0 && good == width) {
            memcpy(out + n, data + i, width);
            n += width;
            i += width;
        } else {
            memcpy(out + n, "\xef\xbf\xbd", 3);
            n += 3;
            i += good ? good : 1;
        }
    }
    out[n] = 0;
    *out_len = n;
    return out;
}

static void run_case(const char *path, out_buf *out) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        exit(1);
    }
    out_buf text = {0};
    char chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, file)) > 0)
        out_bytes(&text, chunk, got);
    fclose(file);
    if (!text.data)
        out_bytes(&text, "", 0);

    char directory[4096];
    const char *slash = strrchr(path, '/');
    if (slash)
        snprintf(directory, sizeof directory, "%.*s", (int)(slash - path), path);
    else
        snprintf(directory, sizeof directory, ".");

    session s = {0};
    char *cursor = text.data;
    while (cursor && *cursor) {
        char *newline = strchr(cursor, '\n');
        char *next = newline ? newline + 1 : NULL;
        if (newline)
            *newline = 0;
        size_t line_len = strlen(cursor);
        while (line_len > 0 && cursor[line_len - 1] == '\r')
            cursor[--line_len] = 0;
        char *line = cursor;
        cursor = next;
        if (line_len == 0 || line[0] == '#')
            continue;
        out_fmt(out, "> %s\n", line);

        char *space = strchr(line, ' ');
        char op[32];
        const char *rest = "";
        if (space) {
            snprintf(op, sizeof op, "%.*s", (int)(space - line), line);
            rest = space + 1;
        } else {
            snprintf(op, sizeof op, "%s", line);
        }
        char *rest_copy = strdup(rest);
        char *args[MAX_ARGS];
        size_t count = 0;
        for (char *token = strtok(rest_copy, " \t"); token && count < MAX_ARGS; token = strtok(NULL, " \t"))
            args[count++] = token;

        if (strcmp(op, "term") == 0) {
            size_t cols = number(args, count, 0), rows = number(args, count, 1), scrollback = number(args, count, 2);
            s.cols = cols;
            s.rows = rows;
            s.log.len = 0;
            pd_vt_free(s.term);
            s.term = pd_vt_new(cols, rows, scrollback, listener, &s);
            s.focused = false;
        } else if (strcmp(op, "feed") == 0) {
            bytes data = unescape(rest);
            feed(&s, data.data, data.len, (size_t)-1, out);
            free(data.data);
        } else if (strcmp(op, "feedfile") == 0) {
            char file_path[8192];
            snprintf(file_path, sizeof file_path, "%s/%s", directory, count ? args[0] : "");
            FILE *data_file = fopen(file_path, "rb");
            if (!data_file) {
                fprintf(stderr, "feedfile %s: %s\n", file_path, strerror(errno));
                exit(1);
            }
            out_buf data = {0};
            while ((got = fread(chunk, 1, sizeof chunk, data_file)) > 0)
                out_bytes(&data, chunk, got);
            fclose(data_file);
            size_t piece = count > 1 ? number(args, count, 1) : (size_t)-1;
            feed(&s, (const uint8_t *)(data.data ? data.data : ""), data.len, piece, out);
            free(data.data);
        } else if (strcmp(op, "resize") == 0) {
            s.cols = number(args, count, 0);
            s.rows = number(args, count, 1);
            if (s.term)
                pd_vt_resize(s.term, s.cols, s.rows);
            flush(&s, out);
        } else if (strcmp(op, "scroll") == 0) {
            if (s.term) {
                const char *kind = count ? args[0] : "";
                if (strcmp(kind, "top") == 0)
                    pd_vt_scroll_display(s.term, PD_VT_SCROLL_TOP, 0);
                else if (strcmp(kind, "bottom") == 0)
                    pd_vt_scroll_display(s.term, PD_VT_SCROLL_BOTTOM, 0);
                else if (strcmp(kind, "pageup") == 0)
                    pd_vt_scroll_display(s.term, PD_VT_SCROLL_PAGE_UP, 0);
                else if (strcmp(kind, "pagedown") == 0)
                    pd_vt_scroll_display(s.term, PD_VT_SCROLL_PAGE_DOWN, 0);
                else
                    pd_vt_scroll_display(s.term, PD_VT_SCROLL_DELTA, number_i32(args, count, 1));
            }
            flush(&s, out);
        } else if (strcmp(op, "select") == 0) {
            if (s.term) {
                pd_vt_selection_type ty = PD_VT_SELECTION_SIMPLE;
                if (strcmp(args[0], "semantic") == 0)
                    ty = PD_VT_SELECTION_SEMANTIC;
                else if (strcmp(args[0], "lines") == 0)
                    ty = PD_VT_SELECTION_LINES;
                else if (strcmp(args[0], "block") == 0)
                    ty = PD_VT_SELECTION_BLOCK;
                pd_vt_point point = {number_i32(args, count, 1), (uint32_t)number(args, count, 2)};
                pd_vt_selection selection = pd_vt_selection_new(ty, point, side(count > 3 ? args[3] : NULL));
                pd_vt_set_selection(s.term, &selection);
            }
        } else if (strcmp(op, "update") == 0) {
            if (s.term && pd_vt_get_selection(s.term)) {
                pd_vt_selection selection = *pd_vt_get_selection(s.term);
                pd_vt_point point = {number_i32(args, count, 0), (uint32_t)number(args, count, 1)};
                pd_vt_selection_update(&selection, point, side(count > 2 ? args[2] : NULL));
                pd_vt_set_selection(s.term, &selection);
            }
        } else if (strcmp(op, "clearsel") == 0) {
            if (s.term)
                pd_vt_set_selection(s.term, NULL);
        } else if (strcmp(op, "focus") == 0) {
            s.focused = number(args, count, 0) != 0;
        } else if (strcmp(op, "snap") == 0) {
            if (s.term)
                snapshot(s.term, out);
        } else if (strcmp(op, "paint") == 0) {
            if (s.term) {
                pd_vt_theme theme;
                pd_vt_theme_default(&theme);
                pd_vt_look look = {4.0f, 2.0f, &theme, {"mono", 13.0f, 400, false, "\"liga\" 0, \"calt\" 0"},
                                   CELL_W, CELL_H, BASELINE, s.focused};
                pd_vt_draws draws = {0};
                pd_vt_paint_grid(s.term, &look, &draws);
                print_draws(&draws, &look, out);
                pd_vt_draws_free(&draws);
            }
        } else if (strcmp(op, "key") == 0) {
            const char *mods = count > 1 ? args[1] : "-";
            pd_vt_modifiers modifiers = {strchr(mods, 's') != NULL, strchr(mods, 'c') != NULL,
                                         strchr(mods, 'a') != NULL, strchr(mods, 'm') != NULL};
            bool application = number(args, count, 2) != 0;
            const char *name = strcmp(args[0], "space") == 0 ? " " : args[0];
            uint8_t data[32];
            size_t len = 0;
            if (pd_vt_encode_key(name, strlen(name), modifiers, application, data, &len)) {
                out_str(out, "keybytes ");
                out_quoted_bytes(out, data, len);
                out_str(out, "\n");
            } else {
                out_str(out, "keybytes none\n");
            }
        } else if (strcmp(op, "paste") == 0) {
            const char *sp = strchr(rest, ' ');
            char flag[16];
            const char *body = "";
            if (sp) {
                snprintf(flag, sizeof flag, "%.*s", (int)(sp - rest), rest);
                body = sp + 1;
            } else {
                snprintf(flag, sizeof flag, "%s", rest);
            }
            bytes data = unescape(body);
            size_t text_len;
            char *text_utf8 = lossy(data.data, data.len, &text_len);
            size_t len;
            uint8_t *pasted = pd_vt_paste_bytes(text_utf8, text_len, strcmp(flag, "1") == 0, &len);
            out_str(out, "pastebytes ");
            out_quoted_bytes(out, pasted, len);
            out_str(out, "\n");
            free(pasted);
            free(text_utf8);
            free(data.data);
        } else if (strcmp(op, "gridsize") == 0) {
            float v[4];
            for (int i = 0; i < 4; i++)
                v[i] = (size_t)i < count ? strtof(args[i], NULL) : 0.0f;
            size_t cols, rows;
            pd_vt_grid_size(v[0], v[1], v[2], v[3], &cols, &rows);
            out_fmt(out, "grid %zu %zu\n", cols, rows);
        } else if (strcmp(op, "palette") == 0) {
            pd_vt_rgba palette[16];
            pd_vt_parse_palette(rest, strlen(rest), palette);
            out_str(out, "palette");
            for (int i = 0; i < 16; i++)
                out_fmt(out, " #%08x", pd_vt_rgba_to_argb(palette[i]));
            out_str(out, "\n");
        } else {
            fprintf(stderr, "unknown op %s\n", op);
            exit(1);
        }
        free(rest_copy);
    }
    pd_vt_free(s.term);
    free(s.log.data);
    free(text.data);
}

int main(int argc, char **argv) {
    out_buf out = {0};
    for (int i = 1; i < argc; i++) {
        out_fmt(&out, "case %s\n", argv[i]);
        run_case(argv[i], &out);
    }
    if (out.len)
        fwrite(out.data, 1, out.len, stdout);
    free(out.data);
    return 0;
}

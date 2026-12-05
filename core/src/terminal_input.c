/* Bytes in, handler calls out: the port of vte 0.15's ansi `Processor`
 * (synchronized updates included) and `Performer` (print, execute, CSI,
 * ESC and OSC dispatch, SGR) on top of libvterm's parser in its patched vte
 * mode (core/vendor/libvterm/PATCHES.md). The parser does the byte state
 * machine; this file does what vte's `advance_ground` does with text (UTF-8
 * with Rust's error rules, partial characters across chunks) and what the
 * Performer does with each sequence. */
#include "terminal_internal.h"

#include <stdio.h>

#include "vterm.h"

#define SYNC_ESCAPE_LEN 8
static const uint8_t BSU_CSI[SYNC_ESCAPE_LEN] = {0x1b, '[', '?', '2', '0', '2', '6', 'h'};
static const uint8_t ESU_CSI[SYNC_ESCAPE_LEN] = {0x1b, '[', '?', '2', '0', '2', '6', 'l'};
#define MAX_OSC_PARAMS 16
#define REPLACEMENT 0xFFFDu

/* Set while vte's `advance_until_terminated` runs (a sync start stops it). */
static _Thread_local bool until_terminated;

/* ---- UTF-8 with core::str::from_utf8's rules ------------------------------------------- */

enum { UTF8_OK, UTF8_ERROR, UTF8_INCOMPLETE };

static bool is_cont(uint8_t byte) { return (byte & 0xC0) == 0x80; }

/* One character at `s`: UTF8_OK (c, *n bytes), UTF8_ERROR (error_len *n)
 * or UTF8_INCOMPLETE (the bytes run out inside a valid prefix). */
static int utf8_next(const uint8_t *s, size_t len, uint32_t *c, size_t *n) {
    uint8_t first = s[0];
    if (first < 0x80) {
        *c = first;
        *n = 1;
        return UTF8_OK;
    }
    size_t width = first >= 0xC2 && first <= 0xDF ? 2 : first >= 0xE0 && first <= 0xEF ? 3
                                                 : first >= 0xF0 && first <= 0xF4 ? 4
                                                                                   : 0;
    if (width == 0) {
        *n = 1;
        return UTF8_ERROR;
    }
    if (len < 2) {
        *n = len;
        return UTF8_INCOMPLETE;
    }
    uint8_t second = s[1];
    bool second_ok;
    if (width == 2)
        second_ok = is_cont(second);
    else if (width == 3)
        second_ok = first == 0xE0 ? (second >= 0xA0 && second <= 0xBF)
                    : first == 0xED ? (second >= 0x80 && second <= 0x9F)
                                    : is_cont(second);
    else
        second_ok = first == 0xF0 ? (second >= 0x90 && second <= 0xBF)
                    : first == 0xF4 ? (second >= 0x80 && second <= 0x8F)
                                    : is_cont(second);
    if (!second_ok) {
        *n = 1;
        return UTF8_ERROR;
    }
    if (width == 2) {
        *c = ((uint32_t)(first & 0x1F) << 6) | (second & 0x3F);
        *n = 2;
        return UTF8_OK;
    }
    if (len < 3) {
        *n = len;
        return UTF8_INCOMPLETE;
    }
    if (!is_cont(s[2])) {
        *n = 2;
        return UTF8_ERROR;
    }
    if (width == 3) {
        *c = ((uint32_t)(first & 0x0F) << 12) | ((uint32_t)(second & 0x3F) << 6) | (s[2] & 0x3F);
        *n = 3;
        return UTF8_OK;
    }
    if (len < 4) {
        *n = len;
        return UTF8_INCOMPLETE;
    }
    if (!is_cont(s[3])) {
        *n = 3;
        return UTF8_ERROR;
    }
    *c = ((uint32_t)(first & 0x07) << 18) | ((uint32_t)(second & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) |
         (s[3] & 0x3F);
    *n = 4;
    return UTF8_OK;
}

/* from_utf8(bytes): the valid prefix length; *error_len 0 for None. */
static size_t utf8_valid_up_to(const uint8_t *s, size_t len, size_t *error_len, bool *ok) {
    size_t index = 0;
    *ok = false;
    *error_len = 0;
    while (index < len) {
        uint32_t c;
        size_t n;
        int result = utf8_next(s + index, len - index, &c, &n);
        if (result == UTF8_ERROR) {
            *error_len = n;
            return index;
        }
        if (result == UTF8_INCOMPLETE)
            return index;
        index += n;
    }
    *ok = true;
    return len;
}

static bool utf8_valid(const uint8_t *s, size_t len) {
    size_t error_len;
    bool ok;
    utf8_valid_up_to(s, len, &error_len, &ok);
    return ok;
}

/* ---- the Performer -------------------------------------------------------------------- */

static void perform_print(pd_vt *term, uint32_t c) {
    pd_vt_input(term, c);
    term->has_preceding_char = true;
    term->preceding_char = c;
}

static void perform_execute(pd_vt *term, uint8_t byte) {
    switch (byte) {
    case 0x09: pd_vt_put_tab(term, 1); break;
    case 0x08: pd_vt_backspace(term); break;
    case 0x0D: pd_vt_carriage_return(term); break;
    case 0x0A:
    case 0x0B:
    case 0x0C: pd_vt_linefeed(term); break;
    case 0x07: pd_vt_bell(term); break;
    case 0x0F: pd_vt_set_active_charset(term, 0); break;
    case 0x0E: pd_vt_set_active_charset(term, 1); break;
    default: break; /* SUB (substitute) and the rest: nothing */
    }
}

/* vte advance_ground on `bytes[..len]`: returns the bytes used. Stops
 * before the first ESC, which the parser then takes. */
static int on_text(const char *bytes, size_t len, void *user) {
    pd_vt *term = user;
    const uint8_t *s = (const uint8_t *)bytes;
    if (len > (size_t)INT32_MAX)
        len = (size_t)INT32_MAX;
    const uint8_t *esc = memchr(s, 0x1b, len);
    size_t plain = esc ? (size_t)(esc - s) : len;
    size_t i = 0;
    while (i < plain) {
        uint8_t byte = s[i];
        if (byte < 0x80) {
            if (byte < 0x20)
                perform_execute(term, byte);
            else
                perform_print(term, byte);
            i++;
            continue;
        }
        uint32_t c = 0;
        size_t n;
        int result = utf8_next(s + i, plain - i, &c, &n);
        if (result == UTF8_OK) {
            if (c >= 0x80 && c <= 0x9F)
                perform_execute(term, (uint8_t)c);
            else
                perform_print(term, c);
            i += n;
        } else if (result == UTF8_ERROR) {
            if (n == 1 && byte <= 0x9F)
                perform_execute(term, byte);
            else
                perform_print(term, REPLACEMENT);
            i += n;
        } else if (plain < len) {
            perform_print(term, REPLACEMENT);
            i = plain;
        } else {
            memcpy(term->partial_utf8 + term->partial_utf8_len, s + i, plain - i);
            term->partial_utf8_len += plain - i;
            i = plain;
        }
    }
    return (int)i;
}

/* vte advance_partial_utf8 */
static size_t advance_partial_utf8(pd_vt *term, const uint8_t *bytes, size_t len) {
    size_t old_bytes = term->partial_utf8_len;
    size_t to_copy = len < 4 - old_bytes ? len : 4 - old_bytes;
    memcpy(term->partial_utf8 + old_bytes, bytes, to_copy);
    term->partial_utf8_len += to_copy;

    size_t error_len;
    bool ok;
    size_t valid = utf8_valid_up_to(term->partial_utf8, term->partial_utf8_len, &error_len, &ok);
    if (ok || valid > 0) {
        uint32_t c;
        size_t n;
        utf8_next(term->partial_utf8, term->partial_utf8_len, &c, &n);
        perform_print(term, c);
        term->partial_utf8_len = 0;
        return (ok ? n : valid) - old_bytes;
    }
    if (error_len) {
        perform_print(term, REPLACEMENT);
        term->partial_utf8_len = 0;
        return error_len - old_bytes;
    }
    return to_copy;
}

static int on_control(unsigned char control, void *user) {
    pd_vt *term = user;
    if (control == 0x1b)
        return 1; /* ground ESC: the escape state follows */
    if (control == 0x7f) {
        /* only from ground: DEL is a printable character to vte */
        perform_print(term, 0x7f);
        return 1;
    }
    perform_execute(term, control);
    return 1;
}

static int on_escape(const char *bytes, size_t len, void *user) {
    pd_vt *term = user;
    if (len == 0)
        return 1;
    uint8_t byte = (uint8_t)bytes[len - 1];
    size_t n = len - 1;
    const char *in = bytes;
    bool none = n == 0;

    if (byte == 'B' || byte == '0') {
        size_t index;
        if (n == 1 && in[0] == '(')
            index = 0;
        else if (n == 1 && in[0] == ')')
            index = 1;
        else if (n == 1 && in[0] == '*')
            index = 2;
        else if (n == 1 && in[0] == '+')
            index = 3;
        else
            return 1;
        pd_vt_configure_charset(term, index, byte == '0' ? 1 : 0);
        return 1;
    }
    if (byte == '8' && n == 1 && in[0] == '#') {
        pd_vt_decaln(term);
        return 1;
    }
    if (!none)
        return 1;
    switch (byte) {
    case 'D': pd_vt_linefeed(term); break;
    case 'E':
        pd_vt_linefeed(term);
        pd_vt_carriage_return(term);
        break;
    case 'H': pd_vt_set_horizontal_tabstop(term); break;
    case 'M': pd_vt_reverse_index(term); break;
    case 'Z': pd_vt_identify_terminal(term, 0); break;
    case 'c': pd_vt_reset_state(term); break;
    case '7': pd_vt_save_cursor_position(term); break;
    case '8': pd_vt_restore_cursor_position(term); break;
    case '=': pd_vt_set_keypad_application_mode(term, true); break;
    case '>': pd_vt_set_keypad_application_mode(term, false); break;
    default: break;
    }
    return 1;
}

/* ---- CSI -------------------------------------------------------------------------------- */

typedef struct csi_params {
    uint16_t values[32];
    size_t starts[33]; /* group i is values[starts[i]..starts[i + 1]] */
    size_t groups;
    size_t next; /* the iterator */
} csi_params;

static void params_from_args(csi_params *p, const long args[], int argcount) {
    size_t count = 0;
    p->groups = 0;
    p->next = 0;
    bool open = false;
    for (int index = 0; index < argcount && count < 32; index++) {
        long raw = CSI_ARG(args[index]);
        uint16_t value = CSI_ARG_IS_MISSING(args[index]) ? 0 : (uint16_t)(raw > 65535 ? 65535 : raw);
        if (!open) {
            p->starts[p->groups++] = count;
            open = true;
        }
        p->values[count++] = value;
        if (!CSI_ARG_HAS_MORE(args[index]))
            open = false;
    }
    p->starts[p->groups] = count;
}

static bool params_group(csi_params *p, const uint16_t **values, size_t *len) {
    if (p->next >= p->groups)
        return false;
    *values = p->values + p->starts[p->next];
    *len = p->starts[p->next + 1] - p->starts[p->next];
    p->next++;
    return true;
}

static uint16_t next_param_or(csi_params *p, uint16_t fallback) {
    const uint16_t *values;
    size_t len;
    if (params_group(p, &values, &len) && len > 0 && values[0] != 0)
        return values[0];
    return fallback;
}

/* parse_sgr_color over a u16 iterator given as an array. */
typedef struct u16_iter {
    csi_params *groups; /* the next values come from the groups' first values… */
    const uint16_t *list; /* … or from this list */
    size_t list_len, list_next;
} u16_iter;

static bool iter_next(u16_iter *iter, uint16_t *value) {
    if (iter->groups) {
        const uint16_t *values;
        size_t len;
        if (!params_group(iter->groups, &values, &len))
            return false;
        *value = values[0];
        return true;
    }
    if (iter->list_next >= iter->list_len)
        return false;
    *value = iter->list[iter->list_next++];
    return true;
}

static bool parse_sgr_color(u16_iter *iter, pd_vt_color *out) {
    uint16_t kind;
    if (!iter_next(iter, &kind))
        return false;
    if (kind == 2) {
        uint16_t r, g, b;
        if (!iter_next(iter, &r) || r > 255)
            return false;
        if (!iter_next(iter, &g) || g > 255)
            return false;
        if (!iter_next(iter, &b) || b > 255)
            return false;
        *out = PD_VT_SPEC(r, g, b);
        return true;
    }
    if (kind == 5) {
        uint16_t index;
        if (!iter_next(iter, &index) || index > 255)
            return false;
        *out = PD_VT_INDEXED(index);
        return true;
    }
    return false;
}

/* handle_colon_rgb on the sub-parameters after 38/48/58. */
static bool handle_colon_rgb(const uint16_t *rest, size_t len, pd_vt_color *out) {
    uint16_t list[32];
    size_t count = 0;
    size_t rgb_start = len > 4 ? 2 : 1;
    list[count++] = rest[0];
    for (size_t index = rgb_start; index < len; index++)
        list[count++] = rest[index];
    u16_iter iter = {NULL, list, count, 0};
    return parse_sgr_color(&iter, out);
}

static void sgr(pd_vt *term, csi_params *p) {
    const uint16_t *v;
    size_t len;
    while (params_group(p, &v, &len)) {
        int attr = -1;
        bool has_color = false;
        pd_vt_color color = 0;
        uint16_t first = v[0];
        if (len == 1) {
            switch (first) {
            case 0: attr = PD_VT_ATTR_RESET; break;
            case 1: attr = PD_VT_ATTR_BOLD; break;
            case 2: attr = PD_VT_ATTR_DIM; break;
            case 3: attr = PD_VT_ATTR_ITALIC; break;
            case 4: attr = PD_VT_ATTR_UNDERLINE; break;
            case 5: attr = PD_VT_ATTR_BLINK_SLOW; break;
            case 6: attr = PD_VT_ATTR_BLINK_FAST; break;
            case 7: attr = PD_VT_ATTR_REVERSE; break;
            case 8: attr = PD_VT_ATTR_HIDDEN; break;
            case 9: attr = PD_VT_ATTR_STRIKE; break;
            case 21: attr = PD_VT_ATTR_CANCEL_BOLD; break;
            case 22: attr = PD_VT_ATTR_CANCEL_BOLD_DIM; break;
            case 23: attr = PD_VT_ATTR_CANCEL_ITALIC; break;
            case 24: attr = PD_VT_ATTR_CANCEL_UNDERLINE; break;
            case 25: attr = PD_VT_ATTR_CANCEL_BLINK; break;
            case 27: attr = PD_VT_ATTR_CANCEL_REVERSE; break;
            case 28: attr = PD_VT_ATTR_CANCEL_HIDDEN; break;
            case 29: attr = PD_VT_ATTR_CANCEL_STRIKE; break;
            case 38:
            case 48:
            case 58: {
                u16_iter iter = {p, NULL, 0, 0};
                if (parse_sgr_color(&iter, &color)) {
                    attr = first == 38 ? PD_VT_ATTR_FOREGROUND
                           : first == 48 ? PD_VT_ATTR_BACKGROUND
                                         : PD_VT_ATTR_UNDERLINE_COLOR;
                    has_color = true;
                }
                break;
            }
            case 39:
                attr = PD_VT_ATTR_FOREGROUND;
                color = PD_VT_NAMED(PD_VT_FOREGROUND);
                break;
            case 49:
                attr = PD_VT_ATTR_BACKGROUND;
                color = PD_VT_NAMED(PD_VT_BACKGROUND);
                break;
            case 59: attr = PD_VT_ATTR_UNDERLINE_COLOR; break;
            default:
                if (first >= 30 && first <= 37) {
                    attr = PD_VT_ATTR_FOREGROUND;
                    color = PD_VT_NAMED(first - 30);
                } else if (first >= 40 && first <= 47) {
                    attr = PD_VT_ATTR_BACKGROUND;
                    color = PD_VT_NAMED(first - 40);
                } else if (first >= 90 && first <= 97) {
                    attr = PD_VT_ATTR_FOREGROUND;
                    color = PD_VT_NAMED(first - 90 + 8);
                } else if (first >= 100 && first <= 107) {
                    attr = PD_VT_ATTR_BACKGROUND;
                    color = PD_VT_NAMED(first - 100 + 8);
                }
                break;
            }
        } else if (first == 4) {
            attr = PD_VT_ATTR_UNDERLINE;
            if (len == 2) {
                switch (v[1]) {
                case 0: attr = PD_VT_ATTR_CANCEL_UNDERLINE; break;
                case 2: attr = PD_VT_ATTR_DOUBLE_UNDERLINE; break;
                case 3: attr = PD_VT_ATTR_UNDERCURL; break;
                case 4: attr = PD_VT_ATTR_DOTTED_UNDERLINE; break;
                case 5: attr = PD_VT_ATTR_DASHED_UNDERLINE; break;
                default: break;
                }
            }
        } else if (first == 38 || first == 48 || first == 58) {
            if (handle_colon_rgb(v + 1, len - 1, &color)) {
                attr = first == 38 ? PD_VT_ATTR_FOREGROUND
                       : first == 48 ? PD_VT_ATTR_BACKGROUND
                                     : PD_VT_ATTR_UNDERLINE_COLOR;
                has_color = true;
            }
        }
        if (attr >= 0)
            pd_vt_terminal_attribute(term, attr, has_color, color);
    }
}

static void sync_start(pd_vt *term) {
    term->sync_pending = true;
    term->terminated = true;
    if (until_terminated)
        vterm_parser_stop(term->vterm);
}

static int on_csi(const char *leader, const long args[], int argcount, const char *intermed, char command,
                  void *user) {
    pd_vt *term = user;
    char in[4] = {0};
    size_t n = 0;
    for (const char *s = leader; s && *s && n < 2; s++)
        in[n++] = *s;
    for (const char *s = intermed; s && *s && n < 2; s++)
        in[n++] = *s;
    if (n > 2)
        return 1;
    csi_params p;
    params_from_args(&p, args, argcount);
    bool none = n == 0;
    uint8_t action = (uint8_t)command;

#define IS(text) (n == sizeof(text) - 1 && memcmp(in, text, n) == 0)

    if (action == 'c') {
        if (next_param_or(&p, 0) == 0) {
            char first = n ? in[0] : 0;
            if (first == 0 || first == '>')
                pd_vt_identify_terminal(term, first);
        }
        return 1;
    }
    if (action == 'h' && (none || IS("?"))) {
        const uint16_t *v;
        size_t len;
        while (params_group(&p, &v, &len)) {
            if (none) {
                pd_vt_set_mode(term, v[0]);
                continue;
            }
            if (v[0] == 2026)
                sync_start(term);
            pd_vt_set_private_mode(term, v[0]);
        }
        return 1;
    }
    if (action == 'l' && (none || IS("?"))) {
        const uint16_t *v;
        size_t len;
        while (params_group(&p, &v, &len)) {
            if (none)
                pd_vt_unset_mode(term, v[0]);
            else
                pd_vt_unset_private_mode(term, v[0]);
        }
        return 1;
    }
    if (action == 'p' && IS("$")) {
        pd_vt_report_mode(term, next_param_or(&p, 0));
        return 1;
    }
    if (action == 'p' && IS("?$")) {
        pd_vt_report_private_mode(term, next_param_or(&p, 0));
        return 1;
    }
    if (action == 'q' && IS(" ")) {
        uint16_t id = next_param_or(&p, 0);
        pd_vt_cursor_style style = {PD_VT_CURSOR_BLOCK, id % 2 == 1};
        switch (id) {
        case 0: pd_vt_set_cursor_style(term, false, style); return 1;
        case 1:
        case 2: style.shape = PD_VT_CURSOR_BLOCK; break;
        case 3:
        case 4: style.shape = PD_VT_CURSOR_UNDERLINE; break;
        case 5:
        case 6: style.shape = PD_VT_CURSOR_BEAM; break;
        default: return 1;
        }
        pd_vt_set_cursor_style(term, true, style);
        return 1;
    }
    if (!none)
        return 1; /* W ?, k SP, m > ?, u ? = > <: nothing in alacritty's Term */

    switch (action) {
    case '@': pd_vt_insert_blank(term, next_param_or(&p, 1)); break;
    case 'A': pd_vt_move_up(term, next_param_or(&p, 1)); break;
    case 'B':
    case 'e': pd_vt_move_down(term, next_param_or(&p, 1)); break;
    case 'b':
        if (term->has_preceding_char) {
            uint16_t count = next_param_or(&p, 1);
            for (uint16_t i = 0; i < count; i++)
                pd_vt_input(term, term->preceding_char);
        }
        break;
    case 'C':
    case 'a': pd_vt_move_forward(term, next_param_or(&p, 1)); break;
    case 'D': pd_vt_move_backward(term, next_param_or(&p, 1)); break;
    case 'd': pd_vt_goto_line(term, (int32_t)next_param_or(&p, 1) - 1); break;
    case 'E': pd_vt_move_down_and_cr(term, next_param_or(&p, 1)); break;
    case 'F': pd_vt_move_up_and_cr(term, next_param_or(&p, 1)); break;
    case 'G':
    case '`': pd_vt_goto_col(term, (size_t)next_param_or(&p, 1) - 1); break;
    case 'g': {
        uint16_t mode = next_param_or(&p, 0);
        if (mode == 0)
            pd_vt_clear_tabs(term, 0);
        else if (mode == 3)
            pd_vt_clear_tabs(term, 1);
        break;
    }
    case 'H':
    case 'f': {
        int32_t y = next_param_or(&p, 1);
        size_t x = next_param_or(&p, 1);
        pd_vt_goto(term, y - 1, x - 1);
        break;
    }
    case 'I': pd_vt_move_forward_tabs(term, next_param_or(&p, 1)); break;
    case 'J': {
        uint16_t mode = next_param_or(&p, 0);
        if (mode <= 3)
            pd_vt_clear_screen(term, mode);
        break;
    }
    case 'K': {
        uint16_t mode = next_param_or(&p, 0);
        if (mode <= 2)
            pd_vt_clear_line(term, mode);
        break;
    }
    case 'L': pd_vt_insert_blank_lines(term, next_param_or(&p, 1)); break;
    case 'M': pd_vt_delete_lines(term, next_param_or(&p, 1)); break;
    case 'm':
        if (p.groups == 0)
            pd_vt_terminal_attribute(term, PD_VT_ATTR_RESET, false, 0);
        else
            sgr(term, &p);
        break;
    case 'n': pd_vt_device_status(term, next_param_or(&p, 0)); break;
    case 'P': pd_vt_delete_chars(term, next_param_or(&p, 1)); break;
    case 'r': {
        size_t top = next_param_or(&p, 1);
        const uint16_t *v;
        size_t len;
        bool has_bottom = params_group(&p, &v, &len) && v[0] != 0;
        pd_vt_set_scrolling_region(term, top, has_bottom, has_bottom ? v[0] : 0);
        break;
    }
    case 'S': pd_vt_scroll_up(term, next_param_or(&p, 1)); break;
    case 's': pd_vt_save_cursor_position(term); break;
    case 'T': pd_vt_scroll_down(term, next_param_or(&p, 1)); break;
    case 't':
        switch (next_param_or(&p, 1)) {
        case 14: pd_vt_text_area_size_pixels(term); break;
        case 18: pd_vt_text_area_size_chars(term); break;
        case 22: pd_vt_push_title(term); break;
        case 23: pd_vt_pop_title(term); break;
        default: break;
        }
        break;
    case 'u': pd_vt_restore_cursor_position(term); break;
    case 'X': pd_vt_erase_chars(term, next_param_or(&p, 1)); break;
    case 'Z': pd_vt_move_backward_tabs(term, next_param_or(&p, 1)); break;
    default: break;
    }
#undef IS
    return 1;
}

/* ---- OSC -------------------------------------------------------------------------------- */

typedef struct slice {
    const uint8_t *data;
    size_t len;
} slice;

static bool slice_is(slice s, const char *text) {
    size_t len = strlen(text);
    return s.len == len && memcmp(s.data, text, len) == 0;
}

/* parse_number: decimal digits into a u8, None when empty or too big. */
static bool parse_number(slice s, uint8_t *out) {
    if (s.len == 0)
        return false;
    unsigned value = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.data[i] < '0' || s.data[i] > '9')
            return false;
        value = value * 10 + (s.data[i] - '0');
        if (value > 255)
            return false;
    }
    *out = (uint8_t)value;
    return true;
}

/* u64::from_str_radix(text, 16) (a leading '+' is accepted). */
static bool from_hex(const uint8_t *s, size_t len, uint64_t *out) {
    if (len > 0 && s[0] == '+') {
        s++;
        len--;
    }
    if (len == 0)
        return false;
    uint64_t value = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = s[i];
        unsigned digit;
        if (c >= '0' && c <= '9')
            digit = c - '0';
        else if (c >= 'a' && c <= 'f')
            digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            digit = c - 'A' + 10;
        else
            return false;
        if (value > (UINT64_MAX >> 4))
            return false;
        value = value * 16 + digit;
    }
    *out = value;
    return true;
}

static bool legacy_part(const uint8_t *s, size_t len, uint8_t *out) {
    uint64_t value;
    if (!utf8_valid(s, len) || !from_hex(s, len, &value))
        return false;
    uint64_t col = value << 4;
    unsigned shift = (unsigned)(4 * (len ? len - 1 : 0)) & 63;
    *out = (uint8_t)(col >> shift);
    return true;
}

static bool rgb_part(const uint8_t *s, size_t len, uint8_t *out) {
    if (len > 4)
        return false;
    uint64_t value;
    if (!from_hex(s, len, &value))
        return false;
    uint64_t max = 1;
    for (size_t i = 0; i < len; i++)
        max *= 16;
    max -= 1;
    if (max == 0)
        return false;
    *out = (uint8_t)(255 * value / max);
    return true;
}

/* xparse_color */
static bool xparse_color(slice color, uint8_t rgb[3]) {
    if (color.len > 0 && color.data[0] == '#') {
        const uint8_t *s = color.data + 1;
        size_t len = color.len - 1;
        size_t item = len / 3;
        return legacy_part(s, item, &rgb[0]) && legacy_part(s + item, item, &rgb[1]) &&
               legacy_part(s + item * 2, len - item * 2, &rgb[2]);
    }
    if (color.len >= 4 && memcmp(color.data, "rgb:", 4) == 0) {
        const uint8_t *s = color.data + 4;
        size_t len = color.len - 4;
        if (!utf8_valid(s, len))
            return false;
        size_t parts[4], count = 0, start = 0;
        for (size_t i = 0; i <= len; i++) {
            if (i == len || s[i] == '/') {
                if (count < 4)
                    parts[count] = start;
                count++;
                start = i + 1;
            }
        }
        if (count != 3)
            return false;
        size_t ends[3] = {parts[1] - 1, parts[2] - 1, len};
        for (int i = 0; i < 3; i++)
            if (!rgb_part(s + parts[i], ends[i] - parts[i], &rgb[i]))
                return false;
        return true;
    }
    return false;
}

static bool is_rust_whitespace(uint32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

static void osc_title(pd_vt *term, slice *params, size_t count) {
    size_t total = 0;
    for (size_t i = 1; i < count; i++)
        total += params[i].len + 1;
    char *title = malloc(total + 1);
    if (!title)
        abort();
    size_t len = 0;
    bool first = true;
    for (size_t i = 1; i < count; i++) {
        if (!utf8_valid(params[i].data, params[i].len))
            continue;
        if (!first)
            title[len++] = ';';
        first = false;
        memcpy(title + len, params[i].data, params[i].len);
        len += params[i].len;
    }
    /* str::trim */
    size_t start = 0, end = len;
    while (start < end) {
        uint32_t c;
        size_t n;
        utf8_next((const uint8_t *)title + start, end - start, &c, &n);
        if (!is_rust_whitespace(c))
            break;
        start += n;
    }
    while (end > start) {
        size_t begin = end - 1;
        while (begin > start && ((uint8_t)title[begin] & 0xC0) == 0x80)
            begin--;
        uint32_t c;
        size_t n;
        utf8_next((const uint8_t *)title + begin, end - begin, &c, &n);
        if (!is_rust_whitespace(c))
            break;
        end = begin;
    }
    pd_vt_set_title(term, true, title + start, end - start);
    free(title);
}

static void osc_dispatch(pd_vt *term, bool bell_terminated) {
    const char *terminator = bell_terminated ? "\x07" : "\x1b\\";
    slice params[MAX_OSC_PARAMS];
    size_t count = 0, start = 0;
    const uint8_t *raw = term->osc;
    if (raw == NULL) /* nothing buffered yet: no NULL + 0 below */
        return;
    for (size_t i = 0; i <= term->osc_len && count < MAX_OSC_PARAMS; i++) {
        if (i == term->osc_len || raw[i] == ';') {
            params[count].data = raw + start;
            params[count].len = i - start;
            count++;
            start = i + 1;
        }
    }
    if (count == 0 || params[0].len == 0)
        return;
    slice p0 = params[0];

    if (slice_is(p0, "0") || slice_is(p0, "2")) {
        if (count >= 2)
            osc_title(term, params, count);
        return;
    }
    if (slice_is(p0, "4")) {
        if (count <= 1 || count % 2 == 0)
            return;
        for (size_t i = 1; i + 1 < count; i += 2) {
            uint8_t index;
            if (!parse_number(params[i], &index))
                continue;
            uint8_t rgb[3];
            if (xparse_color(params[i + 1], rgb)) {
                pd_vt_set_color(term, index, rgb[0], rgb[1], rgb[2]);
            } else if (slice_is(params[i + 1], "?")) {
                char prefix[16];
                snprintf(prefix, sizeof prefix, "4;%u", (unsigned)index);
                pd_vt_dynamic_color_sequence(term, prefix, index, terminator);
            }
        }
        return;
    }
    if (slice_is(p0, "8") && count > 2) {
        slice link_params = params[1];
        size_t uri_cap = 0;
        for (size_t i = 2; i < count; i++)
            uri_cap += params[i].len + 1;
        char *uri = malloc(uri_cap + 1);
        if (!uri)
            abort();
        size_t uri_len = 0;
        for (size_t i = 2; i < count; i++) {
            if (i > 2)
                uri[uri_len++] = ';';
            if (utf8_valid(params[i].data, params[i].len)) {
                memcpy(uri + uri_len, params[i].data, params[i].len);
                uri_len += params[i].len;
            }
        }
        if (uri_len == 0) {
            pd_vt_set_hyperlink(term, NULL, 0, false, NULL, 0, false);
            free(uri);
            return;
        }
        const char *id = NULL;
        size_t id_len = 0;
        bool has_id = false;
        size_t kv = 0;
        for (size_t i = 0; i <= link_params.len; i++) {
            if (i == link_params.len || link_params.data[i] == ':') {
                size_t len = i - kv;
                if (len >= 3 && memcmp(link_params.data + kv, "id=", 3) == 0) {
                    if (utf8_valid(link_params.data + kv + 3, len - 3)) {
                        id = (const char *)link_params.data + kv + 3;
                        id_len = len - 3;
                        has_id = true;
                    }
                    break;
                }
                kv = i + 1;
            }
        }
        pd_vt_set_hyperlink(term, id, id_len, has_id, uri, uri_len, true);
        free(uri);
        return;
    }
    if (slice_is(p0, "10") || slice_is(p0, "11") || slice_is(p0, "12")) {
        if (count < 2)
            return;
        uint8_t dynamic_code = 0;
        parse_number(p0, &dynamic_code);
        for (size_t i = 1; i < count; i++) {
            size_t index = PD_VT_FOREGROUND + (size_t)dynamic_code - 10;
            if (index > PD_VT_CURSOR_COLOR)
                break;
            uint8_t rgb[3];
            if (xparse_color(params[i], rgb)) {
                pd_vt_set_color(term, index, rgb[0], rgb[1], rgb[2]);
            } else if (slice_is(params[i], "?")) {
                char prefix[8];
                snprintf(prefix, sizeof prefix, "%u", (unsigned)dynamic_code);
                pd_vt_dynamic_color_sequence(term, prefix, index, terminator);
            }
            dynamic_code++;
        }
        return;
    }
    if (slice_is(p0, "50")) {
        if (count >= 2 && params[1].len >= 13 && memcmp(params[1].data, "CursorShape=", 12) == 0) {
            switch (params[1].data[12]) {
            case '0': pd_vt_set_cursor_shape(term, PD_VT_CURSOR_BLOCK); break;
            case '1': pd_vt_set_cursor_shape(term, PD_VT_CURSOR_BEAM); break;
            case '2': pd_vt_set_cursor_shape(term, PD_VT_CURSOR_UNDERLINE); break;
            default: break;
            }
        }
        return;
    }
    if (slice_is(p0, "104")) {
        if (count == 1 || params[1].len == 0) {
            for (size_t i = 0; i < 256; i++)
                pd_vt_reset_color(term, i);
            return;
        }
        for (size_t i = 1; i < count; i++) {
            uint8_t index;
            if (parse_number(params[i], &index))
                pd_vt_reset_color(term, index);
        }
        return;
    }
    if (slice_is(p0, "110"))
        pd_vt_reset_color(term, PD_VT_FOREGROUND);
    else if (slice_is(p0, "111"))
        pd_vt_reset_color(term, PD_VT_BACKGROUND);
    else if (slice_is(p0, "112"))
        pd_vt_reset_color(term, PD_VT_CURSOR_COLOR);
    /* 22 (mouse cursor icon) and 52 (clipboard): nothing the element uses */
}

static int on_osc(int command, VTermStringFragment frag, void *user) {
    (void)command;
    pd_vt *term = user;
    if (frag.initial) {
        term->osc_len = 0;
        term->osc_overflow = false;
    }
    if (frag.len) {
        size_t room = PD_VT_OSC_MAX - term->osc_len;
        size_t take = frag.len < room ? frag.len : room;
        if (take < frag.len)
            term->osc_overflow = true;
        if (term->osc_len + take > term->osc_cap) {
            size_t cap = term->osc_cap ? term->osc_cap : 256;
            while (cap < term->osc_len + take)
                cap *= 2;
            uint8_t *grown = realloc(term->osc, cap);
            if (!grown)
                abort();
            term->osc = grown;
            term->osc_cap = cap;
        }
        memcpy(term->osc + term->osc_len, frag.str, take);
        term->osc_len += take;
    }
    if (frag.final) {
        osc_dispatch(term, vterm_parser_string_bel(term->vterm));
        term->osc_len = 0;
    }
    return 1;
}

static const VTermParserCallbacks CALLBACKS = {
    .text = on_text,
    .control = on_control,
    .escape = on_escape,
    .csi = on_csi,
    .osc = on_osc,
};

bool pd_vt_parser_init(pd_vt *term) {
    term->vterm = vterm_new(1, 1);
    if (!term->vterm)
        return false;
    vterm_parser_set_callbacks(term->vterm, &CALLBACKS, term);
    vterm_parser_set_vte_mode(term->vterm, true);
    return true;
}

void pd_vt_parser_free(pd_vt *term) {
    if (term->vterm)
        vterm_free(term->vterm);
    term->vterm = NULL;
    free(term->sync_buffer);
    term->sync_buffer = NULL;
    free(term->osc);
    term->osc = NULL;
}

/* ---- the Processor ---------------------------------------------------------------------- */

/* vte Parser::advance (all of it) or advance_until_terminated. */
static size_t parser_advance(pd_vt *term, const uint8_t *bytes, size_t len, bool stop_on_terminate) {
    size_t i = 0;
    term->terminated = false; /* a new Performer */
    if (term->partial_utf8_len != 0)
        i += advance_partial_utf8(term, bytes, len);
    while (i < len) {
        if (stop_on_terminate && term->terminated)
            break;
        bool saved = until_terminated;
        until_terminated = stop_on_terminate;
        size_t used = vterm_input_write(term->vterm, (const char *)bytes + i, len - i);
        until_terminated = saved;
        i += used;
        if (!stop_on_terminate || !term->terminated)
            break;
    }
    return i;
}

static void sync_reserve(pd_vt *term, size_t len) {
    if (len <= term->sync_cap)
        return;
    size_t cap = term->sync_cap ? term->sync_cap : 4096;
    while (cap < len)
        cap *= 2;
    uint8_t *grown = realloc(term->sync_buffer, cap);
    if (!grown)
        abort();
    term->sync_buffer = grown;
    term->sync_cap = cap;
}

static void stop_sync_internal(pd_vt *term, bool has_bsu, size_t bsu_offset) {
    uint8_t *buffer = term->sync_buffer;
    size_t buffer_len = term->sync_len, buffer_cap = term->sync_cap;
    term->sync_buffer = NULL;
    term->sync_len = term->sync_cap = 0;
    size_t offset = has_bsu ? bsu_offset : buffer_len;
    parser_advance(term, buffer, offset, false);
    free(term->sync_buffer); /* nothing can fill it meanwhile */
    term->sync_buffer = buffer;
    term->sync_len = buffer_len;
    term->sync_cap = buffer_cap;
    if (has_bsu) {
        size_t new_len = term->sync_len - bsu_offset;
        memmove(term->sync_buffer, term->sync_buffer + bsu_offset, new_len);
        term->sync_len = new_len;
    } else {
        pd_vt_unset_private_mode(term, 2026);
        term->sync_pending = false;
        term->sync_len = 0;
    }
}

static void advance_sync_csi(pd_vt *term, size_t new_bytes) {
    size_t buffer_len = term->sync_len;
    size_t before = buffer_len - new_bytes;
    size_t start_offset = before > SYNC_ESCAPE_LEN - 1 ? before - (SYNC_ESCAPE_LEN - 1) : 0;
    size_t end_offset = buffer_len > SYNC_ESCAPE_LEN - 1 ? buffer_len - (SYNC_ESCAPE_LEN - 1) : 0;
    bool has_bsu = false;
    size_t bsu_offset = 0;
    for (size_t offset = end_offset; offset-- > start_offset;) {
        if (term->sync_buffer[offset] != 0x1b)
            continue;
        const uint8_t *escape = term->sync_buffer + offset;
        if (memcmp(escape, BSU_CSI, SYNC_ESCAPE_LEN) == 0) {
            term->sync_pending = true;
            has_bsu = true;
            bsu_offset = offset;
        } else if (memcmp(escape, ESU_CSI, SYNC_ESCAPE_LEN) == 0) {
            stop_sync_internal(term, has_bsu, bsu_offset);
            break;
        }
    }
}

static size_t advance_sync(pd_vt *term, const uint8_t *bytes, size_t len) {
    if (term->sync_len + len >= PD_VT_SYNC_BUFFER_SIZE - 1) {
        stop_sync_internal(term, false, 0);
        return parser_advance(term, bytes, len, true);
    }
    sync_reserve(term, term->sync_len + len);
    memcpy(term->sync_buffer + term->sync_len, bytes, len);
    term->sync_len += len;
    advance_sync_csi(term, len);
    return len;
}

void pd_vt_advance(pd_vt *term, const uint8_t *bytes, size_t len) {
    size_t processed = 0;
    while (processed != len) {
        if (term->sync_pending)
            processed += advance_sync(term, bytes + processed, len - processed);
        else
            processed += parser_advance(term, bytes + processed, len - processed, true);
    }
}

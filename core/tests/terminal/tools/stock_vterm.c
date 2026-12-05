/* Feeds a stream to stock libvterm (its own state and screen layers, the
 * parser in its upstream mode) and prints the screen in the snapshot's
 * text form, to show where libvterm alone and alacritty differ.
 *
 *     stock_vterm <cols> <rows> <escaped stream>
 *
 * The stream uses the escapes of the case files (\e \r \n \t \a \xNN \\). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vterm.h"

static char title[512];
static char replies[512];
static size_t replies_len;

static int settermprop(VTermProp prop, VTermValue *val, void *user) {
    (void)user;
    if (prop == VTERM_PROP_TITLE && val->string.initial)
        title[0] = 0;
    if (prop == VTERM_PROP_TITLE) {
        size_t have = strlen(title), add = val->string.len;
        if (have + add >= sizeof title)
            add = sizeof title - have - 1;
        memcpy(title + have, val->string.str, add);
        title[have + add] = 0;
    }
    return 1;
}

static void output(const char *s, size_t len, void *user) {
    (void)user;
    for (size_t i = 0; i < len && replies_len + 6 < sizeof replies; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c >= 0x7f)
            replies_len += (size_t)snprintf(replies + replies_len, sizeof replies - replies_len, "\\x%02x", c);
        else
            replies[replies_len++] = (char)c;
    }
}

static size_t unescape(const char *in, char *out) {
    size_t n = 0;
    for (size_t i = 0; in[i]; i++) {
        if (in[i] != '\\' || !in[i + 1]) {
            out[n++] = in[i];
            continue;
        }
        char e = in[++i];
        if (e == 'e') out[n++] = 0x1b;
        else if (e == 'r') out[n++] = '\r';
        else if (e == 'n') out[n++] = '\n';
        else if (e == 't') out[n++] = '\t';
        else if (e == 'a') out[n++] = 0x07;
        else if (e == 'x' && in[i + 1] && in[i + 2]) {
            char hex[3] = {in[i + 1], in[i + 2], 0};
            out[n++] = (char)strtoul(hex, NULL, 16);
            i += 2;
        } else out[n++] = e;
    }
    return n;
}

static void put_char(uint32_t c) {
    if (c >= 0x20 && c < 0x7f && c != '\\' && c != '[')
        putchar((int)c);
    else
        printf("\\u%x;", (unsigned)c);
}

int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    int cols = atoi(argv[1]), rows = atoi(argv[2]);
    char *bytes = malloc(strlen(argv[3]) + 1);
    size_t len = unescape(argv[3], bytes);
    VTerm *vt = vterm_new(rows, cols);
    vterm_set_utf8(vt, 1);
    vterm_output_set_callback(vt, output, NULL);
    VTermScreen *screen = vterm_obtain_screen(vt);
    static VTermScreenCallbacks callbacks = {.settermprop = settermprop};
    vterm_screen_set_callbacks(screen, &callbacks, NULL);
    vterm_screen_enable_altscreen(screen, 1);
    vterm_screen_reset(screen, 1);
    vterm_input_write(vt, bytes, len);
    VTermPos cursor;
    vterm_state_get_cursorpos(vterm_obtain_state(vt), &cursor);
    printf("cursor %d %d\n", cursor.row, cursor.col);
    for (int row = 0; row < rows; row++) {
        printf("l %d: ", row);
        int last = -1;
        VTermScreenCell cell;
        for (int col = 0; col < cols; col++) {
            vterm_screen_get_cell(screen, (VTermPos){row, col}, &cell);
            if (cell.chars[0] && cell.chars[0] != ' ')
                last = col;
        }
        for (int col = 0; col <= last; col++) {
            vterm_screen_get_cell(screen, (VTermPos){row, col}, &cell);
            if (cell.chars[0] == (uint32_t)-1) {
                put_char(' '); /* right half of a wide character, as alacritty's spacer */
                continue;
            }
            if (!cell.chars[0])
                put_char(' ');
            for (int k = 0; k < VTERM_MAX_CHARS_PER_CELL && cell.chars[k]; k++)
                put_char(cell.chars[k]);
        }
        putchar('\n');
    }
    printf("title \"%s\"\nreplies \"%.*s\"\n", title, (int)replies_len, replies);
    vterm_free(vt);
    free(bytes);
    return 0;
}

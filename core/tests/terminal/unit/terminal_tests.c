/* Ports of crates/pam-desktop-ui/src/terminal.rs tests. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pd_terminal.h"

static const pd_vt_modifiers NONE = {false, false, false, false};

static bool key_is(const char *key, pd_vt_modifiers modifiers, bool app, const char *expected, size_t len) {
    uint8_t out[32];
    size_t n = 0;
    if (!pd_vt_encode_key(key, strlen(key), modifiers, app, out, &n))
        return false;
    return n == len && memcmp(out, expected, len) == 0;
}
#define KEY(key, mods, app, lit) key_is(key, mods, app, lit, sizeof(lit) - 1)

static void keys_encode_like_xterm(void) {
    pd_vt_modifiers shift = {true, false, false, false}, control = {false, true, false, false};
    pd_vt_modifiers alt = {false, false, true, false}, meta = {false, false, false, true};
    pd_vt_modifiers control_alt = {false, true, true, false};
    CHECK(KEY("a", NONE, false, "a"));
    CHECK(KEY(" ", NONE, false, " "));
    CHECK(KEY("Enter", NONE, false, "\r"));
    CHECK(KEY("Backspace", NONE, false, "\x7f"));
    CHECK(KEY("Tab", NONE, false, "\t"));
    CHECK(KEY("Tab", shift, false, "\x1b[Z"));
    CHECK(KEY("Escape", NONE, false, "\x1b"));
    CHECK(KEY("ArrowUp", NONE, false, "\x1b[A"));
    CHECK(KEY("ArrowUp", NONE, true, "\x1bOA"));
    CHECK(KEY("ArrowLeft", control, false, "\x1b[1;5D"));
    CHECK(KEY("Home", NONE, false, "\x1b[H"));
    CHECK(KEY("End", NONE, false, "\x1b[F"));
    CHECK(KEY("PageUp", NONE, false, "\x1b[5~"));
    CHECK(KEY("Delete", shift, false, "\x1b[3;2~"));
    CHECK(KEY("F1", NONE, false, "\x1bOP"));
    CHECK(KEY("F4", NONE, false, "\x1bOS"));
    CHECK(KEY("F5", NONE, false, "\x1b[15~"));
    CHECK(KEY("F12", NONE, false, "\x1b[24~"));
    CHECK(KEY("F2", shift, false, "\x1b[1;2Q"));
    CHECK(KEY("c", control, false, "\x03"));
    CHECK(KEY("C", control, false, "\x03"));
    CHECK(KEY("[", control, false, "\x1b"));
    CHECK(KEY(" ", control, false, "\x00"));
    CHECK(KEY("b", alt, false, "\x1b" "b"));
    CHECK(KEY("Backspace", alt, false, "\x1b\x7f"));
    CHECK(KEY("x", control_alt, false, "\x1b\x18"));
    uint8_t out[32];
    size_t n;
    CHECK(!pd_vt_encode_key("Shift", 5, NONE, false, out, &n));
    CHECK(!pd_vt_encode_key("Dead_acute", 10, NONE, false, out, &n));
    CHECK(!pd_vt_encode_key("c", 1, meta, false, out, &n));
}

static void pastes_are_bracketed_and_bounded(void) {
    size_t n;
    uint8_t *bytes = pd_vt_paste_bytes("a\nb\r\nc", 6, false, &n);
    CHECK(n == 5 && memcmp(bytes, "a\rb\rc", 5) == 0);
    free(bytes);
    /* A bracketed paste carries no ESC and no ETX (alacritty's `paste`), so
     * the only end marker is the closing one. */
    bytes = pd_vt_paste_bytes("x\x1b[201~y", 8, true, &n);
    CHECK(n == 19 && memcmp(bytes, "\x1b[200~x[201~y\x1b[201~", 19) == 0);
    free(bytes);
    /* Removing the marker once rebuilt it here: "\x1b[20" + marker + "1~".
     * The shell then ran the rest as typed, with the Enter from "\n". */
    static const char nested[] = "echo a\x1b[20\x1b[201~1~\nid\n";
    bytes = pd_vt_paste_bytes(nested, sizeof nested - 1, true, &n);
    CHECK(n == 32 && memcmp(bytes, "\x1b[200~echo a[20[201~1~\rid\r\x1b[201~", 32) == 0);
    CHECK(memchr(bytes + 6, 0x1b, n - 12) == NULL);
    free(bytes);
    bytes = pd_vt_paste_bytes("a\x03" "b", 3, true, &n);
    CHECK(n == 14 && memcmp(bytes, "\x1b[200~ab\x1b[201~", 14) == 0);
    free(bytes);
    /* Not bracketed, the shell cannot tell a paste from typing: the bytes stay. */
    bytes = pd_vt_paste_bytes("a\x1b[201~\x03", 8, false, &n);
    CHECK(n == 8 && memcmp(bytes, "a\x1b[201~\x03", 8) == 0);
    free(bytes);
    size_t long_len = PD_VT_MAX_PASTE + 10;
    char *text = malloc(long_len);
    for (size_t i = 0; i < long_len; i += 2) {
        text[i] = (char)0xC3; /* é, two bytes, misaligned with the cut */
        text[i + 1] = (char)0xA9;
    }
    bytes = pd_vt_paste_bytes(text + 1, long_len - 1 - 1, false, &n);
    CHECK(n <= PD_VT_MAX_PASTE);
    free(bytes);
    bytes = pd_vt_paste_bytes(text, long_len, false, &n);
    CHECK(n <= PD_VT_MAX_PASTE && n % 2 == 0);
    free(bytes);
    free(text);
}

static void grid_size_fits_whole_cells(void) {
    size_t cols, rows;
    pd_vt_grid_size(800, 480, 8, 16, &cols, &rows);
    CHECK(cols == 100 && rows == 30);
    pd_vt_grid_size(803.9f, 495, 8, 16, &cols, &rows);
    CHECK(cols == 100 && rows == 30);
    pd_vt_grid_size(3, 3, 8, 16, &cols, &rows);
    CHECK(cols == 1 && rows == 1);
    pd_vt_grid_size(1e9f, 1e9f, 8, 16, &cols, &rows);
    CHECK(cols == PD_VT_MAX_COLS && rows == PD_VT_MAX_ROWS);
}

static void palettes_parse_and_fall_back(void) {
    pd_vt_rgba palette[16];
    const char *text = "#000000, #f00, bogus,#80112233";
    pd_vt_parse_palette(text, strlen(text), palette);
    pd_vt_theme theme;
    pd_vt_theme_default(&theme);
    CHECK(pd_vt_rgba_to_argb(palette[0]) == 0xFF000000u);
    CHECK(pd_vt_rgba_to_argb(palette[1]) == 0xFFFF0000u);
    CHECK(pd_vt_rgba_to_argb(palette[2]) == pd_vt_rgba_to_argb(theme.palette[2]));
    CHECK(pd_vt_rgba_to_argb(palette[3]) == 0x80112233u);
}

static pd_vt *term(size_t cols, size_t rows, const char *bytes) {
    pd_vt *t = pd_vt_new(cols, rows, 100, NULL, NULL);
    pd_vt_advance(t, (const uint8_t *)bytes, strlen(bytes));
    return t;
}

static void paint(const pd_vt *t, bool focused, pd_vt_draws *draws) {
    static pd_vt_theme theme;
    pd_vt_theme_default(&theme);
    pd_vt_look look = {0, 0, &theme, {"mono", 13, 400, false, ""}, 8, 16, 12, focused};
    pd_vt_draws_clear(draws);
    CHECK(pd_vt_paint_grid(t, &look, draws));
}

static const pd_vt_draw *text_at(const pd_vt_draws *draws, size_t index) {
    for (size_t i = 0; i < draws->len; i++)
        if (draws->items[i].kind == PD_VT_DRAW_TEXT && index-- == 0)
            return &draws->items[i];
    return NULL;
}

static size_t count_color(const pd_vt_draws *draws, pd_vt_rgba color, const pd_vt_draw **first) {
    size_t n = 0;
    for (size_t i = 0; i < draws->len; i++) {
        if (draws->items[i].kind == PD_VT_DRAW_RECT &&
            pd_vt_rgba_to_argb(draws->items[i].color) == pd_vt_rgba_to_argb(color)) {
            if (n == 0 && first)
                *first = &draws->items[i];
            n++;
        }
    }
    return n;
}

static void paint_tests(void) {
    pd_vt_theme theme;
    pd_vt_theme_default(&theme);
    pd_vt_draws draws = {0};

    pd_vt *t = term(20, 3, "ab\x1b[31mcd\x1b[0m \x1b[1mef\x1b[0m\r\nxy");
    paint(t, false, &draws);
    const pd_vt_draw *r0 = text_at(&draws, 0), *r1 = text_at(&draws, 1), *r2 = text_at(&draws, 2),
                     *r3 = text_at(&draws, 3);
    CHECK(r0 && strcmp(r0->text, "ab") == 0 && pd_vt_rgba_to_argb(r0->color) == pd_vt_rgba_to_argb(theme.foreground));
    CHECK(r1 && strcmp(r1->text, "cd") == 0 && r1->baseline_x == 16.0f &&
          pd_vt_rgba_to_argb(r1->color) == pd_vt_rgba_to_argb(theme.palette[1]));
    CHECK(r2 && strcmp(r2->text, "ef") == 0 && r2->baseline_x == 40.0f && r2->weight == 700);
    CHECK(r3 && strcmp(r3->text, "xy") == 0 && r3->baseline_y == 28.0f);
    CHECK(text_at(&draws, 4) == NULL);
    pd_vt_free(t);

    t = term(20, 2, "\x1b[44m    \x1b[0m  \x1b[41m  \x1b[0m\r\n\xe6\xbc\xa2x");
    paint(t, false, &draws);
    const pd_vt_draw *blue = NULL, *red = NULL;
    CHECK(count_color(&draws, theme.palette[4], &blue) == 1 && count_color(&draws, theme.palette[1], &red) == 1);
    CHECK(blue && blue->x == 0 && blue->y == 0 && blue->width == 32 && blue->height == 16);
    CHECK(red && red->x == 48 && red->width == 16);
    bool wide_ok = false, after_ok = false;
    for (size_t i = 0; text_at(&draws, i); i++) {
        const pd_vt_draw *d = text_at(&draws, i);
        if (strcmp(d->text, "\xe6\xbc\xa2") == 0)
            wide_ok = d->baseline_x == 0.0f;
        if (strcmp(d->text, "x") == 0)
            after_ok = d->baseline_x == 16.0f;
    }
    CHECK(wide_ok && after_ok);
    pd_vt_free(t);

    t = term(20, 2, "hello world");
    pd_vt_selection selection = pd_vt_selection_new(PD_VT_SELECTION_SIMPLE, (pd_vt_point){0, 6}, PD_VT_LEFT);
    pd_vt_selection_update(&selection, (pd_vt_point){0, 10}, PD_VT_RIGHT);
    pd_vt_set_selection(t, &selection);
    char *copied = pd_vt_selection_to_string(t, NULL);
    CHECK(copied && strcmp(copied, "world") == 0);
    free(copied);
    paint(t, false, &draws);
    const pd_vt_draw *selected = NULL;
    CHECK(count_color(&draws, theme.selection, &selected) == 1);
    CHECK(selected && selected->x == 48 && selected->width == 40 && selected->height == 16);
    selection = pd_vt_selection_new(PD_VT_SELECTION_SEMANTIC, (pd_vt_point){0, 1}, PD_VT_LEFT);
    pd_vt_set_selection(t, &selection);
    copied = pd_vt_selection_to_string(t, NULL);
    CHECK(copied && strcmp(copied, "hello") == 0);
    free(copied);
    pd_vt_free(t);

    t = term(10, 2, "ab");
    const pd_vt_draw *cursor = NULL;
    paint(t, true, &draws);
    CHECK(count_color(&draws, theme.cursor, &cursor) == 1);
    CHECK(cursor && cursor->x == 16 && cursor->y == 0 && cursor->width == 8 && cursor->height == 16);
    paint(t, false, &draws);
    CHECK(count_color(&draws, theme.cursor, NULL) == 4);
    pd_vt_free(t);
    t = term(10, 2, "ab\x1b[?25l");
    paint(t, true, &draws);
    CHECK(count_color(&draws, theme.cursor, NULL) == 0);
    pd_vt_free(t);

    t = term(10, 3, "one\r\ntwo\r\nthree");
    pd_vt_resize(t, 20, 5);
    CHECK(pd_vt_columns(t) == 20 && pd_vt_screen_lines(t) == 5);
    paint(t, false, &draws);
    bool one = false, three = false;
    for (size_t i = 0; text_at(&draws, i); i++) {
        one |= strstr(text_at(&draws, i)->text, "one") != NULL;
        three |= strstr(text_at(&draws, i)->text, "three") != NULL;
    }
    CHECK(one && three);
    pd_vt_free(t);
    char *lines = malloc(3000 + 1);
    for (int i = 0; i < 1000; i++)
        memcpy(lines + i * 3, "x\r\n", 3);
    lines[3000] = 0;
    t = term(10, 3, lines);
    free(lines);
    CHECK(pd_vt_history_size(t) <= 100);
    pd_vt_scroll_display(t, PD_VT_SCROLL_DELTA, 5);
    CHECK(pd_vt_display_offset(t) == 5);
    pd_vt_free(t);
    pd_vt_draws_free(&draws);
}

void terminal_tests(void) {
    keys_encode_like_xterm();
    pastes_are_bracketed_and_bounded();
    grid_size_fits_whole_cells();
    palettes_parse_and_fall_back();
    paint_tests();
}

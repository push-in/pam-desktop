/* Bounded random input for the terminal under ASan/UBSan: seeded byte
 * streams biased towards escape sequences, random chunking, resizes,
 * scrolls, selections and paints.
 *
 *   terminal_fuzz_san <seed> <iterations> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_terminal.h"

static uint64_t state;
static uint32_t next(void) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)(state >> 11);
}
static uint32_t below(uint32_t n) { return n ? next() % n : 0; }

static const char *const PIECES[] = {
    "\x1b[", "\x1b]", "\x1bP", "\x1b[?", "\x1b[?2026h", "\x1b[?2026l", "\x1b[?1049h", "\x1b[?1049l", ";", ":",
    "m", "H", "J", "K", "L", "M", "P", "@", "X", "r", "S", "T", "b", "h", "l", "\x07", "\x1b\\", "\x1b(0",
    "\x1b(B", "\x1b#8", "\x1b" "c", "\x1bM", "\x1b" "D", "\x1b" "E", "\x0e", "\x0f", "\t", "\r", "\n", "\b",
    "\xe4\xb8\xad", "\xcc\x81", "\xf0\x9f\x98\x80", "\xe2", "\x80", "\xc3", "\xff", "0;title", "4;1;rgb:ff/00/00",
    "8;id=x;http://a", "10;?", "11;?", "\x1b[38;2;1;2;3m", "\x1b[58:2::1:2:3m", "\x1b[4:3m", "\x1b[6n", "\x1b[c",
    "\x1b[>c", "\x1b[14t", "\x1b[18t", "\x1b[22t", "\x1b[23t", "\x1b[?1$p", "\x1b[4$p", "\x1b[3 q", "\x1b[4h",
    "\x1b[20h", "\x1b[?6h", "\x1b[?7l", "\x1b[3g", "\x1bH", "\x1b[2I", "\x1b[2Z", "\x1b[3J", "\x1b[2J",
};

static void listener(void *context, const pd_vt_event *event) {
    (void)context;
    char reply[128];
    if (event->kind == PD_VT_EVENT_COLOR_REQUEST)
        pd_vt_color_reply(event, 1, 2, 3, reply, sizeof reply);
    else if (event->kind == PD_VT_EVENT_TEXT_AREA_SIZE_REQUEST)
        pd_vt_text_area_reply(24, 80, 8, 16, reply, sizeof reply);
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 10) : 1;
    unsigned long iterations = argc > 2 ? strtoul(argv[2], NULL, 10) : 10000;
    state = seed * 0x9E3779B97F4A7C15ull + 1;
    pd_vt_theme theme;
    pd_vt_theme_default(&theme);
    pd_vt_look look = {4, 2, &theme, {"mono", 13, 400, false, ""}, 8, 16, 12, true};
    pd_vt_draws draws = {0};
    uint8_t buffer[4096];
    for (unsigned long round = 0; round < iterations / 200 + 1; round++) {
        pd_vt *term = pd_vt_new(1 + below(30), 1 + below(12), below(3) ? below(200) : 0, listener, NULL);
        if (!term)
            return 1;
        for (int step = 0; step < 200; step++) {
            size_t len = 0;
            size_t target = 1 + below(sizeof buffer / 2);
            while (len < target) {
                uint32_t pick = below(10);
                if (pick < 5) {
                    const char *piece = PIECES[below(sizeof PIECES / sizeof PIECES[0])];
                    size_t n = strlen(piece);
                    if (len + n > sizeof buffer)
                        break;
                    memcpy(buffer + len, piece, n);
                    len += n;
                } else if (pick < 7) {
                    buffer[len++] = (uint8_t)('0' + below(10));
                } else if (pick < 9) {
                    buffer[len++] = (uint8_t)(0x20 + below(0x5f));
                } else {
                    buffer[len++] = (uint8_t)below(256);
                }
            }
            for (size_t at = 0; at < len;) {
                size_t n = 1 + below((uint32_t)(len - at));
                pd_vt_advance(term, buffer + at, n);
                at += n;
            }
            switch (below(12)) {
            case 0: pd_vt_resize(term, 1 + below(40), 1 + below(15)); break;
            case 1: pd_vt_scroll_display(term, (pd_vt_scroll_kind)below(5), (int32_t)below(20) - 10); break;
            case 2: {
                int32_t lines = (int32_t)pd_vt_screen_lines(term), history = (int32_t)pd_vt_history_size(term);
                /* Mostly points inside the grid; sometimes past it (the API
                 * clamps those, alacritty would panic). */
                uint32_t over = below(4) ? 0 : 6;
                pd_vt_point a = {(int32_t)below((uint32_t)(lines + history) + over) - history - (int32_t)over,
                                 below((uint32_t)pd_vt_columns(term) + over)};
                pd_vt_point b = {(int32_t)below((uint32_t)(lines + history) + over) - history - (int32_t)over,
                                 below((uint32_t)pd_vt_columns(term) + over)};
                pd_vt_selection selection = pd_vt_selection_new((pd_vt_selection_type)below(4), a, below(2));
                pd_vt_selection_update(&selection, b, below(2));
                pd_vt_set_selection(term, &selection);
                size_t text_len;
                free(pd_vt_selection_to_string(term, &text_len));
                break;
            }
            case 3:
                pd_vt_draws_clear(&draws);
                look.focused = below(2);
                pd_vt_paint_grid(term, &look, &draws);
                break;
            default: break;
            }
        }
        pd_vt_free(term);
    }
    pd_vt_draws_free(&draws);
    printf("fuzz seed %llu: %lu rounds clean\n", (unsigned long long)seed, iterations / 200 + 1);
    return 0;
}

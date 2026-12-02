/* Port of the tests of crates/pam-desktop-gtk/src/aaa.rs. */
#include "../src/aaa.h"
#include "test.h"
#include "aaa_cases.h"

void test_aaa_glyph_masks_match_skia(void)
{
    for (size_t c = 0; c < sizeof SKIA / sizeof *SKIA; c++) {
        AaaMask mask;
        bool filled = aaa_fill(SKIA[c].path, SKIA[c].len, &mask);
        CHECK_MSG(filled, "%s", SKIA[c].name);
        if (!filled)
            continue;
        CHECK_MSG(mask.left == SKIA[c].left && mask.top == SKIA[c].top &&
                      mask.width == SKIA[c].width && mask.height == SKIA[c].height,
                  "%s: %d %d %zu %zu", SKIA[c].name, mask.left, mask.top, mask.width, mask.height);
        size_t n = strlen(SKIA[c].hex) / 2;
        bool same = n == mask.width * mask.height;
        for (size_t i = 0; same && i < n; i++) {
            unsigned value;
            sscanf(SKIA[c].hex + 2 * i, "%2x", &value);
            same = mask.data[i] == value;
        }
        CHECK_MSG(same, "%s data", SKIA[c].name);
        aaa_mask_free(&mask);
    }
}

void test_aaa_empty_and_degenerate_paths_fill_nothing(void)
{
    AaaMask mask;
    CHECK(!aaa_fill(NULL, 0, &mask));
    AaaVerb line[] = {{AAA_MOVE, 0, 0, 1, 1}, {AAA_LINE, 0, 0, 5, 1}, {AAA_CLOSE, 0, 0, 0, 0}};
    CHECK(!aaa_fill(line, 3, &mask));
}

void test_aaa_a_square_is_covered_exactly(void)
{
    AaaVerb square[] = {{AAA_MOVE, 0, 0, 1, 1}, {AAA_LINE, 0, 0, 4, 1}, {AAA_LINE, 0, 0, 4, 3},
                        {AAA_LINE, 0, 0, 1, 3}, {AAA_CLOSE, 0, 0, 0, 0}};
    AaaMask mask;
    CHECK(aaa_fill(square, 5, &mask));
    CHECK(mask.left == 1 && mask.top == 1 && mask.width == 3 && mask.height == 2);
    for (size_t i = 0; i < mask.width * mask.height; i++)
        CHECK(mask.data[i] == 0xFF);
    aaa_mask_free(&mask);
}

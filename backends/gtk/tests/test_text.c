/* Port of the tests of crates/pam-desktop-gtk/src/text.rs. */
#include "../src/gtk_backend.h"
#include "test.h"

#include <math.h>

void test_text_line_heights_are_blink_layout_units(void)
{
    CHECK(pgtk_text_line_height(18.56f) == 18.5625f);
    CHECK(pgtk_text_line_height(23.52f) == 23.515625f);
    CHECK(pgtk_text_line_height(20.0f) == 20.0f);
}

void test_text_faces_are_sized_in_freetype_26_6(void)
{
#define PX(size) (pgtk_text_face_size(size) / (double)PANGO_SCALE)
    CHECK(PX(12.48f) == 12.46875);
    CHECK(PX(12.16f) == 12.15625);
    CHECK(PX(14.0f) == 14.0);
#undef PX
}

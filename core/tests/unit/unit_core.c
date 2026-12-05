/* C ports of the #[cfg(test)] tests of color.rs, geometry.rs, style.rs,
 * wiremap.rs, text.rs and accessibility.rs (same names, same assertions). */
#include <float.h>

#include "pd_accessibility.h"
#include "pd_color.h"
#include "pd_geometry.h"
#include "pd_keys.h"
#include "pd_style.h"
#include "pd_text.h"
#include "pd_wiremap.h"
#include "test.h"

static bool color_eq(pd_color a, pd_color b) { return pd_color_eq(a, b); }

/* ---- color.rs ------------------------------------------------------------------ */

static void argb_round_trip(void) {
    pd_color color = pd_color_from_argb(0x80FF7F00u);
    CHECK(color_eq(color, pd_color_rgba(255, 127, 0, 128)));
    CHECK(pd_color_to_argb(color) == 0x80FF7F00u);
    CHECK(color_eq(pd_color_from_wire(-1), PD_COLOR_WHITE));
}

static void lerp_is_premultiplied(void) {
    pd_color faded = pd_color_lerp(pd_color_rgba(255, 0, 0, 255), PD_COLOR_TRANSPARENT, 0.5f);
    CHECK(color_eq(faded, pd_color_rgba(255, 0, 0, 128)));
    CHECK(color_eq(pd_color_lerp(PD_COLOR_BLACK, PD_COLOR_WHITE, 0.0f), PD_COLOR_BLACK));
    CHECK(color_eq(pd_color_lerp(PD_COLOR_BLACK, PD_COLOR_WHITE, 1.0f), PD_COLOR_WHITE));
}

/* ---- geometry.rs --------------------------------------------------------------- */

static void rect_intersection_and_union(void) {
    pd_rect a = pd_rect_new(0, 0, 10, 10), b = pd_rect_new(5, 5, 10, 10), out;
    CHECK(pd_rect_intersect(a, b, &out) && pd_rect_eq(out, pd_rect_new(5, 5, 5, 5)));
    CHECK(pd_rect_eq(pd_rect_union(a, b), pd_rect_new(0, 0, 15, 15)));
    CHECK(!pd_rect_intersect(a, pd_rect_new(20, 0, 1, 1), &out));
    CHECK(pd_rect_contains(a, pd_point_new(9.9f, 0)) && !pd_rect_contains(a, pd_point_new(10, 0)));
}

static void affine_inverse_round_trips(void) {
    pd_affine scaling = pd_affine_scaling(2, 3), rotation = pd_affine_rotation(30), translation = pd_affine_translation(7, -4);
    pd_affine step = pd_affine_then(&scaling, &rotation);
    pd_affine transform = pd_affine_then(&step, &translation);
    pd_affine inverse;
    CHECK(pd_affine_invert(&transform, &inverse));
    pd_point point = pd_point_new(3.5f, -2.0f);
    pd_point back = pd_affine_apply(&inverse, pd_affine_apply(&transform, point));
    CHECK(fabsf(back.x - point.x) < 1e-4f && fabsf(back.y - point.y) < 1e-4f);
    pd_affine flat = pd_affine_scaling(0, 1);
    CHECK(!pd_affine_invert(&flat, &inverse));
}

static void transform_around_origin_keeps_the_origin_fixed(void) {
    pd_point origin = pd_point_new(50, 20);
    pd_affine scaling = pd_affine_scaling(2, 2);
    pd_affine scaled = pd_affine_around(&scaling, origin);
    CHECK(pd_point_eq(pd_affine_apply(&scaled, origin), origin));
}

static void snapping_keeps_adjacent_edges_together(void) {
    pd_rect left = pd_rect_snapped(pd_rect_new(0, 0, 33.3f, 10), 1);
    pd_rect right = pd_rect_snapped(pd_rect_new(33.3f, 0, 33.3f, 10), 1);
    CHECK(pd_rect_right(left) == right.x);
}

/* ---- style.rs ------------------------------------------------------------------ */

static void free_gradients(pd_gradient *gradients, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pd_gradient_free(&gradients[i]);
    }
    free(gradients);
}

static bool radial(const char *wire, float *x, float *y) {
    size_t count;
    pd_gradient *gradients = pd_parse_gradients(pd_str_c(wire), &count);
    bool ok = count > 0 && pd_gradient_radii(&gradients[0], pd_size_new(200, 100), x, y);
    free_gradients(gradients, count);
    return ok;
}

#define STOPS "\"s\":[[4294901760,0,1],[0,1,1]]"

static void radial_gradients_size_their_ending_shape_like_css(void) {
    float x, y;
    CHECK(radial("[{\"t\":2," STOPS ",\"e\":0,\"z\":4,\"c\":[[0,1],[0,1]]}]", &x, &y));
    CHECK(fabsf(x - hypotf(200.0f, 100.0f)) < 0.01f && x == y);
    CHECK(radial("[{\"t\":2," STOPS ",\"e\":1,\"z\":4}]", &x, &y));
    CHECK(fabsf(x - 100.0f * (float)M_SQRT2) < 0.01f);
    CHECK(fabsf(y - 50.0f * (float)M_SQRT2) < 0.01f);
    CHECK(radial("[{\"t\":2," STOPS ",\"e\":0,\"z\":1,\"c\":[[0.2,1],[1,1]]}]", &x, &y));
    CHECK(x == 1.0f);
    CHECK(radial("[{\"t\":2," STOPS ",\"e\":1,\"z\":5,\"w\":[40,2],\"h\":[0.5,1]}]", &x, &y));
    CHECK(x == 40.0f && y == 50.0f);
}

static void resolves_radii_borders_and_shadows(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_float(&map, PD_KEY_BORDER_RADIUS, 8.0);
    pm_float(&map, PD_KEY_BORDER_TOP_LEFT_RADIUS, 2.0);
    pm_int(&map, PD_KEY_BORDER_WIDTH, 1);
    pm_int(&map, PD_KEY_BORDER_BOTTOM_WIDTH, 3);
    pm_int(&map, PD_KEY_BORDER_COLOR, 0xFF000000);
    pm_int(&map, PD_KEY_BACKGROUND_COLOR, 0xFFFFFFFF);
    pm_str(&map, PD_KEY_BOX_SHADOWS, "[[0,4,12,0,1493172224,0],[0,1,0,0,-1,1]]");
    pd_decoration decoration = pd_decoration_resolve(PD_KIND_VIEW, pd_props_new(&map));
    pd_radii expected = {2, 8, 8, 8};
    CHECK(pd_radii_eq(decoration.radii, expected));
    CHECK(decoration.border.widths[0] == 1 && decoration.border.widths[1] == 1 && decoration.border.widths[2] == 1 &&
          decoration.border.widths[3] == 3);
    CHECK(pd_border_is_visible(&decoration.border) && !pd_border_is_uniform(&decoration.border));
    CHECK(decoration.shadow_count == 2);
    CHECK(decoration.shadow_count == 2 && color_eq(decoration.shadows[0].color, pd_color_from_argb(0x59000000u)));
    CHECK(decoration.shadow_count == 2 && decoration.shadows[1].inset);
    CHECK(color_eq(decoration.background, PD_COLOR_WHITE));
    pd_decoration_free(&decoration);
    pd_propmap_free(&map);
}

static void elevation_becomes_a_shadow_only_without_css_shadows(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_float(&map, PD_KEY_ELEVATION, 4.0);
    pd_decoration decoration = pd_decoration_resolve(PD_KIND_VIEW, pd_props_new(&map));
    CHECK(decoration.shadow_count == 1);
    pd_decoration_free(&decoration);
    pm_int(&map, PD_KEY_SHADOW_COLOR, 0x40000000);
    decoration = pd_decoration_resolve(PD_KIND_VIEW, pd_props_new(&map));
    CHECK(decoration.shadow_count == 1);
    CHECK(decoration.shadow_count == 1 && color_eq(decoration.shadows[0].color, pd_color_from_argb(0x40000000u)));
    pd_decoration_free(&decoration);
    pd_propmap_free(&map);
}

static void parses_linear_gradients_and_spreads_auto_stops(void) {
    size_t count;
    pd_gradient *gradients =
        pd_parse_gradients(pd_str_c("[{\"t\":1,\"m\":1,\"a\":90,\"s\":[[-65536,0,0],[-16711936,0,0],[-16776961,0,0]]}]"), &count);
    CHECK(count == 1);
    if (count == 1) {
        CHECK(gradients[0].stop_count == 3);
        CHECK(gradients[0].stop_count == 3 && gradients[0].stops[0].offset == 0.0f &&
              gradients[0].stops[1].offset == 0.5f && gradients[0].stops[2].offset == 1.0f);
        pd_point start, end;
        CHECK(pd_gradient_line(&gradients[0], pd_size_new(100, 50), &start, &end));
        CHECK(fabsf(start.x - 0.0f) < 1e-3f && fabsf(end.x - 100.0f) < 1e-3f);
        CHECK(fabsf(start.y - 25.0f) < 1e-3f && fabsf(end.y - 25.0f) < 1e-3f);
        CHECK(color_eq(pd_gradient_color_at(&gradients[0], 0.0f), pd_color_from_argb(0xFFFF0000u)));
    }
    free_gradients(gradients, count);
}

static void radii_are_clamped_like_css(void) {
    pd_radii clamped = pd_radii_clamped(pd_radii_all(40), pd_size_new(40, 100));
    CHECK(pd_radii_eq(clamped, pd_radii_all(20)));
}

static void transform_scales_around_the_center_by_default(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_float(&map, PD_KEY_SCALE_X, 2.0);
    pm_float(&map, PD_KEY_SCALE_Y, 2.0);
    pm_float(&map, PD_KEY_TRANSLATION_X, 10.0);
    pd_affine transform = pd_resolve_transform(pd_props_new(&map), pd_size_new(100, 40));
    CHECK(pd_point_eq(pd_affine_apply(&transform, pd_point_new(50, 20)), pd_point_new(60, 20)));
    CHECK(pd_point_eq(pd_affine_apply(&transform, pd_point_new(0, 0)), pd_point_new(-40, -20)));
    pd_propmap_free(&map);
}

static void color_matrix_needs_twenty_values(void) {
    float matrix[20];
    CHECK(pd_parse_color_matrix(pd_str_c("1 0 0 0 0 0 1 0 0 0 0 0 1 0 0 0 0 0 1 0"), matrix));
    CHECK(!pd_parse_color_matrix(pd_str_c("1,0,0"), matrix));
}

/* ---- wiremap.rs ---------------------------------------------------------------- */

static void encodes_like_the_php_sdk(void) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_boolean(&map, "b", true);
    pd_wiremap_insert_text(&map, "a", pd_str_c("x"));
    pd_wiremap_insert_integer(&map, "n", 7);
    pd_wiremap_insert_float(&map, "f", 1.5);
    const char *expected = "0400" "0100" "61" "01" "01000000" "78" "0100" "62" "04" "01" "0100" "66" "03"
                           "000000000000f83f" "0100" "6e" "02" "0700000000000000";
    size_t length;
    uint8_t *bytes = pd_wiremap_encode(&map, &length);
    char hex[256] = {0};
    for (size_t i = 0; i < length && i * 2 + 2 < sizeof hex; i++) {
        snprintf(hex + i * 2, 3, "%02x", bytes[i]);
    }
    CHECK_STR(hex, expected);
    pd_wiremap decoded;
    CHECK(pd_wiremap_decode(bytes, length, &decoded) == PD_WIREMAP_OK && pd_wiremap_equal(&decoded, &map));
    pd_wiremap_free(&decoded);
    free(bytes);
    pd_wiremap_free(&map);
}

static void rejects_malformed_payloads(void) {
    pd_wiremap out;
    const uint8_t truncated[] = {1, 0};
    CHECK(pd_wiremap_decode(truncated, sizeof truncated, &out) == PD_WIREMAP_TRUNCATED);
    const uint8_t trailing[] = {0, 0, 9};
    CHECK(pd_wiremap_decode(trailing, sizeof trailing, &out) == PD_WIREMAP_TRAILING_BYTES);
    const uint8_t duplicate[] = {2, 0, 1, 0, 'a', 4, 1, 1, 0, 'a', 4, 1};
    CHECK(pd_wiremap_decode(duplicate, sizeof duplicate, &out) == PD_WIREMAP_DUPLICATE_KEY);
    const uint8_t invalid[] = {1, 0, 1, 0, '1', 4, 1};
    CHECK(pd_wiremap_decode(invalid, sizeof invalid, &out) == PD_WIREMAP_INVALID_KEY);
}

static void string_lists_round_trip(void) {
    pd_str items[3] = {pd_str_c("um"), pd_str_c("dois"), pd_str_c("tr\xc3\xaas")};
    size_t length;
    uint8_t *bytes = pd_encode_string_list(items, 3, &length);
    pd_string_list list;
    CHECK(pd_decode_string_list(bytes, length, &list));
    CHECK(list.len == 3);
    for (size_t i = 0; i < list.len && i < 3; i++) {
        CHECK(pd_str_eq(list.items[i], items[i]));
    }
    pd_string_list_free(&list);
    free(bytes);
    const uint8_t short_list[] = {1, 0, 0, 0};
    CHECK(!pd_decode_string_list(short_list, sizeof short_list, &list));
}

/* ---- text.rs ------------------------------------------------------------------- */

static pd_text_source source(const pd_propmap *map) { return pd_text_source_from_props(PD_KIND_TEXT, pd_props_new(map), 1.0f); }

static const char *run_text(const pd_text_block *block, size_t i) { return pd_string_view(&block->runs[i].text).ptr; }

static void line_heights_reach_every_backend_as_blink_layout_units(void) {
    CHECK(pd_layout_unit(18.56f) == 18.5625f);
    CHECK(pd_layout_unit(18.4f) == 18.40625f);
    const float probes[][2] = {{12.096f, 12.09375f}, {17.024f, 17.03125f}, {7.2f, 7.203125f},
                               {14.352f, 14.359375f}, {18.6667f, 18.671875f}, {13.6f, 13.59375f}};
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; i++) {
        CHECK(pd_layout_unit(probes[i][0]) == probes[i][1]);
    }
    CHECK(pd_layout_unit(23.52f) == 23.515625f);
    CHECK(pd_layout_unit(24.0f) == 24.0f);
    pd_propmap map = {NULL, 0, 0};
    pm_str(&map, PD_KEY_TEXT, "Ol\xc3\xa1");
    pm_float(&map, PD_KEY_LINE_HEIGHT, 18.56);
    pd_text_source s = source(&map);
    pd_text_block block = pd_text_source_measure_block(&s);
    CHECK(block.line_height == 18.5625f);
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void plain_text_is_one_run(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_str(&map, PD_KEY_TEXT, "Ol\xc3\xa1");
    pm_float(&map, PD_KEY_FONT_SIZE, 18.0);
    pm_int(&map, PD_KEY_FONT_WEIGHT, 700);
    pm_int(&map, PD_KEY_TEXT_TRANSFORM, 2);
    pd_text_source s = source(&map);
    pd_text_block block;
    pd_text_block_init(&block);
    pd_text_source_styled(&s, pd_opt_color_some(PD_COLOR_BLACK), 2, &block);
    CHECK(block.run_count == 1);
    CHECK_STR(run_text(&block, 0), "OL\xc3\x81");
    CHECK(block.runs[0].font.size == 18.0f);
    CHECK(block.runs[0].font.weight == 700);
    CHECK(block.runs[0].underline && !block.runs[0].strikethrough);
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void spans_split_on_code_points_and_nest(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_str(&map, PD_KEY_TEXT, "a\xc3\xa7\xc3\xa3o j\xc3\xa1 feita");
    pm_str(&map, PD_KEY_TEXT_SPANS, "0,7,,700;5,7,,,,-65536,,,,,3");
    pd_text_source s = source(&map);
    pd_text_block block;
    pd_text_block_init(&block);
    pd_opt_color none = {false, PD_COLOR_TRANSPARENT};
    pd_text_source_styled(&s, none, 1, &block);
    CHECK(block.run_count == 3);
    if (block.run_count == 3) {
        CHECK_STR(run_text(&block, 0), "a\xc3\xa7\xc3\xa3o ");
        CHECK_STR(run_text(&block, 1), "j\xc3\xa1");
        CHECK_STR(run_text(&block, 2), " feita");
        CHECK(block.runs[0].font.weight == 700);
        CHECK(block.runs[1].font.weight == 700);
        CHECK(pd_opt_color_eq(block.runs[1].color, pd_opt_color_some(pd_color_from_argb(0xFFFF0000u))));
        CHECK(block.runs[1].has_press && block.runs[1].press == 3);
        CHECK(block.runs[2].font.weight == 400);
    }
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void a_block_whose_text_is_all_in_other_fonts_keeps_its_strut(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_str(&map, PD_KEY_TEXT, "R$ 1,00");
    pm_str(&map, PD_KEY_TEXT_SPANS, "0,7,,800,,,,,,ui-monospace|Liberation Mono");
    pm_str(&map, PD_KEY_TEXT_SPAN_BOXES, "3,7,,,,,,,,,,,,,1");
    pd_text_source s = source(&map);
    pd_text_block block;
    pd_text_block_init(&block);
    pd_opt_color none = {false, PD_COLOR_TRANSPARENT};
    pd_text_source_styled(&s, none, 1, &block);
    CHECK(block.run_count == 3);
    if (block.run_count == 3) {
        CHECK_STR(run_text(&block, 0), "");
        CHECK_STR(run_text(&block, 1), "R$ ");
        CHECK_STR(run_text(&block, 2), "1,00");
        CHECK(block.runs[0].font.weight == 400);
        CHECK_STR(pd_string_view(&block.runs[1].font.family).ptr, "ui-monospace,Liberation Mono");
    }
    CHECK(block.box_count >= 1 && block.boxes[0].run_start == 2 && block.boxes[0].run_end == 3);
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void inline_block_boxes_hold_their_vertical_edges_in_the_line(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_str(&map, PD_KEY_TEXT, "a Ctrl b");
    pm_str(&map, PD_KEY_TEXT_SPAN_BOXES, "2,6,1,6,1,6,1,1,2,1,,6,,15.4,1");
    pd_text_source s = source(&map);
    pd_text_block block;
    pd_text_block_init(&block);
    pd_opt_color none = {false, PD_COLOR_TRANSPARENT};
    pd_text_source_styled(&s, none, 1, &block);
    CHECK(block.box_count == 1);
    if (block.box_count == 1) {
        pd_inline_box *box = &block.boxes[0];
        CHECK(box->inline_block);
        CHECK(pd_inline_box_edge_above(box) == 2.0f);
        CHECK(pd_inline_box_edge_below(box) == 3.0f);
        CHECK(pd_inline_box_line_box_height(box) == pd_layout_unit(15.4f) + 5.0f);
        pd_inline_box inline_box = *box;
        inline_box.inline_block = false;
        CHECK(pd_inline_box_line_box_height(&inline_box) == pd_layout_unit(15.4f));
    }
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void inline_boxes_split_runs_and_map_offsets(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_str(&map, PD_KEY_TEXT, "a Ctrl+Enter b");
    pm_str(&map, PD_KEY_TEXT_SPANS, "2,6,,600");
    pm_str(&map, PD_KEY_TEXT_SPAN_BOXES, "2,6,1,6,1,6,1,1,2,1,-1,4,-16777216,15.4;7,12,,4,,4");
    pd_text_source s = source(&map);
    pd_text_block block;
    pd_text_block_init(&block);
    pd_opt_color none = {false, PD_COLOR_TRANSPARENT};
    pd_text_source_styled(&s, none, 1, &block);
    const char *texts[] = {"a ", "Ctrl", "+", "Enter", " b"};
    CHECK(block.run_count == 5);
    for (size_t i = 0; i < block.run_count && i < 5; i++) {
        CHECK_STR(run_text(&block, i), texts[i]);
    }
    CHECK(block.box_count == 2);
    if (block.box_count == 2) {
        CHECK(block.boxes[0].run_start == 1 && block.boxes[0].run_end == 2);
        CHECK(pd_inline_box_leading(&block.boxes[0]) == 7.0f);
        CHECK(block.boxes[0].border[0] == 1 && block.boxes[0].border[1] == 1 && block.boxes[0].border[2] == 2 &&
              block.boxes[0].border[3] == 1);
        CHECK(block.boxes[0].line_height == pd_layout_unit(15.4f));
        CHECK(!block.boxes[0].inline_block);
        CHECK(block.boxes[1].run_start == 3 && block.boxes[1].run_end == 4);
        CHECK(pd_inline_box_trailing(&block.boxes[1]) == 4.0f);
    }
    size_t count;
    pd_spacer *spacers = pd_text_block_spacers(&block, &count);
    CHECK(count == 4);
    if (count == 4) {
        CHECK(spacers[0].run == 1 && spacers[0].character == PD_SPACER_OPEN);
        CHECK(spacers[1].run == 2 && spacers[1].character == PD_SPACER_CLOSE);
        CHECK(spacers[2].run == 3 && spacers[2].character == PD_SPACER_OPEN);
        CHECK(spacers[3].run == 4 && spacers[3].character == PD_SPACER_CLOSE);
    }
    free(spacers);
    pd_spacer_map offsets = pd_text_block_spacer_map(&block);
    CHECK(pd_spacer_map_layout_index(&offsets, 2, true) == 3);
    CHECK(pd_spacer_map_layout_index(&offsets, 2, false) == 2);
    CHECK(pd_spacer_map_layout_index(&offsets, 6, false) == 7);
    CHECK(pd_spacer_map_layout_index(&offsets, 14, false) == 18);
    const uint32_t pairs[][2] = {{0, 0}, {2, 2}, {3, 2}, {7, 6}, {8, 6}, {9, 7}, {18, 14}};
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        CHECK(pd_spacer_map_paragraph_index(&offsets, pairs[i][0]) == pairs[i][1]);
    }
    pd_spacer_map_free(&offsets);
    /* Nested boxes on one range: outer opens first, inner closes first. */
    pd_text_block nested = pd_text_block_clone(&block);
    free(nested.boxes);
    nested.boxes = pd_xcalloc(2, sizeof(pd_inline_box));
    nested.box_count = 2;
    nested.boxes[0].run_start = nested.boxes[1].run_start = 1;
    nested.boxes[0].run_end = nested.boxes[1].run_end = 2;
    spacers = pd_text_block_spacers(&nested, &count);
    CHECK(count == 4);
    if (count == 4) {
        CHECK(spacers[0].character == PD_SPACER_OPEN && spacers[0].box_index == 0);
        CHECK(spacers[1].character == PD_SPACER_OPEN && spacers[1].box_index == 1);
        CHECK(spacers[2].character == PD_SPACER_CLOSE && spacers[2].box_index == 1);
        CHECK(spacers[3].character == PD_SPACER_CLOSE && spacers[3].box_index == 0);
    }
    free(spacers);
    pd_text_block_free(&nested);
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void single_line_inputs_measure_one_line(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_int(&map, PD_KEY_NUMBER_OF_LINES, 3);
    CHECK(pd_text_source_from_props(PD_KIND_INPUT, pd_props_new(&map), 1.0f).max_lines == 1);
    CHECK(pd_text_source_from_props(PD_KIND_TEXT, pd_props_new(&map), 1.0f).max_lines == 3);
    pd_propmap_free(&map);
}

static void font_scale_respects_the_node_policy(void) {
    pd_propmap map = {NULL, 0, 0};
    CHECK(pd_effective_font_scale(pd_props_new(&map), 1.5f) == 1.5f);
    pm_float(&map, PD_KEY_TEXT_MAX_FONT_SIZE_MULTIPLIER, 1.2);
    CHECK(pd_effective_font_scale(pd_props_new(&map), 1.5f) == 1.2f);
    pm_bool(&map, PD_KEY_TEXT_ALLOW_FONT_SCALING, false);
    CHECK(pd_effective_font_scale(pd_props_new(&map), 1.5f) == 1.0f);
    pd_propmap_free(&map);
}

static void utf16_offsets_convert_without_splitting_pairs(void) {
    pd_str text = pd_str_c("a\xf0\x9f\x98\x80\xc3\xa9");
    CHECK(pd_utf16_len(text) == 4);
    CHECK(pd_utf16_to_char_offset(text, 0) == 0);
    CHECK(pd_utf16_to_char_offset(text, 1) == 1);
    CHECK(pd_utf16_to_char_offset(text, 2) == 1);
    CHECK(pd_utf16_to_char_offset(text, 3) == 2);
    CHECK(pd_utf16_to_char_offset(text, 99) == 3);
    CHECK(pd_char_to_utf16_offset(text, 2) == 3);
    CHECK(pd_char_to_utf16_offset(text, 99) == 4);
}

static void capitalize_only_touches_word_starts(void) {
    pd_string out = {NULL, 0, 0};
    pd_transform_text(pd_str_c("ol\xc3\xa1 mundo-novo"), 4, &out);
    CHECK_STR(pd_string_view(&out).ptr, "Ol\xc3\xa1 Mundo-Novo");
    pd_string_free(&out);
}

/* ---- accessibility.rs ---------------------------------------------------------- */

static bool resolve(uint8_t kind, const pd_propmap *map, bool pressable, pd_accessibility *out) {
    return pd_accessibility_resolve(kind, pd_props_new(map), pressable, out);
}

static void plain_views_have_nothing_to_say(void) {
    pd_propmap map = {NULL, 0, 0};
    pd_accessibility a;
    CHECK(!resolve(PD_KIND_VIEW, &map, false, &a));
    pm_float(&map, PD_KEY_WIDTH, 10.0);
    CHECK(!resolve(PD_KIND_COLUMN, &map, false, &a));
    pd_propmap_free(&map);
}

static void kinds_bring_their_role(void) {
    pd_propmap map = {NULL, 0, 0};
    pd_accessibility a;
    CHECK(resolve(PD_KIND_TEXT, &map, false, &a) && a.role == PD_ROLE_TEXT);
    pd_accessibility_free(&a);
    CHECK(resolve(PD_KIND_VIEW, &map, true, &a) && a.role == PD_ROLE_BUTTON);
    pd_accessibility_free(&a);
    pm_bool(&map, PD_KEY_CHECKED, true);
    CHECK(resolve(PD_KIND_SWITCH, &map, true, &a) && a.role == PD_ROLE_SWITCH && a.has_checked &&
          a.checked == PD_CHECKED);
    pd_accessibility_free(&a);
    pd_propmap_free(&map);
    CHECK(resolve(PD_KIND_IMAGE, &map, false, &a) && a.hidden);
    pd_accessibility_free(&a);
    pm_str(&map, PD_KEY_ACCESSIBILITY_LABEL, "Logo");
    CHECK(resolve(PD_KIND_IMAGE, &map, false, &a) && !a.hidden && a.role == PD_ROLE_IMAGE &&
          pd_str_eq_c(pd_string_view(&a.label), "Logo"));
    pd_accessibility_free(&a);
    pd_propmap_free(&map);
}

static void authored_properties_win(void) {
    pd_propmap map = {NULL, 0, 0};
    pm_int(&map, PD_KEY_ACCESSIBILITY_ROLE, 10);
    pm_str(&map, PD_KEY_ACCESSIBILITY_HINT, "Opens the menu");
    pm_str(&map, PD_KEY_TEST_ID, "title");
    pm_bool(&map, PD_KEY_ACCESSIBILITY_EXPANDED, false);
    pm_int(&map, PD_KEY_ACCESSIBILITY_LIVE_REGION, 3);
    pm_float(&map, PD_KEY_ACCESSIBILITY_VALUE_MIN, 0.0);
    pm_float(&map, PD_KEY_ACCESSIBILITY_VALUE_MAX, 10.0);
    pm_float(&map, PD_KEY_ACCESSIBILITY_VALUE_NOW, 4.0);
    pm_bool(&map, PD_KEY_ENABLED, false);
    pd_accessibility a;
    CHECK(resolve(PD_KIND_VIEW, &map, false, &a));
    CHECK(a.role == PD_ROLE_HEADING);
    CHECK(pd_str_eq_c(pd_string_view(&a.hint), "Opens the menu"));
    CHECK(pd_str_eq_c(pd_string_view(&a.identifier), "title"));
    CHECK(a.has_expanded && !a.expanded);
    CHECK(a.live == PD_LIVE_ASSERTIVE);
    CHECK(a.has_range && a.range[0] == 0.0f && a.range[1] == 10.0f && a.range[2] == 4.0f);
    CHECK(a.disabled);
    pd_accessibility_free(&a);
    pd_propmap_free(&map);
}

static void hiding_roles_and_importance(void) {
    pd_propmap map = {NULL, 0, 0};
    pd_accessibility a;
    pm_int(&map, PD_KEY_ACCESSIBILITY_ROLE, 17);
    CHECK(resolve(PD_KIND_TEXT, &map, false, &a) && a.hidden);
    pd_accessibility_free(&a);
    pd_propmap_free(&map);
    pm_int(&map, PD_KEY_ACCESSIBILITY_IMPORTANCE, 4);
    CHECK(resolve(PD_KIND_VIEW, &map, false, &a) && a.hidden && a.hide_descendants);
    pd_accessibility_free(&a);
    pd_propmap_free(&map);
}

static void free_actions(pd_a11y_action *actions, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pd_string_free(&actions[i].name);
        pd_string_free(&actions[i].label);
    }
    free(actions);
}

static void actions_need_the_handler_and_a_valid_list(void) {
    const char *list = "[{\"name\":\"archive\",\"label\":\"Archive\"},{\"name\":\"mark.read\",\"label\":\"Mark as read\"}]";
    pd_propmap map = {NULL, 0, 0};
    pd_accessibility a;
    pm_str(&map, PD_KEY_ACCESSIBILITY_ACTIONS, list);
    CHECK(!resolve(PD_KIND_VIEW, &map, false, &a));
    pm_bool(&map, PD_KEY_ON_ACCESSIBILITY_ACTION, true);
    CHECK(resolve(PD_KIND_VIEW, &map, false, &a));
    CHECK(a.action_count == 2);
    if (a.action_count == 2) {
        CHECK(pd_str_eq_c(pd_string_view(&a.actions[1].name), "mark.read"));
        CHECK(pd_str_eq_c(pd_string_view(&a.actions[1].label), "Mark as read"));
    }
    pd_accessibility_free(&a);
    pd_propmap_free(&map);
    const char *rejected[] = {
        "[{\"name\":\"Bad\",\"label\":\"x\"}]",
        "[{\"name\":\"a\",\"label\":\"x\"},{\"name\":\"a\",\"label\":\"y\"}]",
        "[{\"name\":\"a\",\"label\":\"x\",\"extra\":1}]",
    };
    for (size_t i = 0; i < 3; i++) {
        size_t count;
        pd_a11y_action *actions = pd_accessibility_parse_actions(pd_str_c(rejected[i]), &count);
        CHECK(count == 0);
        free_actions(actions, count);
    }
}

static void fingerprints_follow_changes(void) {
    pd_accessibility a;
    memset(&a, 0, sizeof a);
    a.role = PD_ROLE_BUTTON;
    pd_string_push_str(&a.label, pd_str_c("Save"));
    pd_accessibility b = pd_accessibility_clone(&a);
    CHECK(pd_accessibility_fingerprint(&a) == pd_accessibility_fingerprint(&b));
    b.disabled = true;
    CHECK(pd_accessibility_fingerprint(&a) != pd_accessibility_fingerprint(&b));
    pd_accessibility_free(&a);
    pd_accessibility_free(&b);
}

#define T(name) {#name, name}

const pd_test pd_core_tests[] = {
    T(argb_round_trip),
    T(lerp_is_premultiplied),
    T(rect_intersection_and_union),
    T(affine_inverse_round_trips),
    T(transform_around_origin_keeps_the_origin_fixed),
    T(snapping_keeps_adjacent_edges_together),
    T(radial_gradients_size_their_ending_shape_like_css),
    T(resolves_radii_borders_and_shadows),
    T(elevation_becomes_a_shadow_only_without_css_shadows),
    T(parses_linear_gradients_and_spreads_auto_stops),
    T(radii_are_clamped_like_css),
    T(transform_scales_around_the_center_by_default),
    T(color_matrix_needs_twenty_values),
    T(encodes_like_the_php_sdk),
    T(rejects_malformed_payloads),
    T(string_lists_round_trip),
    T(line_heights_reach_every_backend_as_blink_layout_units),
    T(plain_text_is_one_run),
    T(spans_split_on_code_points_and_nest),
    T(a_block_whose_text_is_all_in_other_fonts_keeps_its_strut),
    T(inline_block_boxes_hold_their_vertical_edges_in_the_line),
    T(inline_boxes_split_runs_and_map_offsets),
    T(single_line_inputs_measure_one_line),
    T(font_scale_respects_the_node_policy),
    T(utf16_offsets_convert_without_splitting_pairs),
    T(capitalize_only_touches_word_starts),
    T(plain_views_have_nothing_to_say),
    T(kinds_bring_their_role),
    T(authored_properties_win),
    T(hiding_roles_and_importance),
    T(actions_need_the_handler_and_a_valid_list),
    T(fingerprints_follow_changes),
};
const size_t pd_core_test_count = sizeof pd_core_tests / sizeof pd_core_tests[0];

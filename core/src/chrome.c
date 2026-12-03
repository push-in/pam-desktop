/* Host chrome builder (chrome.rs) and Rust's Display of floats. */
#include "pd_chrome.h"
#include "pd_rust_fmt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_keys.h"
#include "pd_text.h"

/* ---- property bags ------------------------------------------------------------- */

void pd_props_put_int(pd_propmap *map, uint16_t key, int64_t value) {
    pam_value v = pd_value_integer(value);
    pd_propmap_insert(map, key, &v);
}

void pd_props_put_float(pd_propmap *map, uint16_t key, double value) {
    pam_value v = pd_value_float(value);
    pd_propmap_insert(map, key, &v);
}

void pd_props_put_str(pd_propmap *map, uint16_t key, pd_str value) {
    pam_value v = pd_value_string(value);
    pd_propmap_insert(map, key, &v);
}

/* ---- Display of floats ------------------------------------------------------------ */

static void display(pd_string *out, double value, bool single) {
    if (isnan(value)) {
        pd_string_push(out, "NaN", 3);
        return;
    }
    if (signbit(value)) {
        pd_string_push(out, "-", 1);
        value = -value;
    }
    if (isinf(value)) {
        pd_string_push(out, "inf", 3);
        return;
    }
    if (value == 0.0) {
        pd_string_push(out, "0", 1);
        return;
    }
    char buffer[64];
    for (int precision = 0; precision < 17; precision++) {
        snprintf(buffer, sizeof buffer, "%.*e", precision, value);
        /* The C locale may print another decimal separator. */
        for (char *c = buffer; *c; c++) {
            if (!(*c >= '0' && *c <= '9') && *c != 'e' && *c != '+' && *c != '-') {
                *c = '.';
            }
        }
        bool exact;
        if (single) {
            float back;
            exact = pd_parse_f32(pd_str_c(buffer), &back) && back == (float)value;
        } else {
            double back;
            exact = pd_parse_f64(pd_str_c(buffer), &back) && back == value;
        }
        if (exact) {
            break;
        }
    }
    char digits[40];
    size_t count = 0;
    const char *c = buffer;
    for (; *c && *c != 'e'; c++) {
        if (*c >= '0' && *c <= '9') {
            digits[count++] = *c;
        }
    }
    long exponent = *c == 'e' ? strtol(c + 1, NULL, 10) : 0;
    while (count > 1 && digits[count - 1] == '0') {
        count--;
    }
    long point = exponent + 1; /* digits before the decimal point */
    if (point <= 0) {
        pd_string_push(out, "0.", 2);
        for (long i = 0; i < -point; i++) {
            pd_string_push(out, "0", 1);
        }
        pd_string_push(out, digits, count);
    } else if ((size_t)point >= count) {
        pd_string_push(out, digits, count);
        for (size_t i = count; i < (size_t)point; i++) {
            pd_string_push(out, "0", 1);
        }
    } else {
        pd_string_push(out, digits, (size_t)point);
        pd_string_push(out, ".", 1);
        pd_string_push(out, digits + point, count - (size_t)point);
    }
}

/* One Display of f32 in the core: rust_fmt.c. */
void pd_display_f32(pd_string *out, float value) { pd_rust_fmt_f32(out, value); }
void pd_display_f64(pd_string *out, double value) { display(out, value, false); }

/* ---- Builder ------------------------------------------------------------------------- */

void pd_builder_init(pd_builder *builder, pd_ctx *ctx, pd_measure *measure) {
    builder->ctx = ctx;
    builder->measure = measure;
    builder->order = 0;
}

void pd_builder_set_frame(pd_builder *builder, pd_node_id id, pd_rect frame) {
    pd_scene_set_synthetic_frame(builder->ctx->scene, id, frame);
}

static pd_text_metrics measure(pd_builder *builder, const pd_text_block *block, float width) {
    pd_text_metrics metrics = {0};
    builder->measure->measure(builder->measure->context, block, width, &metrics);
    return metrics;
}

pd_node_id pd_builder_view(pd_builder *builder, pd_node_id parent, uint8_t kind, pd_rect frame, pd_propmap *props,
                           int32_t command) {
    builder->order++;
    pd_action action = {PD_ACTION_CHROME, 0, 0, (uint16_t)(command < 0 ? 0 : command)};
    return pd_scene_add_synthetic(builder->ctx->scene, parent, kind, props, frame, builder->order,
                                  command < 0 ? NULL : &action);
}

static pd_node_id text_node(pd_builder *builder, pd_node_id parent, float x, float y, float width, pd_str content,
                            const pd_text_style *style) {
    pd_propmap props = {0};
    pd_props_put_str(&props, PD_KEY_TEXT, content);
    pd_props_put_float(&props, PD_KEY_FONT_SIZE, (double)style->size);
    pd_props_put_int(&props, PD_KEY_FONT_WEIGHT, style->weight);
    pd_props_put_int(&props, PD_KEY_TEXT_COLOR, style->color);
    /* Chrome never takes the pointer away from the row it sits in. */
    pd_props_put_int(&props, PD_KEY_POINTER_EVENTS, 2);
    if (style->mono) {
        pd_props_put_str(&props, PD_KEY_FONT_FAMILY, pd_str_c(PD_MONOSPACE));
    } else if (style->family.len > 0) {
        pd_props_put_str(&props, PD_KEY_FONT_FAMILY, style->family);
    }
    if (style->max_lines > 0) {
        pd_props_put_int(&props, PD_KEY_NUMBER_OF_LINES, style->max_lines);
    }
    if (style->centered) {
        pd_props_put_int(&props, PD_KEY_TEXT_ALIGN, 2);
    }
    return pd_builder_view(builder, parent, PD_KIND_TEXT, pd_rect_new(x, y, width, style->size * 1.4f), &props, -1);
}

/* The block of `id` measured at `width`; `fallback` when it has none. */
static bool measured(pd_builder *builder, pd_node_id id, float width, pd_text_metrics *out) {
    pd_text_block block;
    if (!pd_scene_text_block(builder->ctx->scene, id, &block)) {
        return false;
    }
    *out = measure(builder, &block, width);
    pd_text_block_free(&block);
    return true;
}

float pd_builder_text_height(pd_builder *builder, float width, pd_str content, const pd_text_style *style) {
    pd_node_id id = text_node(builder, 0, 0.0f, 0.0f, width, content, style);
    pd_text_metrics metrics;
    float height = measured(builder, id, width, &metrics) ? metrics.height : style->size * 1.4f;
    pd_scene_remove_synthetic(builder->ctx->scene, id);
    return height;
}

float pd_builder_text_width(pd_builder *builder, pd_str content, const pd_text_style *style) {
    pd_node_id id = text_node(builder, 0, 0.0f, 0.0f, 10000.0f, content, style);
    pd_text_metrics metrics;
    float width = measured(builder, id, INFINITY, &metrics) ? metrics.width : 0.0f;
    pd_scene_remove_synthetic(builder->ctx->scene, id);
    return width;
}

float pd_builder_text(pd_builder *builder, pd_node_id parent, float x, float y, float width, pd_str content,
                      const pd_text_style *style) {
    pd_node_id id = text_node(builder, parent, x, y, width, content, style);
    pd_text_metrics metrics;
    float height = measured(builder, id, width, &metrics) ? metrics.height : style->size * 1.4f;
    pd_scene_set_synthetic_frame(builder->ctx->scene, id, pd_rect_new(x, y, width, height));
    return height;
}

void pd_builder_button(pd_builder *builder, pd_node_id parent, pd_rect frame, pd_str label, int64_t background,
                       int64_t color, bool has_border, int64_t border, uint16_t command) {
    pd_propmap props = {0};
    pd_props_put_str(&props, PD_KEY_TEXT, label);
    pd_props_put_float(&props, PD_KEY_FONT_SIZE, 14.0);
    pd_props_put_int(&props, PD_KEY_FONT_WEIGHT, 600);
    pd_props_put_int(&props, PD_KEY_TEXT_COLOR, color);
    pd_props_put_int(&props, PD_KEY_TEXT_ALIGN, 2);
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, background);
    pd_props_put_float(&props, PD_KEY_BORDER_RADIUS, 10.0);
    pd_props_put_str(&props, PD_KEY_CURSOR, pd_str_c("pointer"));
    pd_props_put_int(&props, PD_KEY_ACCESSIBILITY_ROLE, 2);
    if (has_border) {
        pd_props_put_float(&props, PD_KEY_BORDER_WIDTH, 1.0);
        pd_props_put_int(&props, PD_KEY_BORDER_COLOR, border);
    }
    pd_builder_view(builder, parent, PD_KIND_TEXT, frame, &props, command);
}

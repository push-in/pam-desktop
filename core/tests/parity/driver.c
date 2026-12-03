/* C side of the parity check: replays the cases of gen_cases.py against the
 * C render core and prints exactly what recorder/src/main.rs prints for the
 * Rust one. Usage: parity_driver < cases.txt > out.txt */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_accessibility.h"
#include "pd_backend_view.h"
#include "pd_cursor.h"
#include "pd_frame_dump.h"
#include "pd_hash.h"
#include "pd_json.h"
#include "pd_keys.h"
#include "pd_scene.h"
#include "pd_style.h"
#include "pd_text.h"
#include "pd_unicode.h"
#include "pd_wiremap.h"
#include "trace.h"

/* ---- output ------------------------------------------------------------------------ */

static pd_string OUT;

static void w_raw(const char *text) { pd_string_push(&OUT, text, strlen(text)); }
static void w_word(const char *text) {
    w_raw(" ");
    w_raw(text);
}
static void w_f(float v) { pd_trace_f32(&OUT, v); }
static void w_d(double v) {
    if (isnan(v)) {
        w_raw(" nan");
        return;
    }
    char b[24];
    snprintf(b, sizeof b, " %016" PRIx64, pd_f64_bits(v));
    w_raw(b);
}
static void w_u(uint64_t v) { pd_trace_u64(&OUT, v); }
static void w_i(int64_t v) {
    char b[32];
    snprintf(b, sizeof b, " %" PRId64, v);
    w_raw(b);
}
static void w_x64(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, " %016" PRIx64, v);
    w_raw(b);
}
static void w_b(bool v) { w_raw(v ? " 1" : " 0"); }
static void w_s(const char *p, size_t n) { pd_trace_str(&OUT, p, n); }
static void w_str(pd_str s) { w_s(s.ptr, s.len); }
static void w_y(const uint8_t *p, size_t n) {
    static const char hex[] = "0123456789abcdef";
    w_raw(" y");
    for (size_t i = 0; i < n; i++) {
        char pair[2] = {hex[p[i] >> 4], hex[p[i] & 15]};
        pd_string_push(&OUT, pair, 2);
    }
}
static void w_none(void) { w_raw(" -"); }
static void w_c(pd_color c) { pd_trace_color(&OUT, pd_view_color(c)); }
static void w_oc(pd_opt_color c) {
    if (c.some) {
        w_c(c.value);
    } else {
        w_none();
    }
}
static void w_end(void) { w_raw("\n"); }
static void w_rect(pd_rect r) {
    w_f(r.x);
    w_f(r.y);
    w_f(r.width);
    w_f(r.height);
}
static void w_point(pd_point p) {
    w_f(p.x);
    w_f(p.y);
}
static void w_size(pd_size s) {
    w_f(s.width);
    w_f(s.height);
}
static void w_insets(pd_insets i) {
    w_f(i.left);
    w_f(i.top);
    w_f(i.right);
    w_f(i.bottom);
}
static void w_affine(pd_affine t) {
    w_f(t.a);
    w_f(t.b);
    w_f(t.c);
    w_f(t.d);
    w_f(t.tx);
    w_f(t.ty);
}
static void w_radii(pd_radii r) {
    w_f(r.top_left);
    w_f(r.top_right);
    w_f(r.bottom_right);
    w_f(r.bottom_left);
}

static void w_shadow(const pd_shadow *s) {
    w_point(s->offset);
    w_f(s->blur);
    w_f(s->spread);
    w_c(s->color);
    w_b(s->inset);
}

static void w_gradient(const pd_gradient *g) {
    w_u((uint64_t)g->shape.kind);
    switch (g->shape.kind) {
    case PD_GRADIENT_LINEAR: w_f(g->shape.angle); break;
    case PD_GRADIENT_LINEAR_POINTS:
        w_point(g->shape.start);
        w_point(g->shape.end);
        break;
    case PD_GRADIENT_RADIAL:
        w_point(g->shape.center);
        w_b(g->shape.circle);
        w_u((uint64_t)g->shape.extent.kind);
        if (g->shape.extent.kind == PD_EXTENT_EXPLICIT) {
            w_f(g->shape.extent.horizontal);
            w_b(g->shape.extent.horizontal_fraction);
            w_f(g->shape.extent.vertical);
            w_b(g->shape.extent.vertical_fraction);
        }
        break;
    case PD_GRADIENT_CONIC:
        w_point(g->shape.center);
        w_f(g->shape.angle);
        break;
    }
    w_u(g->stop_count);
    for (size_t i = 0; i < g->stop_count; i++) {
        w_c(g->stops[i].color);
        w_f(g->stops[i].offset);
    }
    w_b(g->repeating);
}

static void w_backdrop_box(const pd_backdrop_box *b) {
    w_rect(b->rect);
    w_radii(b->radii);
    if (b->has_shadow) {
        w_shadow(&b->shadow);
    } else {
        w_none();
    }
    w_oc(b->fill);
    if (b->has_clip) {
        w_rect(b->clip);
    } else {
        w_none();
    }
}

/* Through the backend views, like the scene's own calls. */
static void w_decoration(const pd_decoration *d) {
    pd_view_arena arena = {NULL, 0, 0};
    pam_desktop_decoration view;
    pd_view_decoration(&arena, d, &view);
    pd_trace_decoration(&OUT, &view);
    pd_view_arena_free(&arena);
}

static void w_text_block(const pd_text_block *b) {
    pd_view_arena arena = {NULL, 0, 0};
    pam_desktop_text_block view;
    pd_view_text_block(&arena, b, &view);
    pd_trace_text_block(&OUT, &view);
    pd_view_arena_free(&arena);
}

static void w_accessibility(const pd_accessibility *a) {
    if (!a) {
        pd_trace_accessibility(&OUT, NULL);
        return;
    }
    pd_view_arena arena = {NULL, 0, 0};
    pam_desktop_accessibility view;
    pd_view_accessibility(&arena, a, &view);
    pd_trace_accessibility(&OUT, &view);
    pd_view_arena_free(&arena);
}

static void w_value(const pam_value *v) {
    if (!v) {
        w_none();
        return;
    }
    switch (v->tag) {
    case PAM_VALUE_STRING:
        w_word("S");
        w_s((const char *)v->u.bytes, v->length);
        break;
    case PAM_VALUE_INTEGER:
        w_word("I");
        w_i(v->u.integer);
        break;
    case PAM_VALUE_FLOAT:
        w_word("F");
        w_d(v->u.number);
        break;
    case PAM_VALUE_BOOLEAN:
        w_word("B");
        w_b(v->boolean != 0);
        break;
    default:
        w_word("Y");
        w_y(v->u.bytes, v->length);
        break;
    }
}

static void w_propmap(const pd_propmap *map) {
    w_u(map->len);
    for (size_t i = 0; i < map->len; i++) {
        w_u(map->items[i].key);
        w_value(&map->items[i].value);
    }
}

/* ---- input ------------------------------------------------------------------------- */

typedef struct tok {
    char *p;
} tok;

static char *t_tok(tok *t) {
    while (*t->p == ' ' || *t->p == '\t') {
        t->p++;
    }
    if (!*t->p) {
        fprintf(stderr, "missing token\n");
        exit(2);
    }
    char *start = t->p;
    while (*t->p && *t->p != ' ' && *t->p != '\t') {
        t->p++;
    }
    if (*t->p) {
        *t->p++ = '\0';
    }
    return start;
}

static bool t_peek_dash(tok *t) {
    char *p = t->p;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p[0] == '-' && (p[1] == '\0' || p[1] == ' ' || p[1] == '\t');
}

static uint64_t t_u64(tok *t) { return strtoull(t_tok(t), NULL, 10); }
static int64_t t_i64(tok *t) { return strtoll(t_tok(t), NULL, 10); }
static float t_f32(tok *t) { return pd_f32_from_bits((uint32_t)strtoul(t_tok(t) + 1, NULL, 16)); }

static int hexval(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

/* malloc'd, NUL terminated. */
static uint8_t *unhex(const char *text, size_t *len) {
    size_t n = strlen(text) / 2;
    uint8_t *out = pd_xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(hexval(text[2 * i]) << 4 | hexval(text[2 * i + 1]));
    }
    out[n] = 0;
    *len = n;
    return out;
}

typedef struct owned_str {
    char *ptr;
    size_t len;
} owned_str;

static owned_str t_string(tok *t) {
    owned_str s;
    s.ptr = (char *)unhex(t_tok(t) + 2, &s.len);
    return s;
}
static pd_str view(owned_str s) { return pd_str_make(s.ptr, s.len); }

/* Owned value; false for "N". */
static bool t_value(tok *t, pam_value *out) {
    char *s = t_tok(t);
    memset(out, 0, sizeof *out);
    if (strcmp(s, "N") == 0) {
        return false;
    }
    size_t n;
    switch (s[0]) {
    case 'S':
    case 'Y':
        out->tag = s[0] == 'S' ? PAM_VALUE_STRING : PAM_VALUE_BYTES;
        out->u.bytes = unhex(s + 2, &n);
        out->length = (uint32_t)n;
        out->owned = 1;
        break;
    case 'I': *out = pd_value_integer(strtoll(s + 2, NULL, 10)); break;
    case 'F': *out = pd_value_float(pd_f64_from_bits(strtoull(s + 2, NULL, 16))); break;
    case 'B': *out = pd_value_boolean(s[2] == '1'); break;
    default: fprintf(stderr, "bad value %s\n", s); exit(2);
    }
    return true;
}

static pd_propmap t_props(tok *t) {
    pd_propmap map = {NULL, 0, 0};
    uint64_t count = t_u64(t);
    for (uint64_t i = 0; i < count; i++) {
        uint16_t key = (uint16_t)t_u64(t);
        pam_value value;
        if (t_value(t, &value)) {
            pd_propmap_insert_owned(&map, key, value);
        }
    }
    return map;
}

static bool t_opt_props(tok *t, pd_propmap *out) {
    if (t_peek_dash(t)) {
        t_tok(t);
        return false;
    }
    *out = t_props(t);
    return true;
}

static pd_rect t_rect(tok *t) {
    float x = t_f32(t), y = t_f32(t), w = t_f32(t), h = t_f32(t);
    return pd_rect_new(x, y, w, h);
}

static pd_affine t_affine(tok *t) {
    pd_affine a;
    a.a = t_f32(t);
    a.b = t_f32(t);
    a.c = t_f32(t);
    a.d = t_f32(t);
    a.tx = t_f32(t);
    a.ty = t_f32(t);
    return a;
}

static pd_node_id *t_ids(tok *t, size_t *count) {
    *count = (size_t)t_u64(t);
    pd_node_id *ids = pd_xcalloc(*count ? *count : 1, sizeof(pd_node_id));
    for (size_t i = 0; i < *count; i++) {
        ids[i] = t_u64(t);
    }
    return ids;
}

/* ---- function cases ------------------------------------------------------------------ */

static int cmp_u16(const void *a, const void *b) {
    return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static void props_case(tok *t) {
    pd_propmap base = t_props(t);
    pd_propmap o[3];
    bool has[3];
    for (int i = 0; i < 3; i++) {
        has[i] = t_opt_props(t, &o[i]);
    }
    pd_props props = pd_props_with_overlays(&base, has[0] ? &o[0] : NULL, has[1] ? &o[1] : NULL,
                                            has[2] ? &o[2] : NULL);
    size_t total = base.len + 2;
    for (int i = 0; i < 3; i++) {
        total += has[i] ? o[i].len : 0;
    }
    uint16_t *keys = pd_xmalloc(sizeof(uint16_t) * total);
    size_t n = 0;
    for (size_t i = 0; i < base.len; i++) {
        keys[n++] = base.items[i].key;
    }
    for (int k = 0; k < 3; k++) {
        for (size_t i = 0; has[k] && i < o[k].len; i++) {
            keys[n++] = o[k].items[i].key;
        }
    }
    keys[n++] = 1;
    keys[n++] = 5;
    qsort(keys, n, sizeof(uint16_t), cmp_u16);
    for (size_t i = 0; i < n; i++) {
        if (i > 0 && keys[i] == keys[i - 1]) {
            continue;
        }
        uint16_t k = keys[i];
        float f;
        int64_t integer;
        bool flag;
        pd_str text;
        const uint8_t *data;
        size_t len;
        pd_color color;
        w_u(k);
        w_b(pd_props_has(props, k));
        w_value(pd_props_raw(props, k));
        if (pd_props_number(props, k, &f)) {
            w_f(f);
        } else {
            w_none();
        }
        w_f(pd_props_number_or(props, k, 7.5f));
        if (pd_props_integer(props, k, &integer)) {
            w_i(integer);
        } else {
            w_none();
        }
        w_i(pd_props_integer_or(props, k, -3));
        if (pd_props_flag(props, k, &flag)) {
            w_u(flag);
        } else {
            w_none();
        }
        w_b(pd_props_flag_or(props, k, true));
        if (pd_props_text(props, k, &text)) {
            w_str(text);
        } else {
            w_none();
        }
        w_str(pd_props_text_or_empty(props, k));
        if (pd_props_bytes(props, k, &data, &len)) {
            w_y(data, len);
        } else {
            w_none();
        }
        if (pd_props_color(props, k, &color)) {
            w_c(color);
        } else {
            w_none();
        }
    }
    w_insets(pd_props_padding(props));
    free(keys);
    pd_propmap_free(&base);
    for (int i = 0; i < 3; i++) {
        if (has[i]) {
            pd_propmap_free(&o[i]);
        }
    }
}

static void json_dump(const pd_json *v) {
    char b[48];
    double d;
    int64_t i;
    switch (v->kind) {
    case PD_JSON_NULL: w_word("n"); return;
    case PD_JSON_BOOL: w_word(v->u.boolean ? "t" : "f"); return;
    case PD_JSON_POSINT:
    case PD_JSON_NEGINT:
    case PD_JSON_FLOAT:
        if (v->kind == PD_JSON_POSINT) {
            snprintf(b, sizeof b, " u%" PRIu64, v->u.posint);
        } else if (v->kind == PD_JSON_NEGINT) {
            snprintf(b, sizeof b, " i%" PRId64, v->u.negint);
        } else {
            snprintf(b, sizeof b, " f%016" PRIx64, pd_f64_bits(v->u.number));
        }
        w_raw(b);
        pd_json_as_f64(v, &d);
        w_d(d);
        if (pd_json_as_i64(v, &i)) {
            w_i(i);
        } else {
            w_none();
        }
        return;
    case PD_JSON_STRING: w_s(v->u.string.ptr, v->u.string.len); return;
    case PD_JSON_ARRAY:
        snprintf(b, sizeof b, " a%zu", v->u.array.len);
        w_raw(b);
        for (size_t k = 0; k < v->u.array.len; k++) {
            json_dump(&v->u.array.items[k]);
        }
        return;
    case PD_JSON_OBJECT:
        snprintf(b, sizeof b, " o%zu", v->u.object.len);
        w_raw(b);
        for (size_t k = 0; k < v->u.object.len; k++) {
            w_s(v->u.object.items[k].key, v->u.object.items[k].key_len);
            json_dump(&v->u.object.items[k].value);
        }
        return;
    }
}

static void gradient_extras(const pd_gradient *g, pd_size size) {
    pd_point a, b;
    float h, v;
    if (pd_gradient_line(g, size, &a, &b)) {
        w_point(a);
        w_point(b);
    } else {
        w_none();
    }
    if (pd_gradient_radii(g, size, &h, &v)) {
        w_f(h);
        w_f(v);
    } else {
        w_none();
    }
    const float offsets[] = {-0.5f, 0.0f, 0.3f, 0.5f, 0.999f, 1.0f, 1.5f, NAN};
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        w_c(pd_gradient_color_at(g, offsets[i]));
    }
}

static void wire_accessors(const pd_wiremap *map, const char *key) {
    pd_str s;
    int64_t i;
    double d;
    bool b;
    const uint8_t *data;
    size_t len;
    if (pd_wiremap_text(map, key, &s)) {
        w_str(s);
    } else {
        w_none();
    }
    if (pd_wiremap_integer(map, key, &i)) {
        w_i(i);
    } else {
        w_none();
    }
    if (pd_wiremap_number(map, key, &d)) {
        w_d(d);
    } else {
        w_none();
    }
    if (pd_wiremap_boolean(map, key, &b)) {
        w_u(b);
    } else {
        w_none();
    }
    if (pd_wiremap_bytes(map, key, &data, &len)) {
        w_y(data, len);
    } else {
        w_none();
    }
}

static void block_extras(const pd_text_block *b, float max_width) {
    w_b(pd_text_block_is_empty(b));
    pd_string plain = {NULL, 0, 0};
    pd_string_push(&plain, "", 0);
    pd_text_block_plain_text(b, &plain);
    w_s(plain.ptr, plain.len);
    size_t count;
    pd_spacer *spacers = pd_text_block_spacers(b, &count);
    w_u(count);
    for (size_t i = 0; i < count; i++) {
        w_u(spacers[i].run);
        w_u(spacers[i].character);
        w_f(spacers[i].width);
        w_u(spacers[i].box_index);
    }
    pd_spacer_map map = pd_text_block_spacer_map(b);
    w_b(pd_spacer_map_is_empty(&map));
    uint32_t len = pd_utf16_len(pd_string_view(&plain));
    for (uint32_t i = 0; i <= len + (uint32_t)count + 1; i++) {
        w_u(pd_spacer_map_layout_index(&map, i, false));
        w_u(pd_spacer_map_layout_index(&map, i, true));
        w_u(pd_spacer_map_paragraph_index(&map, i));
    }
    w_x64(pd_text_block_layout_key(b, max_width));
    w_x64(pd_text_block_layout_key(b, INFINITY));
    pd_spacer_map_free(&map);
    free(spacers);
    pd_string_free(&plain);
}

static void text_case(tok *t) {
    uint8_t kind = (uint8_t)t_u64(t);
    float font_scale = t_f32(t);
    pd_propmap map = t_props(t);
    float max_width = t_f32(t);
    pam_value cv;
    pd_opt_color color = {false, {0, 0, 0, 0}};
    if (t_value(t, &cv)) {
        if (cv.tag == PAM_VALUE_INTEGER) {
            color = pd_opt_color_some(pd_color_from_wire(cv.u.integer));
        }
        pd_value_release(&cv);
    }
    int64_t decoration = t_i64(t);
    pd_props props = pd_props_new(&map);
    pd_text_source s = pd_text_source_from_props(kind, props, font_scale);
    w_str(s.text);
    w_str(s.spans);
    w_str(s.boxes);
    w_str(s.family);
    w_str(s.features);
    w_f(s.font_size);
    w_f(s.font_scale);
    w_f(s.letter_spacing);
    w_f(s.line_height);
    w_u(s.weight);
    w_b(s.italic);
    w_i(s.transform);
    w_u(s.max_lines);
    w_i(s.break_strategy);
    w_i(s.hyphenation);
    w_b(s.nowrap);
    pd_text_block styled;
    pd_text_block_init(&styled);
    pd_text_source_styled(&s, color, decoration, &styled);
    w_word("|");
    w_text_block(&styled);
    pd_text_block block = pd_text_source_measure_block(&s);
    w_word("|");
    w_text_block(&block);
    w_word("|");
    block_extras(&styled, max_width);
    block_extras(&block, max_width);
    w_f(pd_effective_font_scale(props, font_scale));
    uint32_t len = pd_utf16_len(s.text);
    w_u(len);
    for (uint32_t i = 0; i <= len + 1; i++) {
        w_u(pd_utf16_to_char_offset(s.text, i));
        w_u(pd_char_to_utf16_offset(s.text, i));
    }
    const float units[] = {0.0f, 1.0f, 17.3f, 20.0f, -2.5f, 1.0f / 128.0f, 1e9f};
    for (size_t i = 0; i < sizeof units / sizeof units[0]; i++) {
        w_f(pd_layout_unit(units[i]));
    }
    pd_text_block_free(&styled);
    pd_text_block_free(&block);
    pd_propmap_free(&map);
}

static void function_case(const char *op, tok *t) {
    if (strcmp(op, "pf32") == 0 || strcmp(op, "pf64") == 0 || strcmp(op, "pusize") == 0 ||
        strcmp(op, "pi64") == 0) {
        owned_str s = t_string(t);
        float f;
        double d;
        uint64_t u;
        int64_t i;
        if (op[1] == 'f' && op[2] == '3') {
            if (pd_parse_f32(view(s), &f)) {
                w_f(f);
            } else {
                w_word("err");
            }
        } else if (op[1] == 'f') {
            if (pd_parse_f64(view(s), &d)) {
                w_d(d);
            } else {
                w_word("err");
            }
        } else if (op[1] == 'u') {
            if (pd_parse_usize(view(s), &u)) {
                w_u(u);
            } else {
                w_word("err");
            }
        } else if (pd_parse_i64(view(s), &i)) {
            w_i(i);
        } else {
            w_word("err");
        }
        free(s.ptr);
    } else if (strcmp(op, "case") == 0) {
        owned_str s = t_string(t);
        pd_string out = {NULL, 0, 0};
        pd_string_push(&out, "", 0);
        pd_str_to_uppercase(view(s), &out);
        w_s(out.ptr, out.len);
        out.len = 0;
        pd_str_to_lowercase(view(s), &out);
        w_s(out.ptr, out.len);
        for (int transform = 0; transform <= 5; transform++) {
            out.len = 0;
            pd_transform_text(view(s), transform, &out);
            w_s(out.ptr, out.len);
        }
        pd_string_free(&out);
        free(s.ptr);
    } else if (strcmp(op, "char") == 0) {
        uint32_t c = (uint32_t)t_u64(t), mapped[3];
        w_b(pd_char_is_whitespace(c));
        w_b(pd_char_is_alphanumeric(c));
        size_t n = pd_char_to_uppercase(c, mapped);
        w_u(n);
        for (size_t i = 0; i < n; i++) {
            w_u(mapped[i]);
        }
        n = pd_char_to_lowercase(c, mapped);
        w_u(n);
        for (size_t i = 0; i < n; i++) {
            w_u(mapped[i]);
        }
    } else if (strcmp(op, "json") == 0) {
        owned_str s = t_string(t);
        pd_json v;
        if (pd_json_parse(view(s), &v)) {
            json_dump(&v);
            pd_json_free(&v);
        } else {
            w_word("err");
        }
        free(s.ptr);
    } else if (strcmp(op, "color") == 0) {
        pd_color a = pd_color_from_argb((uint32_t)t_u64(t));
        pd_color b = pd_color_from_argb((uint32_t)t_u64(t));
        float t1 = t_f32(t), t2 = t_f32(t);
        int64_t wire = t_i64(t);
        float f[4];
        w_c(a);
        w_u(pd_color_to_argb(a));
        w_b(pd_color_is_transparent(a));
        w_b(pd_color_is_opaque(a));
        w_c(pd_color_with_alpha(a, t1));
        pd_color_to_f32(a, f);
        for (int i = 0; i < 4; i++) {
            w_f(f[i]);
        }
        w_c(pd_color_lerp(a, b, t2));
        w_f(pd_color_luminance(a));
        w_c(pd_color_from_wire(wire));
    } else if (strcmp(op, "rect") == 0) {
        pd_rect r = t_rect(t), o = t_rect(t), x;
        float scale = t_f32(t);
        float px = t_f32(t), py = t_f32(t);
        pd_point p = pd_point_new(px, py);
        float amount = t_f32(t);
        pd_insets insets = pd_insets_new(o.x, o.y, o.width, o.height);
        w_f(pd_rect_right(r));
        w_f(pd_rect_bottom(r));
        w_point(pd_rect_center(r));
        w_b(pd_rect_is_empty(r));
        w_b(pd_rect_contains(r, p));
        w_rect(pd_rect_translate(r, p.x, p.y));
        w_rect(pd_rect_outset(r, amount));
        w_rect(pd_rect_outset_by(r, insets));
        w_rect(pd_rect_inset_by(r, insets));
        if (pd_rect_intersect(r, o, &x)) {
            w_rect(x);
        } else {
            w_none();
        }
        w_b(pd_rect_intersects(r, o));
        w_rect(pd_rect_union(r, o));
        w_rect(pd_rect_snapped(r, scale));
        w_point(pd_point_offset(p, amount, scale));
        w_f(pd_point_distance(p, pd_rect_origin(r)));
        w_b(pd_size_is_empty(pd_rect_size(r)));
        w_rect(pd_rect_from_size(pd_rect_size(r)));
        w_b(pd_insets_is_zero(insets));
        w_f(pd_insets_horizontal(insets));
        w_f(pd_insets_vertical(insets));
        w_insets(pd_insets_all(amount));
    } else if (strcmp(op, "affine") == 0) {
        pd_affine a = t_affine(t), b = t_affine(t), inv;
        float px = t_f32(t), py = t_f32(t);
        pd_point p = pd_point_new(px, py);
        float degrees = t_f32(t);
        pd_rect r = t_rect(t);
        w_b(pd_affine_is_identity(&a));
        w_b(pd_affine_is_translation(&a));
        w_affine(pd_affine_then(&a, &b));
        w_affine(pd_affine_around(&a, p));
        w_point(pd_affine_apply(&a, p));
        w_f(pd_affine_determinant(&a));
        if (pd_affine_invert(&a, &inv)) {
            w_affine(inv);
        } else {
            w_none();
        }
        w_rect(pd_affine_bounds(&a, r));
        w_affine(pd_affine_rotation(degrees));
        w_affine(pd_affine_translation(p.x, p.y));
        w_affine(pd_affine_scaling(p.x, p.y));
    } else if (strcmp(op, "radii") == 0) {
        pd_radii r;
        r.top_left = t_f32(t);
        r.top_right = t_f32(t);
        r.bottom_right = t_f32(t);
        r.bottom_left = t_f32(t);
        float sw = t_f32(t), sh = t_f32(t);
        float amount = t_f32(t), arr[4];
        w_b(pd_radii_is_zero(r));
        w_b(pd_radii_is_uniform(r));
        pd_radii_as_array(r, arr);
        for (int i = 0; i < 4; i++) {
            w_f(arr[i]);
        }
        w_radii(pd_radii_clamped(r, pd_size_new(sw, sh)));
        w_radii(pd_radii_outset(r, amount));
    } else if (strcmp(op, "deco") == 0) {
        uint8_t kind = (uint8_t)t_u64(t);
        pd_propmap map = t_props(t);
        pd_decoration d = pd_decoration_resolve(kind, pd_props_new(&map));
        w_decoration(&d);
        w_b(pd_decoration_is_plain(&d));
        w_b(pd_decoration_has_outer_shadow(&d));
        pd_rect rect = pd_rect_new(10, 20, 100, 50);
        w_rect(pd_decoration_overflow_bounds(&d, rect));
        w_b(pd_border_is_visible(&d.border));
        w_b(pd_border_is_uniform(&d.border));
        w_b(pd_border_has_width(&d.border));
        for (size_t i = 0; i < d.gradient_count; i++) {
            gradient_extras(&d.gradients[i], pd_rect_size(rect));
        }
        if (d.has_border_gradient) {
            gradient_extras(&d.border_gradient, pd_rect_size(rect));
        }
        for (size_t i = 0; i < d.shadow_count; i++) {
            w_rect(pd_shadow_bounds(&d.shadows[i], rect));
        }
        pd_decoration_free(&d);
        pd_propmap_free(&map);
    } else if (strcmp(op, "grad") == 0) {
        owned_str s = t_string(t);
        float sw = t_f32(t), sh = t_f32(t);
        size_t count;
        pd_gradient *g = pd_parse_gradients(view(s), &count);
        w_u(count);
        for (size_t i = 0; i < count; i++) {
            w_gradient(&g[i]);
            gradient_extras(&g[i], pd_size_new(sw, sh));
            pd_gradient_free(&g[i]);
        }
        free(g);
        free(s.ptr);
    } else if (strcmp(op, "shadows") == 0) {
        owned_str s = t_string(t);
        size_t count;
        pd_shadow *shadows = pd_parse_shadows(view(s), &count);
        w_u(count);
        for (size_t i = 0; i < count; i++) {
            w_shadow(&shadows[i]);
            w_rect(pd_shadow_bounds(&shadows[i], pd_rect_new(-5, 3, 40, 30)));
        }
        free(shadows);
        free(s.ptr);
    } else if (strcmp(op, "matrix") == 0) {
        owned_str s = t_string(t);
        float m[20];
        if (pd_parse_color_matrix(view(s), m)) {
            for (int i = 0; i < 20; i++) {
                w_f(m[i]);
            }
        } else {
            w_none();
        }
        free(s.ptr);
    } else if (strcmp(op, "xform") == 0) {
        pd_propmap map = t_props(t);
        float sw = t_f32(t), sh = t_f32(t);
        float v[5];
        for (int i = 0; i < 5; i++) {
            v[i] = t_f32(t);
        }
        pd_props props = pd_props_new(&map);
        pd_size size = pd_size_new(sw, sh);
        w_affine(pd_resolve_transform(props, size));
        pd_point origin = pd_transform_origin(props, size);
        w_point(origin);
        w_affine(pd_compose_transform(v[0], v[1], v[2], v[3], v[4], origin));
        pd_propmap_free(&map);
    } else if (strcmp(op, "props") == 0) {
        props_case(t);
    } else if (strcmp(op, "wire") == 0) {
        size_t len;
        uint8_t *payload = unhex(t_tok(t) + 2, &len);
        pd_wiremap map;
        pd_wiremap_error e = pd_wiremap_decode(payload, len, &map);
        if (e == PD_WIREMAP_OK) {
            w_word("ok");
            w_u(map.len);
            w_b(map.len == 0);
            for (size_t i = 0; i < map.len; i++) {
                const pd_wire_value *v = &map.entries[i].value;
                w_s(map.entries[i].key, map.entries[i].key_len);
                switch (v->tag) {
                case PD_WIRE_TEXT:
                    w_word("T");
                    w_s((const char *)v->data, v->length);
                    break;
                case PD_WIRE_INTEGER:
                    w_word("I");
                    w_i(v->integer);
                    break;
                case PD_WIRE_FLOAT:
                    w_word("F");
                    w_d(v->number);
                    break;
                case PD_WIRE_BOOLEAN:
                    w_word("B");
                    w_b(v->boolean);
                    break;
                default:
                    w_word("Y");
                    w_y(v->data, v->length);
                    break;
                }
            }
            size_t elen;
            uint8_t *encoded = pd_wiremap_encode(&map, &elen);
            w_y(encoded, elen);
            free(encoded);
            wire_accessors(&map, "a");
            wire_accessors(&map, "b");
            wire_accessors(&map, "name");
            pd_wiremap_free(&map);
        } else {
            w_word("err");
            w_u((uint64_t)e);
        }
        free(payload);
    } else if (strcmp(op, "strlist") == 0) {
        size_t len;
        uint8_t *payload = unhex(t_tok(t) + 2, &len);
        pd_string_list list;
        if (pd_decode_string_list(payload, len, &list)) {
            w_u(list.len);
            for (size_t i = 0; i < list.len; i++) {
                w_str(list.items[i]);
            }
            size_t elen;
            uint8_t *encoded = pd_encode_string_list(list.items, list.len, &elen);
            w_y(encoded, elen);
            free(encoded);
            pd_string_list_free(&list);
        } else {
            w_none();
        }
        free(payload);
    } else if (strcmp(op, "text") == 0) {
        text_case(t);
    } else if (strcmp(op, "a11y") == 0) {
        uint8_t kind = (uint8_t)t_u64(t);
        bool pressable = t_u64(t) == 1;
        pd_propmap map = t_props(t);
        pd_accessibility a;
        if (pd_accessibility_resolve(kind, pd_props_new(&map), pressable, &a)) {
            w_accessibility(&a);
            w_x64(pd_accessibility_fingerprint(&a));
            pd_accessibility_free(&a);
        } else {
            w_accessibility(NULL);
        }
        pd_propmap_free(&map);
    } else if (strcmp(op, "cursor") == 0) {
        owned_str s = t_string(t);
        w_u((uint64_t)pd_cursor_parse(view(s)));
        free(s.ptr);
    } else if (strcmp(op, "jnum") == 0) {
        pam_value v;
        t_value(t, &v);
        pd_string text = {NULL, 0, 0};
        pd_string_push(&text, "", 0);
        pd_json_write_f64(&text, v.u.number);
        w_s(text.ptr, text.len);
        text.len = 0;
        pd_json_write_f64(&text, (double)(float)v.u.number);
        w_s(text.ptr, text.len);
        pd_string_free(&text);
    } else if (strcmp(op, "jstr") == 0) {
        owned_str s = t_string(t);
        pd_string text = {NULL, 0, 0};
        pd_string_push(&text, "", 0);
        pd_json_write_str(&text, view(s));
        w_s(text.ptr, text.len);
        pd_string_free(&text);
        free(s.ptr);
    } else if (strcmp(op, "idmap") == 0) {
        pd_idmap map;
        pd_idmap_init(&map, sizeof(uint64_t));
        uint64_t n = t_u64(t), counter = 0;
        for (uint64_t k = 0; k < n; k++) {
            char *o = t_tok(t);
            counter++;
            uint64_t key = strtoull(o + 1, NULL, 10), value;
            bool inserted;
            switch (o[0]) {
            case 'i': pd_idmap_insert(&map, key, &counter, NULL); break;
            case 'r':
                if (pd_idmap_remove(&map, key, &value)) {
                    w_u(value);
                } else {
                    w_none();
                }
                break;
            case 'e': *(uint64_t *)pd_idmap_entry(&map, key, &inserted) += counter; break;
            case 'c': pd_idmap_clear(&map); break;
            default: {
                w_word("[");
                size_t position = 0;
                uint64_t id;
                void *slot;
                while (pd_idmap_next(&map, &position, &id, &slot)) {
                    w_u(id);
                    w_u(*(uint64_t *)slot);
                }
                w_word("]");
            }
            }
        }
        pd_idmap_free(&map);
    } else {
        fprintf(stderr, "unknown op %s\n", op);
        exit(2);
    }
}

/* ---- scene ----------------------------------------------------------------------------- */

static void w_style_value(pd_opt_style_value v) {
    if (!v.some) {
        w_none();
    } else if (v.value.kind == PD_STYLE_COLOR) {
        w_word("c");
        w_u(v.value.color);
    } else {
        w_word("l");
        w_f(v.value.length);
    }
}

static void w_action(const pd_scene_node *node) {
    if (!node->has_action) {
        w_none();
        return;
    }
    const pd_action *a = &node->action;
    w_u((uint64_t)a->kind);
    switch (a->kind) {
    case PD_ACTION_TAB_SELECT:
        w_u(a->node);
        w_u(a->index);
        break;
    case PD_ACTION_CHROME: w_u(a->command); break;
    default: w_u(a->node); break;
    }
}

static bool t_action(tok *t, pd_action *out) {
    char *kind = t_tok(t);
    memset(out, 0, sizeof *out);
    if (strcmp(kind, "-") == 0) {
        return false;
    }
    switch (kind[0]) {
    case '0':
        out->kind = PD_ACTION_TAB_SELECT;
        out->node = t_u64(t);
        out->index = (uint32_t)t_u64(t);
        break;
    case '1':
        out->kind = PD_ACTION_MODAL_BACKDROP;
        out->node = t_u64(t);
        break;
    case '2':
        out->kind = PD_ACTION_NAVIGATION_BACK;
        out->node = t_u64(t);
        break;
    case '3':
        out->kind = PD_ACTION_TOGGLE;
        out->node = t_u64(t);
        break;
    default:
        out->kind = PD_ACTION_CHROME;
        out->command = (uint16_t)t_u64(t);
        break;
    }
    return true;
}

static void query(const pd_scene *scene) {
    w_word("query");
    w_u(pd_scene_root(scene));
    w_u(pd_scene_len(scene));
    w_b(pd_scene_is_empty(scene));
    w_word("nodes");
    size_t position = 0;
    const pd_scene_node *each;
    while ((each = pd_scene_nodes_next(scene, &position)) != NULL) {
        w_u(each->id);
    }
    w_word("overlays");
    size_t count;
    const pd_node_id *overlays = pd_scene_overlays(scene, &count);
    for (size_t i = 0; i < count; i++) {
        w_u(overlays[i]);
    }
    w_u(scene->stats.batches);
    w_u(scene->stats.mutations);
    w_u(scene->stats.commands);
    w_end();
    pd_node_id root = pd_scene_root(scene);
    size_t order_count;
    pd_node_id *order = pd_scene_nodes_in_order(scene, &order_count);
    for (size_t k = 0; k < order_count; k++) {
        pd_node_id id = order[k];
        const pd_scene_node *node = pd_scene_node_get(scene, id);
        if (!node) {
            w_word("missing");
            w_u(id);
            w_end();
            continue;
        }
        w_word("node");
        w_u(id);
        w_u(node->kind);
        w_u(node->parent);
        w_u(node->index);
        w_rect(node->frame);
        w_u((uint64_t)node->view_class);
        w_u(node->children.len);
        for (size_t i = 0; i < node->children.len; i++) {
            w_u(node->children.items[i]);
        }
        w_propmap(&node->props);
        w_word("|");
        w_decoration(&node->decoration);
        w_word("|");
        w_f(node->layer.opacity);
        w_affine(node->layer.transform);
        w_b(node->layer.visible);
        w_action(node);
        w_b(pd_scene_node_is_pressable(node));
        w_b(pd_scene_node_is_synthetic(node));
        w_b(pd_scene_node_is_text_bearing(node));
        w_b(pd_scene_node_handles(node, PD_KEY_TEXT));
        w_b(pd_scene_node_handles(node, PD_KEY_VALUE));
        w_word("|");
        size_t ordered_count;
        pd_node_id *ordered = pd_scene_ordered_children(scene, id, &ordered_count);
        w_u(ordered_count);
        for (size_t i = 0; i < ordered_count; i++) {
            w_u(ordered[i]);
        }
        free(ordered);
        w_b(pd_scene_is_effectively_visible(scene, id));
        pd_string plain = {NULL, 0, 0};
        if (pd_scene_plain_text(scene, id, &plain)) {
            w_s(plain.ptr ? plain.ptr : "", plain.len);
        } else {
            w_none();
        }
        pd_string_free(&plain);
        pd_insets insets;
        if (pd_scene_text_insets(scene, id, &insets)) {
            w_insets(insets);
        } else {
            w_none();
        }
        w_f(pd_scene_visible_fraction(scene, id, pd_size_new(400, 300)));
        w_point(pd_scene_window_origin(scene, id));
        w_point(pd_scene_window_point(scene, id, pd_point_new(3, 4)));
        w_point(pd_scene_scroll_offset(scene, id));
        w_size(pd_scene_content_size(scene, id));
        for (int p = 0; p < PD_MOTION_PROPERTY_COUNT; p++) {
            w_f(pd_scene_displayed(scene, id, (pd_motion_property)p));
        }
        pd_motion_values motion = pd_scene_motion(scene, id);
        for (int p = 0; p < PD_MOTION_PROPERTY_COUNT; p++) {
            if (motion.has[p]) {
                w_f(motion.value[p]);
            } else {
                w_none();
            }
        }
        for (int slot = 0; slot < PD_LAYER_SLOTS; slot++) {
            pd_layer_override o = pd_scene_layer_override(scene, id, (pd_layer_slot)slot);
            w_f(o.opacity);
            w_affine(o.transform);
            w_b(o.hidden);
        }
        for (int i = 0; i < 4; i++) {
            w_style_value(pd_scene_styled_value(scene, id, PD_TRANSITION_STYLES[i]));
        }
        for (int layer = 0; layer < PD_STYLE_LAYERS; layer++) {
            const pd_propmap *overlay = pd_scene_style_overlay(scene, id, (pd_style_layer)layer);
            if (overlay) {
                w_propmap(overlay);
            } else {
                w_none();
            }
        }
        size_t box_count;
        const pd_backdrop_box *boxes = pd_scene_backdrop_boxes(scene, id, &box_count);
        w_u(box_count);
        for (size_t i = 0; i < box_count; i++) {
            w_backdrop_box(&boxes[i]);
        }
        w_b(pd_scene_fill_composited(scene, id));
        pd_props effective;
        if (pd_scene_effective_props(scene, id, &effective)) {
            float f;
            w_insets(pd_props_padding(effective));
            if (pd_props_number(effective, PD_KEY_OPACITY, &f)) {
                w_f(f);
            } else {
                w_none();
            }
        } else {
            w_none();
        }
        w_b(pd_scene_is_within(scene, id, root));
        w_b(pd_scene_is_within(scene, root, id));
        w_word("|");
        pd_text_block block;
        if (pd_scene_text_block(scene, id, &block)) {
            w_text_block(&block);
            pd_text_block_free(&block);
        } else {
            w_none();
        }
        w_end();
    }
    static const char *const refs[] = {"a", "b", "c"};
    for (int r = 0; r < 3; r++) {
        pd_node_id found;
        if (pd_scene_find_native_ref(scene, root, pd_str_c(refs[r]), &found)) {
            w_u(found);
        } else {
            w_none();
        }
        if (order_count > 0) {
            if (pd_scene_find_native_ref(scene, order[0], pd_str_c(refs[r]), &found)) {
                w_u(found);
            } else {
                w_none();
            }
        }
    }
    free(order);
    w_word("hits");
    for (int y = 0; y <= 300; y += 25) {
        for (int x = 0; x <= 400; x += 25) {
            pd_node_id hit;
            if (pd_scene_hit_test(scene, pd_point_new((float)x + 0.25f, (float)y + 0.25f), &hit)) {
                w_u(hit);
            } else {
                w_none();
            }
        }
    }
    w_end();
    w_word("dump");
    pd_string dump = {NULL, 0, 0};
    pd_frame_dump_document(scene, 1, &dump);
    w_s(dump.ptr ? dump.ptr : "", dump.len);
    pd_string_free(&dump);
    w_end();
}

static void changes(pd_scene *scene) {
    w_word("changes");
    size_t count;
    pd_change *list = pd_scene_take_changes(scene, &count);
    for (size_t i = 0; i < count; i++) {
        const pd_change *c = &list[i];
        switch (c->kind) {
        case PD_CHANGE_CREATED:
        case PD_CHANGE_REMOVED:
            w_word(c->kind == PD_CHANGE_CREATED ? "C" : "R");
            w_u(c->id);
            w_u(c->node_kind);
            break;
        case PD_CHANGE_UPDATED:
            w_word("U");
            w_u(c->id);
            w_u(c->key);
            break;
        case PD_CHANGE_MOTION:
            w_word("M");
            w_u(c->id);
            w_u((uint64_t)c->property);
            if (c->has_previous) {
                w_f(c->previous);
            } else {
                w_none();
            }
            break;
        case PD_CHANGE_STYLE:
            w_word("S");
            w_u(c->id);
            w_u(c->key);
            w_style_value(c->style_previous);
            break;
        case PD_CHANGE_CHILDREN:
            w_word("H");
            w_u(c->id);
            break;
        case PD_CHANGE_FRAME:
            w_word("F");
            w_u(c->id);
            break;
        }
    }
    free(list);
    w_end();
}

/* One batch of mutations and the storage they point into. */
typedef struct batch {
    pam_mutation *items;
    pam_node *nodes;
    pd_propmap *maps;
    pam_value *values;
    size_t len, node_len, value_len;
} batch;

static void read_mutation(batch *b, char *line) {
    tok t = {line};
    t_tok(&t); /* "m" */
    char *kind = t_tok(&t);
    pam_mutation *m = &b->items[b->len++];
    memset(m, 0, sizeof *m);
    if (strcmp(kind, "create") == 0) {
        pam_node *node = &b->nodes[b->node_len];
        pd_propmap *map = &b->maps[b->node_len++];
        memset(node, 0, sizeof *node);
        node->id = t_u64(&t);
        node->parent = t_u64(&t);
        node->index = (uint32_t)t_u64(&t);
        node->kind = (uint8_t)t_u64(&t);
        *map = t_props(&t);
        node->properties = map->items;
        node->property_count = (uint16_t)map->len;
        m->kind = PAM_MUTATION_CREATE;
        m->u.node = node;
    } else if (strcmp(kind, "remove") == 0) {
        m->kind = PAM_MUTATION_REMOVE;
        m->id = t_u64(&t);
    } else if (strcmp(kind, "update") == 0) {
        m->kind = PAM_MUTATION_UPDATE;
        m->id = t_u64(&t);
        m->key = (uint16_t)t_u64(&t);
        pam_value *v = &b->values[b->value_len];
        if (t_value(&t, v)) {
            b->value_len++;
            m->has_value = 1;
            m->u.value = v;
        }
    } else if (strcmp(kind, "move") == 0) {
        m->kind = PAM_MUTATION_MOVE;
        m->id = t_u64(&t);
        m->parent = t_u64(&t);
        m->index = (uint32_t)t_u64(&t);
    } else if (strcmp(kind, "layout") == 0) {
        m->kind = PAM_MUTATION_LAYOUT;
        m->id = t_u64(&t);
        m->u.frame.x = t_f32(&t);
        m->u.frame.y = t_f32(&t);
        m->u.frame.width = t_f32(&t);
        m->u.frame.height = t_f32(&t);
    } else if (strcmp(kind, "root") == 0) {
        m->kind = PAM_MUTATION_SET_ROOT;
        m->id = t_u64(&t);
    } else {
        fprintf(stderr, "bad mutation %s\n", kind);
        exit(2);
    }
}

/* Appends the trace lines as "> line". */
static void drain(pd_trace *trace) {
    const char *p = trace->lines.ptr;
    while (*p) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        w_raw("> ");
        pd_string_push(&OUT, p, n);
        w_raw("\n");
        p += n + (end ? 1 : 0);
    }
    pd_trace_clear(trace);
}

#include "presenters.inc"

static void scene_script(char **lines, size_t count) {
    pd_scene scene;
    pd_trace trace;
    pstate presenters;
    pd_scene_init(&scene);
    p_init(&presenters);
    pd_trace_init(&trace);
    pam_desktop_backend backend = pd_trace_backend(&trace);
    size_t i = 0;
    while (i < count) {
        tok t = {lines[i++]};
        char *op = t_tok(&t);
        if (strcmp(op, "apply") == 0) {
            size_t n = (size_t)t_u64(&t);
            batch b;
            memset(&b, 0, sizeof b);
            b.items = pd_xcalloc(n ? n : 1, sizeof(pam_mutation));
            b.nodes = pd_xcalloc(n ? n : 1, sizeof(pam_node));
            b.maps = pd_xcalloc(n ? n : 1, sizeof(pd_propmap));
            b.values = pd_xcalloc(n ? n : 1, sizeof(pam_value));
            for (size_t k = 0; k < n; k++) {
                read_mutation(&b, lines[i++]);
            }
            pd_scene_apply(&scene, b.items, b.len);
            for (size_t k = 0; k < b.node_len; k++) {
                pd_propmap_free(&b.maps[k]);
            }
            for (size_t k = 0; k < b.value_len; k++) {
                pd_value_release(&b.values[k]);
            }
            free(b.items);
            free(b.nodes);
            free(b.maps);
            free(b.values);
        } else if (strcmp(op, "flush") == 0) {
            pd_scene_flush(&scene, &backend, (pd_window_id)t_u64(&t));
        } else if (strcmp(op, "clear") == 0) {
            pd_scene_clear(&scene, &backend);
        } else if (strcmp(op, "query") == 0) {
            query(&scene);
        } else if (strcmp(op, "changes") == 0) {
            changes(&scene);
        } else if (strcmp(op, "layer_override") == 0) {
            pd_node_id id = t_u64(&t);
            pd_layer_slot slot = t_u64(&t) == 0 ? PD_LAYER_SLOT_PRESENTER : PD_LAYER_SLOT_INTERACTION;
            pd_layer_override o;
            o.opacity = t_f32(&t);
            o.transform = t_affine(&t);
            o.hidden = t_u64(&t) == 1;
            pd_scene_set_layer_override(&scene, id, slot, o);
        } else if (strcmp(op, "text_painted") == 0) {
            pd_node_id id = t_u64(&t);
            pd_scene_set_text_painted(&scene, id, t_u64(&t) == 1);
        } else if (strcmp(op, "motion") == 0) {
            pd_node_id id = t_u64(&t);
            pd_motion_values values;
            memset(&values, 0, sizeof values);
            for (int p = 0; p < PD_MOTION_PROPERTY_COUNT; p++) {
                char *v = t_tok(&t);
                if (strcmp(v, "-") != 0) {
                    pd_motion_values_set(&values, (pd_motion_property)p, true,
                                         pd_f32_from_bits((uint32_t)strtoul(v + 1, NULL, 16)));
                }
            }
            pd_scene_set_motion(&scene, id, values);
        } else if (strcmp(op, "style_overlay") == 0) {
            pd_node_id id = t_u64(&t);
            uint64_t layer = t_u64(&t);
            pd_style_layer l = layer == 0   ? PD_STYLE_LAYER_INTERACTION
                               : layer == 1 ? PD_STYLE_LAYER_PRESENTER
                                            : PD_STYLE_LAYER_TRANSITION;
            pd_propmap overlay;
            if (t_opt_props(&t, &overlay)) {
                pd_scene_set_style_overlay(&scene, id, l, &overlay);
            } else {
                pd_scene_set_style_overlay(&scene, id, l, NULL);
            }
        } else if (strcmp(op, "backdrop") == 0) {
            pd_node_id id = t_u64(&t);
            size_t n = (size_t)t_u64(&t);
            pd_backdrop_box *boxes = pd_xcalloc(n ? n : 1, sizeof(pd_backdrop_box));
            for (size_t k = 0; k < n; k++) {
                pd_backdrop_box *b = &boxes[k];
                b->rect = t_rect(&t);
                b->radii.top_left = t_f32(&t);
                b->radii.top_right = t_f32(&t);
                b->radii.bottom_right = t_f32(&t);
                b->radii.bottom_left = t_f32(&t);
                if (t_peek_dash(&t)) {
                    t_tok(&t);
                } else {
                    b->has_shadow = true;
                    float ox = t_f32(&t), oy = t_f32(&t);
                    b->shadow.offset = pd_point_new(ox, oy);
                    b->shadow.blur = t_f32(&t);
                    b->shadow.spread = t_f32(&t);
                    b->shadow.color = pd_color_from_wire(t_i64(&t));
                    b->shadow.inset = t_u64(&t) == 1;
                }
                pam_value fill;
                if (t_value(&t, &fill)) {
                    if (fill.tag == PAM_VALUE_INTEGER) {
                        b->fill = pd_opt_color_some(pd_color_from_wire(fill.u.integer));
                    }
                    pd_value_release(&fill);
                }
                if (t_peek_dash(&t)) {
                    t_tok(&t);
                } else {
                    b->has_clip = true;
                    b->clip = t_rect(&t);
                }
            }
            pd_scene_set_backdrop_boxes(&scene, id, boxes, n);
            free(boxes);
        } else if (strcmp(op, "fill_composited") == 0) {
            pd_node_id id = t_u64(&t);
            pd_scene_set_fill_composited(&scene, id, t_u64(&t) == 1);
        } else if (strcmp(op, "overlays") == 0 || strcmp(op, "passive") == 0 || strcmp(op, "window_roots") == 0 ||
                   strcmp(op, "host_overlays") == 0) {
            size_t n;
            pd_node_id *ids = t_ids(&t, &n);
            if (op[0] == 'o') {
                pd_scene_set_overlays(&scene, ids, n);
            } else if (op[0] == 'p') {
                pd_scene_set_passive_overlays(&scene, ids, n);
            } else if (op[0] == 'w') {
                pd_scene_set_window_roots(&scene, ids, n);
            } else {
                pd_scene_set_host_overlays(&scene, ids, n);
            }
            free(ids);
        } else if (strcmp(op, "pointer_root") == 0) {
            char *v = t_tok(&t);
            pd_scene_set_pointer_root(&scene, strcmp(v, "-") != 0, strtoull(v, NULL, 10));
        } else if (strcmp(op, "scroll_offset") == 0) {
            pd_node_id id = t_u64(&t);
            float x = t_f32(&t), y = t_f32(&t);
            pd_scene_set_scroll_offset(&scene, id, pd_point_new(x, y));
        } else if (strcmp(op, "synthetic") == 0) {
            pd_node_id parent = t_u64(&t);
            uint8_t kind = (uint8_t)t_u64(&t);
            pd_propmap props = t_props(&t);
            pd_rect frame = t_rect(&t);
            uint32_t order = (uint32_t)t_u64(&t);
            pd_action action;
            bool has_action = t_action(&t, &action);
            pd_node_id id =
                pd_scene_add_synthetic(&scene, parent, kind, &props, frame, order, has_action ? &action : NULL);
            w_word("synthetic");
            w_u(id);
            w_end();
        } else if (strcmp(op, "remove_synthetic") == 0) {
            pd_scene_remove_synthetic(&scene, t_u64(&t));
        } else if (strcmp(op, "set_prop") == 0) {
            pd_node_id id = t_u64(&t);
            uint16_t key = (uint16_t)t_u64(&t);
            pam_value value;
            if (t_value(&t, &value)) {
                pd_scene_set_prop(&scene, id, key, &value);
                pd_value_release(&value);
            } else {
                pd_scene_set_prop(&scene, id, key, NULL);
            }
        } else if (strcmp(op, "synthetic_frame") == 0) {
            pd_node_id id = t_u64(&t);
            pd_scene_set_synthetic_frame(&scene, id, t_rect(&t));
        } else if (strcmp(op, "invalidate_all") == 0) {
            pd_scene_invalidate_all(&scene);
        } else if (strcmp(op, "touch") == 0) {
            pd_node_id id = t_u64(&t);
            pd_scene_touch(&scene, id, (pd_dirty)t_u64(&t));
        } else if (strcmp(op, "environment") == 0) {
            scene.environment.scale = t_f32(&t);
            scene.environment.font_scale = t_f32(&t);
        } else if (presenter_op(&presenters, &scene, op, &t)) {
        } else {
            fprintf(stderr, "bad scene op %s\n", op);
            exit(2);
        }
        drain(&trace);
    }
    p_free(&presenters);
    pd_scene_free(&scene);
    pd_trace_free(&trace);
}

#include "driver_media.c"
#include "controllers.inc.c"

int main(void) {
    pd_string input = {NULL, 0, 0};
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, stdin)) > 0) {
        pd_string_push(&input, chunk, n);
    }
    pd_string_push(&input, "", 0);
    size_t line_count = 0, line_cap = 0;
    char **lines = NULL;
    for (char *p = input.ptr; p && *p;) {
        char *end = strchr(p, '\n');
        if (end) {
            *end = '\0';
        }
        PD_VEC_PUSH(lines, line_count, line_cap, p);
        p = end ? end + 1 : p + strlen(p);
    }
    pd_string_push(&OUT, "", 0);
    for (size_t i = 0; i < line_count;) {
        char *line = lines[i++];
        OUT.len = 0;
        if (strcmp(line, "media") == 0) {
            size_t start = i;
            while (strcmp(lines[i], "endmedia") != 0) {
                i++;
            }
            w_raw("media\n");
            media_script(&lines[start], i - start);
            w_raw("endmedia\n");
            i++;
        } else if (strcmp(line, "session") == 0) {
            size_t start = i;
            while (strcmp(lines[i], "endsession") != 0) {
                i++;
            }
            w_raw("session\n");
            session_script(&lines[start], i - start);
            w_raw("endsession\n");
            i++;
        } else if (strcmp(line, "scene") == 0) {
            size_t start = i;
            while (strcmp(lines[i], "endscene") != 0) {
                i++;
            }
            w_raw("scene\n");
            scene_script(&lines[start], i - start);
            w_raw("endscene\n");
            i++;
        } else {
            tok t = {line};
            char *op = t_tok(&t);
            w_raw(op);
            if (!media_function_case(op, &t)) {
                function_case(op, &t);
            }
            w_end();
        }
        fwrite(OUT.ptr, 1, OUT.len, stdout);
    }
    free(lines);
    pd_string_free(&input);
    pd_string_free(&OUT);
    return 0;
}

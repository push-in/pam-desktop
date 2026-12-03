/* Paragraph description (text.rs, data model). */
#include "pd_text.h"

#include <stdlib.h>

#include "pd_hash.h"
#include "pd_unicode.h"

static pd_string string_from(pd_str text) {
    pd_string s = {NULL, 0, 0};
    pd_string_push_str(&s, text);
    return s;
}

static pd_string string_clone(const pd_string *text) { return string_from(pd_string_view(text)); }

/* ---- fonts and runs ------------------------------------------------------------ */

pd_font_spec pd_font_spec_default(void) {
    pd_font_spec spec = {{NULL, 0, 0}, 14.0f, 400, false, {NULL, 0, 0}};
    return spec;
}

bool pd_font_spec_eq(const pd_font_spec *a, const pd_font_spec *b) {
    return pd_str_eq(pd_string_view(&a->family), pd_string_view(&b->family)) && a->size == b->size &&
           a->weight == b->weight && a->italic == b->italic &&
           pd_str_eq(pd_string_view(&a->features), pd_string_view(&b->features));
}

static pd_font_spec font_clone(const pd_font_spec *font) {
    pd_font_spec out = *font;
    out.family = string_clone(&font->family);
    out.features = string_clone(&font->features);
    return out;
}

void pd_text_run_free(pd_text_run *run) {
    pd_string_free(&run->text);
    pd_string_free(&run->font.family);
    pd_string_free(&run->font.features);
}

pd_text_run pd_text_run_clone(const pd_text_run *run) {
    pd_text_run out = *run;
    out.text = string_clone(&run->text);
    out.font = font_clone(&run->font);
    return out;
}

bool pd_text_run_eq(const pd_text_run *a, const pd_text_run *b) {
    return pd_str_eq(pd_string_view(&a->text), pd_string_view(&b->text)) && pd_font_spec_eq(&a->font, &b->font) &&
           pd_opt_color_eq(a->color, b->color) && pd_opt_color_eq(a->background, b->background) &&
           a->underline == b->underline && a->strikethrough == b->strikethrough &&
           a->letter_spacing == b->letter_spacing && a->has_press == b->has_press &&
           (!a->has_press || a->press == b->press);
}

pd_text_wrap pd_text_wrap_from_break_strategy(int64_t strategy) {
    switch (strategy) {
    case 2: return PD_WRAP_CHAR;
    case 3: return PD_WRAP_WORD_CHAR;
    default: return PD_WRAP_WORD;
    }
}

/* ---- inline boxes -------------------------------------------------------------- */

bool pd_inline_box_eq(const pd_inline_box *a, const pd_inline_box *b) {
    for (int i = 0; i < 4; i++) {
        if (a->padding[i] != b->padding[i] || a->border[i] != b->border[i]) {
            return false;
        }
    }
    return a->run_start == b->run_start && a->run_end == b->run_end && pd_opt_color_eq(a->border_color, b->border_color) &&
           a->radius == b->radius && pd_opt_color_eq(a->background, b->background) &&
           a->line_height == b->line_height && a->inline_block == b->inline_block;
}

float pd_inline_box_edge_above(const pd_inline_box *box) {
    return box->inline_block ? box->padding[0] + box->border[0] : 0.0f;
}

float pd_inline_box_edge_below(const pd_inline_box *box) {
    return box->inline_block ? box->padding[2] + box->border[2] : 0.0f;
}

float pd_inline_box_line_box_height(const pd_inline_box *box) {
    if (box->line_height > 0.0f) {
        return box->line_height + pd_inline_box_edge_above(box) + pd_inline_box_edge_below(box);
    }
    return 0.0f;
}

float pd_inline_box_leading(const pd_inline_box *box) { return box->padding[3] + box->border[3]; }

float pd_inline_box_trailing(const pd_inline_box *box) { return box->padding[1] + box->border[1]; }

/* ---- spacers ---------------------------------------------------------------------- */

void pd_spacer_map_free(pd_spacer_map *map) {
    free(map->offsets);
    map->offsets = NULL;
    map->len = 0;
}

uint32_t pd_spacer_map_layout_index(const pd_spacer_map *map, uint32_t offset, bool after) {
    size_t before = 0;
    while (before < map->len &&
           (map->offsets[before] < offset || (after && map->offsets[before] == offset))) {
        before++;
    }
    return offset + (uint32_t)before;
}

uint32_t pd_spacer_map_paragraph_index(const pd_spacer_map *map, uint32_t layout) {
    size_t before = 0;
    while (before < map->len && map->offsets[before] + (uint32_t)before < layout) {
        before++;
    }
    return layout - (uint32_t)before;
}

/* ---- blocks ------------------------------------------------------------------------ */

void pd_text_block_init(pd_text_block *block) {
    memset(block, 0, sizeof *block);
    block->wrap = PD_WRAP_WORD;
    block->align = PD_ALIGN_START;
    block->ellipsize = PD_ELLIPSIZE_TAIL;
}

void pd_text_block_free(pd_text_block *block) {
    for (size_t i = 0; i < block->run_count; i++) {
        pd_text_run_free(&block->runs[i]);
    }
    free(block->runs);
    free(block->boxes);
    pd_text_block_init(block);
}

pd_text_block pd_text_block_clone(const pd_text_block *block) {
    pd_text_block out = *block;
    out.runs = NULL;
    out.boxes = NULL;
    if (block->run_count) {
        out.runs = pd_xmalloc(sizeof(pd_text_run) * block->run_count);
        for (size_t i = 0; i < block->run_count; i++) {
            out.runs[i] = pd_text_run_clone(&block->runs[i]);
        }
    }
    if (block->box_count) {
        out.boxes = pd_xmalloc(sizeof(pd_inline_box) * block->box_count);
        memcpy(out.boxes, block->boxes, sizeof(pd_inline_box) * block->box_count);
    }
    return out;
}

bool pd_text_block_eq(const pd_text_block *a, const pd_text_block *b) {
    if (a->run_count != b->run_count || a->box_count != b->box_count) {
        return false;
    }
    for (size_t i = 0; i < a->run_count; i++) {
        if (!pd_text_run_eq(&a->runs[i], &b->runs[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < a->box_count; i++) {
        if (!pd_inline_box_eq(&a->boxes[i], &b->boxes[i])) {
            return false;
        }
    }
    if (a->has_shadow != b->has_shadow) {
        return false;
    }
    if (a->has_shadow && (!pd_point_eq(a->shadow.offset, b->shadow.offset) || a->shadow.radius != b->shadow.radius ||
                          !pd_color_eq(a->shadow.color, b->shadow.color))) {
        return false;
    }
    return a->wrap == b->wrap && a->hyphens == b->hyphens && a->align == b->align && a->max_lines == b->max_lines &&
           a->ellipsize == b->ellipsize && a->line_height == b->line_height && a->selectable == b->selectable &&
           a->antialiased == b->antialiased;
}

bool pd_text_block_is_empty(const pd_text_block *block) {
    for (size_t i = 0; i < block->run_count; i++) {
        if (block->runs[i].text.len != 0) {
            return false;
        }
    }
    return true;
}

void pd_text_block_plain_text(const pd_text_block *block, pd_string *out) {
    for (size_t i = 0; i < block->run_count; i++) {
        pd_string_push_str(out, pd_string_view(&block->runs[i].text));
    }
}

static void spacer_key(const pd_spacer *s, size_t *run, int *opens, long long *nesting) {
    *run = s->run;
    *opens = s->character == PD_SPACER_OPEN;
    *nesting = *opens ? (long long)s->box_index : -(long long)s->box_index;
}

static int spacer_compare(const pd_spacer *a, const pd_spacer *b) {
    size_t ra, rb;
    int oa, ob;
    long long na, nb;
    spacer_key(a, &ra, &oa, &na);
    spacer_key(b, &rb, &ob, &nb);
    if (ra != rb) {
        return ra < rb ? -1 : 1;
    }
    if (oa != ob) {
        return oa < ob ? -1 : 1;
    }
    if (na != nb) {
        return na < nb ? -1 : 1;
    }
    return 0;
}

pd_spacer *pd_text_block_spacers(const pd_text_block *block, size_t *count) {
    pd_spacer *spacers = pd_xmalloc(sizeof(pd_spacer) * (block->box_count * 2 + 1));
    size_t n = 0;
    for (size_t i = 0; i < block->box_count; i++) {
        const pd_inline_box *box = &block->boxes[i];
        if (box->run_start >= box->run_end || box->run_end > block->run_count) {
            continue;
        }
        pd_spacer open = {box->run_start, PD_SPACER_OPEN, pd_inline_box_leading(box), i};
        pd_spacer close = {box->run_end, PD_SPACER_CLOSE, pd_inline_box_trailing(box), i};
        spacers[n++] = open;
        spacers[n++] = close;
    }
    /* Stable insertion sort (sort_by_key). */
    for (size_t i = 1; i < n; i++) {
        pd_spacer item = spacers[i];
        size_t j = i;
        while (j > 0 && spacer_compare(&spacers[j - 1], &item) > 0) {
            spacers[j] = spacers[j - 1];
            j--;
        }
        spacers[j] = item;
    }
    *count = n;
    return spacers;
}

pd_spacer_map pd_text_block_spacer_map(const pd_text_block *block) {
    pd_spacer_map map = {NULL, 0};
    if (block->box_count == 0) {
        return map;
    }
    uint32_t *starts = pd_xmalloc(sizeof(uint32_t) * (block->run_count + 1));
    uint32_t offset = 0;
    for (size_t i = 0; i < block->run_count; i++) {
        starts[i] = offset;
        offset += pd_utf16_len(pd_string_view(&block->runs[i].text));
    }
    starts[block->run_count] = offset;
    size_t count;
    pd_spacer *spacers = pd_text_block_spacers(block, &count);
    map.offsets = pd_xmalloc(sizeof(uint32_t) * (count ? count : 1));
    for (size_t i = 0; i < count; i++) {
        map.offsets[i] = starts[spacers[i].run];
    }
    map.len = count;
    free(spacers);
    free(starts);
    return map;
}

uint64_t pd_text_block_layout_key(const pd_text_block *block, float max_width) {
    pd_sip13 h;
    pd_sip13_init(&h);
    for (size_t i = 0; i < block->run_count; i++) {
        const pd_text_run *run = &block->runs[i];
        pd_hash_str(&h, pd_string_view(&run->text));
        pd_hash_str(&h, pd_string_view(&run->font.family));
        pd_hash_u32(&h, pd_f32_bits(run->font.size));
        pd_hash_u16(&h, run->font.weight);
        pd_hash_bool(&h, run->font.italic);
        pd_hash_str(&h, pd_string_view(&run->font.features));
        pd_hash_u32(&h, pd_f32_bits(run->letter_spacing));
    }
    for (size_t i = 0; i < block->box_count; i++) {
        const pd_inline_box *box = &block->boxes[i];
        pd_hash_usize(&h, box->run_start);
        pd_hash_usize(&h, box->run_end);
        pd_hash_u32(&h, pd_f32_bits(pd_inline_box_leading(box)));
        pd_hash_u32(&h, pd_f32_bits(pd_inline_box_trailing(box)));
    }
    pd_hash_u32(&h, block->max_lines);
    pd_hash_discriminant(&h, block->wrap);
    pd_hash_bool(&h, block->hyphens);
    pd_hash_bool(&h, block->ellipsize == PD_ELLIPSIZE_CLIP);
    pd_hash_u32(&h, pd_f32_bits(block->line_height));
    pd_hash_u32(&h, pd_f32_bits(max_width));
    return pd_sip13_finish(&h);
}

/* ---- spans and boxes ------------------------------------------------------------ */

typedef struct span_spec {
    size_t start, end;
    bool has_size;
    float size;
    bool has_weight;
    uint16_t weight;
    bool has_italic;
    bool italic;
    pd_opt_color color;
    pd_opt_color background;
    bool has_decoration;
    int64_t decoration;
    bool has_letter_spacing;
    float letter_spacing;
    bool has_family;
    pd_string family;
    bool has_press;
    uint32_t press;
    bool has_transform;
    int64_t transform;
} span_spec;

typedef struct box_spec {
    size_t start, end;
    float padding[4];
    float border[4];
    pd_opt_color border_color;
    float radius;
    pd_opt_color background;
    float line_height;
    bool inline_block;
} box_spec;

#define MAX_FIELDS 16

/* Splits `record` on ',' into at most MAX_FIELDS fields; returns the total
 * field count (fields past the limit are never read). */
static size_t split_fields(pd_str record, pd_str fields[MAX_FIELDS]) {
    size_t count = 0, start = 0;
    for (size_t i = 0; i <= record.len; i++) {
        if (i == record.len || record.ptr[i] == ',') {
            if (count < MAX_FIELDS) {
                fields[count] = pd_str_make(record.ptr + start, i - start);
            }
            count++;
            start = i + 1;
        }
    }
    return count;
}

/* `fields.get(index).filter(|value| !value.is_empty())` */
static bool field(const pd_str *fields, size_t count, size_t index, pd_str *out) {
    if (index >= count || index >= MAX_FIELDS || fields[index].len == 0) {
        return false;
    }
    *out = fields[index];
    return true;
}

static bool field_usize(const pd_str *fields, size_t count, size_t index, size_t *out) {
    pd_str value;
    uint64_t parsed;
    if (!field(fields, count, index, &value) || !pd_parse_usize(value, &parsed)) {
        return false;
    }
    *out = (size_t)parsed;
    return true;
}

static bool field_i64(const pd_str *fields, size_t count, size_t index, int64_t *out) {
    pd_str value;
    return field(fields, count, index, &value) && pd_parse_i64(value, out);
}

static bool field_f32(const pd_str *fields, size_t count, size_t index, float *out) {
    pd_str value;
    return field(fields, count, index, &value) && pd_parse_f32(value, out);
}

/* Iterates `wire.split(';')`. */
static bool next_record(pd_str wire, size_t *position, pd_str *record) {
    if (*position > wire.len) {
        return false;
    }
    size_t start = *position, end = start;
    while (end < wire.len && wire.ptr[end] != ';') {
        end++;
    }
    *record = pd_str_make(wire.ptr + start, end - start);
    *position = end + 1;
    return true;
}

static span_spec *parse_spans(pd_str wire, size_t *count) {
    span_spec *spans = NULL;
    size_t len = 0, cap = 0, position = 0;
    pd_str record;
    while (next_record(wire, &position, &record)) {
        if (record.len == 0) {
            continue;
        }
        pd_str fields[MAX_FIELDS];
        size_t n = split_fields(record, fields);
        size_t start, end;
        if (!field_usize(fields, n, 0, &start) || !field_usize(fields, n, 1, &end)) {
            continue;
        }
        if (end <= start) {
            continue;
        }
        span_spec span;
        memset(&span, 0, sizeof span);
        span.start = start;
        span.end = end;
        float f;
        int64_t i;
        pd_str text;
        if (field_f32(fields, n, 2, &f) && isfinite(f) && f > 0.0f) {
            span.has_size = true;
            span.size = f;
        }
        if (field_i64(fields, n, 3, &i)) {
            span.has_weight = true;
            span.weight = (uint16_t)(i < 1 ? 1 : i > 1000 ? 1000 : i);
        }
        if (field_i64(fields, n, 4, &i)) {
            span.has_italic = true;
            span.italic = i == 2;
        }
        if (field_i64(fields, n, 5, &i)) {
            span.color = pd_opt_color_some(pd_color_from_wire(i));
        }
        if (field_i64(fields, n, 6, &i)) {
            span.background = pd_opt_color_some(pd_color_from_wire(i));
        }
        if (field_i64(fields, n, 7, &i)) {
            span.has_decoration = true;
            span.decoration = i;
        }
        if (field_f32(fields, n, 8, &f) && isfinite(f)) {
            span.has_letter_spacing = true;
            span.letter_spacing = f;
        }
        if (field(fields, n, 9, &text)) {
            /* A family list's commas travel as `|`. */
            span.has_family = true;
            for (size_t k = 0; k < text.len; k++) {
                pd_string_push(&span.family, text.ptr[k] == '|' ? "," : text.ptr + k, 1);
            }
            if (span.family.ptr == NULL) {
                pd_string_push(&span.family, "", 0);
            }
        }
        if (field_i64(fields, n, 10, &i) && i >= 0) {
            span.has_press = true;
            span.press = (uint32_t)i;
        }
        if (field_i64(fields, n, 11, &i)) {
            span.has_transform = true;
            span.transform = i;
        }
        PD_VEC_PUSH(spans, len, cap, span);
    }
    *count = len;
    return spans;
}

static float box_length(const pd_str *fields, size_t n, size_t index) {
    float value;
    if (field_f32(fields, n, index, &value) && isfinite(value)) {
        return pd_clampf(value, 0.0f, 1000.0f);
    }
    return 0.0f;
}

static pd_opt_color box_color(const pd_str *fields, size_t n, size_t index) {
    int64_t value;
    pd_opt_color none = {false, {0, 0, 0, 0}};
    return field_i64(fields, n, index, &value) ? pd_opt_color_some(pd_color_from_wire(value)) : none;
}

static box_spec *parse_boxes(pd_str wire, size_t *count) {
    box_spec *boxes = NULL;
    size_t len = 0, cap = 0, position = 0;
    pd_str record;
    while (next_record(wire, &position, &record)) {
        pd_str fields[MAX_FIELDS];
        size_t n = split_fields(record, fields);
        size_t start, end;
        if (!field_usize(fields, n, 0, &start) || !field_usize(fields, n, 1, &end)) {
            continue;
        }
        if (end <= start) {
            continue;
        }
        box_spec box;
        memset(&box, 0, sizeof box);
        box.start = start;
        box.end = end;
        for (int k = 0; k < 4; k++) {
            box.padding[k] = box_length(fields, n, 2 + (size_t)k);
            box.border[k] = box_length(fields, n, 6 + (size_t)k);
        }
        box.border_color = box_color(fields, n, 10);
        box.radius = box_length(fields, n, 11);
        box.background = box_color(fields, n, 12);
        box.line_height = box_length(fields, n, 13);
        pd_str flag;
        box.inline_block = field(fields, n, 14, &flag) && pd_str_eq_c(flag, "1");
        PD_VEC_PUSH(boxes, len, cap, box);
    }
    *count = len;
    return boxes;
}

/* ---- text transform ------------------------------------------------------------ */

void pd_transform_text(pd_str text, int64_t transform, pd_string *out) {
    switch (transform) {
    case 2: pd_str_to_uppercase(text, out); return;
    case 3: pd_str_to_lowercase(text, out); return;
    case 4: {
        bool word_start = true;
        size_t offset = 0;
        while (offset < text.len) {
            uint32_t c = pd_utf8_next(text.ptr, text.len, &offset);
            if (pd_char_is_alphanumeric(c)) {
                if (word_start) {
                    uint32_t mapped[3];
                    size_t n = pd_char_to_uppercase(c, mapped);
                    for (size_t i = 0; i < n; i++) {
                        pd_string_push_char(out, mapped[i]);
                    }
                } else {
                    pd_string_push_char(out, c);
                }
                word_start = false;
            } else {
                pd_string_push_char(out, c);
                word_start = true;
            }
        }
        return;
    }
    default: pd_string_push_str(out, text); return;
    }
}

/* ---- sources ------------------------------------------------------------------- */

pd_text_source pd_text_source_from_props(uint8_t kind, pd_props props, float font_scale) {
    pd_text_source s;
    bool single_line_input = kind == PD_KIND_INPUT && !pd_props_flag_or(props, PD_KEY_MULTILINE, false);
    s.text = pd_props_text_or_empty(props, PD_KEY_TEXT);
    s.spans = pd_props_text_or_empty(props, PD_KEY_TEXT_SPANS);
    s.boxes = pd_props_text_or_empty(props, PD_KEY_TEXT_SPAN_BOXES);
    s.family = pd_props_text_or_empty(props, PD_KEY_FONT_FAMILY);
    s.features = pd_props_text_or_empty(props, PD_KEY_FONT_FEATURE_SETTINGS);
    s.font_size = pd_maxf(pd_props_number_or(props, PD_KEY_FONT_SIZE, 14.0f), 1.0f);
    s.font_scale = pd_effective_font_scale(props, font_scale);
    s.letter_spacing = pd_props_number_or(props, PD_KEY_LETTER_SPACING, 0.0f);
    s.line_height = pd_maxf(pd_props_number_or(props, PD_KEY_LINE_HEIGHT, 0.0f), 0.0f);
    int64_t weight = pd_props_integer_or(props, PD_KEY_FONT_WEIGHT, 400);
    s.weight = (uint16_t)(weight < 1 ? 1 : weight > 1000 ? 1000 : weight);
    int64_t value;
    s.italic = pd_props_integer(props, PD_KEY_FONT_STYLE, &value) && value == 2;
    s.transform = pd_props_integer_or(props, PD_KEY_TEXT_TRANSFORM, 1);
    s.break_strategy = pd_props_integer_or(props, PD_KEY_TEXT_BREAK_STRATEGY, 0);
    s.hyphenation = pd_props_integer_or(props, PD_KEY_TEXT_HYPHENATION_FREQUENCY, 0);
    int64_t lines, mode;
    s.nowrap = pd_props_integer(props, PD_KEY_NUMBER_OF_LINES, &lines) && lines == 1 &&
               pd_props_integer(props, PD_KEY_TEXT_ELLIPSIZE_MODE, &mode) && mode == 4;
    if (single_line_input) {
        s.max_lines = 1;
    } else if (pd_props_integer(props, PD_KEY_NUMBER_OF_LINES, &lines) && lines > 0) {
        s.max_lines = (uint32_t)(lines < (int64_t)UINT32_MAX ? lines : (int64_t)UINT32_MAX);
    } else {
        s.max_lines = 0;
    }
    return s;
}

typedef struct segment {
    size_t start, end;
} segment;

static int compare_size(const void *a, const void *b) {
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

void pd_text_source_styled(const pd_text_source *source, pd_opt_color color, int64_t decoration,
                           pd_text_block *block) {
    pd_text_run base;
    memset(&base, 0, sizeof base);
    base.font.family = string_from(source->family);
    base.font.size = source->font_size * source->font_scale;
    base.font.weight = source->weight;
    base.font.italic = source->italic;
    base.font.features = string_from(source->features);
    base.color = color;
    base.underline = decoration == 2 || decoration == 4;
    base.strikethrough = decoration == 3 || decoration == 4;
    base.letter_spacing = source->letter_spacing;

    size_t span_count, box_count;
    span_spec *spans = parse_spans(source->spans, &span_count);
    box_spec *boxes = parse_boxes(source->boxes, &box_count);
    block->runs = NULL;
    block->run_count = 0;
    block->boxes = NULL;
    block->box_count = 0;
    if (span_count == 0 && box_count == 0) {
        pd_text_run run = base;
        run.text.ptr = NULL;
        run.text.len = run.text.cap = 0;
        pd_transform_text(source->text, source->transform, &run.text);
        if (run.text.ptr == NULL) {
            pd_string_push(&run.text, "", 0);
        }
        block->runs = pd_xmalloc(sizeof(pd_text_run));
        block->runs[0] = run;
        block->run_count = 1;
        free(spans);
        free(boxes);
        return;
    }

    /* Character boundaries (byte offset of each code point). */
    size_t length = pd_utf8_char_count(source->text);
    size_t *char_offsets = pd_xmalloc(sizeof(size_t) * (length + 1));
    {
        size_t offset = 0, k = 0;
        while (offset < source->text.len) {
            char_offsets[k++] = offset;
            pd_utf8_next(source->text.ptr, source->text.len, &offset);
        }
        char_offsets[k] = source->text.len;
    }
    size_t boundary_count = 2 + 2 * (span_count + box_count);
    size_t *boundaries = pd_xmalloc(sizeof(size_t) * boundary_count);
    size_t nb = 0;
    boundaries[nb++] = 0;
    boundaries[nb++] = length;
    for (size_t i = 0; i < span_count; i++) {
        boundaries[nb++] = spans[i].start < length ? spans[i].start : length;
        boundaries[nb++] = spans[i].end < length ? spans[i].end : length;
    }
    for (size_t i = 0; i < box_count; i++) {
        boundaries[nb++] = boxes[i].start < length ? boxes[i].start : length;
        boundaries[nb++] = boxes[i].end < length ? boxes[i].end : length;
    }
    qsort(boundaries, nb, sizeof(size_t), compare_size);
    size_t unique = 0;
    for (size_t i = 0; i < nb; i++) {
        if (unique == 0 || boundaries[unique - 1] != boundaries[i]) {
            boundaries[unique++] = boundaries[i];
        }
    }
    nb = unique;

    pd_text_run *runs = NULL;
    size_t run_count = 0, run_cap = 0;
    segment *segments = pd_xmalloc(sizeof(segment) * (nb ? nb : 1));
    size_t segment_count = 0;
    for (size_t w = 0; w + 1 < nb; w++) {
        size_t start = boundaries[w], end = boundaries[w + 1];
        if (end <= start) {
            continue;
        }
        segments[segment_count].start = start;
        segments[segment_count].end = end;
        segment_count++;
        pd_text_run run = pd_text_run_clone(&base);
        int64_t transform = source->transform;
        for (size_t s = 0; s < span_count; s++) {
            const span_spec *span = &spans[s];
            if (!(span->start <= start && span->end >= end)) {
                continue;
            }
            if (span->has_size) {
                run.font.size = span->size * source->font_scale;
            }
            if (span->has_weight) {
                run.font.weight = span->weight;
            }
            if (span->has_italic) {
                run.font.italic = span->italic;
            }
            if (span->color.some) {
                run.color = span->color;
            }
            if (span->background.some) {
                run.background = span->background;
            }
            if (span->has_decoration) {
                run.underline = span->decoration == 2 || span->decoration == 4;
                run.strikethrough = span->decoration == 3 || span->decoration == 4;
            }
            if (span->has_letter_spacing) {
                run.letter_spacing = span->letter_spacing;
            }
            if (span->has_family) {
                pd_string_free(&run.font.family);
                run.font.family = string_clone(&span->family);
            }
            if (span->has_press) {
                run.has_press = true;
                run.press = span->press;
            }
            if (span->has_transform) {
                transform = span->transform;
            }
        }
        pd_str piece = pd_str_make(source->text.ptr + char_offsets[start], char_offsets[end] - char_offsets[start]);
        pd_string_free(&run.text);
        pd_transform_text(piece, transform, &run.text);
        if (run.text.ptr == NULL) {
            pd_string_push(&run.text, "", 0);
        }
        PD_VEC_PUSH(runs, run_count, run_cap, run);
    }

    /* The block's own font sets up every line box (the CSS strut). */
    size_t strut = 0;
    if (run_count > 0) {
        bool any = false;
        for (size_t i = 0; i < run_count; i++) {
            if (pd_font_spec_eq(&runs[i].font, &base.font)) {
                any = true;
                break;
            }
        }
        strut = any ? 0 : 1;
    }
    pd_inline_box *inline_boxes = NULL;
    size_t inline_count = 0, inline_cap = 0;
    for (size_t b = 0; b < box_count; b++) {
        const box_spec *spec = &boxes[b];
        size_t first = 0, last = 0;
        bool found_first = false, found_last = false;
        for (size_t s = 0; s < segment_count; s++) {
            if (segments[s].start >= spec->start) {
                first = s;
                found_first = true;
                break;
            }
        }
        if (!found_first) {
            continue;
        }
        for (size_t s = segment_count; s-- > 0;) {
            if (segments[s].end <= spec->end) {
                last = s;
                found_last = true;
                break;
            }
        }
        if (!found_last || first > last) {
            continue;
        }
        pd_inline_box box;
        box.run_start = first + strut;
        box.run_end = last + 1 + strut;
        memcpy(box.padding, spec->padding, sizeof box.padding);
        memcpy(box.border, spec->border, sizeof box.border);
        box.border_color = spec->border_color;
        box.radius = spec->radius;
        box.background = spec->background;
        box.line_height = pd_layout_unit(spec->line_height * source->font_scale);
        box.inline_block = spec->inline_block;
        PD_VEC_PUSH(inline_boxes, inline_count, inline_cap, box);
    }
    if (run_count == 0 || strut == 1) {
        pd_text_run empty = base;
        empty.text.ptr = NULL;
        empty.text.len = empty.text.cap = 0;
        pd_string_push(&empty.text, "", 0);
        PD_VEC_PUSH(runs, run_count, run_cap, empty);
        memmove(&runs[1], &runs[0], sizeof(pd_text_run) * (run_count - 1));
        runs[0] = empty;
    } else {
        pd_string_free(&base.font.family);
        pd_string_free(&base.font.features);
    }
    block->runs = runs;
    block->run_count = run_count;
    block->boxes = inline_boxes;
    block->box_count = inline_count;

    for (size_t i = 0; i < span_count; i++) {
        pd_string_free(&spans[i].family);
    }
    free(spans);
    free(boxes);
    free(segments);
    free(boundaries);
    free(char_offsets);
}

pd_text_block pd_text_source_measure_block(const pd_text_source *source) {
    pd_text_block block;
    pd_text_block_init(&block);
    pd_opt_color none = {false, {0, 0, 0, 0}};
    pd_text_source_styled(source, none, 1, &block);
    block.wrap = pd_text_wrap_from_break_strategy(source->break_strategy);
    block.hyphens = source->hyphenation > 1;
    block.ellipsize = source->nowrap ? PD_ELLIPSIZE_CLIP : PD_ELLIPSIZE_TAIL;
    block.max_lines = source->max_lines;
    block.line_height = pd_layout_unit(source->line_height * source->font_scale);
    return block;
}

/* ---- helpers ------------------------------------------------------------------- */

float pd_layout_unit(float value) { return pd_roundf(value * 64.0f) / 64.0f; }

uint32_t pd_utf16_len(pd_str text) {
    uint32_t units = 0;
    size_t offset = 0;
    while (offset < text.len) {
        uint32_t c = pd_utf8_next(text.ptr, text.len, &offset);
        units += c >= 0x10000 ? 2 : 1;
    }
    return units;
}

uint32_t pd_utf16_to_char_offset(pd_str text, uint32_t offset) {
    uint32_t units = 0, characters = 0;
    size_t position = 0;
    while (position < text.len) {
        uint32_t c = pd_utf8_next(text.ptr, text.len, &position);
        uint32_t width = c >= 0x10000 ? 2 : 1;
        if (units + width > offset) {
            break;
        }
        units += width;
        characters++;
    }
    return characters;
}

uint32_t pd_char_to_utf16_offset(pd_str text, uint32_t offset) {
    uint32_t units = 0, characters = 0;
    size_t position = 0;
    while (position < text.len && characters < offset) {
        uint32_t c = pd_utf8_next(text.ptr, text.len, &position);
        units += c >= 0x10000 ? 2 : 1;
        characters++;
    }
    return units;
}

float pd_effective_font_scale(pd_props props, float scale) {
    if (!pd_props_flag_or(props, PD_KEY_TEXT_ALLOW_FONT_SCALING, true)) {
        return 1.0f;
    }
    if (!(isfinite(scale) && scale > 0.0f)) {
        scale = 1.0f;
    }
    float maximum;
    if (pd_props_number(props, PD_KEY_TEXT_MAX_FONT_SIZE_MULTIPLIER, &maximum) && maximum >= 1.0f) {
        return pd_minf(scale, maximum);
    }
    return scale;
}

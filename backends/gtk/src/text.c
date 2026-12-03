/* Pango paragraph construction shared by measurement and drawing.
   Port of crates/pam-desktop-gtk/src/text.rs. */
#include "gtk_backend.h"

#include <hb.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <string.h>

#define SCALE ((float)PANGO_SCALE)

static int32_t units(float value) { return pgtk_f32_to_i32(roundf(value * SCALE)); }

/* A CSS line height as Blink stores it: a LayoutUnit (1/64 px), rounded. */
float pgtk_text_line_height(float value) { return roundf(value * 64.0f) / 64.0f; }

PangoWeight pgtk_text_weight(uint16_t weight)
{
    switch (weight) {
    case 100: return PANGO_WEIGHT_THIN;
    case 200: return PANGO_WEIGHT_ULTRALIGHT;
    case 300: return PANGO_WEIGHT_LIGHT;
    case 350: return PANGO_WEIGHT_SEMILIGHT;
    case 380: return PANGO_WEIGHT_BOOK;
    case 400: return PANGO_WEIGHT_NORMAL;
    case 500: return PANGO_WEIGHT_MEDIUM;
    case 600: return PANGO_WEIGHT_SEMIBOLD;
    case 700: return PANGO_WEIGHT_BOLD;
    case 800: return PANGO_WEIGHT_ULTRABOLD;
    case 900: return PANGO_WEIGHT_HEAVY;
    case 1000: return PANGO_WEIGHT_ULTRAHEAVY;
    default: return (PangoWeight)weight;
    }
}

/* The size (Pango units) of the face that shapes and draws `size` px text:
   FreeType 26.6, truncated, like Skia. */
double pgtk_text_face_size(float size) { return floor((double)size * 64.0) / 64.0 * (double)SCALE; }

/* The run's font at its exact CSS size (for font metrics). */
static PangoFontDescription *metrics_description(PangoLayout *layout, const pam_desktop_text_run *run)
{
    PangoFontDescription *description = pango_font_description_new();
    if (run->font.family.len) {
        bool changed;
        char *family = pgtk_font_stack(run->font.family.ptr, &changed);
        if (changed) {
            PangoFontMap *map = pango_context_get_font_map(pango_layout_get_context(layout));
            if (map)
                pgtk_invalidate_map(map);
            pango_layout_context_changed(layout);
        }
        if (family[0])
            pango_font_description_set_family(description, family);
        g_free(family);
    }
    pango_font_description_set_absolute_size(description, (double)(run->font.size * SCALE));
    pango_font_description_set_weight(description, pgtk_text_weight(run->font.weight));
    pango_font_description_set_style(description, run->font.italic ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
    return description;
}

static PangoFontDescription *font_description(PangoLayout *layout, const pam_desktop_text_run *run)
{
    PangoFontDescription *description = metrics_description(layout, run);
    pango_font_description_set_absolute_size(description, pgtk_text_face_size(run->font.size));
    return description;
}

/* Ascent and ascent + descent of a run's font in Pango units. */
static void font_extents(PangoLayout *layout, const pam_desktop_text_run *run, int *ascent, int *height)
{
    PangoFontDescription *description = font_description(layout, run);
    PangoFont *font = pango_context_load_font(pango_layout_get_context(layout), description);
    pango_font_description_free(description);
    *ascent = 0;
    *height = 0;
    if (!font)
        return;
    PangoRectangle logical;
    pango_font_get_glyph_extents(font, 0, NULL, &logical);
    g_object_unref(font);
    *ascent = -logical.y;
    *height = logical.height;
}

typedef struct {
    float ascent, descent;
} Extents;

static GHashTable *UNHINTED; /* description string -> Extents */

/* The unhinted ascent and descent Pango reports for `exact` (a size of
   `exact_units`), computed from the face of the font the layout already
   loaded at the shaping size: a HarfBuzz font of the same face, variation
   coordinates and scale gives the same extents Pango's metrics take, without
   a second Fontconfig pattern (each one costs a FcFontSort and a
   FcFontSetMatch over every installed font). False when the face is not
   there. */
static bool face_extents(PangoLayout *layout, const pam_desktop_text_run *run, int exact_units, Extents *out)
{
    PangoFontDescription *description = font_description(layout, run);
    PangoFont *font = pango_context_load_font(pango_layout_get_context(layout), description);
    pango_font_description_free(description);
    if (!font)
        return false;
    hb_font_t *shaping = pango_font_get_hb_font(font);
    bool done = false;
    if (shaping) {
        hb_font_t *sized = hb_font_create(hb_font_get_face(shaping));
        unsigned int coord_count = 0;
        const int *coords = hb_font_get_var_coords_normalized(shaping, &coord_count);
        if (coord_count)
            hb_font_set_var_coords_normalized(sized, coords, coord_count);
        hb_font_set_scale(sized, exact_units, exact_units);
        hb_font_extents_t extents;
        hb_font_get_extents_for_direction(sized, HB_DIRECTION_LTR, &extents);
        hb_font_destroy(sized);
        out->ascent = (float)extents.ascender / SCALE;
        out->descent = (float)-extents.descender / SCALE;
        done = true;
    }
    g_object_unref(font);
    return done;
}

static Extents loaded_unhinted_extents(PangoLayout *layout, const pam_desktop_text_run *run,
                                       PangoFontDescription *description);

/* Ascent and descent of a run's font in pixels before hinting rounds them. */
static Extents unhinted_extents(PangoLayout *layout, const pam_desktop_text_run *run)
{
    PangoFontDescription *description = metrics_description(layout, run);
    char *key = pango_font_description_to_string(description);
    if (!UNHINTED)
        UNHINTED = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    Extents *cached = g_hash_table_lookup(UNHINTED, key);
    if (cached) {
        g_free(key);
        pango_font_description_free(description);
        return *cached;
    }
    Extents extents;
    if (face_extents(layout, run, pango_font_description_get_size(description), &extents)) {
        static int check = -1;
        if (check < 0)
            check = g_getenv("PGTK_CHECK_UNHINTED") != NULL;
        if (check) {
            Extents loaded = loaded_unhinted_extents(layout, run, pango_font_description_copy(description));
            fprintf(stderr, "pgtk unhinted %s %s: face %.9g %.9g loaded %.9g %.9g\n",
                    loaded.ascent == extents.ascent && loaded.descent == extents.descent ? "same" : "DIFFERENT",
                    key, extents.ascent, extents.descent, loaded.ascent, loaded.descent);
        }
        g_hash_table_insert(UNHINTED, key, g_memdup2(&extents, sizeof extents));
        pango_font_description_free(description);
        return extents;
    }
    g_free(key);
    return loaded_unhinted_extents(layout, run, description);
}

/* The Rust port's way: the font loaded again at the exact size through a
   context whose metrics are unhinted. Takes `description`. */
static Extents loaded_unhinted_extents(PangoLayout *layout, const pam_desktop_text_run *run,
                                       PangoFontDescription *description)
{
    char *key = pango_font_description_to_string(description);
    if (!UNHINTED)
        UNHINTED = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    Extents extents;
    bool done = false;
    PangoFontMap *map = pango_context_get_font_map(pango_layout_get_context(layout));
    cairo_font_options_t *options = cairo_font_options_create();
    if (map && cairo_font_options_status(options) == CAIRO_STATUS_SUCCESS) {
        cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
        PangoContext *context = pango_font_map_create_context(map);
        pango_cairo_context_set_font_options(context, options);
        PangoFont *font = pango_context_load_font(context, description);
        if (font) {
            PangoFontMetrics *metrics = pango_font_get_metrics(font, NULL);
            extents.ascent = (float)pango_font_metrics_get_ascent(metrics) / SCALE;
            extents.descent = (float)pango_font_metrics_get_descent(metrics) / SCALE;
            pango_font_metrics_unref(metrics);
            g_object_unref(font);
            done = true;
        }
        g_object_unref(context);
        if (!done) {
            int ascent, height;
            font_extents(layout, run, &ascent, &height);
            extents.ascent = (float)ascent / SCALE;
            extents.descent = (float)(height - ascent) / SCALE;
            done = true;
        }
        cairo_font_options_destroy(options);
        g_hash_table_insert(UNHINTED, key, g_memdup2(&extents, sizeof extents));
        pango_font_description_free(description);
        return extents;
    }
    cairo_font_options_destroy(options);
    /* No map or options: the hinted extents, not cached. */
    int ascent, height;
    font_extents(layout, run, &ascent, &height);
    extents.ascent = (float)ascent / SCALE;
    extents.descent = (float)(height - ascent) / SCALE;
    g_free(key);
    pango_font_description_free(description);
    return extents;
}

/* Blink's distance from a line box's top to the baseline of `run` in a line
   `height` tall (0: the font's own). */
static float chromium_above(PangoLayout *layout, const pam_desktop_text_run *run, float height)
{
    Extents extents = unhinted_extents(layout, run);
    float ascent = roundf(extents.ascent), descent = roundf(extents.descent);
    if (height > 0.0f)
        return ascent + floorf((pgtk_text_line_height(height) - ascent - descent) / 2.0f);
    return ascent;
}

float pgtk_text_baseline_shift(PangoLayout *layout, const pam_desktop_text_block *block)
{
    float chromium = -INFINITY;
    for (size_t index = 0; index < block->run_count; index++) {
        const pam_desktop_text_run *run = &block->runs[index];
        /* An empty first run is the block's strut. */
        if (!(run->text.len > 0 || index == 0))
            continue;
        const pam_desktop_inline_box *owner = NULL;
        for (size_t b = block->box_count; b-- > 0;) {
            const pam_desktop_inline_box *inline_box = &block->boxes[b];
            if (inline_box->run_start <= index && index < inline_box->run_end && inline_box->line_height > 0.0f) {
                owner = inline_box;
                break;
            }
        }
        float height = owner ? owner->line_height : block->line_height;
        float edge = owner ? pam_desktop_inline_box_edge_above(owner) : 0.0f;
        chromium = fmaxf(chromium, edge + chromium_above(layout, run, height));
    }
    if (isfinite(chromium))
        return chromium - (float)pango_layout_get_baseline(layout) / SCALE;
    return 0.0f;
}

/* CSS `line-height: normal` as Blink computes it; false when none. */
static bool normal_line_height(PangoLayout *layout, const pam_desktop_text_block *block, float *out)
{
    bool any = false;
    float best = 0.0f;
    for (size_t i = 0; i < block->run_count; i++) {
        if (!block->runs[i].text.len)
            continue;
        Extents extents = unhinted_extents(layout, &block->runs[i]);
        float height = roundf(extents.ascent) + roundf(extents.descent);
        best = any ? fmaxf(best, height) : height;
        any = true;
    }
    if (!any || !(best > 0.0f))
        return false;
    *out = best;
    return true;
}

static void insert_range(PangoAttrList *attributes, PangoAttribute *attribute, guint start, guint end)
{
    attribute->start_index = start;
    attribute->end_index = end;
    pango_attr_list_insert(attributes, attribute);
}

static guint16 wide(uint8_t channel) { return (guint16)(channel * 257u); }

static int utf8_len(uint32_t character) { return character < 0x80 ? 1 : character < 0x800 ? 2 : character < 0x10000 ? 3 : 4; }

void pgtk_text_configure(PangoLayout *layout, const pam_desktop_text_block *block)
{
    GString *text = g_string_new(NULL);
    PangoAttrList *attributes = pango_attr_list_new();
    float normal;
    if (block->line_height > 0.0f)
        pango_attr_list_insert(attributes,
                               pango_attr_line_height_new_absolute(units(pgtk_text_line_height(block->line_height))));
    else if (normal_line_height(layout, block, &normal))
        pango_attr_list_insert(attributes, pango_attr_line_height_new_absolute(units(normal)));
    /* Inline box edges are characters shaped as empty glyphs of the edge's
       width. */
    pam_desktop_spacer *spacers = g_new(pam_desktop_spacer, block->box_count * 2 + 1);
    size_t spacer_count = pam_desktop_text_block_spacers(block, spacers);
    size_t next_spacer = 0;
    guint *box_starts = g_new0(guint, block->box_count + 1);
    for (size_t index = 0; index <= block->run_count; index++) {
        while (next_spacer < spacer_count && spacers[next_spacer].run == index) {
            const pam_desktop_spacer *spacer = &spacers[next_spacer++];
            guint start = (guint)text->len;
            const pam_desktop_inline_box *inline_box = &block->boxes[spacer->box_index];
            if (spacer->character == PAM_DESKTOP_SPACER_OPEN) {
                box_starts[spacer->box_index] = start;
            } else if (inline_box->line_height > 0.0f) {
                insert_range(attributes,
                             pango_attr_line_height_new_absolute(
                                 units(pam_desktop_inline_box_line_box_height(inline_box))),
                             box_starts[spacer->box_index], start + (guint)utf8_len(spacer->character));
            }
            g_string_append_unichar(text, spacer->character);
            int ascent = 0, height = 0;
            if (inline_box->run_start < block->run_count)
                font_extents(layout, &block->runs[inline_box->run_start], &ascent, &height);
            PangoRectangle ink = {0, 0, units(spacer->width), 0};
            PangoRectangle logical = {0, -ascent, units(spacer->width), height};
            insert_range(attributes, pango_attr_shape_new(&ink, &logical), start, (guint)text->len);
        }
        if (index == block->run_count)
            break;
        const pam_desktop_text_run *run = &block->runs[index];
        guint start = (guint)text->len;
        g_string_append_len(text, run->text.ptr, (gssize)run->text.len);
        guint end = (guint)text->len;
        if (end == start)
            continue;
        PangoFontDescription *description = font_description(layout, run);
        insert_range(attributes, pango_attr_font_desc_new(description), start, end);
        pango_font_description_free(description);
        if (run->font.features.len)
            insert_range(attributes, pango_attr_font_features_new(run->font.features.ptr), start, end);
        if (run->has_color) {
            pam_desktop_color color = run->color;
            insert_range(attributes, pango_attr_foreground_new(wide(color.r), wide(color.g), wide(color.b)), start, end);
            if (color.a != 255)
                insert_range(attributes, pango_attr_foreground_alpha_new(wide(color.a)), start, end);
        }
        if (run->has_background) {
            pam_desktop_color color = run->background;
            insert_range(attributes, pango_attr_background_new(wide(color.r), wide(color.g), wide(color.b)), start, end);
            if (color.a != 255)
                insert_range(attributes, pango_attr_background_alpha_new(wide(color.a)), start, end);
        }
        if (run->underline)
            insert_range(attributes, pango_attr_underline_new(PANGO_UNDERLINE_SINGLE), start, end);
        if (run->strikethrough)
            insert_range(attributes, pango_attr_strikethrough_new(TRUE), start, end);
        if (run->letter_spacing != 0.0f)
            insert_range(attributes, pango_attr_letter_spacing_new(units(run->letter_spacing)), start, end);
    }
    g_free(box_starts);
    g_free(spacers);
    /* CSS never hyphenates unless `hyphens` asks for it. */
    pango_attr_list_insert(attributes, pango_attr_insert_hyphens_new(block->hyphens));
    pango_layout_set_text(layout, text->str, (int)text->len);
    pango_layout_set_attributes(layout, attributes);
    pango_attr_list_unref(attributes);
    g_string_free(text, TRUE);
    pango_layout_set_wrap(layout, block->wrap == PAM_DESKTOP_TEXT_WRAP_WORD_CHAR ? PANGO_WRAP_WORD_CHAR
                                  : block->wrap == PAM_DESKTOP_TEXT_WRAP_CHAR    ? PANGO_WRAP_CHAR
                                                                                 : PANGO_WRAP_WORD);
    pango_layout_set_alignment(layout, block->align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? PANGO_ALIGN_CENTER
                                       : block->align == PAM_DESKTOP_TEXT_ALIGN_END  ? PANGO_ALIGN_RIGHT
                                                                                     : PANGO_ALIGN_LEFT);
    pango_layout_set_justify(layout, block->align == PAM_DESKTOP_TEXT_ALIGN_JUSTIFY);
    if (block->max_lines == 1 && block->ellipsize == PAM_DESKTOP_ELLIPSIZE_CLIP) {
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
        pango_layout_set_height(layout, -1);
    } else if (block->max_lines > 0) {
        pango_layout_set_ellipsize(layout, block->ellipsize == PAM_DESKTOP_ELLIPSIZE_HEAD     ? PANGO_ELLIPSIZE_START
                                           : block->ellipsize == PAM_DESKTOP_ELLIPSIZE_MIDDLE ? PANGO_ELLIPSIZE_MIDDLE
                                                                                              : PANGO_ELLIPSIZE_END);
        pango_layout_set_height(layout, -(int)MIN(block->max_lines, (uint32_t)INT32_MAX));
    } else {
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
        pango_layout_set_height(layout, -1);
    }
}

void pgtk_text_use_subpixel_positions(PangoLayout *layout)
{
    PangoContext *context = pango_layout_get_context(layout);
    if (pango_context_get_round_glyph_positions(context)) {
        pango_context_set_round_glyph_positions(context, FALSE);
        pango_layout_context_changed(layout);
    }
}

bool pgtk_text_nowrap(const pam_desktop_text_block *block)
{
    return block->max_lines == 1 && block->ellipsize == PAM_DESKTOP_ELLIPSIZE_CLIP;
}

float pgtk_text_alignment_shift(const pam_desktop_text_block *block)
{
    if (pgtk_text_nowrap(block))
        return 0.0f;
    float trailing = 0.0f;
    for (size_t i = block->run_count; i-- > 0;) {
        if (block->runs[i].text.len) {
            trailing = fmaxf(block->runs[i].letter_spacing, 0.0f);
            break;
        }
    }
    switch (block->align) {
    case PAM_DESKTOP_TEXT_ALIGN_CENTER: return -trailing / 2.0f;
    case PAM_DESKTOP_TEXT_ALIGN_END: return -trailing;
    default: return 0.0f;
    }
}

void pgtk_text_set_width(PangoLayout *layout, float width)
{
    if (isfinite(width) && width >= 0.0f)
        pango_layout_set_width(layout, units(fmaxf(width, 0.0f)));
    else
        pango_layout_set_width(layout, -1);
}

pam_desktop_text_metrics pgtk_text_measure(PangoLayout *layout, const pam_desktop_text_block *block, float max_width)
{
    pgtk_text_configure(layout, block);
    pgtk_text_set_width(layout, pgtk_text_nowrap(block) ? INFINITY : max_width);
    PangoRectangle logical;
    pango_layout_get_extents(layout, NULL, &logical);
    float tracking = 0.0f;
    for (size_t i = 0; i < block->run_count; i++)
        tracking = fmaxf(tracking, fmaxf(block->runs[i].letter_spacing, 0.0f));
    pam_desktop_text_metrics metrics;
    metrics.width = fminf(ceilf(((float)logical.width / SCALE + tracking) * 64.0f) / 64.0f, max_width);
    metrics.height = (float)logical.height / SCALE;
    metrics.first_baseline = (float)pango_layout_get_baseline(layout) / SCALE + pgtk_text_baseline_shift(layout, block);
    int lines = pango_layout_get_line_count(layout);
    metrics.line_count = (uint32_t)(lines > 0 ? lines : 0);
    return metrics;
}

/* The big-endian i16 at `offset` of an sfnt table of `face`. */
static bool table_i16(hb_face_t *face, const char tag[4], size_t offset, int16_t *out)
{
    hb_blob_t *blob = hb_face_reference_table(face, HB_TAG(tag[0], tag[1], tag[2], tag[3]));
    if (!blob)
        return false;
    unsigned int length = 0;
    const char *data = hb_blob_get_data(blob, &length);
    bool ok = data && (size_t)length >= offset + 2;
    if (ok)
        *out = (int16_t)(((uint16_t)(uint8_t)data[offset] << 8) | (uint8_t)data[offset + 1]);
    hb_blob_destroy(blob);
    return ok;
}

typedef struct {
    bool has;
    pam_desktop_char_metrics metrics;
} ControlEntry;

static GHashTable *CONTROL;

static bool compute_control(PangoLayout *layout, const pam_desktop_text_run *run, PangoFontDescription *description,
                            pam_desktop_char_metrics *out)
{
    PangoFont *font = pango_context_load_font(pango_layout_get_context(layout), description);
    if (!font)
        return false;
    hb_font_t *hb = pango_font_get_hb_font(font);
    if (!hb) {
        g_object_unref(font);
        return false;
    }
    hb_face_t *face = hb_font_get_face(hb);
    float upem = (float)hb_face_get_upem(face);
    float size = run->font.size;
    int16_t x_min, x_max, average_units;
    if (!face || upem <= 0.0f || !table_i16(face, "head", 36, &x_min) || !table_i16(face, "head", 40, &x_max)) {
        g_object_unref(font);
        return false;
    }
    float average;
    if (table_i16(face, "OS/2", 2, &average_units) && average_units != 0) {
        average = (float)average_units / upem * size;
    } else {
        pam_desktop_text_run probe_run = *run;
        probe_run.text = (pam_desktop_str){"x", 1};
        probe_run.letter_spacing = 0.0f;
        pam_desktop_text_block probe;
        memset(&probe, 0, sizeof probe);
        probe.runs = &probe_run;
        probe.run_count = 1;
        pgtk_text_configure(layout, &probe);
        pgtk_text_set_width(layout, INFINITY);
        PangoRectangle logical;
        pango_layout_get_extents(layout, NULL, &logical);
        average = (float)logical.width / SCALE;
    }
    g_object_unref(font);
    out->average = average;
    out->maximum = floorf(((float)x_max - (float)x_min) / upem * size + 0.5f);
    return true;
}

bool pgtk_text_control_metrics(PangoLayout *layout, const pam_desktop_text_block *block, pam_desktop_char_metrics *out)
{
    if (block->run_count == 0)
        return false;
    const pam_desktop_text_run *run = &block->runs[0];
    PangoFontDescription *description = font_description(layout, run);
    char *key = pango_font_description_to_string(description);
    if (!CONTROL)
        CONTROL = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    ControlEntry *cached = g_hash_table_lookup(CONTROL, key);
    if (cached) {
        g_free(key);
        pango_font_description_free(description);
        if (cached->has)
            *out = cached->metrics;
        return cached->has;
    }
    ControlEntry entry = {false, {0, 0}};
    entry.has = compute_control(layout, run, description, &entry.metrics);
    pango_font_description_free(description);
    g_hash_table_insert(CONTROL, key, g_memdup2(&entry, sizeof entry));
    if (entry.has)
        *out = entry.metrics;
    return entry.has;
}

float pgtk_text_height(PangoLayout *layout)
{
    PangoRectangle logical;
    pango_layout_get_extents(layout, NULL, &logical);
    return (float)logical.height / SCALE;
}

/* Byte offset of a UTF-16 offset in `text`, clamped to its end. */
size_t pgtk_text_byte_offset(const char *text, size_t len, uint32_t utf16)
{
    uint32_t count = 0;
    size_t index = 0;
    while (index < len) {
        if (count >= utf16)
            return index;
        unsigned char c = (unsigned char)text[index];
        size_t width = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        count += width == 4 ? 2 : 1;
        index += width;
    }
    return len;
}

void pgtk_text_set_selection(PangoLayout *layout, const pam_desktop_text_block *block, bool has_range, uint32_t start,
                             uint32_t end)
{
    pgtk_text_configure(layout, block);
    if (!has_range || !(start < end))
        return;
    const char *text = pango_layout_get_text(layout);
    size_t len = strlen(text);
    pam_desktop_spacer_map map = pam_desktop_text_block_spacer_map(block);
    guint byte_start = (guint)pgtk_text_byte_offset(text, len, pam_desktop_spacer_map_layout_index(&map, start, true));
    guint byte_end = (guint)pgtk_text_byte_offset(text, len, pam_desktop_spacer_map_layout_index(&map, end, false));
    pam_desktop_spacer_map_free(&map);
    PangoAttrList *attributes = pango_layout_get_attributes(layout);
    if (!attributes)
        return;
    pango_attr_list_ref(attributes);
    /* The accent blue every GTK theme uses for selections. */
    insert_range(attributes, pango_attr_background_new(0x3535, 0x8484, 0xE4E4), byte_start, byte_end);
    insert_range(attributes, pango_attr_foreground_new(0xFFFF, 0xFFFF, 0xFFFF), byte_start, byte_end);
    pango_layout_set_attributes(layout, attributes);
    pango_attr_list_unref(attributes);
}

/* UTF-16 length of the valid UTF-8 `text[..byte]`, 0 when `byte` is not a
   character boundary (Rust `str::get`). */
static size_t utf16_prefix(const char *text, size_t len, size_t byte)
{
    if (byte > len || (byte < len && ((unsigned char)text[byte] & 0xC0) == 0x80))
        return 0;
    size_t count = 0;
    for (size_t index = 0; index < byte;) {
        unsigned char c = (unsigned char)text[index];
        size_t width = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        count += width == 4 ? 2 : 1;
        index += width;
    }
    return count;
}

uint32_t pgtk_text_index_at(PangoLayout *layout, const pam_desktop_spacer_map *map, float x, float y)
{
    int byte_index = 0, trailing = 0;
    pango_layout_xy_to_index(layout, units(x), units(y), &byte_index, &trailing);
    const char *text = pango_layout_get_text(layout);
    size_t len = strlen(text);
    size_t byte = byte_index > 0 ? MIN((size_t)byte_index, len) : 0;
    size_t before = utf16_prefix(text, len, byte);
    size_t after = 0;
    if (!(byte < len && ((unsigned char)text[byte] & 0xC0) == 0x80)) {
        size_t index = byte;
        for (int step = 0; step < (trailing > 0 ? trailing : 0) && index < len; step++) {
            unsigned char c = (unsigned char)text[index];
            size_t width = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            after += width == 4 ? 2 : 1;
            index += width;
        }
    }
    return pam_desktop_spacer_map_paragraph_index(map, (uint32_t)(before + after));
}

GArray *pgtk_text_box_fragments(PangoLayout *layout, const pam_desktop_text_block *block)
{
    GArray *fragments = g_array_new(FALSE, TRUE, sizeof(PgtkFragment));
    if (block->box_count == 0)
        return fragments;
    const char *text = pango_layout_get_text(layout);
    size_t text_len = strlen(text);
    /* Byte range of every box in the layout text. */
    size_t (*ranges)[2] = g_malloc(block->box_count * sizeof *ranges);
    for (size_t i = 0; i < block->box_count; i++) {
        ranges[i][0] = SIZE_MAX;
        ranges[i][1] = 0;
    }
    pam_desktop_spacer *spacers = g_new(pam_desktop_spacer, block->box_count * 2 + 1);
    size_t spacer_count = pam_desktop_text_block_spacers(block, spacers);
    size_t next = 0, byte = 0;
    for (size_t index = 0; index <= block->run_count; index++) {
        while (next < spacer_count && spacers[next].run == index) {
            const pam_desktop_spacer *current = &spacers[next++];
            size_t width = (size_t)utf8_len(current->character);
            if (current->character == PAM_DESKTOP_SPACER_OPEN)
                ranges[current->box_index][0] = byte;
            else
                ranges[current->box_index][1] = byte + width;
            byte += width;
        }
        byte += index < block->run_count ? block->runs[index].text.len : 0;
    }
    g_free(spacers);
    PangoLayoutIter *lines = pango_layout_get_iter(layout);
    for (;;) {
        PangoLayoutLine *line = pango_layout_iter_get_line_readonly(lines);
        if (!line)
            break;
        float baseline = (float)pango_layout_iter_get_baseline(lines) / SCALE;
        PangoRectangle line_logical;
        pango_layout_iter_get_line_extents(lines, NULL, &line_logical);
        float x_offset = (float)line_logical.x / SCALE;
        size_t line_start = (size_t)MAX(line->start_index, 0);
        size_t line_end = line_start + (size_t)MAX(line->length, 0);
        for (size_t b = 0; b < block->box_count; b++) {
            const pam_desktop_inline_box *inline_box = &block->boxes[b];
            size_t start = MAX(ranges[b][0], line_start), end = MIN(ranges[b][1], line_end);
            if (start >= end || end > text_len)
                continue;
            if (inline_box->run_start >= block->run_count)
                continue;
            const pam_desktop_text_run *run = &block->runs[inline_box->run_start];
            int ascent_units, height_units;
            font_extents(layout, run, &ascent_units, &height_units);
            float ascent = (float)ascent_units / SCALE, descent = (float)(height_units - ascent_units) / SCALE;
            float above, below;
            if (inline_box->inline_block && inline_box->line_height > 0.0f) {
                above = chromium_above(layout, run, inline_box->line_height);
                below = inline_box->line_height - above;
            } else if (inline_box->line_height > 0.0f) {
                float leading = (inline_box->line_height - ascent - descent) / 2.0f;
                above = ascent + leading;
                below = descent + leading;
            } else {
                above = ascent;
                below = descent;
            }
            float top = baseline - above - inline_box->padding[0] - inline_box->border[0];
            float bottom = baseline + below + inline_box->padding[2] + inline_box->border[2];
            int xa, xb;
            pango_layout_line_index_to_x(line, (int)start, FALSE, &xa);
            pango_layout_line_index_to_x(line, (int)end, FALSE, &xb);
            float a = x_offset + (float)xa / SCALE, bx = x_offset + (float)xb / SCALE;
            float left = fminf(a, bx), right = fmaxf(a, bx);
            if (right <= left)
                continue;
            pam_desktop_color color = inline_box->has_border_color ? inline_box->border_color : (pam_desktop_color){0, 0, 0, 0};
            PgtkFragment fragment;
            memset(&fragment, 0, sizeof fragment);
            fragment.rect = (pam_desktop_rect){left, top, right - left, bottom - top};
            fragment.decoration.background =
                inline_box->has_background ? inline_box->background : (pam_desktop_color){0, 0, 0, 0};
            fragment.decoration.radii = (pam_desktop_radii){inline_box->radius, inline_box->radius,
                                                            inline_box->radius, inline_box->radius};
            /* [top, right, bottom, left] to the wire order left, top, right, bottom. */
            fragment.decoration.border.widths[0] = inline_box->border[3];
            fragment.decoration.border.widths[1] = inline_box->border[0];
            fragment.decoration.border.widths[2] = inline_box->border[1];
            fragment.decoration.border.widths[3] = inline_box->border[2];
            for (int i = 0; i < 4; i++)
                fragment.decoration.border.colors[i] = color;
            g_array_append_val(fragments, fragment);
        }
        if (!pango_layout_iter_next_line(lines))
            break;
    }
    pango_layout_iter_free(lines);
    g_free(ranges);
    return fragments;
}

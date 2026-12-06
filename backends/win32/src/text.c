/* text.rs: text with DirectWrite: formats, layouts (wrapping, alignment,
 * letter spacing, line height, max lines with an ellipsis, head and middle
 * elision), cached measurements, hit testing and selection rectangles. */
#include "w32.h"

#define UNBOUNDED_WIDTH 1000000.0f
#define METRICS_CACHE_LIMIT 4096
#define ELLIPSIS 0x2026

static char *system_ui_font(void)
{
    NONCLIENTMETRICSW metrics;
    memset(&metrics, 0, sizeof metrics);
    metrics.cbSize = sizeof metrics;
    char *name = NULL;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, metrics.cbSize, &metrics, 0))
        name = from_wide(metrics.lfMessageFont.lfFaceName, -1);
    if (!name || !name[0]) {
        free(name);
        name = _strdup("Segoe UI");
    }
    return name;
}

static bool is_ws(char c) { return c == ' ' || (c >= 9 && c <= 13); }

/* `parse_features`: CSS font-feature-settings (`"liga" 0, tnum`). */
size_t parse_features(const char *features, DWRITE_FONT_FEATURE *out, size_t capacity)
{
    size_t count = 0;
    const char *at = features;
    for (;;) {
        const char *comma = strchr(at, ',');
        const char *a = at, *b = comma ? comma : at + strlen(at);
        while (a < b && is_ws(*a))
            a++;
        while (b > a && is_ws(b[-1]))
            b--;
        const char *tag = NULL, *rest = NULL;
        size_t tag_len = 0, rest_len = 0;
        bool skip = false;
        if (a < b && (*a == '"' || *a == '\'')) {
            const char *u = a + 1, *end = u;
            while (end < b && *end != '"' && *end != '\'')
                end++;
            if (end >= b) {
                skip = true;
            } else {
                tag = u;
                tag_len = (size_t)(end - u);
                rest = end + 1;
                const char *re = b;
                while (rest < re && is_ws(*rest))
                    rest++;
                rest_len = (size_t)(re - rest);
            }
        } else {
            const char *space = a;
            while (space < b && !is_ws(*space))
                space++;
            tag = a;
            tag_len = (size_t)(space - a);
            if (space < b) {
                rest = space + 1;
                while (rest < b && is_ws(*rest))
                    rest++;
                rest_len = (size_t)(b - rest);
            } else {
                rest = b;
                rest_len = 0;
            }
        }
        if (!skip && tag_len == 4) {
            bool ascii = true;
            for (size_t i = 0; i < 4; i++)
                ascii &= (unsigned char)tag[i] < 0x80;
            uint32_t parameter = 0;
            bool ok = ascii;
            if (ok) {
                if (rest_len == 0 || (rest_len == 2 && !memcmp(rest, "on", 2))) {
                    parameter = 1;
                } else if (rest_len == 3 && !memcmp(rest, "off", 3)) {
                    parameter = 0;
                } else {
                    /* u32::from_str: optional '+', digits, no overflow. */
                    size_t i = 0;
                    uint64_t value = 0;
                    if (rest[0] == '+')
                        i = 1;
                    ok = i < rest_len;
                    for (; ok && i < rest_len; i++) {
                        if (rest[i] < '0' || rest[i] > '9')
                            ok = false;
                        else if ((value = value * 10 + (uint64_t)(rest[i] - '0')) > 0xFFFFFFFFull)
                            ok = false;
                    }
                    parameter = (uint32_t)value;
                }
            }
            if (ok && count < capacity) {
                out[count].nameTag = (DWRITE_FONT_FEATURE_TAG)((uint32_t)(uint8_t)tag[0] |
                                                               ((uint32_t)(uint8_t)tag[1] << 8) |
                                                               ((uint32_t)(uint8_t)tag[2] << 16) |
                                                               ((uint32_t)(uint8_t)tag[3] << 24));
                out[count].parameter = parameter;
                count++;
            }
        }
        if (!comma)
            break;
        at = comma + 1;
    }
    return count;
}

static DWRITE_FONT_WEIGHT weight(const pam_desktop_font_spec *font)
{
    unsigned w = font->weight < 1 ? 1 : font->weight > 999 ? 999 : font->weight;
    return (DWRITE_FONT_WEIGHT)w;
}

/* `cluster_stops`: UTF-16 offsets between clusters (fallback: between
 * scalar values). */
static uint32_t *cluster_stops(IDWriteTextLayout *layout, const WCHAR *text, uint32_t len, size_t *count)
{
    DWRITE_CLUSTER_METRICS *clusters = calloc(len ? len : 1, sizeof *clusters);
    UINT32 reported_count = 0;
    HRESULT reported = IDWriteTextLayout_GetClusterMetrics(layout, clusters, len, &reported_count);
    uint32_t *stops = malloc(((size_t)len + 2) * sizeof *stops);
    size_t n = 0;
    stops[n++] = 0;
    if (SUCCEEDED(reported)) {
        uint32_t end = 0;
        for (UINT32 i = 0; i < reported_count && i < len; i++) {
            if (clusters[i].length > 0) {
                end += clusters[i].length;
                stops[n++] = end;
            }
        }
    }
    free(clusters);
    if (stops[n - 1] != len) {
        n = 1;
        for (uint32_t index = 1; index < len; index++)
            if (!(text[index] >= 0xDC00 && text[index] <= 0xDFFF))
                stops[n++] = index;
        stops[n++] = len;
    }
    *count = n;
    return stops;
}

static void cut_range(const uint32_t *stops, size_t stop_count, size_t removed, bool head, uint32_t *from,
                      uint32_t *to)
{
    size_t clusters = stop_count ? stop_count - 1 : 0;
    if (removed > clusters)
        removed = clusters;
    size_t first = head ? 0 : (clusters - removed + 1) / 2;
    *from = stops[first];
    *to = stops[first + removed];
}

/* `elide`: the text with [from, to) replaced by an ellipsis, and the run
 * ranges moved to match. */
static void elide(const WCHAR *text, uint32_t len, const DWRITE_TEXT_RANGE *ranges, size_t range_count,
                  uint32_t from, uint32_t to, WCHAR **short_out, uint32_t *short_len, DWRITE_TEXT_RANGE **moved_out)
{
    WCHAR *s = malloc(((size_t)len + 2) * sizeof(WCHAR));
    uint32_t n = 0;
    memcpy(s, text, from * sizeof(WCHAR));
    n = from;
    s[n++] = ELLIPSIS;
    memcpy(s + n, text + to, (len - to) * sizeof(WCHAR));
    n += len - to;
    s[n] = 0;
    size_t carrier = 0;
    for (size_t i = 0; i < range_count; i++) {
        uint32_t start = ranges[i].startPosition, end = start + ranges[i].length;
        if (from > 0 ? (start < from && from <= end) : (start <= to && to < end)) {
            carrier = i;
            break;
        }
    }
    DWRITE_TEXT_RANGE *moved = calloc(range_count ? range_count : 1, sizeof *moved);
    uint32_t position = 0;
    for (size_t i = 0; i < range_count; i++) {
        uint32_t start = ranges[i].startPosition, end = start + ranges[i].length;
        uint32_t f = from < start ? start : from > end ? end : from;
        uint32_t t = to < start ? start : to > end ? end : to;
        uint32_t kept = (f - start) + (end - t);
        moved[i].startPosition = position;
        moved[i].length = kept + (i == carrier ? 1 : 0);
        position += moved[i].length;
    }
    *short_out = s;
    *short_len = n;
    *moved_out = moved;
}

/* ---- TextEngine ------------------------------------------------------------ */

void text_engine_init(w32_text_engine *engine, IDWriteFactory *dwrite)
{
    memset(engine, 0, sizeof *engine);
    IDWriteFactory_GetSystemFontCollection(dwrite, &engine->collection, FALSE);
    int written = GetUserDefaultLocaleName(engine->locale, 85);
    if (written <= 0)
        wcscpy(engine->locale, L"en-us");
    engine->ui_font = system_ui_font();
    engine->dwrite = dwrite;
    IDWriteFactory_AddRef(dwrite);
}

static void clear_metrics(w32_text_engine *engine)
{
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&engine->metrics, &at, &key, &value);)
        free(value);
    map_free(&engine->metrics);
}

void text_engine_forget_families(w32_text_engine *engine)
{
    for (size_t i = 0; i < engine->families.len; i++) {
        free(engine->families.data[i].authored);
        free(engine->families.data[i].resolved);
    }
    engine->families.len = 0;
    clear_metrics(engine);
}

void text_engine_free(w32_text_engine *engine)
{
    text_engine_forget_families(engine);
    VEC_FREE(engine->families);
    RELEASE(engine->collection);
    RELEASE(engine->dwrite);
    free(engine->ui_font);
}

static const w32_asset_font *engine_asset(w32_text_engine *engine, const pam_desktop_font_spec *font)
{
    /* A run without a family can carry a null pointer (the specs a DPI
       change re-lays out at 125% reached here with one). */
    if (font->family.len == 0 || !font->family.ptr)
        return NULL;
    return fonts_asset(engine->dwrite, font->family.ptr);
}

static bool installed(w32_text_engine *engine, const char *family, size_t len)
{
    if (!engine->collection)
        return true;
    WCHAR *name = wide_n(family, len);
    UINT32 index = 0;
    BOOL exists = FALSE;
    HRESULT hr = IDWriteFontCollection_FindFamilyName(engine->collection, name, &index, &exists);
    free(name);
    return SUCCEEDED(hr) && exists;
}

typedef struct family_search {
    w32_text_engine *engine;
    char *found;
} family_search;

static void family_each(void *data, pam_desktop_family_kind kind, const char *name, size_t len)
{
    family_search *search = data;
    if (search->found)
        return;
    switch (kind) {
    case PAM_DESKTOP_FAMILY_ASSET:
        break;
    case PAM_DESKTOP_FAMILY_SYSTEM_UI:
    case PAM_DESKTOP_FAMILY_ROUNDED:
        search->found = _strdup(search->engine->ui_font);
        break;
    case PAM_DESKTOP_FAMILY_SERIF:
        search->found = _strdup("Times New Roman");
        break;
    case PAM_DESKTOP_FAMILY_MONOSPACE:
        search->found = _strdup("Consolas");
        break;
    case PAM_DESKTOP_FAMILY_NAMED:
        if (installed(search->engine, name, len)) {
            search->found = malloc(len + 1);
            memcpy(search->found, name, len);
            search->found[len] = 0;
        }
        break;
    }
}

const char *text_engine_family(w32_text_engine *engine, const pam_desktop_font_spec *font)
{
    if (font->family.len == 0)
        return engine->ui_font;
    for (size_t i = 0; i < engine->families.len; i++)
        if (pstr_eq(font->family, engine->families.data[i].authored))
            return engine->families.data[i].resolved;
    w32_family_entry entry = {_strdup(font->family.ptr), NULL};
    const w32_asset_font *asset = engine_asset(engine, font);
    if (asset) {
        entry.resolved = _strdup(asset->family);
    } else {
        family_search search = {engine, NULL};
        pam_desktop_font_families(font->family.ptr, family_each, &search);
        entry.resolved = search.found ? search.found : _strdup(engine->ui_font);
    }
    VEC_PUSH(engine->families, entry);
    return engine->families.data[engine->families.len - 1].resolved;
}

void text_engine_extents(w32_text_engine *engine, const pam_desktop_font_spec *font, float *ascent, float *descent)
{
    WCHAR *family = wide(text_engine_family(engine, font));
    const w32_asset_font *asset = engine_asset(engine, font);
    inline_font_extents(asset ? asset->collection : engine->collection, family, font, ascent, descent);
    free(family);
}

bool text_engine_control_metrics(w32_text_engine *engine, const pam_desktop_text_block *block,
                                 pam_desktop_char_metrics *out)
{
    if (!block->run_count)
        return false;
    const pam_desktop_font_spec *font = &block->runs[0].font;
    WCHAR *family = wide(text_engine_family(engine, font));
    const w32_asset_font *asset = engine_asset(engine, font);
    bool found = inline_control_metrics(asset ? asset->collection : engine->collection, family, font, out);
    free(family);
    return found;
}

static HRESULT format_for(w32_text_engine *engine, IDWriteFactory *dwrite, const pam_desktop_font_spec *font,
                          IDWriteTextFormat **out)
{
    WCHAR *family = wide(text_engine_family(engine, font));
    const w32_asset_font *asset = engine_asset(engine, font);
    HRESULT hr = IDWriteFactory_CreateTextFormat(
        dwrite, family, asset ? asset->collection : NULL, weight(font),
        font->italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        maxf(font->size, 0.1f), engine->locale, out);
    free(family);
    return hr;
}

void layout_free(w32_layout *layout)
{
    if (!layout)
        return;
    RELEASE(layout->layout);
    free(layout->ranges);
    pam_desktop_spacer_map_free(&layout->spacers);
    free(layout->boxes);
    free(layout);
}

static w32_layout *build_layout(w32_text_engine *engine, IDWriteFactory *dwrite, const pam_desktop_text_block *block,
                                const WCHAR *text, uint32_t len, DWRITE_TEXT_RANGE *ranges, float max_width,
                                const w32_placed *spacers, size_t spacer_count)
{
    static const pam_desktop_font_spec fallback = {{"", 0}, 14.0f, 400, false, {"", 0}};
    const pam_desktop_font_spec *base = NULL;
    for (size_t i = 0; i < block->run_count && !base; i++)
        if (block->runs[i].text.len)
            base = &block->runs[i].font;
    if (!base)
        base = block->run_count ? &block->runs[0].font : &fallback;
    IDWriteTextFormat *format = NULL;
    if (FAILED(format_for(engine, dwrite, base, &format))) {
        free(ranges);
        return NULL;
    }
    bool bounded = isfinite(max_width);
    bool wraps = bounded && block->max_lines != 1;
    DWRITE_WORD_WRAPPING wrapping = !wraps                                     ? DWRITE_WORD_WRAPPING_NO_WRAP
                                    : block->wrap == PAM_DESKTOP_TEXT_WRAP_WORD ? DWRITE_WORD_WRAPPING_WHOLE_WORD
                                    : block->wrap == PAM_DESKTOP_TEXT_WRAP_WORD_CHAR
                                        ? DWRITE_WORD_WRAPPING_EMERGENCY_BREAK
                                        : DWRITE_WORD_WRAPPING_CHARACTER;
    if (FAILED(IDWriteTextFormat_SetWordWrapping(format, wrapping)))
        IDWriteTextFormat_SetWordWrapping(format, DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
    DWRITE_TEXT_ALIGNMENT alignment = !bounded                                       ? DWRITE_TEXT_ALIGNMENT_LEADING
                                      : block->align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER
                                      : block->align == PAM_DESKTOP_TEXT_ALIGN_END    ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                      : block->align == PAM_DESKTOP_TEXT_ALIGN_JUSTIFY
                                          ? DWRITE_TEXT_ALIGNMENT_JUSTIFIED
                                          : DWRITE_TEXT_ALIGNMENT_LEADING;
    IDWriteTextFormat_SetTextAlignment(format, alignment);
    float width = bounded ? maxf(max_width, 0.0f) : UNBOUNDED_WIDTH;
    IDWriteTextLayout *layout = NULL;
    if (FAILED(IDWriteFactory_CreateTextLayout(dwrite, text, len, format, width, UNBOUNDED_WIDTH, &layout))) {
        RELEASE(format);
        free(ranges);
        return NULL;
    }
    IDWriteTextLayout1 *spaced = NULL;
    IDWriteTextLayout_QueryInterface(layout, &PD_IID_IDWriteTextLayout1, (void **)&spaced);
    if (spacer_count)
        inline_attach(layout, block, spacers, spacer_count, engine);
    const w32_asset_font *base_asset = engine_asset(engine, base);
    for (size_t i = 0; i < block->run_count; i++) {
        const pam_desktop_text_run *run = &block->runs[i];
        DWRITE_TEXT_RANGE range = ranges[i];
        if (range.length == 0)
            continue;
        if (!font_spec_eq(&run->font, base)) {
            WCHAR *family = wide(text_engine_family(engine, &run->font));
            const w32_asset_font *asset = engine_asset(engine, &run->font);
            if (asset || base_asset) {
                IDWriteFontCollection *collection = asset ? asset->collection : engine->collection;
                IDWriteTextLayout_SetFontCollection(layout, collection, range);
            }
            IDWriteTextLayout_SetFontFamilyName(layout, family, range);
            IDWriteTextLayout_SetFontSize(layout, maxf(run->font.size, 0.1f), range);
            IDWriteTextLayout_SetFontWeight(layout, weight(&run->font), range);
            IDWriteTextLayout_SetFontStyle(layout, run->font.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                                           range);
            free(family);
        }
        if (run->font.features.len) {
            DWRITE_FONT_FEATURE features[32];
            size_t count = parse_features(run->font.features.ptr, features, 32);
            IDWriteTypography *typography = NULL;
            if (count && SUCCEEDED(IDWriteFactory_CreateTypography(dwrite, &typography))) {
                for (size_t f = 0; f < count; f++)
                    IDWriteTypography_AddFontFeature(typography, features[f]);
                IDWriteTextLayout_SetTypography(layout, typography, range);
                RELEASE(typography);
            }
        }
        if (run->letter_spacing != 0.0f && spaced)
            IDWriteTextLayout1_SetCharacterSpacing(spaced, 0.0f, run->letter_spacing, 0.0f, range);
        if (run->underline)
            IDWriteTextLayout_SetUnderline(layout, TRUE, range);
        if (run->strikethrough)
            IDWriteTextLayout_SetStrikethrough(layout, TRUE, range);
    }
    RELEASE(spaced);

    DWRITE_TEXT_METRICS metrics;
    memset(&metrics, 0, sizeof metrics);
    if (FAILED(IDWriteTextLayout_GetMetrics(layout, &metrics))) {
        RELEASE(layout);
        RELEASE(format);
        free(ranges);
        return NULL;
    }
    UINT32 count = metrics.lineCount ? metrics.lineCount : 1;
    DWRITE_LINE_METRICS *lines = calloc(count, sizeof *lines);
    UINT32 reported = 0;
    IDWriteTextLayout_GetLineMetrics(layout, lines, count, &reported);
    float first_baseline = lines[0].baseline;
    if (block->line_height > 0.0f) {
        float baseline = (block->line_height - lines[0].height) / 2.0f + lines[0].baseline;
        IDWriteTextLayout_SetLineSpacing(layout, DWRITE_LINE_SPACING_METHOD_UNIFORM, block->line_height, baseline);
        first_baseline = baseline;
        if (FAILED(IDWriteTextLayout_GetMetrics(layout, &metrics))) {
            free(lines);
            RELEASE(layout);
            RELEASE(format);
            free(ranges);
            return NULL;
        }
    }
    float height = metrics.height;
    uint32_t line_count = metrics.lineCount ? metrics.lineCount : 1;
    bool truncated = false;
    if (block->max_lines > 0) {
        if (metrics.lineCount > block->max_lines) {
            float visible = 0.0f;
            if (block->line_height > 0.0f) {
                visible = block->line_height * (float)block->max_lines;
            } else {
                for (uint32_t i = 0; i < block->max_lines && i < count; i++)
                    visible += lines[i].height;
            }
            IDWriteTextLayout_SetMaxHeight(layout, visible + 0.01f);
            height = visible;
            line_count = block->max_lines;
            truncated = true;
        }
        bool nowrap = block->max_lines == 1 && block->ellipsize == PAM_DESKTOP_ELLIPSIZE_CLIP;
        if (!nowrap && (truncated || (bounded && !wraps))) {
            DWRITE_TRIMMING trimming = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            IDWriteInlineObject *sign = NULL;
            if (SUCCEEDED(IDWriteFactory_CreateEllipsisTrimmingSign(dwrite, format, &sign))) {
                IDWriteTextLayout_SetTrimming(layout, &trimming, sign);
                RELEASE(sign);
            }
            IDWriteTextLayout_GetMetrics(layout, &metrics);
        }
    }
    free(lines);
    RELEASE(format);
    float natural = metrics.widthIncludingTrailingWhitespace;
    w32_layout *out = calloc(1, sizeof *out);
    out->layout = layout;
    out->ranges = ranges;
    out->range_count = block->run_count;
    out->height = height;
    out->width = bounded ? minf(natural, maxf(max_width, 0.0f)) : natural;
    out->natural_width = natural;
    out->first_baseline = first_baseline;
    out->line_count = line_count;
    out->truncated = truncated;
    out->utf16_length = len;
    return out;
}

static DWRITE_TEXT_RANGE *copy_ranges(const DWRITE_TEXT_RANGE *ranges, size_t count)
{
    DWRITE_TEXT_RANGE *copy = malloc((count ? count : 1) * sizeof *copy);
    memcpy(copy, ranges, count * sizeof *copy);
    return copy;
}

/* `elision`: the cut of a head or middle ellipsis, false for none. */
static bool elision(w32_text_engine *engine, IDWriteFactory *dwrite, const pam_desktop_text_block *block,
                    const WCHAR *text, uint32_t len, const DWRITE_TEXT_RANGE *ranges, float max_width, uint32_t *from,
                    uint32_t *to)
{
    bool head;
    if (block->ellipsize == PAM_DESKTOP_ELLIPSIZE_HEAD)
        head = true;
    else if (block->ellipsize == PAM_DESKTOP_ELLIPSIZE_MIDDLE)
        head = false;
    else
        return false;
    if (block->max_lines != 1 || !isfinite(max_width) || max_width <= 0.0f || len == 0)
        return false;
    w32_layout *line = build_layout(engine, dwrite, block, text, len, copy_ranges(ranges, block->run_count), INFINITY,
                                    NULL, 0);
    if (!line)
        return false;
    if (line->truncated || line->natural_width <= max_width) {
        layout_free(line);
        return false;
    }
    size_t stop_count;
    uint32_t *stops = cluster_stops(line->layout, text, len, &stop_count);
    layout_free(line);
    size_t clusters = stop_count - 1;
    size_t low = 1, high = clusters;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        uint32_t f, t;
        cut_range(stops, stop_count, middle, head, &f, &t);
        WCHAR *s;
        uint32_t s_len;
        DWRITE_TEXT_RANGE *moved;
        elide(text, len, ranges, block->run_count, f, t, &s, &s_len, &moved);
        w32_layout *candidate = build_layout(engine, dwrite, block, s, s_len, moved, INFINITY, NULL, 0);
        bool fits = candidate && candidate->natural_width <= max_width;
        layout_free(candidate);
        free(s);
        if (fits)
            high = middle;
        else
            low = middle + 1;
    }
    cut_range(stops, stop_count, low, head, from, to);
    free(stops);
    return true;
}

w32_layout *text_engine_build(w32_text_engine *engine, IDWriteFactory *dwrite, const pam_desktop_text_block *block,
                              float max_width)
{
    if (block->box_count) {
        w32_u16 text = {0};
        DWRITE_TEXT_RANGE *ranges;
        w32_placed *placed;
        size_t placed_count;
        inline_layout_text(block, &text, &ranges, &placed, &placed_count);
        w32_layout *layout = build_layout(engine, dwrite, block, text.data ? text.data : L"", text.len, ranges,
                                          max_width, placed, placed_count);
        if (layout) {
            inline_fragments(layout->layout, block, placed, placed_count, engine, &layout->boxes, &layout->box_count);
            layout->spacers = pam_desktop_text_block_spacer_map(block);
        }
        free(placed);
        u16_free(&text);
        return layout;
    }
    w32_u16 text = {0};
    DWRITE_TEXT_RANGE *ranges = calloc(block->run_count ? block->run_count : 1, sizeof *ranges);
    for (size_t i = 0; i < block->run_count; i++) {
        uint32_t start = text.len;
        u16_push_utf8(&text, block->runs[i].text.ptr, block->runs[i].text.len);
        ranges[i].startPosition = start;
        ranges[i].length = text.len - start;
    }
    const WCHAR *chars = text.data ? text.data : L"";
    uint32_t from, to;
    if (elision(engine, dwrite, block, chars, text.len, ranges, max_width, &from, &to)) {
        WCHAR *s;
        uint32_t s_len;
        DWRITE_TEXT_RANGE *moved;
        elide(chars, text.len, ranges, block->run_count, from, to, &s, &s_len, &moved);
        w32_layout *layout = build_layout(engine, dwrite, block, s, s_len, moved, max_width, NULL, 0);
        free(s);
        if (layout) {
            layout->elided = true;
            layout->elided_from = from;
            layout->elided_to = to;
            free(ranges);
            u16_free(&text);
            return layout;
        }
    }
    w32_layout *layout = build_layout(engine, dwrite, block, chars, text.len, ranges, max_width, NULL, 0);
    u16_free(&text);
    return layout;
}

float layout_unit_width(float width, float max_width) { return minf(ceilf(width * 64.0f) / 64.0f, max_width); }

pam_desktop_text_metrics text_engine_measure(w32_text_engine *engine, IDWriteFactory *dwrite,
                                             const pam_desktop_text_block *block, float max_width)
{
    uint64_t mode = 0;
    if (block->ellipsize == PAM_DESKTOP_ELLIPSIZE_HEAD && block->max_lines == 1)
        mode = 0x9E3779B97F4A7C15ull;
    else if (block->ellipsize == PAM_DESKTOP_ELLIPSIZE_MIDDLE && block->max_lines == 1)
        mode = 0xC2B2AE3D27D4EB4Full;
    uint64_t key = text_block_layout_key(block, max_width) ^ mode;
    pam_desktop_text_metrics *known = map_get(&engine->metrics, key);
    if (known)
        return *known;
    pam_desktop_text_metrics metrics = {0};
    w32_layout *layout = text_engine_build(engine, dwrite, block, max_width);
    if (layout) {
        metrics.width = layout_unit_width(layout->width, max_width);
        metrics.height = layout->height;
        metrics.first_baseline = layout->first_baseline;
        metrics.line_count = layout->line_count;
        layout_free(layout);
    }
    if (engine->metrics.count >= METRICS_CACHE_LIMIT)
        clear_metrics(engine);
    pam_desktop_text_metrics *stored = malloc(sizeof *stored);
    *stored = metrics;
    map_put(&engine->metrics, key, stored);
    return metrics;
}

/* ---- Layout ------------------------------------------------------------------ */

typedef struct brush_entry {
    color c;
    ID2D1SolidColorBrush *brush;
} brush_entry;

static ID2D1SolidColorBrush *brush_for(w32_device *device, brush_entry *brushes, size_t *count, color c)
{
    for (size_t i = 0; i < *count; i++)
        if (color_eq(brushes[i].c, c))
            return brushes[i].brush;
    D2D1_COLOR_F value = color_f(c);
    ID2D1SolidColorBrush *brush = NULL;
    if (FAILED(D2(ID2D1DeviceContext, device->context, CreateSolidColorBrush, &value, NULL, (void **)&brush)))
        return NULL;
    brushes[*count].c = c;
    brushes[*count].brush = brush;
    (*count)++;
    return brush;
}

void layout_apply_colors(w32_layout *layout, const pam_desktop_text_block *block, w32_device *device,
                         bool has_selection, uint32_t start, uint32_t end, color selection)
{
    size_t capacity = block->run_count + 1, count = 0;
    brush_entry *brushes = calloc(capacity, sizeof *brushes);
    for (size_t i = 0; i < block->run_count && i < layout->range_count; i++) {
        DWRITE_TEXT_RANGE range = layout->ranges[i];
        if (range.length == 0)
            continue;
        ID2D1SolidColorBrush *brush =
            block->runs[i].has_color ? brush_for(device, brushes, &count, block->runs[i].color) : NULL;
        IDWriteTextLayout_SetDrawingEffect(layout->layout, (IUnknown *)brush, range);
    }
    if (has_selection) {
        uint32_t s = layout_visible_index(layout, start, true);
        uint32_t e = layout_visible_index(layout, end, false);
        if (e > layout->utf16_length)
            e = layout->utf16_length;
        ID2D1SolidColorBrush *brush;
        if (s < e && (brush = brush_for(device, brushes, &count, selection))) {
            DWRITE_TEXT_RANGE range = {s, e - s};
            IDWriteTextLayout_SetDrawingEffect(layout->layout, (IUnknown *)brush, range);
        }
    }
    for (size_t i = 0; i < count; i++)
        RELEASE(brushes[i].brush);
    free(brushes);
}

static uint32_t source_index(const w32_layout *layout, uint32_t index)
{
    if (layout->elided)
        return index > layout->elided_from ? index - 1 + (layout->elided_to - layout->elided_from) : index;
    return pam_desktop_spacer_map_paragraph_index(&layout->spacers, index);
}

uint32_t layout_index_at(const w32_layout *layout, point p)
{
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS metrics;
    memset(&metrics, 0, sizeof metrics);
    if (FAILED(IDWriteTextLayout_HitTestPoint(layout->layout, p.x, p.y, &trailing, &inside, &metrics)))
        return 0;
    uint32_t index = trailing ? metrics.textPosition + metrics.length : metrics.textPosition;
    if (index > layout->utf16_length)
        index = layout->utf16_length;
    return source_index(layout, index);
}

uint32_t layout_visible_index(const w32_layout *layout, uint32_t index, bool after)
{
    if (layout->elided) {
        if (index >= layout->elided_to)
            return index - (layout->elided_to - layout->elided_from) + 1;
        return index < layout->elided_from ? index : layout->elided_from;
    }
    return pam_desktop_spacer_map_layout_index(&layout->spacers, index, after);
}

void layout_range_rects(const w32_layout *layout, uint32_t start, uint32_t end, rect_vec *rects)
{
    rects->len = 0;
    if (end > layout->utf16_length)
        end = layout->utf16_length;
    if (start >= end)
        return;
    UINT32 count = 0;
    DWRITE_HIT_TEST_METRICS metrics[16];
    HRESULT hr = IDWriteTextLayout_HitTestTextRange(layout->layout, start, end - start, 0.0f, 0.0f, metrics, 16, &count);
    if (SUCCEEDED(hr)) {
        for (UINT32 i = 0; i < count && i < 16; i++)
            VEC_PUSH(*rects, rc(metrics[i].left, metrics[i].top, metrics[i].width, metrics[i].height));
        return;
    }
    DWRITE_HIT_TEST_METRICS *all = calloc(count ? count : 1, sizeof *all);
    UINT32 capacity = count;
    if (SUCCEEDED(
            IDWriteTextLayout_HitTestTextRange(layout->layout, start, end - start, 0.0f, 0.0f, all, capacity, &count))) {
        for (UINT32 i = 0; i < count && i < capacity; i++)
            VEC_PUSH(*rects, rc(all[i].left, all[i].top, all[i].width, all[i].height));
    }
    free(all);
}

point text_origin(size2 size, insets in, pam_desktop_vertical_align vertical, bool is_inline, float height)
{
    float free_space = size.height - insets_vertical(in) - height;
    float offset = 0.0f;
    switch (vertical) {
    case PAM_DESKTOP_VERTICAL_TOP:
        offset = 0.0f;
        break;
    case PAM_DESKTOP_VERTICAL_CENTER:
        offset = is_inline ? ceilf(free_space / 2.0f) : maxf(free_space / 2.0f, 0.0f);
        break;
    case PAM_DESKTOP_VERTICAL_BOTTOM:
        offset = maxf(free_space, 0.0f);
        break;
    }
    return pt(in.left, roundf(in.top + offset));
}

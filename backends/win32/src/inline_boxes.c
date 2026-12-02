/* inline_boxes.rs: inline boxes (`<span>` with padding, border and
 * background inside a paragraph). Each box is surrounded by two spacer
 * characters that DirectWrite lays out as inline objects as wide as the
 * box's edges; after layout each box becomes one fragment per line. */
#include "w32.h"

void inline_layout_text(const pam_desktop_text_block *block, w32_u16 *text, DWRITE_TEXT_RANGE **ranges_out,
                        w32_placed **placed_out, size_t *placed_count)
{
    pam_desktop_spacer *spacers = calloc(block->box_count * 2 + 1, sizeof *spacers);
    size_t spacer_count = pam_desktop_text_block_spacers(block, spacers);
    DWRITE_TEXT_RANGE *ranges = calloc(block->run_count + 1, sizeof *ranges);
    w32_placed *placed = calloc(spacer_count + 1, sizeof *placed);
    size_t next = 0, count = 0;
    if (!text->data)
        u16_push(text, 0), text->len = 0;
    for (size_t index = 0; index <= block->run_count; index++) {
        while (next < spacer_count && spacers[next].run == index) {
            placed[count].position = text->len;
            placed[count].spacer = spacers[next];
            count++;
            uint32_t ch = spacers[next].character;
            if (ch >= 0x10000) {
                ch -= 0x10000;
                u16_push(text, (WCHAR)(0xD800 + (ch >> 10)));
                u16_push(text, (WCHAR)(0xDC00 + (ch & 0x3FF)));
            } else {
                u16_push(text, (WCHAR)ch);
            }
            next++;
        }
        if (index < block->run_count) {
            uint32_t start = text->len;
            u16_push_utf8(text, block->runs[index].text.ptr, block->runs[index].text.len);
            ranges[index].startPosition = start;
            ranges[index].length = text->len - start;
        }
    }
    free(spacers);
    *ranges_out = ranges;
    *placed_out = placed;
    *placed_count = count;
}

static IDWriteFont *matching_font(IDWriteFontCollection *collection, const WCHAR *family,
                                  const pam_desktop_font_spec *font)
{
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(IDWriteFontCollection_FindFamilyName(collection, family, &index, &exists)) || !exists)
        return NULL;
    IDWriteFontFamily *found_family = NULL;
    IDWriteFont *found = NULL;
    if (FAILED(IDWriteFontCollection_GetFontFamily(collection, index, &found_family)))
        return NULL;
    unsigned w = font->weight < 1 ? 1 : font->weight > 999 ? 999 : font->weight;
    HRESULT hr = IDWriteFontFamily_GetFirstMatchingFont(found_family, (DWRITE_FONT_WEIGHT)w, DWRITE_FONT_STRETCH_NORMAL,
                                                        font->italic ? DWRITE_FONT_STYLE_ITALIC
                                                                     : DWRITE_FONT_STYLE_NORMAL,
                                                        &found);
    RELEASE(found_family);
    return SUCCEEDED(hr) ? found : NULL;
}

void inline_font_extents(IDWriteFontCollection *collection, const WCHAR *family, const pam_desktop_font_spec *font,
                         float *ascent, float *descent)
{
    *ascent = font->size * 0.9f;
    *descent = font->size * 0.25f;
    if (!collection)
        return;
    IDWriteFont *found = matching_font(collection, family, font);
    if (!found)
        return;
    DWRITE_FONT_METRICS metrics;
    memset(&metrics, 0, sizeof metrics);
    IDWriteFont_GetMetrics(found, &metrics);
    RELEASE(found);
    if (metrics.designUnitsPerEm == 0)
        return;
    float unit = font->size / (float)metrics.designUnitsPerEm;
    *ascent = (float)metrics.ascent * unit;
    *descent = (float)metrics.descent * unit;
}

static bool table_i16(IDWriteFontFace *face, const char tag[4], size_t offset, int16_t *out)
{
    const void *data = NULL;
    UINT32 size = 0;
    void *context = NULL;
    BOOL exists = FALSE;
    uint32_t name = (uint32_t)(uint8_t)tag[0] | ((uint32_t)(uint8_t)tag[1] << 8) | ((uint32_t)(uint8_t)tag[2] << 16) |
                    ((uint32_t)(uint8_t)tag[3] << 24);
    if (FAILED(IDWriteFontFace_TryGetFontTable(face, name, &data, &size, &context, &exists)) || !exists)
        return false;
    bool found = data && (size_t)size >= offset + 2;
    if (found) {
        const uint8_t *bytes = (const uint8_t *)data + offset;
        *out = (int16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
    }
    IDWriteFontFace_ReleaseFontTable(face, context);
    return found;
}

bool inline_control_metrics(IDWriteFontCollection *collection, const WCHAR *family, const pam_desktop_font_spec *font,
                            pam_desktop_char_metrics *out)
{
    if (!collection)
        return false;
    IDWriteFont *found = matching_font(collection, family, font);
    if (!found)
        return false;
    IDWriteFontFace *face = NULL;
    HRESULT hr = IDWriteFont_CreateFontFace(found, &face);
    RELEASE(found);
    if (FAILED(hr))
        return false;
    DWRITE_FONT_METRICS metrics;
    memset(&metrics, 0, sizeof metrics);
    IDWriteFontFace_GetMetrics(face, &metrics);
    bool ok = false;
    if (metrics.designUnitsPerEm == 0)
        goto done;
    float unit = font->size / (float)metrics.designUnitsPerEm;
    int16_t value;
    float average;
    if (table_i16(face, "OS/2", 2, &value) && value != 0) {
        average = (float)value * unit;
    } else {
        UINT32 code = 'x';
        UINT16 glyph = 0;
        if (FAILED(IDWriteFontFace_GetGlyphIndices(face, &code, 1, &glyph)))
            goto done;
        DWRITE_GLYPH_METRICS advance;
        memset(&advance, 0, sizeof advance);
        if (FAILED(IDWriteFontFace_GetDesignGlyphMetrics(face, &glyph, 1, &advance, FALSE)))
            goto done;
        average = (float)advance.advanceWidth * unit;
    }
    int16_t x_min, x_max;
    float maximum = 0.0f;
    if (table_i16(face, "head", 36, &x_min) && table_i16(face, "head", 40, &x_max))
        maximum = floorf(((float)x_max - (float)x_min) * unit + 0.5f);
    if (maximum < 1.0f)
        maximum = floorf((float)metrics.ascent * unit + 0.5f) * 2.0f;
    out->average = average;
    out->maximum = maximum;
    ok = true;
done:
    RELEASE(face);
    return ok;
}

/* ---- Edge: the spacer as an IDWriteInlineObject ------------------------ */

typedef struct edge {
    IDWriteInlineObject iface;
    LONG refs;
    DWRITE_INLINE_OBJECT_METRICS metrics;
    bool opens;
} edge;

static HRESULT STDMETHODCALLTYPE edge_query(IDWriteInlineObject *self, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &PD_IID_IDWriteInlineObject)) {
        *out = self;
        IDWriteInlineObject_AddRef(self);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE edge_add_ref(IDWriteInlineObject *self) { return (ULONG)InterlockedIncrement(&((edge *)self)->refs); }

static ULONG STDMETHODCALLTYPE edge_release(IDWriteInlineObject *self)
{
    LONG refs = InterlockedDecrement(&((edge *)self)->refs);
    if (refs == 0)
        free(self);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE edge_draw(IDWriteInlineObject *self, void *context, IDWriteTextRenderer *renderer,
                                           FLOAT x, FLOAT y, BOOL sideways, BOOL rtl, IUnknown *effect)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE edge_metrics(IDWriteInlineObject *self, DWRITE_INLINE_OBJECT_METRICS *metrics)
{
    *metrics = ((edge *)self)->metrics;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE edge_overhang(IDWriteInlineObject *self, DWRITE_OVERHANG_METRICS *overhangs)
{
    memset(overhangs, 0, sizeof *overhangs);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE edge_breaks(IDWriteInlineObject *self, DWRITE_BREAK_CONDITION *before,
                                             DWRITE_BREAK_CONDITION *after)
{
    bool opens = ((edge *)self)->opens;
    if (before)
        *before = opens ? DWRITE_BREAK_CONDITION_NEUTRAL : DWRITE_BREAK_CONDITION_MAY_NOT_BREAK;
    if (after)
        *after = opens ? DWRITE_BREAK_CONDITION_MAY_NOT_BREAK : DWRITE_BREAK_CONDITION_NEUTRAL;
    return S_OK;
}

static const IDWriteInlineObjectVtbl EDGE_VTABLE = {edge_query, edge_add_ref, edge_release, edge_draw,
                                                     edge_metrics, edge_overhang, edge_breaks};

static DWRITE_INLINE_OBJECT_METRICS edge_metrics_for(float width, const pam_desktop_inline_box *inline_box,
                                                     float ascent, float descent)
{
    float height = 0.0f, baseline = 0.0f;
    if (inline_box->line_height > 0.0f) {
        float leading = (inline_box->line_height - ascent - descent) / 2.0f;
        height = pam_desktop_inline_box_line_box_height(inline_box);
        baseline = pam_desktop_inline_box_edge_above(inline_box) + ascent + leading;
    }
    DWRITE_INLINE_OBJECT_METRICS metrics = {maxf(width, 0.0f), height, baseline, FALSE};
    return metrics;
}

static void run_extents(w32_text_engine *engine, const pam_desktop_text_block *block, size_t run, float *ascent,
                        float *descent)
{
    if (run < block->run_count) {
        text_engine_extents(engine, &block->runs[run].font, ascent, descent);
    } else {
        *ascent = 0.0f;
        *descent = 0.0f;
    }
}

void inline_attach(IDWriteTextLayout *layout, const pam_desktop_text_block *block, const w32_placed *placed,
                   size_t count, w32_text_engine *engine)
{
    for (size_t i = 0; i < count; i++) {
        if (placed[i].spacer.box_index >= block->box_count)
            continue;
        const pam_desktop_inline_box *inline_box = &block->boxes[placed[i].spacer.box_index];
        float ascent, descent;
        run_extents(engine, block, inline_box->run_start, &ascent, &descent);
        edge *object = calloc(1, sizeof *object);
        object->iface.lpVtbl = (IDWriteInlineObjectVtbl *)&EDGE_VTABLE;
        object->refs = 1;
        object->metrics = edge_metrics_for(placed[i].spacer.width, inline_box, ascent, descent);
        object->opens = placed[i].spacer.character == PAM_DESKTOP_SPACER_OPEN;
        DWRITE_TEXT_RANGE range = {placed[i].position, 1};
        IDWriteTextLayout_SetInlineObject(layout, &object->iface, range);
        IDWriteInlineObject_Release(&object->iface);
    }
}

typedef struct edges {
    float left, right;
} edges;

/* `cluster_edges`: x of each UTF-16 unit's cluster, from the cluster
 * metrics; stands in for HitTestTextPosition where it fails (Wine). */
static edges *cluster_edges(IDWriteTextLayout *layout, const pam_desktop_text_block *block,
                            const DWRITE_LINE_METRICS *lines, size_t line_count, size_t *edge_count)
{
    uint32_t total = 0;
    for (size_t i = 0; i < line_count; i++)
        total += lines[i].length;
    DWRITE_CLUSTER_METRICS *clusters = calloc(total ? total : 1, sizeof *clusters);
    UINT32 count = 0;
    HRESULT reported = IDWriteTextLayout_GetClusterMetrics(layout, clusters, total, &count);
    float max_width = IDWriteTextLayout_GetMaxWidth(layout);
    *edge_count = 0;
    if (FAILED(reported)) {
        free(clusters);
        return NULL;
    }
    if (count > total)
        count = total;
    edges *out = calloc(total ? total : 1, sizeof *out);
    size_t n = 0, next = 0;
    DWRITE_CLUSTER_METRICS *members = calloc(total ? total : 1, sizeof *members);
    for (size_t l = 0; l < line_count; l++) {
        size_t start = n;
        size_t member_count = 0;
        uint32_t covered = 0;
        while (covered < lines[l].length && next < count) {
            covered += clusters[next].length;
            members[member_count++] = clusters[next++];
        }
        float width = 0.0f;
        for (size_t m = 0; m < member_count; m++)
            width += members[m].width;
        for (size_t m = member_count; m-- > 0;) {
            /* isWhitespace is bit 1 of the bit field. */
            if (!members[m].isWhitespace)
                break;
            width -= members[m].width;
        }
        float free_space = max_width < 1.0e5f ? maxf(max_width - width, 0.0f) : 0.0f;
        float x = block->align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? free_space / 2.0f
                  : block->align == PAM_DESKTOP_TEXT_ALIGN_END  ? free_space
                                                                : 0.0f;
        for (size_t m = 0; m < member_count; m++) {
            for (uint32_t k = 0; k < members[m].length && n < total; k++)
                out[n++] = (edges){x, x + members[m].width};
            x += members[m].width;
        }
        if (n > start + lines[l].length)
            n = start + lines[l].length;
    }
    free(members);
    free(clusters);
    *edge_count = n;
    return out;
}

void inline_fragments(IDWriteTextLayout *layout, const pam_desktop_text_block *block, const w32_placed *placed,
                      size_t count, w32_text_engine *engine, w32_fragment **out, size_t *out_count)
{
    *out = NULL;
    *out_count = 0;
    UINT32 line_count = 0;
    DWRITE_LINE_METRICS *lines = calloc(8, sizeof *lines);
    if (FAILED(IDWriteTextLayout_GetLineMetrics(layout, lines, 8, &line_count))) {
        free(lines);
        lines = calloc(line_count ? line_count : 1, sizeof *lines);
        if (FAILED(IDWriteTextLayout_GetLineMetrics(layout, lines, line_count, &line_count))) {
            free(lines);
            return;
        }
    }
    float *tops = calloc(line_count ? line_count : 1, sizeof *tops);
    float top = 0.0f;
    for (UINT32 i = 0; i < line_count; i++) {
        tops[i] = top;
        top += lines[i].height;
    }
    size_t edge_count;
    edges *clusters = cluster_edges(layout, block, lines, line_count, &edge_count);
    VEC(w32_fragment) fragments = {0};
    for (size_t box_index = 0; box_index < block->box_count; box_index++) {
        const pam_desktop_inline_box *inline_box = &block->boxes[box_index];
        const w32_placed *start = NULL, *end = NULL;
        for (size_t i = 0; i < count; i++) {
            if (placed[i].spacer.box_index != box_index)
                continue;
            if (placed[i].spacer.character == PAM_DESKTOP_SPACER_OPEN) {
                if (!start)
                    start = &placed[i];
            } else if (!end) {
                end = &placed[i];
            }
        }
        if (!start || !end)
            continue;
        float ascent, descent;
        run_extents(engine, block, inline_box->run_start, &ascent, &descent);
        float above = ascent, below = descent;
        if (inline_box->line_height > 0.0f) {
            float leading = (inline_box->line_height - ascent - descent) / 2.0f;
            above = ascent + leading;
            below = descent + leading;
        }
        color border_color = inline_box->has_border_color ? inline_box->border_color : COLOR_TRANSPARENT;
        pam_desktop_decoration decoration;
        decoration_init(&decoration);
        decoration.background = inline_box->has_background ? inline_box->background : COLOR_TRANSPARENT;
        decoration.radii = radii_all(inline_box->radius);
        /* InlineBox.border is [top, right, bottom, left]; Border.widths [left, top, right, bottom]. */
        decoration.border.widths[0] = inline_box->border[3];
        decoration.border.widths[1] = inline_box->border[0];
        decoration.border.widths[2] = inline_box->border[1];
        decoration.border.widths[3] = inline_box->border[2];
        for (int i = 0; i < 4; i++)
            decoration.border.colors[i] = border_color;
        uint32_t from = start->position, to = end->position + 1;
        uint32_t line_start = 0;
        for (UINT32 line = 0; line < line_count; line++) {
            uint32_t line_end = line_start + lines[line].length;
            uint32_t first = from > line_start ? from : line_start;
            uint32_t last = to < line_end ? to : line_end;
            line_start = line_end;
            if (first >= last)
                continue;
            float position_x[2];
            bool ok = true;
            for (int side = 0; side < 2; side++) {
                uint32_t position = side == 0 ? first : last - 1;
                BOOL trailing = side == 1;
                FLOAT x = 0.0f, y = 0.0f;
                DWRITE_HIT_TEST_METRICS hit;
                if (SUCCEEDED(IDWriteTextLayout_HitTestTextPosition(layout, position, trailing, &x, &y, &hit))) {
                    position_x[side] = x;
                } else if (position < edge_count) {
                    position_x[side] = trailing ? clusters[position].right : clusters[position].left;
                } else {
                    ok = false;
                }
            }
            if (!ok)
                continue;
            float left = minf(position_x[0], position_x[1]), right = maxf(position_x[0], position_x[1]);
            if (right <= left)
                continue;
            float baseline = tops[line] + lines[line].baseline;
            float box_top = baseline - above - inline_box->padding[0] - inline_box->border[0];
            float box_bottom = baseline + below + inline_box->padding[2] + inline_box->border[2];
            w32_fragment fragment = {rc(left, box_top, right - left, box_bottom - box_top), decoration};
            VEC_PUSH(fragments, fragment);
        }
    }
    free(clusters);
    free(tops);
    free(lines);
    *out = fragments.data;
    *out_count = fragments.len;
}

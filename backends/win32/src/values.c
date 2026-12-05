/* Owned deep copies of the ABI values the backend keeps (Rust clones them),
 * plus the helpers of pam-desktop-ui's style.rs and text.rs it uses. */
#include "w32.h"

/* ---- strings --------------------------------------------------------------- */

pam_desktop_str str_dup(pam_desktop_str text)
{
    char *copy = malloc(text.len + 1);
    if (text.len)
        memcpy(copy, text.ptr, text.len);
    copy[text.len] = 0;
    return (pam_desktop_str){copy, text.len};
}

pam_desktop_str str_from(const char *text)
{
    if (!text)
        return (pam_desktop_str){"", 0};
    return (pam_desktop_str){text, strlen(text)};
}

void str_clear(pam_desktop_str *text)
{
    free((char *)text->ptr);
    text->ptr = NULL;
    text->len = 0;
}

bool pstr_eq(pam_desktop_str a, const char *b) { return strlen(b) == a.len && memcmp(a.ptr, b, a.len) == 0; }

static bool str_eq(pam_desktop_str a, pam_desktop_str b) { return a.len == b.len && !memcmp(a.ptr, b.ptr, a.len); }

static void *dup_array(const void *data, size_t count, size_t size)
{
    if (!count)
        return NULL;
    void *copy = malloc(count * size);
    memcpy(copy, data, count * size);
    return copy;
}

/* ---- Decoration --------------------------------------------------------------- */

void decoration_init(pam_desktop_decoration *d)
{
    memset(d, 0, sizeof *d);
    d->border.style = PAM_DESKTOP_BORDER_SOLID;
}

static void gradient_copy(pam_desktop_gradient *dst, const pam_desktop_gradient *src)
{
    *dst = *src;
    dst->stops = dup_array(src->stops, src->stop_count, sizeof *src->stops);
}

void decoration_copy(pam_desktop_decoration *dst, const pam_desktop_decoration *src)
{
    *dst = *src;
    if (src->gradient_count) {
        pam_desktop_gradient *gradients = calloc(src->gradient_count, sizeof *gradients);
        for (size_t i = 0; i < src->gradient_count; i++)
            gradient_copy(&gradients[i], &src->gradients[i]);
        dst->gradients = gradients;
    } else {
        dst->gradients = NULL;
    }
    if (src->border_gradient) {
        pam_desktop_gradient *g = malloc(sizeof *g);
        gradient_copy(g, src->border_gradient);
        dst->border_gradient = g;
    }
    dst->shadows = dup_array(src->shadows, src->shadow_count, sizeof *src->shadows);
    dst->backdrop_boxes = dup_array(src->backdrop_boxes, src->backdrop_box_count, sizeof *src->backdrop_boxes);
}

void decoration_clear(pam_desktop_decoration *d)
{
    for (size_t i = 0; i < d->gradient_count; i++)
        free((void *)d->gradients[i].stops);
    free((void *)d->gradients);
    if (d->border_gradient)
        free((void *)d->border_gradient->stops);
    free((void *)d->border_gradient);
    free((void *)d->shadows);
    free((void *)d->backdrop_boxes);
    decoration_init(d);
}

bool color_matrix_eq(const pam_desktop_decoration *a, const pam_desktop_decoration *b)
{
    if (a->has_color_matrix != b->has_color_matrix)
        return false;
    if (!a->has_color_matrix)
        return true;
    for (int i = 0; i < 20; i++)
        if (a->color_matrix[i] != b->color_matrix[i])
            return false;
    return true;
}

/* ---- style.rs ----------------------------------------------------------------- */

bool border_is_visible(const pam_desktop_border *b)
{
    for (int i = 0; i < 4; i++)
        if (b->widths[i] > 0.0f && !color_is_transparent(b->colors[i]))
            return true;
    return false;
}

bool border_has_width(const pam_desktop_border *b)
{
    for (int i = 0; i < 4; i++)
        if (b->widths[i] > 0.0f)
            return true;
    return false;
}

bool decoration_is_plain(const pam_desktop_decoration *d)
{
    return color_is_transparent(d->background) && d->gradient_count == 0 && !border_is_visible(&d->border) &&
           d->shadow_count == 0 && !d->clip && d->blur <= 0.0f && !d->has_color_matrix && d->backdrop_blur <= 0.0f;
}

bool decoration_has_outer_shadow(const pam_desktop_decoration *d)
{
    for (size_t i = 0; i < d->shadow_count; i++)
        if (!d->shadows[i].inset && !color_is_transparent(d->shadows[i].color))
            return true;
    return false;
}

rect decoration_overflow_bounds(const pam_desktop_decoration *d, rect r)
{
    rect bounds = r;
    for (size_t i = 0; i < d->shadow_count; i++) {
        if (d->shadows[i].inset)
            continue;
        bounds = rect_union(bounds, pam_desktop_shadow_bounds(&d->shadows[i], r));
    }
    return bounds;
}

pam_desktop_radii radii_all(float v) { return (pam_desktop_radii){v, v, v, v}; }

bool layer_eq(const pam_desktop_layer_state *a, const pam_desktop_layer_state *b)
{
    return a->opacity == b->opacity && a->visible == b->visible && a->transform.a == b->transform.a &&
           a->transform.b == b->transform.b && a->transform.c == b->transform.c && a->transform.d == b->transform.d &&
           a->transform.tx == b->transform.tx && a->transform.ty == b->transform.ty;
}

bool scroll_config_eq(const pam_desktop_scroll_config *a, const pam_desktop_scroll_config *b)
{
    return a->horizontal == b->horizontal && a->both == b->both && a->enabled == b->enabled &&
           a->shows_indicators == b->shows_indicators && a->has_scrollbar_thickness == b->has_scrollbar_thickness &&
           (!a->has_scrollbar_thickness || a->scrollbar_thickness == b->scrollbar_thickness) &&
           a->has_scrollbar_color == b->has_scrollbar_color &&
           (!a->has_scrollbar_color || color_eq(a->scrollbar_color, b->scrollbar_color)) &&
           a->has_scrollbar_track == b->has_scrollbar_track &&
           (!a->has_scrollbar_track || color_eq(a->scrollbar_track, b->scrollbar_track)) &&
           a->reserved_gutter == b->reserved_gutter && a->thumb_inset == b->thumb_inset;
}

bool image_content_eq(const pam_desktop_image_content *a, const pam_desktop_image_content *b)
{
    return a->key == b->key && a->fit == b->fit && a->has_tint == b->has_tint &&
           (!a->has_tint || color_eq(a->tint, b->tint)) && a->has_overlay == b->has_overlay &&
           (!a->has_overlay || color_eq(a->overlay, b->overlay)) && a->insets.left == b->insets.left &&
           a->insets.top == b->insets.top && a->insets.right == b->insets.right &&
           a->insets.bottom == b->insets.bottom && a->opacity == b->opacity;
}

/* ---- text ------------------------------------------------------------------------ */

static void font_copy(pam_desktop_font_spec *dst, const pam_desktop_font_spec *src)
{
    *dst = *src;
    dst->family = str_dup(src->family);
    dst->features = str_dup(src->features);
}

static void font_clear(pam_desktop_font_spec *font)
{
    str_clear(&font->family);
    str_clear(&font->features);
}

bool font_spec_eq(const pam_desktop_font_spec *a, const pam_desktop_font_spec *b)
{
    return str_eq(a->family, b->family) && a->size == b->size && a->weight == b->weight && a->italic == b->italic &&
           str_eq(a->features, b->features);
}

void text_block_copy(pam_desktop_text_block *dst, const pam_desktop_text_block *src)
{
    *dst = *src;
    if (src->run_count) {
        pam_desktop_text_run *runs = calloc(src->run_count, sizeof *runs);
        for (size_t i = 0; i < src->run_count; i++) {
            runs[i] = src->runs[i];
            runs[i].text = str_dup(src->runs[i].text);
            font_copy(&runs[i].font, &src->runs[i].font);
        }
        dst->runs = runs;
    } else {
        dst->runs = NULL;
    }
    dst->boxes = dup_array(src->boxes, src->box_count, sizeof *src->boxes);
}

void text_block_clear(pam_desktop_text_block *block)
{
    for (size_t i = 0; i < block->run_count; i++) {
        pam_desktop_text_run *run = (pam_desktop_text_run *)&block->runs[i];
        str_clear(&run->text);
        font_clear(&run->font);
    }
    free((void *)block->runs);
    free((void *)block->boxes);
    memset(block, 0, sizeof *block);
}

void text_content_copy(pam_desktop_text_content *dst, const pam_desktop_text_content *src)
{
    *dst = *src;
    text_block_copy(&dst->block, &src->block);
}

void text_content_clear(pam_desktop_text_content *content) { text_block_clear(&content->block); }

char *text_block_plain(const pam_desktop_text_block *block)
{
    w32_str out = {0};
    str_push(&out, "", 0);
    for (size_t i = 0; i < block->run_count; i++)
        str_push(&out, block->runs[i].text.ptr, block->runs[i].text.len);
    return out.data;
}

/* FNV-1a over the fields `TextBlock::layout_key` hashes (a cache key only:
   Rust's DefaultHasher values are never compared with these). */
typedef struct hasher {
    uint64_t h;
} hasher;
static void h_bytes(hasher *h, const void *data, size_t len)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < len; i++) {
        h->h ^= p[i];
        h->h *= 0x100000001b3ULL;
    }
}
static void h_u64(hasher *h, uint64_t v) { h_bytes(h, &v, sizeof v); }
static void h_f32(hasher *h, float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    h_u64(h, bits);
}
static void h_str(hasher *h, pam_desktop_str s)
{
    h_u64(h, s.len);
    h_bytes(h, s.ptr, s.len);
}

uint64_t text_block_layout_key(const pam_desktop_text_block *block, float max_width)
{
    hasher h = {0xcbf29ce484222325ULL};
    h_u64(&h, block->run_count);
    for (size_t i = 0; i < block->run_count; i++) {
        const pam_desktop_text_run *run = &block->runs[i];
        h_str(&h, run->text);
        h_str(&h, run->font.family);
        h_f32(&h, run->font.size);
        h_u64(&h, run->font.weight);
        h_u64(&h, run->font.italic);
        h_str(&h, run->font.features);
        h_f32(&h, run->letter_spacing);
    }
    h_u64(&h, block->box_count);
    for (size_t i = 0; i < block->box_count; i++) {
        const pam_desktop_inline_box *b = &block->boxes[i];
        h_u64(&h, b->run_start);
        h_u64(&h, b->run_end);
        h_f32(&h, b->padding[0] + b->border[0]);
        h_f32(&h, b->padding[2] + b->border[2]);
    }
    h_u64(&h, block->max_lines);
    h_u64(&h, block->wrap);
    h_u64(&h, block->hyphens);
    h_u64(&h, block->ellipsize == PAM_DESKTOP_ELLIPSIZE_CLIP);
    h_f32(&h, block->line_height);
    h_f32(&h, max_width);
    return h.h;
}

/* ---- drawings ------------------------------------------------------------------- */

pam_desktop_draw_command *draw_commands_copy(const pam_desktop_draw_command *commands, size_t count)
{
    if (!count)
        return NULL;
    pam_desktop_draw_command *copy = calloc(count, sizeof *copy);
    for (size_t i = 0; i < count; i++) {
        copy[i] = commands[i];
        switch (commands[i].kind) {
        case PAM_DESKTOP_DRAW_PATH:
            copy[i].u.path.segments = dup_array(commands[i].u.path.segments, commands[i].u.path.segment_count,
                                                sizeof *commands[i].u.path.segments);
            break;
        case PAM_DESKTOP_DRAW_TEXT:
            copy[i].u.text.text = str_dup(commands[i].u.text.text);
            font_copy(&copy[i].u.text.font, &commands[i].u.text.font);
            break;
        case PAM_DESKTOP_DRAW_STROKE:
            copy[i].u.stroke.points = dup_array(commands[i].u.stroke.points, commands[i].u.stroke.point_count,
                                                sizeof *commands[i].u.stroke.points);
            break;
        default:
            break;
        }
    }
    return copy;
}

void draw_commands_free(pam_desktop_draw_command *commands, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        switch (commands[i].kind) {
        case PAM_DESKTOP_DRAW_PATH:
            free((void *)commands[i].u.path.segments);
            break;
        case PAM_DESKTOP_DRAW_TEXT:
            str_clear(&commands[i].u.text.text);
            font_clear(&commands[i].u.text.font);
            break;
        case PAM_DESKTOP_DRAW_STROKE:
            free((void *)commands[i].u.stroke.points);
            break;
        default:
            break;
        }
    }
    free(commands);
}

/* ---- accessibility -------------------------------------------------------------- */

pam_desktop_accessibility *accessibility_dup(const pam_desktop_accessibility *a)
{
    if (!a)
        return NULL;
    pam_desktop_accessibility *copy = malloc(sizeof *copy);
    *copy = *a;
    copy->label = str_dup(a->label);
    copy->hint = str_dup(a->hint);
    copy->identifier = str_dup(a->identifier);
    copy->value_text = str_dup(a->value_text);
    if (a->action_count) {
        pam_desktop_accessibility_action *actions = calloc(a->action_count, sizeof *actions);
        for (size_t i = 0; i < a->action_count; i++) {
            actions[i].name = str_dup(a->actions[i].name);
            actions[i].label = str_dup(a->actions[i].label);
        }
        copy->actions = actions;
    } else {
        copy->actions = NULL;
    }
    return copy;
}

void accessibility_free(pam_desktop_accessibility *a)
{
    if (!a)
        return;
    str_clear(&a->label);
    str_clear(&a->hint);
    str_clear(&a->identifier);
    str_clear(&a->value_text);
    for (size_t i = 0; i < a->action_count; i++) {
        pam_desktop_accessibility_action *action = (pam_desktop_accessibility_action *)&a->actions[i];
        str_clear(&action->name);
        str_clear(&action->label);
    }
    free((void *)a->actions);
    free(a);
}

bool accessibility_eq(const pam_desktop_accessibility *a, const pam_desktop_accessibility *b)
{
    if (!a || !b)
        return a == b;
    if (a->role != b->role || a->hidden != b->hidden || a->hide_descendants != b->hide_descendants ||
        !str_eq(a->label, b->label) || !str_eq(a->hint, b->hint) || !str_eq(a->identifier, b->identifier) ||
        !str_eq(a->value_text, b->value_text) || a->has_range != b->has_range || a->checked != b->checked ||
        a->selected != b->selected || a->expanded != b->expanded || a->disabled != b->disabled ||
        a->busy != b->busy || a->live != b->live || a->action_count != b->action_count)
        return false;
    if (a->has_range && memcmp(a->range, b->range, sizeof a->range) != 0)
        return false;
    for (size_t i = 0; i < a->action_count; i++)
        if (!str_eq(a->actions[i].name, b->actions[i].name) || !str_eq(a->actions[i].label, b->actions[i].label))
            return false;
    return true;
}

/* ---- inputs and menus --------------------------------------------------------------- */

void input_config_copy(pam_desktop_input_config *dst, const pam_desktop_input_config *src)
{
    *dst = *src;
    dst->placeholder = str_dup(src->placeholder);
    font_copy(&dst->font, &src->font);
}

void input_config_clear(pam_desktop_input_config *c)
{
    str_clear(&c->placeholder);
    font_clear(&c->font);
}

pam_desktop_menu_node *menu_copy(const pam_desktop_menu_node *nodes, size_t count)
{
    if (!count)
        return NULL;
    pam_desktop_menu_node *copy = calloc(count, sizeof *copy);
    for (size_t i = 0; i < count; i++) {
        copy[i] = nodes[i];
        copy[i].id = str_dup(nodes[i].id);
        copy[i].label = str_dup(nodes[i].label);
        copy[i].accelerator.key = str_dup(nodes[i].accelerator.key);
        copy[i].children = menu_copy(nodes[i].children, nodes[i].child_count);
    }
    return copy;
}

void menu_free(pam_desktop_menu_node *nodes, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        str_clear(&nodes[i].id);
        str_clear(&nodes[i].label);
        str_clear(&nodes[i].accelerator.key);
        menu_free((pam_desktop_menu_node *)nodes[i].children, nodes[i].child_count);
    }
    free(nodes);
}

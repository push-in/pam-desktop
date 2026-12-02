/* Owned copies of the ABI values the backend keeps past a call (the Rust
   backend clones them), and the equality Rust derives for them. */
#include "gtk_backend.h"

#include <string.h>

pam_desktop_str pgtk_str_dup(pam_desktop_str text)
{
    char *copy = g_malloc(text.len + 1);
    if (text.len)
        memcpy(copy, text.ptr, text.len);
    copy[text.len] = 0;
    return (pam_desktop_str){copy, text.len};
}

void pgtk_str_clear(pam_desktop_str *text)
{
    g_free((char *)text->ptr);
    text->ptr = "";
    text->len = 0;
}

bool pgtk_str_eq(pam_desktop_str a, pam_desktop_str b)
{
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}

pam_desktop_str pgtk_str_from(const char *text)
{
    return (pam_desktop_str){text ? text : "", text ? strlen(text) : 0};
}

static void *memdup_array(const void *data, size_t count, size_t size)
{
    return count ? g_memdup2(data, count * size) : NULL;
}

static void gradient_copy(pam_desktop_gradient *dst, const pam_desktop_gradient *src)
{
    *dst = *src;
    dst->stops = memdup_array(src->stops, src->stop_count, sizeof *src->stops);
}

static void gradient_clear(pam_desktop_gradient *gradient) { g_free((void *)gradient->stops); }

void pgtk_decoration_copy(pam_desktop_decoration *dst, const pam_desktop_decoration *src)
{
    *dst = *src;
    pam_desktop_gradient *gradients = src->gradient_count ? g_new(pam_desktop_gradient, src->gradient_count) : NULL;
    for (size_t i = 0; i < src->gradient_count; i++)
        gradient_copy(&gradients[i], &src->gradients[i]);
    dst->gradients = gradients;
    if (src->border_gradient) {
        pam_desktop_gradient *border = g_new(pam_desktop_gradient, 1);
        gradient_copy(border, src->border_gradient);
        dst->border_gradient = border;
    }
    dst->shadows = memdup_array(src->shadows, src->shadow_count, sizeof *src->shadows);
    dst->backdrop_boxes = memdup_array(src->backdrop_boxes, src->backdrop_box_count, sizeof *src->backdrop_boxes);
}

void pgtk_decoration_clear(pam_desktop_decoration *decoration)
{
    for (size_t i = 0; i < decoration->gradient_count; i++)
        gradient_clear((pam_desktop_gradient *)&decoration->gradients[i]);
    g_free((void *)decoration->gradients);
    if (decoration->border_gradient) {
        gradient_clear((pam_desktop_gradient *)decoration->border_gradient);
        g_free((void *)decoration->border_gradient);
    }
    g_free((void *)decoration->shadows);
    g_free((void *)decoration->backdrop_boxes);
    memset(decoration, 0, sizeof *decoration);
}

static void font_copy(pam_desktop_font_spec *dst, const pam_desktop_font_spec *src)
{
    *dst = *src;
    dst->family = pgtk_str_dup(src->family);
    dst->features = pgtk_str_dup(src->features);
}

static void font_clear(pam_desktop_font_spec *font)
{
    pgtk_str_clear(&font->family);
    pgtk_str_clear(&font->features);
}

void pgtk_text_block_copy(pam_desktop_text_block *dst, const pam_desktop_text_block *src)
{
    *dst = *src;
    pam_desktop_text_run *runs = src->run_count ? g_new(pam_desktop_text_run, src->run_count) : NULL;
    for (size_t i = 0; i < src->run_count; i++) {
        runs[i] = src->runs[i];
        runs[i].text = pgtk_str_dup(src->runs[i].text);
        font_copy(&runs[i].font, &src->runs[i].font);
    }
    dst->runs = runs;
    dst->boxes = memdup_array(src->boxes, src->box_count, sizeof *src->boxes);
}

void pgtk_text_block_clear(pam_desktop_text_block *block)
{
    for (size_t i = 0; i < block->run_count; i++) {
        pam_desktop_text_run *run = (pam_desktop_text_run *)&block->runs[i];
        pgtk_str_clear(&run->text);
        font_clear(&run->font);
    }
    g_free((void *)block->runs);
    g_free((void *)block->boxes);
    memset(block, 0, sizeof *block);
}

pam_desktop_draw_command *pgtk_draw_commands_copy(const pam_desktop_draw_command *commands, size_t count)
{
    pam_desktop_draw_command *out = count ? g_new(pam_desktop_draw_command, count) : NULL;
    for (size_t i = 0; i < count; i++) {
        out[i] = commands[i];
        switch (commands[i].kind) {
        case PAM_DESKTOP_DRAW_PATH:
            out[i].u.path.segments = memdup_array(commands[i].u.path.segments, commands[i].u.path.segment_count,
                                                  sizeof(pam_desktop_path_segment));
            break;
        case PAM_DESKTOP_DRAW_TEXT:
            out[i].u.text.text = pgtk_str_dup(commands[i].u.text.text);
            font_copy(&out[i].u.text.font, &commands[i].u.text.font);
            break;
        case PAM_DESKTOP_DRAW_STROKE:
            out[i].u.stroke.points = memdup_array(commands[i].u.stroke.points, commands[i].u.stroke.point_count,
                                                  sizeof(pam_desktop_point));
            break;
        default:
            break;
        }
    }
    return out;
}

void pgtk_draw_commands_free(pam_desktop_draw_command *commands, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        switch (commands[i].kind) {
        case PAM_DESKTOP_DRAW_PATH: g_free((void *)commands[i].u.path.segments); break;
        case PAM_DESKTOP_DRAW_TEXT:
            pgtk_str_clear(&commands[i].u.text.text);
            font_clear(&commands[i].u.text.font);
            break;
        case PAM_DESKTOP_DRAW_STROKE: g_free((void *)commands[i].u.stroke.points); break;
        default: break;
        }
    }
    g_free(commands);
}

static bool color_eq(pam_desktop_color a, pam_desktop_color b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static bool rect_eq(pam_desktop_rect a, pam_desktop_rect b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

static bool shadow_eq(const pam_desktop_shadow *a, const pam_desktop_shadow *b)
{
    return a->offset.x == b->offset.x && a->offset.y == b->offset.y && a->blur == b->blur &&
           a->spread == b->spread && color_eq(a->color, b->color) && a->inset == b->inset;
}

bool pgtk_backdrop_box_eq(const pam_desktop_backdrop_box *a, const pam_desktop_backdrop_box *b)
{
    return rect_eq(a->rect, b->rect) && a->radii.top_left == b->radii.top_left &&
           a->radii.top_right == b->radii.top_right && a->radii.bottom_right == b->radii.bottom_right &&
           a->radii.bottom_left == b->radii.bottom_left && a->has_shadow == b->has_shadow &&
           (!a->has_shadow || shadow_eq(&a->shadow, &b->shadow)) && a->has_fill == b->has_fill &&
           (!a->has_fill || color_eq(a->fill, b->fill)) && a->has_clip == b->has_clip &&
           (!a->has_clip || rect_eq(a->clip, b->clip));
}

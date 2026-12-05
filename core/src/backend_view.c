/* Borrowed backend ABI views of core values. */
#include "pd_backend_view.h"

#include <stdlib.h>

void *pd_view_arena_alloc(pd_view_arena *arena, size_t size) {
    void *block = pd_xmalloc(size ? size : 1);
    PD_VEC_PUSH(arena->blocks, arena->len, arena->cap, block);
    return block;
}

void pd_view_arena_free(pd_view_arena *arena) {
    for (size_t i = 0; i < arena->len; i++) {
        free(arena->blocks[i]);
    }
    free(arena->blocks);
    arena->blocks = NULL;
    arena->len = arena->cap = 0;
}

pam_desktop_str pd_view_str(pd_view_arena *arena, pd_str text) {
    char *copy = pd_view_arena_alloc(arena, text.len + 1);
    if (text.len) {
        memcpy(copy, text.ptr, text.len);
    }
    copy[text.len] = '\0';
    pam_desktop_str out = {copy, text.len};
    return out;
}

static pam_desktop_radii view_radii(pd_radii r) {
    pam_desktop_radii out = {r.top_left, r.top_right, r.bottom_right, r.bottom_left};
    return out;
}

static pam_desktop_shadow view_shadow(const pd_shadow *s) {
    pam_desktop_shadow out;
    out.offset = pd_view_point(s->offset);
    out.blur = s->blur;
    out.spread = s->spread;
    out.color = pd_view_color(s->color);
    out.inset = s->inset;
    return out;
}

static void view_gradient(pd_view_arena *arena, const pd_gradient *g, pam_desktop_gradient *out) {
    memset(out, 0, sizeof *out);
    out->shape = (pam_desktop_gradient_shape)g->shape.kind;
    out->angle = g->shape.angle;
    out->start = pd_view_point(g->shape.start);
    out->end = pd_view_point(g->shape.end);
    out->center = pd_view_point(g->shape.center);
    out->circle = g->shape.circle;
    out->extent = (pam_desktop_radial_extent)g->shape.extent.kind;
    out->explicit_horizontal = g->shape.extent.horizontal;
    out->explicit_horizontal_fraction = g->shape.extent.horizontal_fraction;
    out->explicit_vertical = g->shape.extent.vertical;
    out->explicit_vertical_fraction = g->shape.extent.vertical_fraction;
    pam_desktop_gradient_stop *stops = pd_view_arena_alloc(arena, sizeof *stops * g->stop_count);
    for (size_t i = 0; i < g->stop_count; i++) {
        stops[i].color = pd_view_color(g->stops[i].color);
        stops[i].offset = g->stops[i].offset;
    }
    out->stops = stops;
    out->stop_count = g->stop_count;
    out->repeating = g->repeating;
}

void pd_view_decoration(pd_view_arena *arena, const pd_decoration *d, pam_desktop_decoration *out) {
    memset(out, 0, sizeof *out);
    out->background = pd_view_color(d->background);
    pam_desktop_gradient *gradients = pd_view_arena_alloc(arena, sizeof *gradients * d->gradient_count);
    for (size_t i = 0; i < d->gradient_count; i++) {
        view_gradient(arena, &d->gradients[i], &gradients[i]);
    }
    out->gradients = gradients;
    out->gradient_count = d->gradient_count;
    out->radii = view_radii(d->radii);
    for (int i = 0; i < 4; i++) {
        out->border.widths[i] = d->border.widths[i];
        out->border.colors[i] = pd_view_color(d->border.colors[i]);
    }
    out->border.style = (pam_desktop_border_style)d->border.style;
    if (d->has_border_gradient) {
        pam_desktop_gradient *border = pd_view_arena_alloc(arena, sizeof *border);
        view_gradient(arena, &d->border_gradient, border);
        out->border_gradient = border;
    }
    pam_desktop_shadow *shadows = pd_view_arena_alloc(arena, sizeof *shadows * d->shadow_count);
    for (size_t i = 0; i < d->shadow_count; i++) {
        shadows[i] = view_shadow(&d->shadows[i]);
    }
    out->shadows = shadows;
    out->shadow_count = d->shadow_count;
    out->clip = d->clip;
    out->blur = d->blur;
    out->has_color_matrix = d->has_color_matrix;
    memcpy(out->color_matrix, d->color_matrix, sizeof out->color_matrix);
    out->backdrop_blur = d->backdrop_blur;
    pam_desktop_backdrop_box *boxes = pd_view_arena_alloc(arena, sizeof *boxes * d->backdrop_box_count);
    for (size_t i = 0; i < d->backdrop_box_count; i++) {
        const pd_backdrop_box *b = &d->backdrop_boxes[i];
        memset(&boxes[i], 0, sizeof boxes[i]);
        boxes[i].rect = pd_view_rect(b->rect);
        boxes[i].radii = view_radii(b->radii);
        boxes[i].has_shadow = b->has_shadow;
        if (b->has_shadow) {
            boxes[i].shadow = view_shadow(&b->shadow);
        }
        boxes[i].has_fill = b->fill.some;
        if (b->fill.some) {
            boxes[i].fill = pd_view_color(b->fill.value);
        }
        boxes[i].has_clip = b->has_clip;
        if (b->has_clip) {
            boxes[i].clip = pd_view_rect(b->clip);
        }
    }
    out->backdrop_boxes = boxes;
    out->backdrop_box_count = d->backdrop_box_count;
    out->fill_composited = d->fill_composited;
}

void pd_view_text_block(pd_view_arena *arena, const pd_text_block *block, pam_desktop_text_block *out) {
    memset(out, 0, sizeof *out);
    pam_desktop_text_run *runs = pd_view_arena_alloc(arena, sizeof *runs * block->run_count);
    for (size_t i = 0; i < block->run_count; i++) {
        const pd_text_run *run = &block->runs[i];
        pam_desktop_text_run *v = &runs[i];
        memset(v, 0, sizeof *v);
        v->text = pd_view_str(arena, pd_string_view(&run->text));
        v->font.family = pd_view_str(arena, pd_string_view(&run->font.family));
        v->font.size = run->font.size;
        v->font.weight = run->font.weight;
        v->font.italic = run->font.italic;
        v->font.features = pd_view_str(arena, pd_string_view(&run->font.features));
        v->has_color = run->color.some;
        if (run->color.some) {
            v->color = pd_view_color(run->color.value);
        }
        v->has_background = run->background.some;
        if (run->background.some) {
            v->background = pd_view_color(run->background.value);
        }
        v->underline = run->underline;
        v->strikethrough = run->strikethrough;
        v->letter_spacing = run->letter_spacing;
        v->has_press = run->has_press;
        v->press = run->has_press ? run->press : 0;
    }
    pam_desktop_inline_box *boxes = pd_view_arena_alloc(arena, sizeof *boxes * block->box_count);
    for (size_t i = 0; i < block->box_count; i++) {
        const pd_inline_box *b = &block->boxes[i];
        pam_desktop_inline_box *v = &boxes[i];
        memset(v, 0, sizeof *v);
        v->run_start = b->run_start;
        v->run_end = b->run_end;
        memcpy(v->padding, b->padding, sizeof v->padding);
        memcpy(v->border, b->border, sizeof v->border);
        v->has_border_color = b->border_color.some;
        if (b->border_color.some) {
            v->border_color = pd_view_color(b->border_color.value);
        }
        v->radius = b->radius;
        v->has_background = b->background.some;
        if (b->background.some) {
            v->background = pd_view_color(b->background.value);
        }
        v->line_height = b->line_height;
        v->inline_block = b->inline_block;
    }
    out->runs = runs;
    out->run_count = block->run_count;
    out->boxes = boxes;
    out->box_count = block->box_count;
    out->wrap = (pam_desktop_text_wrap)block->wrap;
    out->hyphens = block->hyphens;
    out->align = (pam_desktop_text_align)block->align;
    out->max_lines = block->max_lines;
    out->ellipsize = (pam_desktop_ellipsize)block->ellipsize;
    out->line_height = block->line_height;
    out->has_shadow = block->has_shadow;
    if (block->has_shadow) {
        out->shadow.offset = pd_view_point(block->shadow.offset);
        out->shadow.radius = block->shadow.radius;
        out->shadow.color = pd_view_color(block->shadow.color);
    }
    out->selectable = block->selectable;
    out->antialiased = block->antialiased;
}

void pd_view_text_content(pd_view_arena *arena, const pd_text_content *content, pam_desktop_text_content *out) {
    memset(out, 0, sizeof *out);
    pd_view_text_block(arena, &content->block, &out->block);
    out->insets = pd_view_insets(content->insets);
    out->vertical = content->vertical;
    out->is_inline = content->is_inline;
}

void pd_view_accessibility(pd_view_arena *arena, const pd_accessibility *a, pam_desktop_accessibility *out) {
    memset(out, 0, sizeof *out);
    out->role = (pam_desktop_role)a->role;
    out->hidden = a->hidden;
    out->hide_descendants = a->hide_descendants;
    out->label = pd_view_str(arena, pd_string_view(&a->label));
    out->hint = pd_view_str(arena, pd_string_view(&a->hint));
    out->identifier = pd_view_str(arena, pd_string_view(&a->identifier));
    out->value_text = pd_view_str(arena, pd_string_view(&a->value_text));
    out->has_range = a->has_range;
    if (a->has_range) {
        memcpy(out->range, a->range, sizeof out->range);
    }
    out->checked = a->has_checked ? (int8_t)a->checked : PAM_DESKTOP_UNSET;
    out->selected = a->has_selected ? (int8_t)a->selected : PAM_DESKTOP_UNSET;
    out->expanded = a->has_expanded ? (int8_t)a->expanded : PAM_DESKTOP_UNSET;
    out->disabled = a->disabled;
    out->busy = a->busy;
    out->live = (pam_desktop_live_region)a->live;
    pam_desktop_accessibility_action *actions = pd_view_arena_alloc(arena, sizeof *actions * a->action_count);
    for (size_t i = 0; i < a->action_count; i++) {
        actions[i].name = pd_view_str(arena, pd_string_view(&a->actions[i].name));
        actions[i].label = pd_view_str(arena, pd_string_view(&a->actions[i].label));
    }
    out->actions = actions;
    out->action_count = a->action_count;
}

/* `.pdt` forms of every value a backend method or an event carries
 * (trace/types.rs), over the ABI types of pam_desktop_backend.h. Struct
 * fields are written in the Rust declaration order. */
#include <stdio.h>
#include <stdlib.h>

#include "pd_trace_types.h"

/* ---- owned strings ---------------------------------------------------------------- */

pam_desktop_str pd_str_dup(const char *ptr, size_t len) {
    pam_desktop_str s = {pd_xstrndup(ptr ? ptr : "", ptr ? len : 0), ptr ? len : 0};
    return s;
}

void pd_str_release(pam_desktop_str *s) {
    free((char *)s->ptr);
    s->ptr = NULL;
    s->len = 0;
}

/* A named object, not a "" literal: release() compares addresses, and GCC's
 * LTO partitions may each emit their own copy of a literal (the mingw build
 * then freed a "" from .rdata: heap corruption on Windows). */
static const char EMPTY_CHARS[1] = {0};
static const pam_desktop_str EMPTY_STR = {EMPTY_CHARS, 0};

/* ---- enum names --------------------------------------------------------------------- */

#define NAME(table, value) ((size_t)(value) < sizeof(table) / sizeof(table[0]) ? table[(value)] : "?")

static const char *const VIEW_CLASSES[] = {"box", "scroll", "input", "text-area", "surface", "media", "web-view"};
static const char *const VERTICAL[] = {"top", "center", "bottom"};
static const char *const BORDER_STYLES[] = {"solid", "dashed", "dotted"};
static const char *const RADIAL_EXTENTS[] = {"closest-side", "closest-corner", "farthest-side", "farthest-corner"};
static const char *const TEXT_ALIGNS[] = {"start", "center", "end", "justify"};
static const char *const TEXT_WRAPS[] = {"word", "word-char", "char"};
static const char *const ELLIPSIZE[] = {"tail", "head", "middle", "clip"};
static const char *const PURPOSES[] = {"text", "email", "number", "decimal", "phone", "url", "search"};
static const char *const CAPITALIZATION[] = {"none", "sentences", "words", "characters"};
static const char *const ROLES[] = {"generic",      "button",       "text-input", "image",      "switch",
                                    "slider",       "alert",        "checkbox",   "combo-box",  "heading",
                                    "link",         "menu",         "menu-bar",   "menu-item",  "progress-bar",
                                    "radio",        "radio-group",  "scroll-bar", "search",     "spin-button",
                                    "summary",      "tab",          "tab-list",   "text",       "timer",
                                    "toggle-button", "toolbar",     "grid",       "list",       "list-item",
                                    "dialog"};
static const char *const CHECKED[] = {"unchecked", "checked", "mixed"};
static const char *const LIVE[] = {"off", "polite", "assertive"};
static const char *const FITS[] = {"cover", "contain", "fill", "center", "repeat"};
static const char *const BUTTON_STYLES[] = {"default", "cancel", "destructive"};
static const char *const GESTURE_PHASES[] = {"begin", "update", "end", "cancel"};
static const char *const BACKDROP_BOXES[] = {"none", "topmost", "all"};
static const char *const MENU_ROLES[] = {"quit",  "about", "preferences", "undo",     "redo",
                                         "cut",   "copy",  "paste",       "select-all", "minimize",
                                         "zoom",  "toggle-full-screen", "close-window", "hide", "hide-others",
                                         "show-all"};
static const char *const DIALOG_KINDS[] = {"open", "open-multiple", "save", "select-folder"};
static const char *const CURSORS[] = {"default", "pointer", "text",         "grab",
                                      "grabbing", "not-allowed", "crosshair", "wait",
                                      "move",    "resize-horizontal", "resize-vertical"};
static const char *const POINTER_PHASES[] = {"down", "up", "move", "cancel", "leave"};
static const char *const POINTER_BUTTONS[] = {"primary", "secondary", "middle"};

static bool name_index(pdt_reader *r, const char *const *table, size_t count, const char *what, int *out) {
    pd_str atom;
    if (!pdt_r_atom(r, &atom)) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (pd_str_eq_c(atom, table[i])) {
            *out = (int)i;
            return true;
        }
    }
    snprintf(r->error, sizeof r->error, "bad %s %.*s", what, (int)atom.len, atom.ptr);
    return false;
}

#define GET_NAME(r, table, what, out) name_index((r), (table), sizeof(table) / sizeof(table[0]), (what), (out))

void pdt_put_view_class(pdt_writer *w, pam_desktop_view_class value) { pdt_atom(w, NAME(VIEW_CLASSES, value)); }
void pdt_put_cursor(pdt_writer *w, pam_desktop_cursor value) { pdt_atom(w, NAME(CURSORS, value)); }

/* ---- geometry ---------------------------------------------------------------------- */

void pdt_put_point(pdt_writer *w, pam_desktop_point p) {
    pdt_open(w, '{');
    pdt_f32(w, p.x);
    pdt_f32(w, p.y);
    pdt_close(w, '}');
}

void pdt_put_size(pdt_writer *w, pam_desktop_size s) {
    pdt_open(w, '{');
    pdt_f32(w, s.width);
    pdt_f32(w, s.height);
    pdt_close(w, '}');
}

void pdt_put_rect(pdt_writer *w, pam_desktop_rect rect) {
    pdt_open(w, '{');
    pdt_f32(w, rect.x);
    pdt_f32(w, rect.y);
    pdt_f32(w, rect.width);
    pdt_f32(w, rect.height);
    pdt_close(w, '}');
}

static void put_insets(pdt_writer *w, pam_desktop_insets insets) {
    pdt_open(w, '{');
    pdt_f32(w, insets.left);
    pdt_f32(w, insets.top);
    pdt_f32(w, insets.right);
    pdt_f32(w, insets.bottom);
    pdt_close(w, '}');
}

static void put_affine(pdt_writer *w, pam_desktop_affine t) {
    pdt_open(w, '{');
    pdt_f32(w, t.a);
    pdt_f32(w, t.b);
    pdt_f32(w, t.c);
    pdt_f32(w, t.d);
    pdt_f32(w, t.tx);
    pdt_f32(w, t.ty);
    pdt_close(w, '}');
}

static void put_modifiers(pdt_writer *w, pam_desktop_modifiers m) {
    pdt_open(w, '{');
    pdt_bool(w, m.shift);
    pdt_bool(w, m.control);
    pdt_bool(w, m.alt);
    pdt_bool(w, m.meta);
    pdt_close(w, '}');
}

static void put_opt_color(pdt_writer *w, bool has, pam_desktop_color color) {
    if (has) {
        pdt_color(w, color);
    } else {
        pdt_none(w);
    }
}

static void put_floats(pdt_writer *w, const float *values, size_t count) {
    pdt_open(w, '[');
    for (size_t i = 0; i < count; i++) {
        pdt_f32(w, values[i]);
    }
    pdt_close(w, ']');
}

static void put_str_list(pdt_writer *w, pam_desktop_str_list list) {
    pdt_open(w, '[');
    for (size_t i = 0; i < list.count; i++) {
        pdt_str(w, list.items[i]);
    }
    pdt_close(w, ']');
}

static void put_tristate_bool(pdt_writer *w, int8_t value) {
    if (value == PAM_DESKTOP_UNSET) {
        pdt_none(w);
    } else {
        pdt_bool(w, value != 0);
    }
}

/* ---- decoration --------------------------------------------------------------------- */

static void put_radii(pdt_writer *w, pam_desktop_radii radii) {
    pdt_open(w, '{');
    pdt_f32(w, radii.top_left);
    pdt_f32(w, radii.top_right);
    pdt_f32(w, radii.bottom_right);
    pdt_f32(w, radii.bottom_left);
    pdt_close(w, '}');
}

static void put_border(pdt_writer *w, const pam_desktop_border *border) {
    pdt_open(w, '{');
    put_floats(w, border->widths, 4);
    pdt_open(w, '[');
    for (int i = 0; i < 4; i++) {
        pdt_color(w, border->colors[i]);
    }
    pdt_close(w, ']');
    pdt_atom(w, NAME(BORDER_STYLES, border->style));
    pdt_close(w, '}');
}

static void put_extent_side(pdt_writer *w, float value, bool fraction) {
    pdt_open(w, '{');
    pdt_f32(w, value);
    pdt_bool(w, fraction);
    pdt_close(w, '}');
}

static void put_gradient(pdt_writer *w, const pam_desktop_gradient *g) {
    pdt_open(w, '{');
    pdt_open(w, '{');
    switch (g->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR:
        pdt_atom(w, "linear");
        pdt_f32(w, g->angle);
        break;
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS:
        pdt_atom(w, "linear-points");
        pdt_put_point(w, g->start);
        pdt_put_point(w, g->end);
        break;
    case PAM_DESKTOP_GRADIENT_RADIAL:
        pdt_atom(w, "radial");
        pdt_put_point(w, g->center);
        pdt_bool(w, g->circle);
        if (g->extent == PAM_DESKTOP_RADIAL_EXPLICIT) {
            pdt_open(w, '{');
            pdt_atom(w, "explicit");
            put_extent_side(w, g->explicit_horizontal, g->explicit_horizontal_fraction);
            put_extent_side(w, g->explicit_vertical, g->explicit_vertical_fraction);
            pdt_close(w, '}');
        } else {
            pdt_atom(w, NAME(RADIAL_EXTENTS, g->extent));
        }
        break;
    case PAM_DESKTOP_GRADIENT_CONIC:
        pdt_atom(w, "conic");
        pdt_put_point(w, g->center);
        pdt_f32(w, g->angle);
        break;
    }
    pdt_close(w, '}');
    pdt_open(w, '[');
    for (size_t i = 0; i < g->stop_count; i++) {
        pdt_open(w, '{');
        pdt_color(w, g->stops[i].color);
        pdt_f32(w, g->stops[i].offset);
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_bool(w, g->repeating);
    pdt_close(w, '}');
}

static void put_shadow(pdt_writer *w, const pam_desktop_shadow *s) {
    pdt_open(w, '{');
    pdt_put_point(w, s->offset);
    pdt_f32(w, s->blur);
    pdt_f32(w, s->spread);
    pdt_color(w, s->color);
    pdt_bool(w, s->inset);
    pdt_close(w, '}');
}

void pdt_put_decoration(pdt_writer *w, const pam_desktop_decoration *d) {
    pdt_open(w, '{');
    pdt_color(w, d->background);
    pdt_open(w, '[');
    for (size_t i = 0; i < d->gradient_count; i++) {
        put_gradient(w, &d->gradients[i]);
    }
    pdt_close(w, ']');
    put_radii(w, d->radii);
    put_border(w, &d->border);
    if (d->border_gradient) {
        put_gradient(w, d->border_gradient);
    } else {
        pdt_none(w);
    }
    pdt_open(w, '[');
    for (size_t i = 0; i < d->shadow_count; i++) {
        put_shadow(w, &d->shadows[i]);
    }
    pdt_close(w, ']');
    pdt_bool(w, d->clip);
    pdt_f32(w, d->blur);
    if (d->has_color_matrix) {
        put_floats(w, d->color_matrix, 20);
    } else {
        pdt_none(w);
    }
    pdt_f32(w, d->backdrop_blur);
    pdt_open(w, '[');
    for (size_t i = 0; i < d->backdrop_box_count; i++) {
        const pam_desktop_backdrop_box *b = &d->backdrop_boxes[i];
        pdt_open(w, '{');
        pdt_put_rect(w, b->rect);
        put_radii(w, b->radii);
        if (b->has_shadow) {
            put_shadow(w, &b->shadow);
        } else {
            pdt_none(w);
        }
        put_opt_color(w, b->has_fill, b->fill);
        if (b->has_clip) {
            pdt_put_rect(w, b->clip);
        } else {
            pdt_none(w);
        }
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_bool(w, d->fill_composited);
    pdt_close(w, '}');
}

void pdt_put_layer(pdt_writer *w, const pam_desktop_layer_state *layer) {
    pdt_open(w, '{');
    pdt_f32(w, layer->opacity);
    put_affine(w, layer->transform);
    pdt_bool(w, layer->visible);
    pdt_close(w, '}');
}

/* ---- text ----------------------------------------------------------------------------- */

static void put_font(pdt_writer *w, const pam_desktop_font_spec *font) {
    pdt_open(w, '{');
    pdt_str(w, font->family);
    pdt_f32(w, font->size);
    pdt_u64(w, font->weight);
    pdt_bool(w, font->italic);
    pdt_str(w, font->features);
    pdt_close(w, '}');
}

void pdt_put_text_block(pdt_writer *w, const pam_desktop_text_block *b) {
    pdt_open(w, '{');
    pdt_open(w, '[');
    for (size_t i = 0; i < b->run_count; i++) {
        const pam_desktop_text_run *run = &b->runs[i];
        pdt_open(w, '{');
        pdt_str(w, run->text);
        put_font(w, &run->font);
        put_opt_color(w, run->has_color, run->color);
        put_opt_color(w, run->has_background, run->background);
        pdt_bool(w, run->underline);
        pdt_bool(w, run->strikethrough);
        pdt_f32(w, run->letter_spacing);
        if (run->has_press) {
            pdt_u64(w, run->press);
        } else {
            pdt_none(w);
        }
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_open(w, '[');
    for (size_t i = 0; i < b->box_count; i++) {
        const pam_desktop_inline_box *box = &b->boxes[i];
        pdt_open(w, '{');
        pdt_open(w, '{');
        pdt_u64(w, box->run_start);
        pdt_u64(w, box->run_end);
        pdt_close(w, '}');
        put_floats(w, box->padding, 4);
        put_floats(w, box->border, 4);
        put_opt_color(w, box->has_border_color, box->border_color);
        pdt_f32(w, box->radius);
        put_opt_color(w, box->has_background, box->background);
        pdt_f32(w, box->line_height);
        pdt_bool(w, box->inline_block);
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_atom(w, NAME(TEXT_WRAPS, b->wrap));
    pdt_bool(w, b->hyphens);
    pdt_atom(w, NAME(TEXT_ALIGNS, b->align));
    pdt_u64(w, b->max_lines);
    pdt_atom(w, NAME(ELLIPSIZE, b->ellipsize));
    pdt_f32(w, b->line_height);
    if (b->has_shadow) {
        pdt_open(w, '{');
        pdt_put_point(w, b->shadow.offset);
        pdt_f32(w, b->shadow.radius);
        pdt_color(w, b->shadow.color);
        pdt_close(w, '}');
    } else {
        pdt_none(w);
    }
    pdt_bool(w, b->selectable);
    pdt_bool(w, b->antialiased);
    pdt_close(w, '}');
}

void pdt_put_text_metrics(pdt_writer *w, const pam_desktop_text_metrics *m) {
    pdt_open(w, '{');
    pdt_f32(w, m->width);
    pdt_f32(w, m->height);
    pdt_f32(w, m->first_baseline);
    pdt_u64(w, m->line_count);
    pdt_close(w, '}');
}

void pdt_put_char_metrics(pdt_writer *w, const pam_desktop_char_metrics *m) {
    pdt_open(w, '{');
    pdt_f32(w, m->average);
    pdt_f32(w, m->maximum);
    pdt_close(w, '}');
}

void pdt_put_text_content(pdt_writer *w, const pam_desktop_text_content *c) {
    pdt_open(w, '{');
    pdt_put_text_block(w, &c->block);
    put_insets(w, c->insets);
    pdt_atom(w, NAME(VERTICAL, c->vertical));
    pdt_bool(w, c->is_inline);
    pdt_close(w, '}');
}

void pdt_put_text_geometry(pdt_writer *w, pam_desktop_text_geometry g) {
    pdt_open(w, '{');
    pdt_f32(w, g.wrap_width);
    pdt_f32(w, g.offset_x);
    pdt_f32(w, g.offset_y);
    pdt_f32(w, g.height);
    pdt_close(w, '}');
}

/* ---- inputs, accessibility -------------------------------------------------------------- */

void pdt_put_input_config(pdt_writer *w, const pam_desktop_input_config *c) {
    pdt_open(w, '{');
    pdt_str(w, c->placeholder);
    put_opt_color(w, c->has_placeholder_color, c->placeholder_color);
    put_font(w, &c->font);
    put_opt_color(w, c->has_color, c->color);
    pdt_atom(w, NAME(TEXT_ALIGNS, c->align));
    pdt_atom(w, NAME(VERTICAL, c->vertical));
    put_insets(w, c->insets);
    pdt_f32(w, c->letter_spacing);
    if (c->has_line_height) {
        pdt_f32(w, c->line_height);
    } else {
        pdt_none(w);
    }
    pdt_bool(w, c->antialiased);
    pdt_bool(w, c->secure);
    pdt_bool(w, c->editable);
    pdt_bool(w, c->enabled);
    if (c->has_max_length) {
        pdt_u64(w, c->max_length);
    } else {
        pdt_none(w);
    }
    pdt_atom(w, NAME(PURPOSES, c->purpose));
    pdt_atom(w, NAME(CAPITALIZATION, c->capitalization));
    pdt_bool(w, c->spellcheck);
    put_opt_color(w, c->has_selection_color, c->selection_color);
    put_opt_color(w, c->has_caret_color, c->caret_color);
    pdt_bool(w, c->caret_hidden);
    pdt_bool(w, c->context_menu_hidden);
    pdt_bool(w, c->select_on_focus);
    pdt_bool(w, c->submit_on_enter);
    pdt_close(w, '}');
}

void pdt_put_accessibility(pdt_writer *w, const pam_desktop_accessibility *a) {
    pdt_open(w, '{');
    pdt_atom(w, NAME(ROLES, a->role));
    pdt_bool(w, a->hidden);
    pdt_bool(w, a->hide_descendants);
    pdt_str(w, a->label);
    pdt_str(w, a->hint);
    pdt_str(w, a->identifier);
    pdt_str(w, a->value_text);
    if (a->has_range) {
        pdt_open(w, '{');
        pdt_f32(w, a->range[0]);
        pdt_f32(w, a->range[1]);
        pdt_f32(w, a->range[2]);
        pdt_close(w, '}');
    } else {
        pdt_none(w);
    }
    if (a->checked == PAM_DESKTOP_UNSET) {
        pdt_none(w);
    } else {
        pdt_atom(w, NAME(CHECKED, a->checked));
    }
    put_tristate_bool(w, a->selected);
    put_tristate_bool(w, a->expanded);
    pdt_bool(w, a->disabled);
    pdt_bool(w, a->busy);
    pdt_atom(w, NAME(LIVE, a->live));
    pdt_open(w, '[');
    for (size_t i = 0; i < a->action_count; i++) {
        pdt_open(w, '{');
        pdt_str(w, a->actions[i].name);
        pdt_str(w, a->actions[i].label);
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_close(w, '}');
}

/* ---- images, media, web views --------------------------------------------------------- */

void pdt_put_image_source(pdt_writer *w, const pam_desktop_image_source *source) {
    pdt_open(w, '{');
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
        pdt_atom(w, "bytes");
        pdt_hex(w, source->bytes.data, source->bytes.len);
    } else {
        pdt_atom(w, "file");
        pdt_str(w, source->path);
    }
    pdt_close(w, '}');
}

void pdt_put_image_content(pdt_writer *w, const pam_desktop_image_content *c) {
    pdt_open(w, '{');
    pdt_u64(w, c->key);
    pdt_atom(w, NAME(FITS, c->fit));
    put_opt_color(w, c->has_tint, c->tint);
    put_opt_color(w, c->has_overlay, c->overlay);
    put_insets(w, c->insets);
    pdt_f32(w, c->opacity);
    pdt_close(w, '}');
}

void pdt_put_media_state(pdt_writer *w, const pam_desktop_media_state *s) {
    pdt_open(w, '{');
    if (s->source_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE) {
        pdt_none(w);
    } else {
        pdt_open(w, '{');
        pdt_atom(w, s->source_kind == PAM_DESKTOP_MEDIA_SOURCE_URL ? "url" : "file");
        pdt_str(w, s->source);
        pdt_close(w, '}');
    }
    pdt_bool(w, s->playing);
    pdt_open(w, '{');
    pdt_u64(w, s->seek_serial);
    pdt_f64(w, s->seek_position);
    pdt_close(w, '}');
    pdt_bool(w, s->controls);
    pdt_bool(w, s->looping);
    pdt_bool(w, s->muted);
    pdt_f32(w, s->volume);
    pdt_f32(w, s->rate);
    pdt_atom(w, NAME(FITS, s->fit));
    pdt_close(w, '}');
}

void pdt_put_web_view_state(pdt_writer *w, const pam_desktop_web_view_state *s) {
    pdt_open(w, '{');
    if (s->source_kind == PAM_DESKTOP_WEB_SOURCE_NONE) {
        pdt_atom(w, "none");
    } else {
        pdt_open(w, '{');
        pdt_atom(w, s->source_kind == PAM_DESKTOP_WEB_SOURCE_URL ? "url" : "html");
        pdt_str(w, s->source);
        pdt_close(w, '}');
    }
    pdt_u64(w, s->stop);
    pdt_bool(w, s->javascript);
    pdt_bool(w, s->dom_storage);
    pdt_str(w, s->user_agent);
    pdt_str(w, s->injected_script);
    pdt_bool(w, s->inline_media);
    put_str_list(w, s->allowed_hosts);
    pdt_bool(w, s->scroll_enabled);
    pdt_close(w, '}');
}

/* ---- drawing ---------------------------------------------------------------------------- */

static void put_paint(pdt_writer *w, const pam_desktop_paint *p) {
    pdt_open(w, '{');
    if (p->kind == PAM_DESKTOP_PAINT_SOLID) {
        pdt_atom(w, "solid");
        pdt_color(w, p->start);
    } else {
        pdt_atom(w, "linear-gradient");
        pdt_put_point(w, p->from);
        pdt_put_point(w, p->to);
        pdt_color(w, p->start);
        pdt_color(w, p->end);
    }
    pdt_close(w, '}');
}

void pdt_put_draw_command(pdt_writer *w, const pam_desktop_draw_command *c) {
    pdt_open(w, '{');
    switch (c->kind) {
    case PAM_DESKTOP_DRAW_PATH:
        pdt_atom(w, "path");
        pdt_open(w, '[');
        for (size_t i = 0; i < c->u.path.segment_count; i++) {
            const pam_desktop_path_segment *s = &c->u.path.segments[i];
            pdt_open(w, '{');
            switch (s->kind) {
            case PAM_DESKTOP_SEGMENT_MOVE:
                pdt_atom(w, "move");
                pdt_put_point(w, s->points[0]);
                break;
            case PAM_DESKTOP_SEGMENT_LINE:
                pdt_atom(w, "line");
                pdt_put_point(w, s->points[0]);
                break;
            case PAM_DESKTOP_SEGMENT_CUBIC:
                pdt_atom(w, "cubic");
                pdt_put_point(w, s->points[0]);
                pdt_put_point(w, s->points[1]);
                pdt_put_point(w, s->points[2]);
                break;
            case PAM_DESKTOP_SEGMENT_CLOSE:
                pdt_atom(w, "close");
                break;
            }
            pdt_close(w, '}');
        }
        pdt_close(w, ']');
        if (c->u.path.has_fill) {
            put_paint(w, &c->u.path.fill);
        } else {
            pdt_none(w);
        }
        put_opt_color(w, c->u.path.has_stroke, c->u.path.stroke);
        pdt_f32(w, c->u.path.width);
        break;
    case PAM_DESKTOP_DRAW_TEXT:
        pdt_atom(w, "text");
        pdt_str(w, c->u.text.text);
        pdt_put_point(w, c->u.text.baseline);
        put_font(w, &c->u.text.font);
        pdt_color(w, c->u.text.color);
        pdt_atom(w, NAME(TEXT_ALIGNS, c->u.text.align));
        break;
    case PAM_DESKTOP_DRAW_RECT:
        pdt_atom(w, "rect");
        pdt_put_rect(w, c->u.rect.rect);
        pdt_f32(w, c->u.rect.radius);
        pdt_color(w, c->u.rect.color);
        break;
    case PAM_DESKTOP_DRAW_CIRCLE:
        pdt_atom(w, "circle");
        pdt_put_point(w, c->u.circle.center);
        pdt_f32(w, c->u.circle.radius);
        pdt_color(w, c->u.circle.color);
        break;
    case PAM_DESKTOP_DRAW_LINE:
        pdt_atom(w, "line");
        pdt_put_point(w, c->u.line.from);
        pdt_put_point(w, c->u.line.to);
        pdt_f32(w, c->u.line.width);
        pdt_color(w, c->u.line.color);
        break;
    case PAM_DESKTOP_DRAW_STROKE:
        pdt_atom(w, "stroke");
        pdt_open(w, '[');
        for (size_t i = 0; i < c->u.stroke.point_count; i++) {
            pdt_put_point(w, c->u.stroke.points[i]);
        }
        pdt_close(w, ']');
        pdt_f32(w, c->u.stroke.width);
        pdt_color(w, c->u.stroke.color);
        pdt_bool(w, c->u.stroke.erase);
        break;
    case PAM_DESKTOP_DRAW_PUSH_GROUP:
        pdt_atom(w, "push-group");
        pdt_put_rect(w, c->u.push_group.clip);
        break;
    case PAM_DESKTOP_DRAW_POP_GROUP:
        pdt_atom(w, "pop-group");
        break;
    case PAM_DESKTOP_DRAW_BITMAP:
        pdt_atom(w, "bitmap");
        pdt_put_size(w, c->u.bitmap.size);
        pdt_f32(w, c->u.bitmap.scale_x);
        pdt_f32(w, c->u.bitmap.scale_y);
        break;
    }
    pdt_close(w, '}');
}

/* ---- dialogs, scrolling, windows ------------------------------------------------------- */

void pdt_put_alert(pdt_writer *w, const pam_desktop_alert_config *a) {
    pdt_open(w, '{');
    pdt_str(w, a->title);
    pdt_str(w, a->message);
    pdt_open(w, '[');
    for (size_t i = 0; i < a->button_count; i++) {
        pdt_open(w, '{');
        pdt_str(w, a->buttons[i].label);
        pdt_atom(w, NAME(BUTTON_STYLES, a->buttons[i].style));
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_close(w, '}');
}

void pdt_put_scroll_config(pdt_writer *w, const pam_desktop_scroll_config *c) {
    pdt_open(w, '{');
    pdt_bool(w, c->horizontal);
    pdt_bool(w, c->both);
    pdt_bool(w, c->enabled);
    pdt_bool(w, c->shows_indicators);
    if (c->has_scrollbar_thickness) {
        pdt_f32(w, c->scrollbar_thickness);
    } else {
        pdt_none(w);
    }
    put_opt_color(w, c->has_scrollbar_color, c->scrollbar_color);
    put_opt_color(w, c->has_scrollbar_track, c->scrollbar_track);
    pdt_bool(w, c->reserved_gutter);
    pdt_f32(w, c->thumb_inset);
    pdt_close(w, '}');
}

void pdt_put_window_config(pdt_writer *w, const pam_desktop_window_config *c) {
    pdt_open(w, '{');
    pdt_str(w, c->title);
    pdt_put_size(w, c->size);
    if (c->has_min_size) {
        pdt_put_size(w, c->min_size);
    } else {
        pdt_none(w);
    }
    pdt_bool(w, c->resizable);
    pdt_bool(w, c->decorated);
    if (c->has_parent) {
        pdt_u64(w, c->parent);
    } else {
        pdt_none(w);
    }
    pdt_bool(w, c->modal);
    pdt_bool(w, c->remember);
    pdt_close(w, '}');
}

void pdt_put_window_metrics(pdt_writer *w, const pam_desktop_window_metrics *m) {
    pdt_open(w, '{');
    pdt_put_size(w, m->size);
    pdt_f32(w, m->scale);
    pdt_f32(w, m->font_scale);
    pdt_bool(w, m->dark);
    pdt_f32(w, m->refresh_rate);
    pdt_bool(w, m->reduced_motion);
    pdt_close(w, '}');
}

void pdt_put_backdrop_boxes(pdt_writer *w, pam_desktop_backdrop_boxes value) {
    pdt_atom(w, NAME(BACKDROP_BOXES, value));
}

/* ---- shell ------------------------------------------------------------------------------- */

static void put_accelerator(pdt_writer *w, const pam_desktop_accelerator *a) {
    pdt_open(w, '{');
    put_modifiers(w, a->modifiers);
    pdt_str(w, a->key);
    pdt_close(w, '}');
}

static void put_menu_node(pdt_writer *w, const pam_desktop_menu_node *node) {
    switch (node->kind) {
    case PAM_DESKTOP_MENU_SEPARATOR:
        pdt_atom(w, "separator");
        return;
    case PAM_DESKTOP_MENU_ITEM:
        pdt_open(w, '{');
        pdt_atom(w, "item");
        pdt_str(w, node->id);
        pdt_str(w, node->label);
        if (node->has_accelerator) {
            put_accelerator(w, &node->accelerator);
        } else {
            pdt_none(w);
        }
        pdt_bool(w, node->enabled);
        put_tristate_bool(w, node->checked);
        if (node->role == PAM_DESKTOP_UNSET) {
            pdt_none(w);
        } else {
            pdt_atom(w, NAME(MENU_ROLES, node->role));
        }
        pdt_bool(w, node->destructive);
        pdt_close(w, '}');
        return;
    case PAM_DESKTOP_MENU_SUBMENU:
        pdt_open(w, '{');
        pdt_atom(w, "submenu");
        pdt_str(w, node->label);
        pdt_bool(w, node->enabled);
        pdt_open(w, '[');
        for (size_t i = 0; i < node->child_count; i++) {
            put_menu_node(w, &node->children[i]);
        }
        pdt_close(w, ']');
        pdt_close(w, '}');
        return;
    }
}

void pdt_put_menu(pdt_writer *w, pam_desktop_menu menu) {
    pdt_open(w, '[');
    for (size_t i = 0; i < menu.count; i++) {
        put_menu_node(w, &menu.nodes[i]);
    }
    pdt_close(w, ']');
}

void pdt_put_file_dialog(pdt_writer *w, const pam_desktop_file_dialog_config *c) {
    pdt_open(w, '{');
    pdt_atom(w, NAME(DIALOG_KINDS, c->kind));
    pdt_str(w, c->title);
    pdt_str(w, c->default_name);
    if (c->has_directory) {
        pdt_str(w, c->directory);
    } else {
        pdt_none(w);
    }
    pdt_open(w, '[');
    for (size_t i = 0; i < c->filter_count; i++) {
        pdt_open(w, '{');
        pdt_str(w, c->filters[i].name);
        put_str_list(w, c->filters[i].extensions);
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_close(w, '}');
}

void pdt_put_tray(pdt_writer *w, const pam_desktop_tray_config *t) {
    pdt_open(w, '{');
    if (t->has_icon) {
        pdt_str(w, t->icon);
    } else {
        pdt_none(w);
    }
    pdt_str(w, t->tooltip);
    pdt_put_menu(w, t->menu);
    pdt_close(w, '}');
}

void pdt_put_notification(pdt_writer *w, const pam_desktop_notification_config *n) {
    pdt_open(w, '{');
    pdt_str(w, n->id);
    pdt_str(w, n->title);
    pdt_str(w, n->body);
    pdt_open(w, '[');
    for (size_t i = 0; i < n->action_count; i++) {
        pdt_open(w, '{');
        pdt_str(w, n->actions[i].id);
        pdt_str(w, n->actions[i].label);
        pdt_close(w, '}');
    }
    pdt_close(w, ']');
    pdt_close(w, '}');
}

void pdt_put_shortcut(pdt_writer *w, const pam_desktop_shortcut *s) {
    pdt_open(w, '{');
    pdt_str(w, s->id);
    put_accelerator(w, &s->accelerator);
    pdt_bool(w, s->global);
    pdt_close(w, '}');
}

void pdt_put_share(pdt_writer *w, const pam_desktop_share_request *s) {
    pdt_open(w, '{');
    pdt_str(w, s->text);
    pdt_str(w, s->title);
    put_str_list(w, s->files);
    pdt_close(w, '}');
}

void pdt_put_window_state(pdt_writer *w, const pam_desktop_window_state *s) {
    pdt_open(w, '{');
    pdt_bool(w, s->maximized);
    pdt_bool(w, s->minimized);
    pdt_bool(w, s->full_screen);
    pdt_bool(w, s->focused);
    pdt_close(w, '}');
}

void pdt_put_window_command(pdt_writer *w, const pam_desktop_window_command *c) {
    const char *unit = NULL;
    switch (c->kind) {
    case PAM_DESKTOP_WINDOW_MINIMIZE:
        unit = "minimize";
        break;
    case PAM_DESKTOP_WINDOW_MAXIMIZE:
        unit = "maximize";
        break;
    case PAM_DESKTOP_WINDOW_RESTORE:
        unit = "restore";
        break;
    case PAM_DESKTOP_WINDOW_FOCUS:
        unit = "focus";
        break;
    case PAM_DESKTOP_WINDOW_CENTER:
        unit = "center";
        break;
    case PAM_DESKTOP_WINDOW_SHOW:
        unit = "show";
        break;
    case PAM_DESKTOP_WINDOW_HIDE:
        unit = "hide";
        break;
    case PAM_DESKTOP_WINDOW_CLOSE:
        unit = "close";
        break;
    default:
        break;
    }
    if (unit) {
        pdt_atom(w, unit);
        return;
    }
    pdt_open(w, '{');
    switch (c->kind) {
    case PAM_DESKTOP_WINDOW_SET_TITLE:
        pdt_atom(w, "set-title");
        pdt_str(w, c->text);
        break;
    case PAM_DESKTOP_WINDOW_SET_SIZE:
        pdt_atom(w, "set-size");
        pdt_put_size(w, c->size);
        break;
    case PAM_DESKTOP_WINDOW_SET_MIN_SIZE:
        pdt_atom(w, "set-min-size");
        if (c->has_value) {
            pdt_put_size(w, c->size);
        } else {
            pdt_none(w);
        }
        break;
    case PAM_DESKTOP_WINDOW_SET_RESIZABLE:
        pdt_atom(w, "set-resizable");
        pdt_bool(w, c->flag);
        break;
    case PAM_DESKTOP_WINDOW_SET_FULL_SCREEN:
        pdt_atom(w, "set-full-screen");
        pdt_bool(w, c->flag);
        break;
    case PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP:
        pdt_atom(w, "set-always-on-top");
        pdt_bool(w, c->flag);
        break;
    case PAM_DESKTOP_WINDOW_SET_PROGRESS:
        pdt_atom(w, "set-progress");
        if (c->has_value) {
            pdt_f32(w, c->progress);
        } else {
            pdt_none(w);
        }
        break;
    case PAM_DESKTOP_WINDOW_SET_BADGE:
        pdt_atom(w, "set-badge");
        if (c->has_value) {
            pdt_u64(w, c->badge);
        } else {
            pdt_none(w);
        }
        break;
    default:
        break;
    }
    pdt_close(w, '}');
}

void pdt_put_print_document(pdt_writer *w, const pam_desktop_print_document *d) {
    pdt_open(w, '{');
    pdt_str(w, d->title);
    pdt_f64(w, d->width);
    pdt_f64(w, d->height);
    pdt_open(w, '[');
    for (size_t p = 0; p < d->page_count; p++) {
        pdt_open(w, '[');
        for (size_t i = 0; i < d->pages[p].block_count; i++) {
            const pam_desktop_print_block *b = &d->pages[p].blocks[i];
            pdt_open(w, '{');
            pdt_str(w, b->text);
            pdt_f64(w, b->x);
            pdt_f64(w, b->y);
            pdt_f64(w, b->width);
            pdt_f64(w, b->height);
            pdt_f64(w, b->size);
            pdt_bool(w, b->bold);
            pdt_u64(w, b->align);
            pdt_close(w, '}');
        }
        pdt_close(w, ']');
    }
    pdt_close(w, ']');
    pdt_close(w, '}');
}

/* ---- events -------------------------------------------------------------------------------- */

static void put_pointer(pdt_writer *w, const pam_desktop_pointer_event *p) {
    pdt_open(w, '{');
    pdt_u64(w, p->window);
    pdt_atom(w, NAME(POINTER_PHASES, p->phase));
    pdt_put_point(w, p->position);
    pdt_atom(w, NAME(POINTER_BUTTONS, p->button));
    put_modifiers(w, p->modifiers);
    pdt_u64(w, p->click_count);
    pdt_u64(w, p->time_ms);
    pdt_close(w, '}');
}

static void put_key(pdt_writer *w, const pam_desktop_key_event *k) {
    pdt_open(w, '{');
    pdt_u64(w, k->window);
    pdt_bool(w, k->pressed);
    pdt_str(w, k->key);
    put_modifiers(w, k->modifiers);
    pdt_bool(w, k->repeat);
    pdt_close(w, '}');
}

static void put_input_event(pdt_writer *w, const pam_desktop_input_event *e) {
    pdt_open(w, '{');
    switch (e->kind) {
    case PAM_DESKTOP_INPUT_EDITED:
        pdt_atom(w, "edited");
        pdt_str(w, e->text);
        pdt_open(w, '{');
        pdt_u64(w, e->start);
        pdt_u64(w, e->end);
        pdt_close(w, '}');
        break;
    case PAM_DESKTOP_INPUT_SELECTION_CHANGED:
        pdt_atom(w, "selection-changed");
        pdt_u64(w, e->start);
        pdt_u64(w, e->end);
        break;
    case PAM_DESKTOP_INPUT_KEY_PRESSED:
        pdt_atom(w, "key-pressed");
        pdt_str(w, e->text);
        break;
    case PAM_DESKTOP_INPUT_SUBMITTED:
        pdt_atom(w, "submitted");
        break;
    case PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED:
        pdt_atom(w, "content-size-changed");
        pdt_put_size(w, e->size);
        break;
    }
    pdt_close(w, '}');
}

static void put_media_event(pdt_writer *w, const pam_desktop_media_event *e) {
    pdt_open(w, '{');
    switch (e->kind) {
    case PAM_DESKTOP_MEDIA_READY:
        pdt_atom(w, "ready");
        pdt_u64(w, e->width);
        pdt_u64(w, e->height);
        pdt_f64(w, e->duration);
        break;
    case PAM_DESKTOP_MEDIA_RENDERED:
        pdt_atom(w, "rendered");
        break;
    case PAM_DESKTOP_MEDIA_BUFFERING:
        pdt_atom(w, "buffering");
        pdt_bool(w, e->flag);
        break;
    case PAM_DESKTOP_MEDIA_ENDED:
        pdt_atom(w, "ended");
        break;
    case PAM_DESKTOP_MEDIA_FAILED:
        pdt_atom(w, "failed");
        pdt_str(w, e->message);
        break;
    case PAM_DESKTOP_MEDIA_PLAYING:
        pdt_atom(w, "playing");
        pdt_bool(w, e->flag);
        break;
    }
    pdt_close(w, '}');
}

static void put_web_view_event(pdt_writer *w, const pam_desktop_web_view_event *e) {
    pdt_open(w, '{');
    switch (e->kind) {
    case PAM_DESKTOP_WEB_VIEW_LOADED:
        pdt_atom(w, "loaded");
        pdt_str(w, e->url);
        break;
    case PAM_DESKTOP_WEB_VIEW_FAILED:
        pdt_atom(w, "failed");
        pdt_str(w, e->message);
        break;
    case PAM_DESKTOP_WEB_VIEW_BLOCKED:
        pdt_atom(w, "blocked");
        pdt_str(w, e->url);
        break;
    case PAM_DESKTOP_WEB_VIEW_MESSAGE:
        pdt_atom(w, "message");
        pdt_str(w, e->message);
        pdt_str(w, e->url);
        break;
    }
    pdt_close(w, '}');
}

void pdt_put_event(pdt_writer *w, const pam_desktop_backend_event *e) {
    switch (e->kind) {
    case PAM_DESKTOP_EVENT_POINTER:
        pdt_atom(w, "pointer");
        put_pointer(w, &e->u.pointer);
        break;
    case PAM_DESKTOP_EVENT_KEY:
        pdt_atom(w, "key");
        put_key(w, &e->u.key);
        break;
    case PAM_DESKTOP_EVENT_BACK_REQUESTED:
        pdt_atom(w, "back-requested");
        pdt_u64(w, e->u.back_requested.window);
        break;
    case PAM_DESKTOP_EVENT_FOCUS_CHANGED:
        pdt_atom(w, "focus-changed");
        pdt_u64(w, e->u.focus_changed.id);
        pdt_bool(w, e->u.focus_changed.focused);
        break;
    case PAM_DESKTOP_EVENT_INPUT:
        pdt_atom(w, "input");
        pdt_u64(w, e->u.input.id);
        put_input_event(w, &e->u.input.event);
        break;
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED:
        pdt_atom(w, "text-committed");
        pdt_u64(w, e->u.text_committed.id);
        pdt_str(w, e->u.text_committed.text);
        break;
    case PAM_DESKTOP_EVENT_MENU_ACTION:
        pdt_atom(w, "menu-action");
        pdt_str(w, e->u.menu_action.id);
        break;
    case PAM_DESKTOP_EVENT_SHORTCUT:
        pdt_atom(w, "shortcut");
        pdt_str(w, e->u.shortcut.id);
        break;
    case PAM_DESKTOP_EVENT_TRAY_ACTIVATED:
        pdt_atom(w, "tray-activated");
        break;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        pdt_atom(w, "notification-activated");
        pdt_str(w, e->u.notification_activated.id);
        if (e->u.notification_activated.action) {
            pdt_str(w, *e->u.notification_activated.action);
        } else {
            pdt_none(w);
        }
        break;
    case PAM_DESKTOP_EVENT_FILES_DROPPED:
        pdt_atom(w, "files-dropped");
        pdt_u64(w, e->u.files_dropped.window);
        pdt_put_point(w, e->u.files_dropped.position);
        put_str_list(w, e->u.files_dropped.paths);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED:
        pdt_atom(w, "window-state-changed");
        pdt_u64(w, e->u.window_state_changed.window);
        pdt_put_window_state(w, &e->u.window_state_changed.state);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_RESIZED:
        pdt_atom(w, "window-resized");
        pdt_u64(w, e->u.window_resized.window);
        pdt_put_size(w, e->u.window_resized.size);
        pdt_f32(w, e->u.window_resized.scale);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED:
        pdt_atom(w, "window-close-requested");
        pdt_u64(w, e->u.window_close_requested.window);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED:
        pdt_atom(w, "window-focus-changed");
        pdt_u64(w, e->u.window_focus_changed.window);
        pdt_bool(w, e->u.window_focus_changed.focused);
        break;
    case PAM_DESKTOP_EVENT_APPEARANCE_CHANGED:
        pdt_atom(w, "appearance-changed");
        pdt_bool(w, e->u.appearance_changed.dark);
        break;
    case PAM_DESKTOP_EVENT_METRICS_CHANGED:
        pdt_atom(w, "metrics-changed");
        break;
    case PAM_DESKTOP_EVENT_OPEN_URL:
        pdt_atom(w, "open-url");
        pdt_str(w, e->u.open_url.url);
        break;
    case PAM_DESKTOP_EVENT_FRAME:
        pdt_atom(w, "frame");
        pdt_u64(w, e->u.frame.time_ms);
        break;
    case PAM_DESKTOP_EVENT_WAKE:
        pdt_atom(w, "wake");
        break;
    case PAM_DESKTOP_EVENT_SCROLL_CHANGED:
        pdt_atom(w, "scroll-changed");
        pdt_u64(w, e->u.scroll_changed.id);
        pdt_put_point(w, e->u.scroll_changed.offset);
        break;
    case PAM_DESKTOP_EVENT_WHEEL:
        pdt_atom(w, "wheel");
        pdt_u64(w, e->u.wheel.window);
        pdt_put_point(w, e->u.wheel.position);
        pdt_put_point(w, e->u.wheel.delta);
        put_modifiers(w, e->u.wheel.modifiers);
        break;
    case PAM_DESKTOP_EVENT_MAGNIFY:
    case PAM_DESKTOP_EVENT_ROTATE:
        pdt_atom(w, e->kind == PAM_DESKTOP_EVENT_MAGNIFY ? "magnify" : "rotate");
        pdt_u64(w, e->u.magnify.window);
        pdt_put_point(w, e->u.magnify.position);
        pdt_atom(w, NAME(GESTURE_PHASES, e->u.magnify.phase));
        pdt_f32(w, e->u.magnify.value);
        break;
    case PAM_DESKTOP_EVENT_DRAG_MOTION:
        pdt_atom(w, "drag-motion");
        pdt_u64(w, e->u.drag_motion.window);
        if (e->u.drag_motion.has_position) {
            pdt_put_point(w, e->u.drag_motion.position);
        } else {
            pdt_none(w);
        }
        break;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED:
        pdt_atom(w, "text-dropped");
        pdt_u64(w, e->u.text_dropped.window);
        pdt_put_point(w, e->u.text_dropped.position);
        pdt_str(w, e->u.text_dropped.text);
        break;
    case PAM_DESKTOP_EVENT_DRAG_FINISHED:
        pdt_atom(w, "drag-finished");
        pdt_u64(w, e->u.drag_finished.source);
        pdt_bool(w, e->u.drag_finished.dropped);
        break;
    case PAM_DESKTOP_EVENT_MEDIA:
        pdt_atom(w, "media");
        pdt_u64(w, e->u.media.id);
        put_media_event(w, &e->u.media.event);
        break;
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        pdt_atom(w, "web-view");
        pdt_u64(w, e->u.web_view.id);
        put_web_view_event(w, &e->u.web_view.event);
        break;
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION:
        pdt_atom(w, "accessibility-action");
        pdt_u64(w, e->u.accessibility_action.id);
        pdt_str(w, e->u.accessibility_action.name);
        break;
    case PAM_DESKTOP_EVENT_IMAGE_LOADED:
        pdt_atom(w, "image-loaded");
        pdt_u64(w, e->u.image_loaded.key);
        pdt_put_size(w, e->u.image_loaded.size);
        break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED:
        pdt_atom(w, "image-failed");
        pdt_u64(w, e->u.image_failed.key);
        pdt_str(w, e->u.image_failed.message);
        break;
    }
}

/* ---- readers --------------------------------------------------------------------------- */

#define TRY(x)                                                                                    \
    do {                                                                                          \
        if (!(x)) {                                                                               \
            return false;                                                                         \
        }                                                                                         \
    } while (0)

static bool get_str(pdt_reader *r, pam_desktop_str *out) {
    pd_str s;
    TRY(pdt_r_string(r, &s));
    *out = pd_str_dup(s.ptr, s.len);
    return true;
}

static bool get_window_id(pdt_reader *r, pam_desktop_window_id *out) { return pdt_r_u32(r, out); }

static bool get_point(pdt_reader *r, pam_desktop_point *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_f32(r, &out->x));
    TRY(pdt_r_f32(r, &out->y));
    return pdt_r_close(r, '}');
}

static bool get_size(pdt_reader *r, pam_desktop_size *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_f32(r, &out->width));
    TRY(pdt_r_f32(r, &out->height));
    return pdt_r_close(r, '}');
}

static bool get_modifiers(pdt_reader *r, pam_desktop_modifiers *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_bool(r, &out->shift));
    TRY(pdt_r_bool(r, &out->control));
    TRY(pdt_r_bool(r, &out->alt));
    TRY(pdt_r_bool(r, &out->meta));
    return pdt_r_close(r, '}');
}

bool pdt_get_window_state(pdt_reader *r, pam_desktop_window_state *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_bool(r, &out->maximized));
    TRY(pdt_r_bool(r, &out->minimized));
    TRY(pdt_r_bool(r, &out->full_screen));
    TRY(pdt_r_bool(r, &out->focused));
    return pdt_r_close(r, '}');
}

bool pdt_get_window_metrics(pdt_reader *r, pam_desktop_window_metrics *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(get_size(r, &out->size));
    TRY(pdt_r_f32(r, &out->scale));
    TRY(pdt_r_f32(r, &out->font_scale));
    TRY(pdt_r_bool(r, &out->dark));
    TRY(pdt_r_f32(r, &out->refresh_rate));
    TRY(pdt_r_bool(r, &out->reduced_motion));
    return pdt_r_close(r, '}');
}

bool pdt_get_text_metrics(pdt_reader *r, pam_desktop_text_metrics *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_f32(r, &out->width));
    TRY(pdt_r_f32(r, &out->height));
    TRY(pdt_r_f32(r, &out->first_baseline));
    TRY(pdt_r_u32(r, &out->line_count));
    return pdt_r_close(r, '}');
}

bool pdt_get_char_metrics(pdt_reader *r, pam_desktop_char_metrics *out) {
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_f32(r, &out->average));
    TRY(pdt_r_f32(r, &out->maximum));
    return pdt_r_close(r, '}');
}

bool pdt_get_backdrop_boxes(pdt_reader *r, pam_desktop_backdrop_boxes *out) {
    int value;
    TRY(GET_NAME(r, BACKDROP_BOXES, "BackdropBoxes", &value));
    *out = (pam_desktop_backdrop_boxes)value;
    return true;
}

void pd_window_config_free(pam_desktop_window_config *config) { pd_str_release(&config->title); }

bool pdt_get_window_config(pdt_reader *r, pam_desktop_window_config *out) {
    bool some;
    memset(out, 0, sizeof *out);
    out->title = pd_str_dup("", 0);
    TRY(pdt_r_open(r, '{'));
    pd_str title;
    TRY(pdt_r_string(r, &title));
    pd_str_release(&out->title);
    out->title = pd_str_dup(title.ptr, title.len);
    TRY(get_size(r, &out->size));
    TRY(pdt_r_none(r, &some));
    if (some) {
        TRY(get_size(r, &out->min_size));
    }
    out->has_min_size = some;
    TRY(pdt_r_bool(r, &out->resizable));
    TRY(pdt_r_bool(r, &out->decorated));
    TRY(pdt_r_none(r, &some));
    if (some) {
        TRY(get_window_id(r, &out->parent));
    }
    out->has_parent = some;
    TRY(pdt_r_bool(r, &out->modal));
    TRY(pdt_r_bool(r, &out->remember));
    return pdt_r_close(r, '}');
}

static bool get_input_event(pdt_reader *r, pam_desktop_input_event *e) {
    pd_str name;
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_atom(r, &name));
    if (pd_str_eq_c(name, "edited")) {
        e->kind = PAM_DESKTOP_INPUT_EDITED;
        TRY(get_str(r, &e->text));
        TRY(pdt_r_open(r, '{'));
        TRY(pdt_r_u32(r, &e->start));
        TRY(pdt_r_u32(r, &e->end));
        TRY(pdt_r_close(r, '}'));
    } else if (pd_str_eq_c(name, "selection-changed")) {
        e->kind = PAM_DESKTOP_INPUT_SELECTION_CHANGED;
        TRY(pdt_r_u32(r, &e->start));
        TRY(pdt_r_u32(r, &e->end));
    } else if (pd_str_eq_c(name, "key-pressed")) {
        e->kind = PAM_DESKTOP_INPUT_KEY_PRESSED;
        TRY(get_str(r, &e->text));
    } else if (pd_str_eq_c(name, "submitted")) {
        e->kind = PAM_DESKTOP_INPUT_SUBMITTED;
    } else if (pd_str_eq_c(name, "content-size-changed")) {
        e->kind = PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED;
        TRY(get_size(r, &e->size));
    } else {
        snprintf(r->error, sizeof r->error, "bad input event %.*s", (int)name.len, name.ptr);
        return false;
    }
    return pdt_r_close(r, '}');
}

static bool get_media_event(pdt_reader *r, pam_desktop_media_event *e) {
    pd_str name;
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_atom(r, &name));
    if (pd_str_eq_c(name, "ready")) {
        e->kind = PAM_DESKTOP_MEDIA_READY;
        TRY(pdt_r_u32(r, &e->width));
        TRY(pdt_r_u32(r, &e->height));
        TRY(pdt_r_f64(r, &e->duration));
    } else if (pd_str_eq_c(name, "rendered")) {
        e->kind = PAM_DESKTOP_MEDIA_RENDERED;
    } else if (pd_str_eq_c(name, "buffering")) {
        e->kind = PAM_DESKTOP_MEDIA_BUFFERING;
        TRY(pdt_r_bool(r, &e->flag));
    } else if (pd_str_eq_c(name, "ended")) {
        e->kind = PAM_DESKTOP_MEDIA_ENDED;
    } else if (pd_str_eq_c(name, "failed")) {
        e->kind = PAM_DESKTOP_MEDIA_FAILED;
        TRY(get_str(r, &e->message));
    } else if (pd_str_eq_c(name, "playing")) {
        e->kind = PAM_DESKTOP_MEDIA_PLAYING;
        TRY(pdt_r_bool(r, &e->flag));
    } else {
        snprintf(r->error, sizeof r->error, "bad media event %.*s", (int)name.len, name.ptr);
        return false;
    }
    return pdt_r_close(r, '}');
}

static bool get_web_view_event(pdt_reader *r, pam_desktop_web_view_event *e) {
    pd_str name;
    TRY(pdt_r_open(r, '{'));
    TRY(pdt_r_atom(r, &name));
    if (pd_str_eq_c(name, "loaded")) {
        e->kind = PAM_DESKTOP_WEB_VIEW_LOADED;
        TRY(get_str(r, &e->url));
    } else if (pd_str_eq_c(name, "failed")) {
        e->kind = PAM_DESKTOP_WEB_VIEW_FAILED;
        TRY(get_str(r, &e->message));
    } else if (pd_str_eq_c(name, "blocked")) {
        e->kind = PAM_DESKTOP_WEB_VIEW_BLOCKED;
        TRY(get_str(r, &e->url));
    } else if (pd_str_eq_c(name, "message")) {
        e->kind = PAM_DESKTOP_WEB_VIEW_MESSAGE;
        TRY(get_str(r, &e->message));
        TRY(get_str(r, &e->url));
    } else {
        snprintf(r->error, sizeof r->error, "bad web view event %.*s", (int)name.len, name.ptr);
        return false;
    }
    return pdt_r_close(r, '}');
}

/* Every string field of the event set to "" so that pd_event_free works on a
 * half-read event. */
static void blank_strings(pam_desktop_backend_event *e) {
    switch (e->kind) {
    case PAM_DESKTOP_EVENT_KEY:
        e->u.key.key = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_INPUT:
        e->u.input.event.text = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED:
        e->u.text_committed.text = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_MENU_ACTION:
    case PAM_DESKTOP_EVENT_SHORTCUT:
        e->u.menu_action.id = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        e->u.notification_activated.id = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_OPEN_URL:
        e->u.open_url.url = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED:
        e->u.text_dropped.text = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_MEDIA:
        e->u.media.event.message = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        e->u.web_view.event.message = EMPTY_STR;
        e->u.web_view.event.url = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION:
        e->u.accessibility_action.name = EMPTY_STR;
        break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED:
        e->u.image_failed.message = EMPTY_STR;
        break;
    default:
        break;
    }
}

static bool get_event_body(pdt_reader *r, pam_desktop_backend_event *e) {
    bool some;
    switch (e->kind) {
    case PAM_DESKTOP_EVENT_POINTER: {
        pam_desktop_pointer_event *p = &e->u.pointer;
        int value;
        TRY(pdt_r_open(r, '{'));
        TRY(get_window_id(r, &p->window));
        TRY(GET_NAME(r, POINTER_PHASES, "PointerPhase", &value));
        p->phase = (pam_desktop_pointer_phase)value;
        TRY(get_point(r, &p->position));
        TRY(GET_NAME(r, POINTER_BUTTONS, "PointerButton", &value));
        p->button = (pam_desktop_pointer_button)value;
        TRY(get_modifiers(r, &p->modifiers));
        TRY(pdt_r_u8(r, &p->click_count));
        TRY(pdt_r_u64(r, &p->time_ms));
        return pdt_r_close(r, '}');
    }
    case PAM_DESKTOP_EVENT_KEY: {
        pam_desktop_key_event *k = &e->u.key;
        TRY(pdt_r_open(r, '{'));
        TRY(get_window_id(r, &k->window));
        TRY(pdt_r_bool(r, &k->pressed));
        TRY(get_str(r, &k->key));
        TRY(get_modifiers(r, &k->modifiers));
        TRY(pdt_r_bool(r, &k->repeat));
        return pdt_r_close(r, '}');
    }
    case PAM_DESKTOP_EVENT_BACK_REQUESTED:
        return get_window_id(r, &e->u.back_requested.window);
    case PAM_DESKTOP_EVENT_FOCUS_CHANGED:
        TRY(pdt_r_u64(r, &e->u.focus_changed.id));
        return pdt_r_bool(r, &e->u.focus_changed.focused);
    case PAM_DESKTOP_EVENT_INPUT:
        TRY(pdt_r_u64(r, &e->u.input.id));
        return get_input_event(r, &e->u.input.event);
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED:
        TRY(pdt_r_u64(r, &e->u.text_committed.id));
        return get_str(r, &e->u.text_committed.text);
    case PAM_DESKTOP_EVENT_MENU_ACTION:
        return get_str(r, &e->u.menu_action.id);
    case PAM_DESKTOP_EVENT_SHORTCUT:
        return get_str(r, &e->u.shortcut.id);
    case PAM_DESKTOP_EVENT_TRAY_ACTIVATED:
        return true;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        TRY(get_str(r, &e->u.notification_activated.id));
        TRY(pdt_r_none(r, &some));
        if (some) {
            pam_desktop_str *action = pd_xmalloc(sizeof *action);
            *action = EMPTY_STR;
            e->u.notification_activated.action = action;
            TRY(get_str(r, action));
        }
        return true;
    case PAM_DESKTOP_EVENT_FILES_DROPPED: {
        TRY(get_window_id(r, &e->u.files_dropped.window));
        TRY(get_point(r, &e->u.files_dropped.position));
        TRY(pdt_r_open(r, '['));
        pam_desktop_str *items = NULL;
        size_t count = 0, cap = 0;
        while (!pdt_r_at_close(r)) {
            pd_str path;
            if (!pdt_r_string(r, &path)) {
                e->u.files_dropped.paths.items = items;
                e->u.files_dropped.paths.count = count;
                return false;
            }
            PD_VEC_PUSH(items, count, cap, pd_str_dup(path.ptr, path.len));
        }
        e->u.files_dropped.paths.items = items;
        e->u.files_dropped.paths.count = count;
        return pdt_r_close(r, ']');
    }
    case PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED:
        TRY(get_window_id(r, &e->u.window_state_changed.window));
        return pdt_get_window_state(r, &e->u.window_state_changed.state);
    case PAM_DESKTOP_EVENT_WINDOW_RESIZED:
        TRY(get_window_id(r, &e->u.window_resized.window));
        TRY(get_size(r, &e->u.window_resized.size));
        return pdt_r_f32(r, &e->u.window_resized.scale);
    case PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED:
        return get_window_id(r, &e->u.window_close_requested.window);
    case PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED:
        TRY(get_window_id(r, &e->u.window_focus_changed.window));
        return pdt_r_bool(r, &e->u.window_focus_changed.focused);
    case PAM_DESKTOP_EVENT_APPEARANCE_CHANGED:
        return pdt_r_bool(r, &e->u.appearance_changed.dark);
    case PAM_DESKTOP_EVENT_METRICS_CHANGED:
        return true;
    case PAM_DESKTOP_EVENT_OPEN_URL:
        return get_str(r, &e->u.open_url.url);
    case PAM_DESKTOP_EVENT_FRAME:
        return pdt_r_u64(r, &e->u.frame.time_ms);
    case PAM_DESKTOP_EVENT_WAKE:
        return true;
    case PAM_DESKTOP_EVENT_SCROLL_CHANGED:
        TRY(pdt_r_u64(r, &e->u.scroll_changed.id));
        return get_point(r, &e->u.scroll_changed.offset);
    case PAM_DESKTOP_EVENT_WHEEL:
        TRY(get_window_id(r, &e->u.wheel.window));
        TRY(get_point(r, &e->u.wheel.position));
        TRY(get_point(r, &e->u.wheel.delta));
        return get_modifiers(r, &e->u.wheel.modifiers);
    case PAM_DESKTOP_EVENT_MAGNIFY:
    case PAM_DESKTOP_EVENT_ROTATE: {
        int phase;
        TRY(get_window_id(r, &e->u.magnify.window));
        TRY(get_point(r, &e->u.magnify.position));
        TRY(GET_NAME(r, GESTURE_PHASES, "GesturePhase", &phase));
        e->u.magnify.phase = (pam_desktop_gesture_phase)phase;
        return pdt_r_f32(r, &e->u.magnify.value);
    }
    case PAM_DESKTOP_EVENT_DRAG_MOTION:
        TRY(get_window_id(r, &e->u.drag_motion.window));
        TRY(pdt_r_none(r, &some));
        e->u.drag_motion.has_position = some;
        return !some || get_point(r, &e->u.drag_motion.position);
    case PAM_DESKTOP_EVENT_TEXT_DROPPED:
        TRY(get_window_id(r, &e->u.text_dropped.window));
        TRY(get_point(r, &e->u.text_dropped.position));
        return get_str(r, &e->u.text_dropped.text);
    case PAM_DESKTOP_EVENT_DRAG_FINISHED:
        TRY(pdt_r_u64(r, &e->u.drag_finished.source));
        return pdt_r_bool(r, &e->u.drag_finished.dropped);
    case PAM_DESKTOP_EVENT_MEDIA:
        TRY(pdt_r_u64(r, &e->u.media.id));
        return get_media_event(r, &e->u.media.event);
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        TRY(pdt_r_u64(r, &e->u.web_view.id));
        return get_web_view_event(r, &e->u.web_view.event);
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION:
        TRY(pdt_r_u64(r, &e->u.accessibility_action.id));
        return get_str(r, &e->u.accessibility_action.name);
    case PAM_DESKTOP_EVENT_IMAGE_LOADED:
        TRY(pdt_r_u64(r, &e->u.image_loaded.key));
        return get_size(r, &e->u.image_loaded.size);
    case PAM_DESKTOP_EVENT_IMAGE_FAILED:
        TRY(pdt_r_u64(r, &e->u.image_failed.key));
        return get_str(r, &e->u.image_failed.message);
    }
    return false;
}

static const char *const EVENT_NAMES[] = {
    "pointer",          "key",           "back-requested",       "focus-changed",
    "input",            "text-committed", "menu-action",         "shortcut",
    "tray-activated",   "notification-activated", "files-dropped", "window-state-changed",
    "window-resized",   "window-close-requested", "window-focus-changed", "appearance-changed",
    "metrics-changed",  "open-url",      "frame",                "wake",
    "scroll-changed",   "wheel",         "magnify",              "rotate",
    "drag-motion",      "text-dropped",  "drag-finished",        "media",
    "web-view",         "accessibility-action", "image-loaded",   "image-failed"};

bool pdt_get_event(pdt_reader *r, pam_desktop_backend_event *out) {
    memset(out, 0, sizeof *out);
    int kind;
    if (!GET_NAME(r, EVENT_NAMES, "event", &kind)) {
        snprintf(r->error, sizeof r->error, "bad event");
        return false;
    }
    out->kind = (pam_desktop_backend_event_kind)kind;
    blank_strings(out);
    if (!get_event_body(r, out)) {
        pd_event_free(out);
        return false;
    }
    return true;
}

/* ---- owned events ---------------------------------------------------------------------- */

static pam_desktop_str dup_str(pam_desktop_str s) { return pd_str_dup(s.ptr, s.len); }

void pd_event_clone(const pam_desktop_backend_event *src, pam_desktop_backend_event *dst) {
    *dst = *src;
    switch (src->kind) {
    case PAM_DESKTOP_EVENT_KEY:
        dst->u.key.key = dup_str(src->u.key.key);
        break;
    case PAM_DESKTOP_EVENT_INPUT:
        dst->u.input.event.text = dup_str(src->u.input.event.text);
        break;
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED:
        dst->u.text_committed.text = dup_str(src->u.text_committed.text);
        break;
    case PAM_DESKTOP_EVENT_MENU_ACTION:
    case PAM_DESKTOP_EVENT_SHORTCUT:
        dst->u.menu_action.id = dup_str(src->u.menu_action.id);
        break;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        dst->u.notification_activated.id = dup_str(src->u.notification_activated.id);
        if (src->u.notification_activated.action) {
            pam_desktop_str *action = pd_xmalloc(sizeof *action);
            *action = dup_str(*src->u.notification_activated.action);
            dst->u.notification_activated.action = action;
        }
        break;
    case PAM_DESKTOP_EVENT_FILES_DROPPED: {
        size_t count = src->u.files_dropped.paths.count;
        pam_desktop_str *items = count ? pd_xmalloc(sizeof *items * count) : NULL;
        for (size_t i = 0; i < count; i++) {
            items[i] = dup_str(src->u.files_dropped.paths.items[i]);
        }
        dst->u.files_dropped.paths.items = items;
        break;
    }
    case PAM_DESKTOP_EVENT_OPEN_URL:
        dst->u.open_url.url = dup_str(src->u.open_url.url);
        break;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED:
        dst->u.text_dropped.text = dup_str(src->u.text_dropped.text);
        break;
    case PAM_DESKTOP_EVENT_MEDIA:
        dst->u.media.event.message = dup_str(src->u.media.event.message);
        break;
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        dst->u.web_view.event.message = dup_str(src->u.web_view.event.message);
        dst->u.web_view.event.url = dup_str(src->u.web_view.event.url);
        break;
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION:
        dst->u.accessibility_action.name = dup_str(src->u.accessibility_action.name);
        break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED:
        dst->u.image_failed.message = dup_str(src->u.image_failed.message);
        break;
    default:
        break;
    }
}

static void release(pam_desktop_str *s) {
    if (s->ptr && s->ptr != EMPTY_STR.ptr) {
        free((char *)s->ptr);
    }
    *s = EMPTY_STR;
}

void pd_event_free(pam_desktop_backend_event *e) {
    switch (e->kind) {
    case PAM_DESKTOP_EVENT_KEY:
        release(&e->u.key.key);
        break;
    case PAM_DESKTOP_EVENT_INPUT:
        release(&e->u.input.event.text);
        break;
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED:
        release(&e->u.text_committed.text);
        break;
    case PAM_DESKTOP_EVENT_MENU_ACTION:
    case PAM_DESKTOP_EVENT_SHORTCUT:
        release(&e->u.menu_action.id);
        break;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        release(&e->u.notification_activated.id);
        if (e->u.notification_activated.action) {
            release((pam_desktop_str *)e->u.notification_activated.action);
            free((void *)e->u.notification_activated.action);
            e->u.notification_activated.action = NULL;
        }
        break;
    case PAM_DESKTOP_EVENT_FILES_DROPPED:
        for (size_t i = 0; i < e->u.files_dropped.paths.count; i++) {
            release((pam_desktop_str *)&e->u.files_dropped.paths.items[i]);
        }
        free((void *)e->u.files_dropped.paths.items);
        e->u.files_dropped.paths.items = NULL;
        e->u.files_dropped.paths.count = 0;
        break;
    case PAM_DESKTOP_EVENT_OPEN_URL:
        release(&e->u.open_url.url);
        break;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED:
        release(&e->u.text_dropped.text);
        break;
    case PAM_DESKTOP_EVENT_MEDIA:
        release(&e->u.media.event.message);
        break;
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        release(&e->u.web_view.event.message);
        release(&e->u.web_view.event.url);
        break;
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION:
        release(&e->u.accessibility_action.name);
        break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED:
        release(&e->u.image_failed.message);
        break;
    default:
        break;
    }
}

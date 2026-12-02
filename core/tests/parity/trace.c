/* Recording backend: one line per backend call (see trace.h). */
#include "trace.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* NaN sign and payload are unspecified in Rust, so every NaN prints `nan`. */
void pd_trace_f32(pd_string *out, float value) {
    if (isnan(value)) {
        pd_string_push(out, " nan", 4);
        return;
    }
    char buffer[16];
    int n = snprintf(buffer, sizeof buffer, " %08x", pd_f32_bits(value));
    pd_string_push(out, buffer, (size_t)n);
}

void pd_trace_str(pd_string *out, const char *bytes, size_t len) {
    static const char hex[] = "0123456789abcdef";
    pd_string_push(out, " s", 2);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)bytes[i];
        char pair[2] = {hex[c >> 4], hex[c & 15]};
        pd_string_push(out, pair, 2);
    }
}

void pd_trace_u64(pd_string *out, uint64_t value) {
    char buffer[32];
    int n = snprintf(buffer, sizeof buffer, " %llu", (unsigned long long)value);
    pd_string_push(out, buffer, (size_t)n);
}

void pd_trace_color(pd_string *out, pam_desktop_color color) {
    char buffer[16];
    int n = snprintf(buffer, sizeof buffer, " #%02x%02x%02x%02x", color.r, color.g, color.b, color.a);
    pd_string_push(out, buffer, (size_t)n);
}

static void word(pd_string *out, const char *text) { pd_string_push(out, text, strlen(text)); }
static void flag(pd_string *out, bool value) { word(out, value ? " 1" : " 0"); }
static void end(pd_string *out) { pd_string_push(out, "\n", 1); }

static void head(pd_trace *t, const char *name, uint64_t id) {
    word(&t->lines, name);
    pd_trace_u64(&t->lines, id);
}

static void rect(pd_string *out, pam_desktop_rect r) {
    pd_trace_f32(out, r.x);
    pd_trace_f32(out, r.y);
    pd_trace_f32(out, r.width);
    pd_trace_f32(out, r.height);
}

static void radii(pd_string *out, pam_desktop_radii r) {
    pd_trace_f32(out, r.top_left);
    pd_trace_f32(out, r.top_right);
    pd_trace_f32(out, r.bottom_right);
    pd_trace_f32(out, r.bottom_left);
}

void pd_trace_shadow(pd_string *out, const pam_desktop_shadow *s) {
    pd_trace_f32(out, s->offset.x);
    pd_trace_f32(out, s->offset.y);
    pd_trace_f32(out, s->blur);
    pd_trace_f32(out, s->spread);
    pd_trace_color(out, s->color);
    flag(out, s->inset);
}

void pd_trace_gradient(pd_string *out, const pam_desktop_gradient *g) {
    pd_trace_u64(out, (uint64_t)g->shape);
    switch (g->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR: pd_trace_f32(out, g->angle); break;
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS:
        pd_trace_f32(out, g->start.x);
        pd_trace_f32(out, g->start.y);
        pd_trace_f32(out, g->end.x);
        pd_trace_f32(out, g->end.y);
        break;
    case PAM_DESKTOP_GRADIENT_RADIAL:
        pd_trace_f32(out, g->center.x);
        pd_trace_f32(out, g->center.y);
        flag(out, g->circle);
        pd_trace_u64(out, (uint64_t)g->extent);
        if (g->extent == PAM_DESKTOP_RADIAL_EXPLICIT) {
            pd_trace_f32(out, g->explicit_horizontal);
            flag(out, g->explicit_horizontal_fraction);
            pd_trace_f32(out, g->explicit_vertical);
            flag(out, g->explicit_vertical_fraction);
        }
        break;
    case PAM_DESKTOP_GRADIENT_CONIC:
        pd_trace_f32(out, g->center.x);
        pd_trace_f32(out, g->center.y);
        pd_trace_f32(out, g->angle);
        break;
    }
    pd_trace_u64(out, g->stop_count);
    for (size_t i = 0; i < g->stop_count; i++) {
        pd_trace_color(out, g->stops[i].color);
        pd_trace_f32(out, g->stops[i].offset);
    }
    flag(out, g->repeating);
}

void pd_trace_text_block(pd_string *out, const pam_desktop_text_block *b) {
    pd_trace_u64(out, b->run_count);
    for (size_t i = 0; i < b->run_count; i++) {
        const pam_desktop_text_run *r = &b->runs[i];
        pd_trace_str(out, r->text.ptr, r->text.len);
        pd_trace_str(out, r->font.family.ptr, r->font.family.len);
        pd_trace_f32(out, r->font.size);
        pd_trace_u64(out, r->font.weight);
        flag(out, r->font.italic);
        pd_trace_str(out, r->font.features.ptr, r->font.features.len);
        if (r->has_color) {
            pd_trace_color(out, r->color);
        } else {
            word(out, " -");
        }
        if (r->has_background) {
            pd_trace_color(out, r->background);
        } else {
            word(out, " -");
        }
        flag(out, r->underline);
        flag(out, r->strikethrough);
        pd_trace_f32(out, r->letter_spacing);
        if (r->has_press) {
            pd_trace_u64(out, r->press);
        } else {
            word(out, " -");
        }
    }
    pd_trace_u64(out, b->box_count);
    for (size_t i = 0; i < b->box_count; i++) {
        const pam_desktop_inline_box *x = &b->boxes[i];
        pd_trace_u64(out, x->run_start);
        pd_trace_u64(out, x->run_end);
        for (int k = 0; k < 4; k++) {
            pd_trace_f32(out, x->padding[k]);
        }
        for (int k = 0; k < 4; k++) {
            pd_trace_f32(out, x->border[k]);
        }
        if (x->has_border_color) {
            pd_trace_color(out, x->border_color);
        } else {
            word(out, " -");
        }
        pd_trace_f32(out, x->radius);
        if (x->has_background) {
            pd_trace_color(out, x->background);
        } else {
            word(out, " -");
        }
        pd_trace_f32(out, x->line_height);
        flag(out, x->inline_block);
    }
    pd_trace_u64(out, (uint64_t)b->wrap);
    flag(out, b->hyphens);
    pd_trace_u64(out, (uint64_t)b->align);
    pd_trace_u64(out, b->max_lines);
    pd_trace_u64(out, (uint64_t)b->ellipsize);
    pd_trace_f32(out, b->line_height);
    if (b->has_shadow) {
        pd_trace_f32(out, b->shadow.offset.x);
        pd_trace_f32(out, b->shadow.offset.y);
        pd_trace_f32(out, b->shadow.radius);
        pd_trace_color(out, b->shadow.color);
    } else {
        word(out, " -");
    }
    flag(out, b->selectable);
    flag(out, b->antialiased);
}

/* ---- vtable ---------------------------------------------------------------------- */

static void set_window_root(void *self, pam_desktop_window_id window, bool has_root, pam_desktop_node_id root) {
    pd_trace *t = self;
    head(t, "root", window);
    if (has_root) {
        pd_trace_u64(&t->lines, root);
    } else {
        word(&t->lines, " -");
    }
    end(&t->lines);
}

static void set_window_overlays(void *self, pam_desktop_window_id window, const pam_desktop_node_id *overlays,
                                size_t count) {
    pd_trace *t = self;
    head(t, "overlays", window);
    pd_trace_u64(&t->lines, count);
    for (size_t i = 0; i < count; i++) {
        pd_trace_u64(&t->lines, overlays[i]);
    }
    end(&t->lines);
}

static void create_view(void *self, pam_desktop_node_id id, pam_desktop_view_class view_class) {
    pd_trace *t = self;
    head(t, "create", id);
    pd_trace_u64(&t->lines, (uint64_t)view_class);
    end(&t->lines);
}

static void destroy_view(void *self, pam_desktop_node_id id) {
    pd_trace *t = self;
    head(t, "destroy", id);
    end(&t->lines);
}

static void set_children(void *self, pam_desktop_node_id parent, const pam_desktop_node_id *children, size_t count) {
    pd_trace *t = self;
    head(t, "children", parent);
    pd_trace_u64(&t->lines, count);
    for (size_t i = 0; i < count; i++) {
        pd_trace_u64(&t->lines, children[i]);
    }
    end(&t->lines);
}

static void set_frame(void *self, pam_desktop_node_id id, pam_desktop_rect frame) {
    pd_trace *t = self;
    head(t, "frame", id);
    rect(&t->lines, frame);
    end(&t->lines);
}

void pd_trace_decoration(pd_string *out, const pam_desktop_decoration *d) {
    pd_trace_color(out, d->background);
    pd_trace_u64(out, d->gradient_count);
    for (size_t i = 0; i < d->gradient_count; i++) {
        pd_trace_gradient(out, &d->gradients[i]);
    }
    radii(out, d->radii);
    for (int i = 0; i < 4; i++) {
        pd_trace_f32(out, d->border.widths[i]);
    }
    for (int i = 0; i < 4; i++) {
        pd_trace_color(out, d->border.colors[i]);
    }
    pd_trace_u64(out, (uint64_t)d->border.style);
    if (d->border_gradient) {
        pd_trace_gradient(out, d->border_gradient);
    } else {
        word(out, " -");
    }
    pd_trace_u64(out, d->shadow_count);
    for (size_t i = 0; i < d->shadow_count; i++) {
        pd_trace_shadow(out, &d->shadows[i]);
    }
    flag(out, d->clip);
    pd_trace_f32(out, d->blur);
    if (d->has_color_matrix) {
        for (int i = 0; i < 20; i++) {
            pd_trace_f32(out, d->color_matrix[i]);
        }
    } else {
        word(out, " -");
    }
    pd_trace_f32(out, d->backdrop_blur);
    pd_trace_u64(out, d->backdrop_box_count);
    for (size_t i = 0; i < d->backdrop_box_count; i++) {
        const pam_desktop_backdrop_box *b = &d->backdrop_boxes[i];
        rect(out, b->rect);
        radii(out, b->radii);
        if (b->has_shadow) {
            pd_trace_shadow(out, &b->shadow);
        } else {
            word(out, " -");
        }
        if (b->has_fill) {
            pd_trace_color(out, b->fill);
        } else {
            word(out, " -");
        }
        if (b->has_clip) {
            rect(out, b->clip);
        } else {
            word(out, " -");
        }
    }
    flag(out, d->fill_composited);
}

static void set_decoration(void *self, pam_desktop_node_id id, const pam_desktop_decoration *d) {
    pd_trace *t = self;
    head(t, "decoration", id);
    pd_trace_decoration(&t->lines, d);
    end(&t->lines);
}

static void set_layer(void *self, pam_desktop_node_id id, const pam_desktop_layer_state *layer) {
    pd_trace *t = self;
    head(t, "layer", id);
    pd_trace_f32(&t->lines, layer->opacity);
    pd_trace_f32(&t->lines, layer->transform.a);
    pd_trace_f32(&t->lines, layer->transform.b);
    pd_trace_f32(&t->lines, layer->transform.c);
    pd_trace_f32(&t->lines, layer->transform.d);
    pd_trace_f32(&t->lines, layer->transform.tx);
    pd_trace_f32(&t->lines, layer->transform.ty);
    flag(&t->lines, layer->visible);
    end(&t->lines);
}

static void remember_text(pd_trace *t, uint64_t id, const pam_desktop_text_content *text) {
    size_t at = t->text_count;
    for (size_t i = 0; i < t->text_count; i++) {
        if (t->text_ids[i] == id) {
            at = i;
            break;
        }
    }
    if (at == t->text_count) {
        pd_string empty = {NULL, 0, 0};
        PD_VEC_PUSH(t->texts, t->text_count, t->text_cap, empty);
        t->text_ids = pd_xrealloc(t->text_ids, sizeof(uint64_t) * t->text_cap);
        t->text_aligns = pd_xrealloc(t->text_aligns, sizeof(int) * t->text_cap);
        t->text_ids[at] = id;
    }
    t->texts[at].len = 0;
    pd_string_push(&t->texts[at], "", 0);
    t->text_aligns[at] = text ? (int)text->block.align : -1;
    if (text) {
        for (size_t i = 0; i < text->block.run_count; i++) {
            pd_string_push(&t->texts[at], text->block.runs[i].text.ptr, text->block.runs[i].text.len);
        }
    }
}

static void set_text(void *self, pam_desktop_node_id id, const pam_desktop_text_content *text) {
    pd_trace *t = self;
    head(t, "text", id);
    if (text) {
        pd_trace_text_block(&t->lines, &text->block);
        pd_trace_f32(&t->lines, text->insets.left);
        pd_trace_f32(&t->lines, text->insets.top);
        pd_trace_f32(&t->lines, text->insets.right);
        pd_trace_f32(&t->lines, text->insets.bottom);
        pd_trace_u64(&t->lines, (uint64_t)text->vertical);
        flag(&t->lines, text->is_inline);
    } else {
        word(&t->lines, " -");
    }
    end(&t->lines);
    remember_text(t, id, text);
}

static void set_text_geometry(void *self, pam_desktop_node_id id, pam_desktop_text_geometry geometry) {
    pd_trace *t = self;
    head(t, "textgeom", id);
    pd_trace_f32(&t->lines, geometry.wrap_width);
    pd_trace_f32(&t->lines, geometry.offset_x);
    pd_trace_f32(&t->lines, geometry.offset_y);
    pd_trace_f32(&t->lines, geometry.height);
    end(&t->lines);
}

static void set_focusable(void *self, pam_desktop_node_id id, bool focusable) {
    pd_trace *t = self;
    head(t, "focusable", id);
    flag(&t->lines, focusable);
    end(&t->lines);
}

static void set_key_capture(void *self, pam_desktop_node_id id, pam_desktop_str keys) {
    pd_trace *t = self;
    head(t, "keys", id);
    pd_trace_str(&t->lines, keys.ptr, keys.len);
    end(&t->lines);
}

static void set_text_input(void *self, pam_desktop_node_id id, bool enabled) {
    pd_trace *t = self;
    head(t, "textinput", id);
    flag(&t->lines, enabled);
    end(&t->lines);
}

static void set_pointer_events(void *self, pam_desktop_node_id id, bool target_self, bool target_children) {
    pd_trace *t = self;
    head(t, "pointer", id);
    flag(&t->lines, target_self);
    flag(&t->lines, target_children);
    end(&t->lines);
}

static void tristate(pd_string *out, int8_t value) {
    if (value == PAM_DESKTOP_UNSET) {
        word(out, " -");
    } else {
        pd_trace_u64(out, (uint64_t)value);
    }
}

void pd_trace_accessibility(pd_string *out, const pam_desktop_accessibility *a) {
    if (!a) {
        word(out, " -");
        return;
    }
    pd_trace_u64(out, (uint64_t)a->role);
    flag(out, a->hidden);
    flag(out, a->hide_descendants);
    pd_trace_str(out, a->label.ptr, a->label.len);
    pd_trace_str(out, a->hint.ptr, a->hint.len);
    pd_trace_str(out, a->identifier.ptr, a->identifier.len);
    pd_trace_str(out, a->value_text.ptr, a->value_text.len);
    if (a->has_range) {
        pd_trace_f32(out, a->range[0]);
        pd_trace_f32(out, a->range[1]);
        pd_trace_f32(out, a->range[2]);
    } else {
        word(out, " -");
    }
    tristate(out, a->checked);
    tristate(out, a->selected);
    tristate(out, a->expanded);
    flag(out, a->disabled);
    flag(out, a->busy);
    pd_trace_u64(out, (uint64_t)a->live);
    pd_trace_u64(out, a->action_count);
    for (size_t i = 0; i < a->action_count; i++) {
        pd_trace_str(out, a->actions[i].name.ptr, a->actions[i].name.len);
        pd_trace_str(out, a->actions[i].label.ptr, a->actions[i].label.len);
    }
}

static void set_accessibility(void *self, pam_desktop_node_id id, const pam_desktop_accessibility *a) {
    pd_trace *t = self;
    head(t, "a11y", id);
    pd_trace_accessibility(&t->lines, a);
    end(&t->lines);
}

static void set_scroll_content(void *self, pam_desktop_node_id id, pam_desktop_size size) {
    pd_trace *t = self;
    head(t, "scrollcontent", id);
    pd_trace_f32(&t->lines, size.width);
    pd_trace_f32(&t->lines, size.height);
    end(&t->lines);
}

static void set_scroll_config(void *self, pam_desktop_node_id id, const pam_desktop_scroll_config *c) {
    pd_trace *t = self;
    pd_string *out = &t->lines;
    head(t, "scrollconfig", id);
    flag(out, c->horizontal);
    flag(out, c->both);
    flag(out, c->enabled);
    flag(out, c->shows_indicators);
    if (c->has_scrollbar_thickness) {
        pd_trace_f32(out, c->scrollbar_thickness);
    } else {
        word(out, " -");
    }
    if (c->has_scrollbar_color) {
        pd_trace_color(out, c->scrollbar_color);
    } else {
        word(out, " -");
    }
    if (c->has_scrollbar_track) {
        pd_trace_color(out, c->scrollbar_track);
    } else {
        word(out, " -");
    }
    flag(out, c->reserved_gutter);
    pd_trace_f32(out, c->thumb_inset);
    end(out);
}

static void set_cursor(void *self, pam_desktop_node_id id, pam_desktop_cursor cursor) {
    pd_trace *t = self;
    head(t, "cursor", id);
    pd_trace_u64(&t->lines, (uint64_t)cursor);
    end(&t->lines);
}

static void set_tooltip(void *self, pam_desktop_node_id id, const pam_desktop_str *text) {
    pd_trace *t = self;
    head(t, "tooltip", id);
    if (text) {
        pd_trace_str(&t->lines, text->ptr, text->len);
    } else {
        word(&t->lines, " -");
    }
    end(&t->lines);
}

static const pam_desktop_backend_vtable TRACE_VTABLE = {
    .abi_version = PAM_DESKTOP_BACKEND_ABI_VERSION,
    .size = sizeof(pam_desktop_backend_vtable),
    .set_window_root = set_window_root,
    .set_window_overlays = set_window_overlays,
    .create_view = create_view,
    .destroy_view = destroy_view,
    .set_children = set_children,
    .set_frame = set_frame,
    .set_decoration = set_decoration,
    .set_layer = set_layer,
    .set_text = set_text,
    .set_text_geometry = set_text_geometry,
    .set_focusable = set_focusable,
    .set_key_capture = set_key_capture,
    .set_text_input = set_text_input,
    .set_pointer_events = set_pointer_events,
    .set_accessibility = set_accessibility,
    .set_scroll_content = set_scroll_content,
    .set_scroll_config = set_scroll_config,
    .set_cursor = set_cursor,
    .set_tooltip = set_tooltip,
};

void pd_trace_init(pd_trace *trace) {
    memset(trace, 0, sizeof *trace);
    pd_string_push(&trace->lines, "", 0);
}

void pd_trace_free(pd_trace *trace) {
    pd_string_free(&trace->lines);
    for (size_t i = 0; i < trace->text_count; i++) {
        pd_string_free(&trace->texts[i]);
    }
    free(trace->texts);
    free(trace->text_ids);
    free(trace->text_aligns);
    memset(trace, 0, sizeof *trace);
}

void pd_trace_clear(pd_trace *trace) {
    trace->lines.len = 0;
    trace->lines.ptr[0] = '\0';
}

pam_desktop_backend pd_trace_backend(pd_trace *trace) {
    pam_desktop_backend backend = {&TRACE_VTABLE, trace};
    return backend;
}

/* Iterates lines: returns false at the end. */
static bool next_line(const pd_trace *t, size_t *offset, const char **line, size_t *len) {
    if (*offset >= t->lines.len) {
        return false;
    }
    const char *start = t->lines.ptr + *offset;
    const char *newline = memchr(start, '\n', t->lines.len - *offset);
    size_t n = newline ? (size_t)(newline - start) : t->lines.len - *offset;
    *line = start;
    *len = n;
    *offset += n + 1;
    return true;
}

size_t pd_trace_count(const pd_trace *trace, const char *prefix) {
    size_t offset = 0, len, count = 0, plen = strlen(prefix);
    const char *line;
    while (next_line(trace, &offset, &line, &len)) {
        count += len >= plen && memcmp(line, prefix, plen) == 0;
    }
    return count;
}

const char *pd_trace_last(const pd_trace *trace, const char *prefix) {
    static char buffer[8192];
    size_t offset = 0, len, plen = strlen(prefix);
    const char *line, *found = NULL;
    size_t found_len = 0;
    while (next_line(trace, &offset, &line, &len)) {
        if (len >= plen && memcmp(line, prefix, plen) == 0) {
            found = line;
            found_len = len;
        }
    }
    if (!found) {
        return NULL;
    }
    if (found_len >= sizeof buffer) {
        found_len = sizeof buffer - 1;
    }
    memcpy(buffer, found, found_len);
    buffer[found_len] = '\0';
    return buffer;
}

long pd_trace_position(const pd_trace *trace, const char *wanted) {
    size_t offset = 0, len, wlen = strlen(wanted);
    const char *line;
    long index = 0;
    while (next_line(trace, &offset, &line, &len)) {
        if (len == wlen && memcmp(line, wanted, len) == 0) {
            return index;
        }
        index++;
    }
    return -1;
}

const char *pd_trace_text(const pd_trace *trace, uint64_t id) {
    for (size_t i = 0; i < trace->text_count; i++) {
        if (trace->text_ids[i] == id) {
            return trace->texts[i].ptr;
        }
    }
    return NULL;
}

int pd_trace_text_align(const pd_trace *trace, uint64_t id) {
    for (size_t i = 0; i < trace->text_count; i++) {
        if (trace->text_ids[i] == id) {
            return trace->text_aligns[i];
        }
    }
    return -1;
}

/* pd_backend_helpers.h: the ABI-typed adapters over the core helpers. */
#include "pd_backend_helpers.h"

#include <stdlib.h>
#include <string.h>

#include "pd_backdrop.h"
#include "pd_color.h"
#include "pd_style.h"
#include "pd_text.h"
#include "pd_webview.h"

const char PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT[] = PD_WEBVIEW_BRIDGE_TEXT;

static pd_color color_in(pam_desktop_color c) {
    pd_color out = {c.r, c.g, c.b, c.a};
    return out;
}

static pam_desktop_color color_out(pd_color c) {
    pam_desktop_color out = {c.r, c.g, c.b, c.a};
    return out;
}

static pd_point point_in(pam_desktop_point p) { return pd_point_new(p.x, p.y); }
static pam_desktop_point point_out(pd_point p) {
    pam_desktop_point out = {p.x, p.y};
    return out;
}
static pd_size size_in(pam_desktop_size s) { return pd_size_new(s.width, s.height); }
static pd_rect rect_in(pam_desktop_rect r) { return pd_rect_new(r.x, r.y, r.width, r.height); }
static pam_desktop_rect rect_out(pd_rect r) {
    pam_desktop_rect out = {r.x, r.y, r.width, r.height};
    return out;
}

static pd_radii radii_in(pam_desktop_radii r) {
    pd_radii out = {r.top_left, r.top_right, r.bottom_right, r.bottom_left};
    return out;
}

static pam_desktop_radii radii_out(pd_radii r) {
    pam_desktop_radii out = {r.top_left, r.top_right, r.bottom_right, r.bottom_left};
    return out;
}

static pd_shadow shadow_in(const pam_desktop_shadow *s) {
    pd_shadow out = {point_in(s->offset), s->blur, s->spread, color_in(s->color), s->inset};
    return out;
}

static pd_opt_color opt_color_in(bool some, pam_desktop_color c) {
    pd_opt_color out = {some, some ? color_in(c) : PD_COLOR_TRANSPARENT};
    return out;
}

pam_desktop_color pam_desktop_color_lerp(pam_desktop_color from, pam_desktop_color to, float t) {
    return color_out(pd_color_lerp(color_in(from), color_in(to), t));
}

pam_desktop_color pam_desktop_color_with_alpha(pam_desktop_color color, float alpha) {
    return color_out(pd_color_with_alpha(color_in(color), alpha));
}

pam_desktop_radii pam_desktop_radii_clamped(pam_desktop_radii radii, pam_desktop_size size) {
    return radii_out(pd_radii_clamped(radii_in(radii), size_in(size)));
}

pam_desktop_radii pam_desktop_radii_outset(pam_desktop_radii radii, float amount) {
    return radii_out(pd_radii_outset(radii_in(radii), amount));
}

/* A pd_gradient view of an ABI gradient; `stops` must be freed. */
static pd_gradient gradient_in(const pam_desktop_gradient *g) {
    pd_gradient out;
    memset(&out, 0, sizeof out);
    switch (g->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS: out.shape.kind = PD_GRADIENT_LINEAR_POINTS; break;
    case PAM_DESKTOP_GRADIENT_RADIAL: out.shape.kind = PD_GRADIENT_RADIAL; break;
    case PAM_DESKTOP_GRADIENT_CONIC: out.shape.kind = PD_GRADIENT_CONIC; break;
    default: out.shape.kind = PD_GRADIENT_LINEAR; break;
    }
    out.shape.angle = g->angle;
    out.shape.start = point_in(g->start);
    out.shape.end = point_in(g->end);
    out.shape.center = point_in(g->center);
    out.shape.circle = g->circle;
    switch (g->extent) {
    case PAM_DESKTOP_RADIAL_CLOSEST_SIDE: out.shape.extent.kind = PD_EXTENT_CLOSEST_SIDE; break;
    case PAM_DESKTOP_RADIAL_CLOSEST_CORNER: out.shape.extent.kind = PD_EXTENT_CLOSEST_CORNER; break;
    case PAM_DESKTOP_RADIAL_FARTHEST_SIDE: out.shape.extent.kind = PD_EXTENT_FARTHEST_SIDE; break;
    case PAM_DESKTOP_RADIAL_EXPLICIT: out.shape.extent.kind = PD_EXTENT_EXPLICIT; break;
    default: out.shape.extent.kind = PD_EXTENT_FARTHEST_CORNER; break;
    }
    out.shape.extent.horizontal = g->explicit_horizontal;
    out.shape.extent.horizontal_fraction = g->explicit_horizontal_fraction;
    out.shape.extent.vertical = g->explicit_vertical;
    out.shape.extent.vertical_fraction = g->explicit_vertical_fraction;
    out.stop_count = g->stop_count;
    out.stops = pd_xmalloc(sizeof(pd_gradient_stop) * (g->stop_count ? g->stop_count : 1));
    for (size_t i = 0; i < g->stop_count; i++) {
        out.stops[i].color = color_in(g->stops[i].color);
        out.stops[i].offset = g->stops[i].offset;
    }
    out.repeating = g->repeating;
    return out;
}

bool pam_desktop_gradient_line(const pam_desktop_gradient *gradient, pam_desktop_size size,
                               pam_desktop_point *start, pam_desktop_point *end) {
    pd_gradient g = gradient_in(gradient);
    pd_point a, b;
    bool ok = pd_gradient_line(&g, size_in(size), &a, &b);
    if (ok) {
        *start = point_out(a);
        *end = point_out(b);
    }
    free(g.stops);
    return ok;
}

bool pam_desktop_gradient_radii(const pam_desktop_gradient *gradient, pam_desktop_size size, float *horizontal,
                                float *vertical) {
    pd_gradient g = gradient_in(gradient);
    bool ok = pd_gradient_radii(&g, size_in(size), horizontal, vertical);
    free(g.stops);
    return ok;
}

pam_desktop_color pam_desktop_gradient_color_at(const pam_desktop_gradient *gradient, float offset) {
    pd_gradient g = gradient_in(gradient);
    pd_color color = pd_gradient_color_at(&g, offset);
    free(g.stops);
    return color_out(color);
}

pam_desktop_rect pam_desktop_shadow_bounds(const pam_desktop_shadow *shadow, pam_desktop_rect rect) {
    pd_shadow s = shadow_in(shadow);
    return rect_out(pd_shadow_bounds(&s, rect_in(rect)));
}

pam_desktop_color pam_desktop_backdrop_skia_over(pam_desktop_color source, pam_desktop_color under) {
    return color_out(pd_backdrop_skia_over(color_in(source), color_in(under)));
}

bool pam_desktop_backdrop_fill(const pam_desktop_decoration *decoration, pam_desktop_color *fill) {
    /* `backdrop_fill` reads the blur, the background and whether gradients exist. */
    pd_decoration d;
    memset(&d, 0, sizeof d);
    d.background = color_in(decoration->background);
    d.gradient_count = decoration->gradient_count;
    d.backdrop_blur = decoration->backdrop_blur;
    pd_color color;
    if (!pd_backdrop_fill(&d, &color)) {
        return false;
    }
    *fill = color_out(color);
    return true;
}

void pam_desktop_backdrop_composite(uint8_t *pixels, size_t width, size_t height, size_t stride, float sigma,
                                    const pam_desktop_color *fill, const pam_desktop_backdrop_box *boxes,
                                    size_t box_count, float scale) {
    if (width == 0 || height == 0) {
        return;
    }
    pd_backdrop_box *converted = pd_xcalloc(box_count ? box_count : 1, sizeof *converted);
    for (size_t i = 0; i < box_count; i++) {
        const pam_desktop_backdrop_box *b = &boxes[i];
        converted[i].rect = rect_in(b->rect);
        converted[i].radii = radii_in(b->radii);
        converted[i].has_shadow = b->has_shadow;
        if (b->has_shadow) {
            converted[i].shadow = shadow_in(&b->shadow);
        }
        converted[i].fill = opt_color_in(b->has_fill, b->fill);
        converted[i].has_clip = b->has_clip;
        converted[i].clip = rect_in(b->clip);
    }
    pd_color fill_color;
    if (fill) {
        fill_color = color_in(*fill);
    }
    pd_backdrop_composite(pixels, stride * (height - 1) + width * 4, width, height, stride, sigma,
                          fill ? &fill_color : NULL, converted, box_count, scale);
    free(converted);
}

static pd_inline_box inline_box_in(const pam_desktop_inline_box *b) {
    pd_inline_box out;
    memset(&out, 0, sizeof out);
    out.run_start = b->run_start;
    out.run_end = b->run_end;
    memcpy(out.padding, b->padding, sizeof out.padding);
    memcpy(out.border, b->border, sizeof out.border);
    out.border_color = opt_color_in(b->has_border_color, b->border_color);
    out.radius = b->radius;
    out.background = opt_color_in(b->has_background, b->background);
    out.line_height = b->line_height;
    out.inline_block = b->inline_block;
    return out;
}

float pam_desktop_inline_box_edge_above(const pam_desktop_inline_box *inline_box) {
    pd_inline_box b = inline_box_in(inline_box);
    return pd_inline_box_edge_above(&b);
}

float pam_desktop_inline_box_edge_below(const pam_desktop_inline_box *inline_box) {
    pd_inline_box b = inline_box_in(inline_box);
    return pd_inline_box_edge_below(&b);
}

float pam_desktop_inline_box_line_box_height(const pam_desktop_inline_box *inline_box) {
    pd_inline_box b = inline_box_in(inline_box);
    return pd_inline_box_line_box_height(&b);
}

float pam_desktop_inline_box_leading(const pam_desktop_inline_box *inline_box) {
    pd_inline_box b = inline_box_in(inline_box);
    return pd_inline_box_leading(&b);
}

float pam_desktop_inline_box_trailing(const pam_desktop_inline_box *inline_box) {
    pd_inline_box b = inline_box_in(inline_box);
    return pd_inline_box_trailing(&b);
}

/* The runs' text (borrowed: `cap` 0, never freed) and the boxes, which is
 * all the spacers read. Free with block_view_free. */
static pd_text_block block_view(const pam_desktop_text_block *block) {
    pd_text_block out;
    pd_text_block_init(&out);
    out.run_count = block->run_count;
    out.runs = pd_xcalloc(block->run_count ? block->run_count : 1, sizeof(pd_text_run));
    for (size_t i = 0; i < block->run_count; i++) {
        out.runs[i].text.ptr = (char *)block->runs[i].text.ptr;
        out.runs[i].text.len = block->runs[i].text.ptr ? block->runs[i].text.len : 0;
    }
    out.box_count = block->box_count;
    out.boxes = pd_xcalloc(block->box_count ? block->box_count : 1, sizeof(pd_inline_box));
    for (size_t i = 0; i < block->box_count; i++) {
        out.boxes[i] = inline_box_in(&block->boxes[i]);
    }
    return out;
}

static void block_view_free(pd_text_block *block) {
    free(block->runs);
    free(block->boxes);
}

size_t pam_desktop_text_block_spacers(const pam_desktop_text_block *block, pam_desktop_spacer *out) {
    pd_text_block view = block_view(block);
    size_t count;
    pd_spacer *spacers = pd_text_block_spacers(&view, &count);
    for (size_t i = 0; i < count; i++) {
        out[i].run = spacers[i].run;
        out[i].character = spacers[i].character;
        out[i].width = spacers[i].width;
        out[i].box_index = spacers[i].box_index;
    }
    free(spacers);
    block_view_free(&view);
    return count;
}

pam_desktop_spacer_map pam_desktop_text_block_spacer_map(const pam_desktop_text_block *block) {
    pd_text_block view = block_view(block);
    pd_spacer_map map = pd_text_block_spacer_map(&view);
    block_view_free(&view);
    pam_desktop_spacer_map out = {map.offsets, map.len};
    return out;
}

void pam_desktop_spacer_map_free(pam_desktop_spacer_map *map) {
    pd_spacer_map inner = {map->offsets, map->count};
    pd_spacer_map_free(&inner);
    map->offsets = NULL;
    map->count = 0;
}

uint32_t pam_desktop_spacer_map_layout_index(const pam_desktop_spacer_map *map, uint32_t offset, bool after) {
    pd_spacer_map inner = {map->offsets, map->count};
    return pd_spacer_map_layout_index(&inner, offset, after);
}

uint32_t pam_desktop_spacer_map_paragraph_index(const pam_desktop_spacer_map *map, uint32_t layout) {
    pd_spacer_map inner = {map->offsets, map->count};
    return pd_spacer_map_paragraph_index(&inner, layout);
}

/* The hosts as core strings, in a malloc block (free with free()). */
static pd_str *webview_hosts(const pam_desktop_str_list *allowed_hosts) {
    pd_str *hosts = pd_xmalloc(sizeof(pd_str) * (allowed_hosts->count ? allowed_hosts->count : 1));
    for (size_t i = 0; i < allowed_hosts->count; i++) {
        const pam_desktop_str *s = &allowed_hosts->items[i];
        hosts[i] = pd_str_make(s->ptr ? s->ptr : "", s->ptr ? s->len : 0);
    }
    return hosts;
}

bool pam_desktop_webview_navigation_allowed(const pam_desktop_str_list *allowed_hosts, const char *url) {
    pd_str *hosts = webview_hosts(allowed_hosts);
    bool allowed = pd_webview_navigation_allowed(hosts, allowed_hosts->count, pd_str_c(url));
    free(hosts);
    return allowed;
}

bool pam_desktop_webview_page_covered(const pam_desktop_str_list *allowed_hosts, const char *url, bool inline_source) {
    pd_str *hosts = webview_hosts(allowed_hosts);
    bool covered = pd_webview_message_allowed(hosts, allowed_hosts->count, pd_str_c(url), inline_source);
    free(hosts);
    return covered;
}

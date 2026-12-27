/* AppKit copy: from pam-desktop-s9-win32 backends/win32/shim/core_shim.c (stage 9, commit 5907ac0),
   unchanged. The lead keeps one copy at merge time. */
/*
 * Stand-ins for core functions other stages own (engine font_family from
 * stage 1, i18n from stage 5h), so that the backend builds and its tests run
 * on their own. Drop this file when those land; the signatures are the ones
 * of include/backend_assumed.h. Each function mirrors its Rust original;
 * i18n is English only here (the core picks the language).
 *
 * Copied from backends/gtk/shim/core_shim.c (stage 6) for the Win32 backend,
 * with the pam_desktop_pixels parts under PAM_DESKTOP_NO_PIXELS (Win32 only
 * calls backdrop_fill). The lead keeps one copy at merge time.
 */
#include "../include/backend_assumed.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* font_family.rs Family::parse + families. */
void pam_desktop_font_families(const char *list,
                               void (*each)(void *data, pam_desktop_family_kind kind,
                                            const char *name, size_t len),
                               void *data)
{
    const char *p = list;
    for (;;) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        const char *s = p, *e = p + n;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        while (s < e && (*s == '"' || *s == '\'')) s++;
        while (e > s && (e[-1] == '"' || e[-1] == '\'')) e--;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        size_t len = (size_t)(e - s);
        if (len) {
            pam_desktop_family_kind kind = PAM_DESKTOP_FAMILY_NAMED;
            if (len >= 8 && strncmp(s, "asset://", 8) == 0)
                kind = PAM_DESKTOP_FAMILY_ASSET;
            else if ((len == 9 && strncasecmp(s, "system-ui", 9) == 0) ||
                     (len == 6 && strncasecmp(s, "system", 6) == 0) ||
                     (len == 10 && strncasecmp(s, "sans-serif", 10) == 0))
                kind = PAM_DESKTOP_FAMILY_SYSTEM_UI;
            else if (len == 9 && strncasecmp(s, "monospace", 9) == 0)
                kind = PAM_DESKTOP_FAMILY_MONOSPACE;
            else if (len == 5 && strncasecmp(s, "serif", 5) == 0)
                kind = PAM_DESKTOP_FAMILY_SERIF;
            each(data, kind, s, len);
        }
        if (!end)
            break;
        p = end + 1;
    }
}

/* i18n.rs, English. */
static const char *const ENGLISH[] = {
    "OK", "Search", "Open link", "Copy", "Copy text", "Copy file", "Copy files",
    "Send by e-mail…", "Open with…", "Show in folder", "Something went wrong",
    "The app hit an unexpected problem. Try again to continue.", "Try again", "About", "About {app}", "Hide",
    "Hide {app}", "Hide Others", "Show All", "Quit", "Quit {app}", "Undo", "Redo", "Cut", "Paste",
    "Select All", "Minimize", "Zoom", "Enter Full Screen", "Close", "Window", "Edit", "Services",
    "Settings…",
};

const char *pam_desktop_i18n_text(pam_desktop_text_id text)
{
    return (size_t)text < sizeof ENGLISH / sizeof *ENGLISH ? ENGLISH[text] : "";
}

char *pam_desktop_i18n_menu_label(const char *label, int8_t role_or_unset, const char *app)
{
    bool blank = true;
    for (const char *p = label; *p; p++)
        if (!isspace((unsigned char)*p))
            blank = false;
    if (role_or_unset < 0 || !blank)
        return strdup(label);
    pam_desktop_menu_role role = (pam_desktop_menu_role)role_or_unset;
    static const pam_desktop_text_id PLAIN[] = {
        PAM_DESKTOP_TEXT_QUIT, PAM_DESKTOP_TEXT_ABOUT, PAM_DESKTOP_TEXT_SETTINGS,
        PAM_DESKTOP_TEXT_UNDO, PAM_DESKTOP_TEXT_REDO, PAM_DESKTOP_TEXT_CUT, PAM_DESKTOP_TEXT_COPY,
        PAM_DESKTOP_TEXT_PASTE, PAM_DESKTOP_TEXT_SELECT_ALL, PAM_DESKTOP_TEXT_MINIMIZE,
        PAM_DESKTOP_TEXT_ZOOM, PAM_DESKTOP_TEXT_ENTER_FULL_SCREEN, PAM_DESKTOP_TEXT_CLOSE,
        PAM_DESKTOP_TEXT_HIDE, PAM_DESKTOP_TEXT_HIDE_OTHERS, PAM_DESKTOP_TEXT_SHOW_ALL,
    };
    pam_desktop_text_id with_app = role == PAM_DESKTOP_MENU_ROLE_QUIT    ? PAM_DESKTOP_TEXT_QUIT_APP
                                   : role == PAM_DESKTOP_MENU_ROLE_ABOUT ? PAM_DESKTOP_TEXT_ABOUT_APP
                                   : role == PAM_DESKTOP_MENU_ROLE_HIDE  ? PAM_DESKTOP_TEXT_HIDE_APP
                                                                         : (pam_desktop_text_id)-1;
    if ((int)with_app >= 0 && app && *app) {
        const char *pattern = pam_desktop_i18n_text(with_app);
        const char *at = strstr(pattern, "{app}");
        size_t total = strlen(pattern) - 5 + strlen(app) + 1;
        char *out = malloc(total);
        size_t head = (size_t)(at - pattern);
        memcpy(out, pattern, head);
        strcpy(out + head, app);
        strcat(out, at + 5);
        return out;
    }
    return strdup(pam_desktop_i18n_text(PLAIN[role]));
}

/* text.rs InlineBox, spacers, SpacerMap. */
float pam_desktop_inline_box_edge_above(const pam_desktop_inline_box *b)
{
    return b->inline_block ? b->padding[0] + b->border[0] : 0.0f;
}

float pam_desktop_inline_box_edge_below(const pam_desktop_inline_box *b)
{
    return b->inline_block ? b->padding[2] + b->border[2] : 0.0f;
}

float pam_desktop_inline_box_line_box_height(const pam_desktop_inline_box *b)
{
    return b->line_height > 0.0f
               ? b->line_height + pam_desktop_inline_box_edge_above(b) + pam_desktop_inline_box_edge_below(b)
               : 0.0f;
}

float pam_desktop_inline_box_leading(const pam_desktop_inline_box *b) { return b->padding[3] + b->border[3]; }
float pam_desktop_inline_box_trailing(const pam_desktop_inline_box *b) { return b->padding[1] + b->border[1]; }

/* The sort key (run, opens, nesting) of TextBlock::spacers. */
static int spacer_order(const pam_desktop_spacer *a, const pam_desktop_spacer *b)
{
    if (a->run != b->run)
        return a->run < b->run ? -1 : 1;
    bool a_opens = a->character == PAM_DESKTOP_SPACER_OPEN, b_opens = b->character == PAM_DESKTOP_SPACER_OPEN;
    if (a_opens != b_opens)
        return a_opens ? 1 : -1;
    long a_nesting = a_opens ? (long)a->box_index : -(long)a->box_index;
    long b_nesting = b_opens ? (long)b->box_index : -(long)b->box_index;
    return (a_nesting > b_nesting) - (a_nesting < b_nesting);
}

size_t pam_desktop_text_block_spacers(const pam_desktop_text_block *block, pam_desktop_spacer *out)
{
    size_t n = 0;
    for (size_t i = 0; i < block->box_count; i++) {
        const pam_desktop_inline_box *b = &block->boxes[i];
        if (b->run_start >= b->run_end || b->run_end > block->run_count)
            continue;
        out[n++] = (pam_desktop_spacer){b->run_start, PAM_DESKTOP_SPACER_OPEN, pam_desktop_inline_box_leading(b), i};
        out[n++] = (pam_desktop_spacer){b->run_end, PAM_DESKTOP_SPACER_CLOSE, pam_desktop_inline_box_trailing(b), i};
    }
    /* Stable, like Rust's sort_by_key. */
    for (size_t i = 1; i < n; i++) {
        pam_desktop_spacer item = out[i];
        size_t j = i;
        while (j > 0 && spacer_order(&out[j - 1], &item) > 0) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = item;
    }
    return n;
}

static uint32_t utf16_len(pam_desktop_str text)
{
    uint32_t units = 0;
    for (size_t i = 0; i < text.len;) {
        unsigned char c = (unsigned char)text.ptr[i];
        size_t width = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        units += width == 4 ? 2 : 1;
        i += width;
    }
    return units;
}

pam_desktop_spacer_map pam_desktop_text_block_spacer_map(const pam_desktop_text_block *block)
{
    pam_desktop_spacer_map map = {NULL, 0};
    if (block->box_count == 0)
        return map;
    uint32_t *starts = malloc((block->run_count + 1) * sizeof *starts);
    uint32_t offset = 0;
    for (size_t i = 0; i < block->run_count; i++) {
        starts[i] = offset;
        offset += utf16_len(block->runs[i].text);
    }
    starts[block->run_count] = offset;
    pam_desktop_spacer *spacers = malloc((block->box_count * 2 + 1) * sizeof *spacers);
    size_t n = pam_desktop_text_block_spacers(block, spacers);
    map.offsets = malloc((n + 1) * sizeof *map.offsets);
    for (size_t i = 0; i < n; i++)
        map.offsets[i] = starts[spacers[i].run];
    map.count = n;
    free(spacers);
    free(starts);
    return map;
}

void pam_desktop_spacer_map_free(pam_desktop_spacer_map *map)
{
    free(map->offsets);
    map->offsets = NULL;
    map->count = 0;
}

uint32_t pam_desktop_spacer_map_layout_index(const pam_desktop_spacer_map *map, uint32_t offset, bool after)
{
    size_t before = 0;
    while (before < map->count &&
           (map->offsets[before] < offset || (after && map->offsets[before] == offset)))
        before++;
    return offset + (uint32_t)before;
}

uint32_t pam_desktop_spacer_map_paragraph_index(const pam_desktop_spacer_map *map, uint32_t layout)
{
    size_t before = 0;
    while (before < map->count && map->offsets[before] + (uint32_t)before < layout)
        before++;
    return layout - (uint32_t)before;
}

/* color.rs */
static float unit(uint8_t channel) { return (float)channel / 255.0f; }

static uint8_t to_u8(float v)
{
    if (v != v || v <= 0.0f)
        return 0;
    return v >= 255.0f ? 255 : (uint8_t)v;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

pam_desktop_color pam_desktop_color_lerp(pam_desktop_color from, pam_desktop_color to, float t)
{
    t = clampf(t, 0.0f, 1.0f);
    float a0 = unit(from.a), a1 = unit(to.a);
    float alpha = a0 + (a1 - a0) * t;
    if (alpha <= FLT_EPSILON)
        return (pam_desktop_color){0, 0, 0, 0};
#define CHANNEL(c0, c1) to_u8(roundf(clampf((unit(c0) * a0 + (unit(c1) * a1 - unit(c0) * a0) * t) / alpha, 0.0f, 1.0f) * 255.0f))
    pam_desktop_color out = {CHANNEL(from.r, to.r), CHANNEL(from.g, to.g), CHANNEL(from.b, to.b),
                             to_u8(roundf(alpha * 255.0f))};
#undef CHANNEL
    return out;
}

pam_desktop_color pam_desktop_color_with_alpha(pam_desktop_color color, float alpha)
{
    color.a = to_u8(roundf((float)color.a * clampf(alpha, 0.0f, 1.0f)));
    return color;
}

/* style.rs */
pam_desktop_radii pam_desktop_radii_clamped(pam_desktop_radii radii, pam_desktop_size size)
{
    float factor = 1.0f;
#define LIMIT(extent, sum)                                                                   \
    do {                                                                                     \
        float e_ = (extent), s_ = (sum);                                                     \
        if (s_ > e_ && s_ > 0.0f)                                                            \
            factor = fminf(factor, e_ / s_);                                                 \
    } while (0)
    LIMIT(size.width, radii.top_left + radii.top_right);
    LIMIT(size.width, radii.bottom_left + radii.bottom_right);
    LIMIT(size.height, radii.top_left + radii.bottom_left);
    LIMIT(size.height, radii.top_right + radii.bottom_right);
#undef LIMIT
    factor = fmaxf(factor, 0.0f);
    return (pam_desktop_radii){radii.top_left * factor, radii.top_right * factor, radii.bottom_right * factor,
                               radii.bottom_left * factor};
}

static float grow(float radius, float amount)
{
    return radius <= 0.0f && amount > 0.0f ? 0.0f : fmaxf(radius + amount, 0.0f);
}

pam_desktop_radii pam_desktop_radii_outset(pam_desktop_radii radii, float amount)
{
    return (pam_desktop_radii){grow(radii.top_left, amount), grow(radii.top_right, amount),
                               grow(radii.bottom_right, amount), grow(radii.bottom_left, amount)};
}

bool pam_desktop_gradient_line(const pam_desktop_gradient *gradient, pam_desktop_size size,
                               pam_desktop_point *start, pam_desktop_point *end)
{
    switch (gradient->shape) {
    case PAM_DESKTOP_GRADIENT_LINEAR: {
        float radians = gradient->angle * ((float)M_PI / 180.0f);
        float sine = sinf(radians), cosine = cosf(radians);
        float half = fabsf(size.width * sine) / 2.0f + fabsf(size.height * cosine) / 2.0f;
        float cx = size.width / 2.0f, cy = size.height / 2.0f;
        *start = (pam_desktop_point){cx - sine * half, cy + cosine * half};
        *end = (pam_desktop_point){cx + sine * half, cy - cosine * half};
        return true;
    }
    case PAM_DESKTOP_GRADIENT_LINEAR_POINTS:
        *start = (pam_desktop_point){gradient->start.x * size.width, gradient->start.y * size.height};
        *end = (pam_desktop_point){gradient->end.x * size.width, gradient->end.y * size.height};
        return true;
    default:
        return false;
    }
}

bool pam_desktop_gradient_radii(const pam_desktop_gradient *gradient, pam_desktop_size size,
                                float *horizontal_out, float *vertical_out)
{
    if (gradient->shape != PAM_DESKTOP_GRADIENT_RADIAL)
        return false;
    float cx = gradient->center.x * size.width, cy = gradient->center.y * size.height;
    float left = fabsf(cx), right = fabsf(size.width - cx);
    float top = fabsf(cy), bottom = fabsf(size.height - cy);
    float near_x = fminf(left, right), far_x = fmaxf(left, right);
    float near_y = fminf(top, bottom), far_y = fmaxf(top, bottom);
    float horizontal, vertical;
    bool circle = gradient->circle;
    switch (gradient->extent) {
    case PAM_DESKTOP_RADIAL_EXPLICIT: {
        float x = gradient->explicit_horizontal_fraction ? gradient->explicit_horizontal * size.width
                                                         : gradient->explicit_horizontal;
        horizontal = x;
        vertical = circle ? x
                          : (gradient->explicit_vertical_fraction ? gradient->explicit_vertical * size.height
                                                                  : gradient->explicit_vertical);
        break;
    }
    case PAM_DESKTOP_RADIAL_CLOSEST_SIDE:
        if (circle)
            horizontal = vertical = fminf(near_x, near_y);
        else
            horizontal = near_x, vertical = near_y;
        break;
    case PAM_DESKTOP_RADIAL_FARTHEST_SIDE:
        if (circle)
            horizontal = vertical = fmaxf(far_x, far_y);
        else
            horizontal = far_x, vertical = far_y;
        break;
    case PAM_DESKTOP_RADIAL_CLOSEST_CORNER:
        if (circle)
            horizontal = vertical = hypotf(near_x, near_y);
        else
            horizontal = near_x * (float)M_SQRT2, vertical = near_y * (float)M_SQRT2;
        break;
    default: /* FARTHEST_CORNER */
        if (circle)
            horizontal = vertical = hypotf(far_x, far_y);
        else
            horizontal = far_x * (float)M_SQRT2, vertical = far_y * (float)M_SQRT2;
        break;
    }
    *horizontal_out = fmaxf(horizontal, 1.0f);
    *vertical_out = fmaxf(vertical, 1.0f);
    return true;
}

pam_desktop_color pam_desktop_gradient_color_at(const pam_desktop_gradient *gradient, float offset)
{
    if (gradient->stop_count == 0)
        return (pam_desktop_color){0, 0, 0, 0};
    const pam_desktop_gradient_stop *stops = gradient->stops;
    if (offset <= stops[0].offset)
        return stops[0].color;
    for (size_t i = 0; i + 1 < gradient->stop_count; i++) {
        if (offset <= stops[i + 1].offset) {
            float span = stops[i + 1].offset - stops[i].offset;
            float t = span > 0.0f ? (offset - stops[i].offset) / span : 1.0f;
            return pam_desktop_color_lerp(stops[i].color, stops[i + 1].color, t);
        }
    }
    return stops[gradient->stop_count - 1].color;
}

pam_desktop_rect pam_desktop_shadow_bounds(const pam_desktop_shadow *shadow, pam_desktop_rect rect)
{
    float amount = fmaxf(shadow->spread, 0.0f) + shadow->blur * 2.0f;
    return (pam_desktop_rect){rect.x + shadow->offset.x - amount, rect.y + shadow->offset.y - amount,
                              fmaxf(rect.width + amount * 2.0f, 0.0f), fmaxf(rect.height + amount * 2.0f, 0.0f)};
}

/* backdrop.rs, over the C pam_desktop_pixels of stage 2. */
#ifndef PAM_DESKTOP_NO_PIXELS
#include "pam_desktop_pixels.h"

pam_desktop_color pam_desktop_backdrop_skia_over(pam_desktop_color source, pam_desktop_color under)
{
    uint32_t alpha = source.a;
#define CHANNEL(s, d) pam_desktop_pixels_over_channel(((uint32_t)(s) * alpha + 127) / 255, alpha, (d))
    pam_desktop_color out = {CHANNEL(source.r, under.r), CHANNEL(source.g, under.g), CHANNEL(source.b, under.b), 255};
#undef CHANNEL
    return out;
}

#endif

bool pam_desktop_backdrop_fill(const pam_desktop_decoration *decoration, pam_desktop_color *fill)
{
    pam_desktop_color background = decoration->background;
    if (decoration->backdrop_blur > 0.0f && background.a > 0 && background.a < 255 && decoration->gradient_count == 0) {
        *fill = background;
        return true;
    }
    return false;
}

#ifndef PAM_DESKTOP_NO_PIXELS
void pam_desktop_backdrop_composite(uint8_t *pixels, size_t width, size_t height, size_t stride, float sigma,
                                    const pam_desktop_color *fill, const pam_desktop_backdrop_box *boxes,
                                    size_t box_count, float scale)
{
    pam_desktop_pixels_painted_box *painted = calloc(box_count + 1, sizeof *painted);
    for (size_t i = 0; i < box_count; i++) {
        const pam_desktop_backdrop_box *b = &boxes[i];
        pam_desktop_pixels_painted_box *p = &painted[i];
        p->rect[0] = b->rect.x * scale;
        p->rect[1] = b->rect.y * scale;
        p->rect[2] = (b->rect.x + b->rect.width) * scale;
        p->rect[3] = (b->rect.y + b->rect.height) * scale;
        p->radii[0] = b->radii.top_left * scale;
        p->radii[1] = b->radii.top_right * scale;
        p->radii[2] = b->radii.bottom_right * scale;
        p->radii[3] = b->radii.bottom_left * scale;
        if (b->has_shadow && !b->shadow.inset) {
            p->has_shadow = 1;
            p->shadow.offset[0] = b->shadow.offset.x * scale;
            p->shadow.offset[1] = b->shadow.offset.y * scale;
            p->shadow.blur = b->shadow.blur * scale;
            p->shadow.spread = b->shadow.spread * scale;
            p->shadow.color[0] = b->shadow.color.r;
            p->shadow.color[1] = b->shadow.color.g;
            p->shadow.color[2] = b->shadow.color.b;
            p->shadow.color[3] = b->shadow.color.a;
        }
        if (b->has_fill) {
            p->has_fill = 1;
            p->fill[0] = b->fill.r;
            p->fill[1] = b->fill.g;
            p->fill[2] = b->fill.b;
            p->fill[3] = b->fill.a;
        }
        if (b->has_clip) {
            p->has_clip = 1;
            p->clip[0] = b->clip.x * scale;
            p->clip[1] = b->clip.y * scale;
            p->clip[2] = (b->clip.x + b->clip.width) * scale;
            p->clip[3] = (b->clip.y + b->clip.height) * scale;
        }
    }
    uint8_t rgba[4];
    if (fill) {
        rgba[0] = fill->r;
        rgba[1] = fill->g;
        rgba[2] = fill->b;
        rgba[3] = fill->a;
    }
    size_t length = height ? stride * (height - 1) + width * 4 : 0;
    pam_desktop_pixels_composite(pixels, length, width, height, stride, sigma, fill ? rgba : NULL, painted,
                                 box_count);
    free(painted);
}

#endif /* PAM_DESKTOP_NO_PIXELS */

/* ---- webview.rs ------------------------------------------------------------ */

const char PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT[] =
    "(function(){if(window.PamNative)return;var post=function(value){__PAM_POST__(String(value));};var "
    "bridge=Object.freeze({postMessage:post});window.PamNative=bridge;window.ReactNativeWebView=bridge;})();";

/* `host_of`: the lower-cased host of a URL, without credentials or port
   (malloc'ed, NULL for none). `url` is already lower-cased. */
static char *host_of(const char *url)
{
    const char *rest = strstr(url, "://");
    if (!rest)
        return NULL;
    rest += 3;
    size_t authority_len = strcspn(rest, "/?#");
    const char *authority = rest;
    const char *at = NULL;
    for (size_t i = 0; i < authority_len; i++)
        if (authority[i] == '@')
            at = authority + i;
    const char *host = at ? at + 1 : authority;
    size_t host_len = (size_t)(authority + authority_len - host);
    if (host_len && host[0] == '[') {
        host++;
        host_len--;
        const char *close = memchr(host, ']', host_len);
        if (close)
            host_len = (size_t)(close - host);
    } else {
        const char *colon = memchr(host, ':', host_len);
        if (colon)
            host_len = (size_t)(colon - host);
    }
    if (!host_len)
        return NULL;
    char *copy = malloc(host_len + 1);
    for (size_t i = 0; i < host_len; i++)
        copy[i] = (char)((host[i] >= 'A' && host[i] <= 'Z') ? host[i] + 32 : host[i]);
    copy[host_len] = 0;
    return copy;
}

bool pam_desktop_webview_navigation_allowed(const pam_desktop_str_list *allowed_hosts, const char *url)
{
    if (allowed_hosts->count == 0)
        return true;
    /* trim (Unicode whitespace approximated by ASCII) and ASCII lower-case. */
    while (*url == ' ' || (*url >= '\t' && *url <= '\r'))
        url++;
    size_t len = strlen(url);
    while (len && (url[len - 1] == ' ' || (url[len - 1] >= '\t' && url[len - 1] <= '\r')))
        len--;
    char *lower = malloc(len + 1);
    for (size_t i = 0; i < len; i++)
        lower[i] = (char)((url[i] >= 'A' && url[i] <= 'Z') ? url[i] + 32 : url[i]);
    lower[len] = 0;
    bool allowed = strncmp(lower, "about:", 6) == 0 || strncmp(lower, "data:", 5) == 0;
    if (!allowed) {
        /* blob: passes as the page that made it; no other scheme passes. */
        const char *web = strncmp(lower, "blob:", 5) == 0 ? lower + 5 : lower;
        bool http = strncmp(web, "http://", 7) == 0 || strncmp(web, "https://", 8) == 0;
        char *host = http ? host_of(web) : NULL;
        for (size_t i = 0; host && i < allowed_hosts->count && !allowed; i++)
            allowed = strlen(host) == allowed_hosts->items[i].len &&
                      memcmp(host, allowed_hosts->items[i].ptr, allowed_hosts->items[i].len) == 0;
        free(host);
    }
    free(lower);
    return allowed;
}

/* `inline_page`: pd_webview_inline_page, the about:blank inline HTML loads on. */
static bool inline_page(const char *url)
{
    static const char blank[] = "about:blank";
    for (size_t i = 0; i < sizeof blank - 1; i++)
        if (((url[i] >= 'A' && url[i] <= 'Z') ? url[i] + 32 : url[i]) != blank[i])
            return false;
    const char *rest = url + sizeof blank - 1;
    if (*rest == '#' || *rest == '?')
        return true;
    while (*rest == ' ' || (*rest >= '\t' && *rest <= '\r'))
        rest++;
    return *rest == 0;
}

/* `page_covered`: the rule of pd_webview_message_allowed. Only http(s) pages
   with a host have an origin; any other page (about:, data:, blob:, file:)
   is covered only when the view shows inline HTML and the page is that
   inline document (about:blank). */
bool pam_desktop_webview_page_covered(const pam_desktop_str_list *allowed_hosts, const char *url, bool inline_source)
{
    if (allowed_hosts->count == 0)
        return true;
    while (*url == ' ' || (*url >= '\t' && *url <= '\r'))
        url++;
    char scheme[9] = {0};
    for (size_t i = 0; i < 8 && url[i]; i++)
        scheme[i] = (char)((url[i] >= 'A' && url[i] <= 'Z') ? url[i] + 32 : url[i]);
    bool web = strncmp(scheme, "http://", 7) == 0 || strncmp(scheme, "https://", 8) == 0;
    if (web) {
        char *host = host_of(url);
        web = host != NULL;
        free(host);
    }
    if (!web)
        return inline_source && inline_page(url);
    return pam_desktop_webview_navigation_allowed(allowed_hosts, url);
}

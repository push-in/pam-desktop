/* Borrowed `pam_desktop_*` views (stage 3's backend ABI) of the core's own
 * values, built right before a backend call. Anything the view needs beyond
 * the source value (arrays of runs, NUL-terminated copies) lives in an arena
 * the caller frees after the call. */
#ifndef PD_BACKEND_VIEW_H
#define PD_BACKEND_VIEW_H

#include "pam_desktop_backend.h"
#include "pd_accessibility.h"
#include "pd_base.h"
#include "pd_geometry.h"
#include "pd_scene.h"
#include "pd_style.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_view_arena {
    void **blocks;
    size_t len, cap;
} pd_view_arena;

void *pd_view_arena_alloc(pd_view_arena *arena, size_t size);
void pd_view_arena_free(pd_view_arena *arena);

/* NUL-terminated as the ABI requires (copied into the arena when needed). */
pam_desktop_str pd_view_str(pd_view_arena *arena, pd_str text);

static inline pam_desktop_color pd_view_color(pd_color c) {
    pam_desktop_color out = {c.r, c.g, c.b, c.a};
    return out;
}
static inline pam_desktop_point pd_view_point(pd_point p) {
    pam_desktop_point out = {p.x, p.y};
    return out;
}
static inline pam_desktop_size pd_view_size(pd_size s) {
    pam_desktop_size out = {s.width, s.height};
    return out;
}
static inline pam_desktop_rect pd_view_rect(pd_rect r) {
    pam_desktop_rect out = {r.x, r.y, r.width, r.height};
    return out;
}
static inline pam_desktop_insets pd_view_insets(pd_insets i) {
    pam_desktop_insets out = {i.left, i.top, i.right, i.bottom};
    return out;
}
static inline pam_desktop_affine pd_view_affine(pd_affine t) {
    pam_desktop_affine out = {t.a, t.b, t.c, t.d, t.tx, t.ty};
    return out;
}
static inline pam_desktop_layer_state pd_view_layer(pd_layer_state layer) {
    pam_desktop_layer_state out = {layer.opacity, pd_view_affine(layer.transform), layer.visible};
    return out;
}

void pd_view_decoration(pd_view_arena *arena, const pd_decoration *decoration, pam_desktop_decoration *out);
void pd_view_text_block(pd_view_arena *arena, const pd_text_block *block, pam_desktop_text_block *out);
void pd_view_text_content(pd_view_arena *arena, const pd_text_content *content, pam_desktop_text_content *out);
void pd_view_accessibility(pd_view_arena *arena, const pd_accessibility *a, pam_desktop_accessibility *out);

#ifdef __cplusplus
}
#endif

#endif

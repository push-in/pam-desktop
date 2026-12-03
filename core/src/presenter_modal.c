/* presenter/modal.rs: `Modal` and bottom sheets, presented above the window
 * content.
 *
 * A modal node covers the whole window. The host adds a backdrop behind its
 * content, animates the entrance and exit, and closes it optimistically on
 * Escape, a system back request or a backdrop click before telling PHP. */
#include <stdlib.h>

#include "pd_presenter.h"
#include "pd_wiremap.h"

#define PRESENTATION_FULL_SCREEN 1
#define PRESENTATION_SHEET 3
/* A window layer (the toast stack): above every other modal, no backdrop,
 * never closed by Escape or the backdrop, presses outside its content pass
 * through. */
#define PRESENTATION_OVERLAY 4

#define ANIMATION_NONE 1
#define ANIMATION_SLIDE 2
#define ANIMATION_FADE 3
#define ANIMATION_SLIDE_FADE 4

#define DEFAULT_BACKDROP 0x52000000
#define HANDLE_COLOR 0x70787880

/* The grab area at the top of a sheet. */
#define SHEET_GRIP 48.0f
#define SHEET_DRAG_SLOP 4.0f
#define SHEET_SETTLE_MS 180

typedef enum phase { PHASE_HIDDEN = 0, PHASE_ENTERING, PHASE_SHOWN, PHASE_EXITING } phase;

typedef struct pd_modal {
    phase phase;
    bool has_backdrop;
    pd_node_id backdrop;
    bool has_handle;
    pd_node_id handle;
    /* `Visible` flipped (or the node appeared) in the commit being applied. */
    bool sync;
    bool restyle;
    /* Animation style in use for the running entrance or exit. */
    int64_t animation;
    bool sheet;
    bool overlay;
    /* The dialog box whose outer shadow the backdrop composites. */
    bool has_shadow_box;
    pd_node_id shadow_box;
    /* Boxes inside it whose fills the backdrop composites too. */
    pd_id_vec inner_fills;
} pd_modal;

typedef pd_modal modal_t;

/* A box with its node (`(NodeId, BackdropBox)`). */
typedef struct painted_box {
    pd_node_id node;
    pd_backdrop_box box;
} painted_box;

typedef struct painted_boxes {
    painted_box *items;
    size_t len, cap;
} painted_boxes;

static pd_owner backdrop_owner(pd_node_id id) { return pd_owner_make(PD_OWNER_MODAL_BACKDROP, id, 0); }
static pd_owner content_owner(pd_node_id id) { return pd_owner_make(PD_OWNER_MODAL_CONTENT, id, 0); }
static pd_owner sheet_owner(pd_node_id id) { return pd_owner_make(PD_OWNER_SHEET_DRAG, id, 0); }

static void ids_push(pd_id_vec *v, pd_node_id id) { PD_VEC_PUSH(v->items, v->len, v->cap, id); }
static bool ids_contains(const pd_id_vec *v, pd_node_id id) {
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] == id) {
            return true;
        }
    }
    return false;
}
static void ids_retain_not(pd_id_vec *v, pd_node_id id) {
    size_t kept = 0;
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] != id) {
            v->items[kept++] = v->items[i];
        }
    }
    v->len = kept;
}

void pd_modals_init(pd_modals *self) {
    memset(self, 0, sizeof *self);
    pd_idmap_init(&self->modals, sizeof(modal_t));
}

void pd_modals_free(pd_modals *self) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->modals, &position, &key, &value)) {
        free(((modal_t *)value)->inner_fills.items);
    }
    pd_idmap_free(&self->modals);
    free(self->stack.items);
}

/* `BottomSheetSnapPoints`: a count and that many fractions of the surface. */
float *pd_modal_snap_points(const uint8_t *bytes, size_t length, bool present, size_t *count) {
    if (!present || length < 2) {
        float *defaults = pd_xmalloc(2 * sizeof(float));
        defaults[0] = 0.5f;
        defaults[1] = 0.9f;
        *count = 2;
        return defaults;
    }
    size_t wanted = (size_t)(bytes[0] | (bytes[1] << 8));
    if (wanted > 16) {
        wanted = 16;
    }
    size_t chunks = (length - 2) / 8;
    float *snaps = pd_xmalloc(sizeof(float) * 17);
    size_t n = 0;
    for (size_t i = 0; i < chunks && i < wanted; i++) {
        uint64_t bits = 0;
        for (int b = 7; b >= 0; b--) {
            bits = (bits << 8) | bytes[2 + i * 8 + (size_t)b];
        }
        float snap = (float)pd_f64_from_bits(bits);
        if (isfinite(snap) && snap > 0.0f && snap <= 1.0f) {
            snaps[n++] = snap;
        }
    }
    *count = n;
    if (n == 0) {
        free(snaps);
        return NULL;
    }
    return snaps;
}

/* Kinds that paint nothing of their own with a plain decoration. */
static bool is_container(uint8_t kind) {
    switch (kind) {
    case PD_KIND_VIEW:
    case PD_KIND_COLUMN:
    case PD_KIND_ROW:
    case PD_KIND_SCROLL:
    case PD_KIND_PRESSABLE:
    case PD_KIND_SAFE_AREA_VIEW:
    case PD_KIND_KEYBOARD_AVOIDING_VIEW:
    case PD_KIND_SPACER: return true;
    default: return false;
    }
}

/* Kinds that scroll (and clip) their content. */
static bool is_scroller(uint8_t kind) {
    return kind == PD_KIND_SCROLL || kind == PD_KIND_VIRTUAL_LIST || kind == PD_KIND_LIST ||
           kind == PD_KIND_SECTION_LIST;
}

static bool nonzero_z(pd_props props) {
    int64_t z;
    return pd_props_integer(props, PD_KEY_Z_INDEX, &z) && z != 0;
}

/* The first box painted in the modal content `content`, when it has an
 * outer shadow that falls straight on the backdrop (`backdrop`: the
 * backdrop's frame): only empty containers (no fill, border, transform,
 * opacity, scroll offset or z-index; clips no smaller than the backdrop) are
 * painted before it. Its shadow in the backdrop's coordinates. */
static bool shadow_box(const pd_ctx *ctx, pd_node_id content, pd_rect backdrop, painted_box *out) {
    pd_id_vec stack = {NULL, 0, 0};
    ids_push(&stack, content);
    size_t visited = 0;
    bool found = false;
    while (stack.len > 0) {
        pd_node_id id = stack.items[--stack.len];
        visited++;
        if (visited > 256) {
            break;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            break;
        }
        if (!node->layer.visible) {
            continue;
        }
        pd_props props = pd_scene_node_props(node);
        if (node->layer.opacity < 0.999f || !pd_affine_is_identity(&node->layer.transform) || nonzero_z(props)) {
            break;
        }
        /* The node's own paint (the overlay that moves it is ignored). */
        pd_decoration decoration = pd_decoration_resolve(node->kind, props);
        bool has_shadow = false;
        pd_shadow shadow;
        if (decoration.shadow_count == 1 && !decoration.shadows[0].inset) {
            has_shadow = true;
            shadow = decoration.shadows[0];
        } else if (decoration.shadow_count != 0) {
            pd_decoration_free(&decoration);
            break;
        }
        bool has_fill =
            decoration.background.a > 0 && decoration.background.a < 255 && decoration.gradient_count == 0;
        if (has_shadow || has_fill) {
            memset(out, 0, sizeof *out);
            out->node = id;
            out->box.rect = pd_rect_new(node->frame.x - backdrop.x, node->frame.y - backdrop.y, node->frame.width,
                                        node->frame.height);
            out->box.radii = decoration.radii;
            out->box.has_shadow = has_shadow;
            if (has_shadow) {
                out->box.shadow = shadow;
            }
            if (has_fill) {
                out->box.fill = pd_opt_color_some(decoration.background);
            }
            out->box.has_clip = false;
            pd_decoration_free(&decoration);
            found = true;
            break;
        }
        bool clips = decoration.clip;
        decoration.clip = false;
        bool plain = pd_decoration_is_plain(&decoration);
        pd_decoration_free(&decoration);
        if (!is_container(node->kind) || !plain) {
            break;
        }
        if (clips) {
            pd_rect cut;
            if (!pd_rect_intersect(node->frame, backdrop, &cut) || !pd_rect_eq(cut, backdrop)) {
                break;
            }
        }
        if (node->kind == PD_KIND_SCROLL && !pd_point_eq(pd_scene_scroll_offset(ctx->scene, id), PD_POINT_ZERO)) {
            break;
        }
        for (size_t i = node->children.len; i > 0; i--) {
            ids_push(&stack, node->children.items[i - 1]);
        }
    }
    free(stack.items);
    return found;
}

typedef struct fill_entry {
    pd_node_id id;
    bool has_clip;
    pd_rect clip;
} fill_entry;

/* Boxes inside the dialog box `dialog` whose translucent plain fills
 * Chromium blends into the dialog's layer: reached through boxes that are
 * empty or themselves such fills (an opaque, gradient or shadowed box, an own
 * layer, opacity, transform, z-index or a scrolled view leaves its subtree to
 * the backend), each cut to its clipping ancestors. */
static void inner_fills(const pd_ctx *ctx, pd_node_id dialog, pd_rect backdrop, painted_boxes *found) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, dialog);
    if (!node) {
        return;
    }
#define LOCAL(r) pd_rect_new((r).x - backdrop.x, (r).y - backdrop.y, (r).width, (r).height)
    pd_decoration own = pd_decoration_resolve(node->kind, pd_scene_node_props(node));
    bool has_clip = own.clip;
    pd_rect clip = has_clip ? LOCAL(node->frame) : PD_RECT_ZERO;
    pd_decoration_free(&own);
    fill_entry *stack = NULL;
    size_t len = 0, cap = 0;
    for (size_t i = node->children.len; i > 0; i--) {
        fill_entry entry = {node->children.items[i - 1], has_clip, clip};
        PD_VEC_PUSH(stack, len, cap, entry);
    }
    size_t visited = 0;
    while (len > 0) {
        fill_entry entry = stack[--len];
        visited++;
        if (visited > 512 || found->len >= 64) {
            break;
        }
        const pd_scene_node *child = pd_scene_node_get(ctx->scene, entry.id);
        if (!child) {
            continue;
        }
        pd_props props = pd_scene_node_props(child);
        pd_str styles;
        if (!child->layer.visible || child->layer.opacity < 0.999f ||
            !pd_affine_is_identity(&child->layer.transform) || nonzero_z(props) ||
            pd_props_flag_or(props, PD_KEY_COMPOSITED_LAYER, false) ||
            (is_scroller(child->kind) &&
             !pd_point_eq(pd_scene_scroll_offset(ctx->scene, entry.id), PD_POINT_ZERO)) ||
            /* Hover, focus and press restyle these boxes later. */
            child->kind == PD_KIND_PRESSABLE || child->kind == PD_KIND_BUTTON ||
            (pd_props_text(props, PD_KEY_NATIVE_STATE_STYLES, &styles) && styles.len > 0)) {
            continue;
        }
        pd_decoration decoration = pd_decoration_resolve(child->kind, props);
        pd_color background = decoration.background;
        if (decoration.shadow_count != 0 || decoration.gradient_count != 0 || background.a == 255) {
            pd_decoration_free(&decoration);
            continue;
        }
        pd_rect frame = LOCAL(child->frame);
        if (background.a > 0) {
            painted_box box;
            memset(&box, 0, sizeof box);
            box.node = entry.id;
            box.box.rect = frame;
            box.box.radii = decoration.radii;
            box.box.fill = pd_opt_color_some(background);
            box.box.has_clip = entry.has_clip;
            box.box.clip = entry.has_clip ? entry.clip : PD_RECT_ZERO;
            PD_VEC_PUSH(found->items, found->len, found->cap, box);
        }
        bool clips = decoration.clip || is_scroller(child->kind);
        pd_decoration_free(&decoration);
        bool inner_has = entry.has_clip;
        pd_rect inner_clip = entry.clip;
        if (clips) {
            inner_has = true;
            if (entry.has_clip) {
                if (!pd_rect_intersect(entry.clip, frame, &inner_clip)) {
                    inner_clip = PD_RECT_ZERO;
                }
            } else {
                inner_clip = frame;
            }
        }
        for (size_t i = child->children.len; i > 0; i--) {
            fill_entry next = {child->children.items[i - 1], inner_has, inner_has ? inner_clip : PD_RECT_ZERO};
            PD_VEC_PUSH(stack, len, cap, next);
        }
    }
#undef LOCAL
    free(stack);
}

static bool content_of(const pd_ctx *ctx, pd_node_id modal, pd_node_id *out) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, modal);
    if (!node) {
        return false;
    }
    for (size_t i = 0; i < node->children.len; i++) {
        const pd_scene_node *child = pd_scene_node_get(ctx->scene, node->children.items[i]);
        if (child && !pd_scene_node_is_synthetic(child)) {
            *out = node->children.items[i];
            return true;
        }
    }
    return false;
}

static void style(pd_modals *self, pd_ctx *ctx, pd_node_id id);
static void dismiss(pd_modals *self, pd_ctx *ctx, pd_node_id id);

void pd_modals_on_change(pd_modals *self, pd_ctx *ctx, const pd_change *change) {
    switch (change->kind) {
    case PD_CHANGE_CREATED: {
        if (change->node_kind != PD_KIND_MODAL) {
            return;
        }
        /* A modal marked as a window is shown by the window controller. */
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, change->id);
        if (node && pd_scene_node_handles(node, PD_KEY_WINDOW_SURFACE)) {
            return;
        }
        modal_t modal, previous;
        memset(&modal, 0, sizeof modal);
        modal.phase = PHASE_HIDDEN;
        modal.sync = true;
        modal.animation = ANIMATION_NONE;
        if (pd_idmap_insert(&self->modals, change->id, &modal, &previous)) {
            free(previous.inner_fills.items);
        }
        self->dirty = true;
        break;
    }
    case PD_CHANGE_REMOVED: {
        if (change->node_kind != PD_KIND_MODAL) {
            return;
        }
        /* Unmounting a visible modal closes it without a dismiss event. */
        modal_t removed;
        if (pd_idmap_remove(&self->modals, change->id, &removed)) {
            free(removed.inner_fills.items);
        }
        ids_retain_not(&self->stack, change->id);
        pd_node_id top;
        if (pd_modals_top(self, &top)) {
            modal_t *modal = pd_idmap_get(&self->modals, top);
            if (modal) {
                modal->restyle = true;
                self->dirty = true;
            }
        }
        pd_animator_cancel(ctx->animator, backdrop_owner(change->id), ctx->now_ms, NULL);
        pd_animator_cancel(ctx->animator, content_owner(change->id), ctx->now_ms, NULL);
        break;
    }
    case PD_CHANGE_UPDATED: {
        modal_t *modal = pd_idmap_get(&self->modals, change->id);
        if (!modal) {
            return;
        }
        switch (change->key) {
        case PD_KEY_VISIBLE: modal->sync = true; break;
        case PD_KEY_MODAL_BACKDROP_COLOR:
        case PD_KEY_BACKDROP_BLUR_RADIUS:
        case PD_KEY_MODAL_TRANSPARENT:
        case PD_KEY_MODAL_PRESENTATION:
        case PD_KEY_BOTTOM_SHEET_CORNER_RADIUS:
        case PD_KEY_BOTTOM_SHEET_HANDLE_VISIBLE: modal->restyle = true; break;
        default: return;
        }
        self->dirty = true;
        break;
    }
    case PD_CHANGE_FRAME:
    case PD_CHANGE_CHILDREN: {
        /* The modal or its content moved: chrome follows. */
        pd_node_id id = change->id;
        bool has_modal = false;
        pd_node_id modal_id = 0;
        bool any_shadow = false;
        size_t position = 0;
        uint64_t key;
        void *value;
        while (pd_idmap_next(&self->modals, &position, &key, &value)) {
            if (((modal_t *)value)->has_shadow_box) {
                any_shadow = true;
                break;
            }
        }
        if (pd_idmap_contains(&self->modals, id)) {
            has_modal = true;
            modal_id = id;
        } else if (any_shadow) {
            /* A box deeper in a dialog moved: its shadow may be the one the
             * backdrop composites. */
            pd_node_id current = id;
            for (int i = 0; i < 64; i++) {
                const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
                if (!node) {
                    break;
                }
                pd_node_id parent = node->parent;
                if (pd_idmap_contains(&self->modals, parent)) {
                    has_modal = true;
                    modal_id = parent;
                    break;
                }
                if (parent == current) {
                    break;
                }
                current = parent;
            }
        } else {
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
            if (node && pd_idmap_contains(&self->modals, node->parent)) {
                has_modal = true;
                modal_id = node->parent;
            }
        }
        if (has_modal) {
            modal_t *modal = pd_idmap_get(&self->modals, modal_id);
            if (modal) {
                modal->restyle = true;
                self->dirty = true;
            }
        }
        break;
    }
    default: break;
    }
}

bool pd_modals_top(const pd_modals *self, pd_node_id *out) {
    for (size_t i = self->stack.len; i > 0; i--) {
        pd_node_id id = self->stack.items[i - 1];
        const modal_t *modal = pd_idmap_get(&self->modals, id);
        if (!modal || !modal->overlay) {
            *out = id;
            return true;
        }
    }
    return false;
}

static bool is_overlay(const pd_modals *self, pd_node_id id) {
    const modal_t *modal = pd_idmap_get(&self->modals, id);
    return modal && modal->overlay;
}

/* Presents the stack: window layers stay above the other modals. */
static void publish(pd_modals *self, pd_ctx *ctx) {
    /* `sort_by_key(overlay)`: stable, plain modals first. */
    pd_id_vec sorted = {NULL, 0, 0}, passive = {NULL, 0, 0};
    for (size_t i = 0; i < self->stack.len; i++) {
        if (!is_overlay(self, self->stack.items[i])) {
            ids_push(&sorted, self->stack.items[i]);
        }
    }
    for (size_t i = 0; i < self->stack.len; i++) {
        if (is_overlay(self, self->stack.items[i])) {
            ids_push(&sorted, self->stack.items[i]);
            ids_push(&passive, self->stack.items[i]);
        }
    }
    if (self->stack.len > 0) {
        memcpy(self->stack.items, sorted.items, sizeof(pd_node_id) * self->stack.len);
    }
    pd_scene_set_overlays(ctx->scene, self->stack.items, self->stack.len);
    pd_scene_set_passive_overlays(ctx->scene, passive.items, passive.len);
    free(sorted.items);
    free(passive.items);
    /* Only the topmost dialog's backdrop composites its boxes. */
    if (ctx->scene->environment.backdrop_boxes == PAM_DESKTOP_BACKDROP_BOXES_TOPMOST) {
        pd_id_vec presented = {NULL, 0, 0};
        for (size_t i = 0; i < self->stack.len; i++) {
            const modal_t *modal = pd_idmap_get(&self->modals, self->stack.items[i]);
            if (modal && modal->phase != PHASE_HIDDEN && !modal->overlay) {
                ids_push(&presented, self->stack.items[i]);
            }
        }
        for (size_t i = 0; i < presented.len; i++) {
            style(self, ctx, presented.items[i]);
        }
        free(presented.items);
    }
}

bool pd_modals_is_presented(const pd_modals *self, pd_node_id id) { return ids_contains(&self->stack, id); }

/* Duration and curves (backdrop, content) of an entrance. */
static uint32_t entrance(int64_t animation, bool sheet, pd_easing *backdrop, pd_easing *content) {
    if (animation == ANIMATION_NONE) {
        *backdrop = *content = pd_easing_simple(PD_EASING_LINEAR);
        return 0;
    }
    if (sheet) {
        *backdrop = pd_easing_simple(PD_EASING_LINEAR);
        *content = PD_EASING_EASE_OUT;
        return 250;
    }
    if (animation == ANIMATION_SLIDE_FADE) {
        *backdrop = pd_easing_simple(PD_EASING_LINEAR);
        *content = pd_easing_simple(PD_EASING_OUT_CUBIC);
        return 320;
    }
    *backdrop = *content = PD_EASING_EASE_OUT;
    return 225;
}

static uint32_t exit_curves(int64_t animation, bool sheet, pd_easing *backdrop, pd_easing *content) {
    if (animation == ANIMATION_NONE) {
        *backdrop = *content = pd_easing_simple(PD_EASING_LINEAR);
        return 0;
    }
    if (sheet) {
        *backdrop = pd_easing_simple(PD_EASING_LINEAR);
        *content = PD_EASING_EASE_IN;
        return 200;
    }
    if (animation == ANIMATION_SLIDE_FADE) {
        *backdrop = pd_easing_simple(PD_EASING_LINEAR);
        *content = pd_easing_simple(PD_EASING_IN_QUAD);
        return 220;
    }
    *backdrop = *content = PD_EASING_EASE_IN;
    return 125;
}

static void apply_backdrop(const pd_modals *self, pd_ctx *ctx, pd_node_id id, float progress) {
    const modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
    layer.opacity = pd_clampf(progress, 0.0f, 1.0f);
    if (modal->has_backdrop) {
        pd_scene_set_layer_override(ctx->scene, modal->backdrop, PD_LAYER_SLOT_PRESENTER, layer);
    }
}

/* `progress` 0 = fully out, 1 = resting position. */
static void apply_content(const pd_modals *self, pd_ctx *ctx, pd_node_id id, float progress) {
    const modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    pd_node_id content;
    if (!content_of(ctx, id, &content)) {
        return;
    }
    const pd_scene_node *surface_node = pd_scene_node_get(ctx->scene, id);
    const pd_scene_node *content_node = pd_scene_node_get(ctx->scene, content);
    if (!surface_node || !content_node) {
        return;
    }
    pd_rect surface = surface_node->frame, frame = content_node->frame;
    float remaining = 1.0f - progress;
    pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
    if (modal->sheet) {
        if (modal->animation != ANIMATION_NONE) {
            layer.transform = pd_affine_translation(0.0f, (frame.height + 24.0f) * remaining);
        }
    } else {
        switch (modal->animation) {
        case ANIMATION_SLIDE:
            layer.transform = pd_affine_translation(0.0f, 0.12f * surface.height * remaining);
            layer.opacity = pd_clampf(progress, 0.0f, 1.0f);
            break;
        case ANIMATION_FADE: layer.opacity = pd_clampf(progress, 0.0f, 1.0f); break;
        case ANIMATION_SLIDE_FADE: {
            float distance = pd_maxf(pd_rect_bottom(surface) - frame.y, surface.height / 2.0f);
            layer.transform = pd_affine_translation(0.0f, distance * remaining);
            break;
        }
        default: break;
        }
    }
    pd_scene_set_layer_override(ctx->scene, content, PD_LAYER_SLOT_PRESENTER, layer);
    if (modal->has_handle) {
        pd_layer_override moved = PD_LAYER_OVERRIDE_NONE;
        moved.transform = layer.transform;
        pd_scene_set_layer_override(ctx->scene, modal->handle, PD_LAYER_SLOT_PRESENTER, moved);
    }
}

static void apply(const pd_modals *self, pd_ctx *ctx, pd_node_id id, float backdrop, float content) {
    apply_backdrop(self, ctx, id, backdrop);
    apply_content(self, ctx, id, content);
}

/* Moves the outer shadow of the dialog box `shadow` (or none) onto the
 * backdrop of `id`: Chromium paints a dialog's shadow inside its mask's
 * layer, blended in 8 bits with the mask's fill before the layer meets the
 * blurred backdrop, which only a backend compositing the backdrop itself
 * reproduces. */
static void place_shadow(pd_modals *self, pd_ctx *ctx, pd_node_id id, const painted_box *shadow,
                         const painted_boxes *inner) {
    modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    bool has_next = shadow != NULL;
    pd_node_id next = shadow ? shadow->node : 0;
    bool differs = modal->has_shadow_box != has_next || (has_next && modal->shadow_box != next);
    if (differs && modal->has_shadow_box) {
        pd_node_id previous = modal->shadow_box;
        pd_scene_set_style_overlay(ctx->scene, previous, PD_STYLE_LAYER_PRESENTER, NULL);
        pd_scene_set_fill_composited(ctx->scene, previous, false);
    }
    if (shadow) {
        /* The box paints neither what the backdrop composites. */
        pd_propmap overlay = {NULL, 0, 0};
        if (shadow->box.has_shadow) {
            pam_value none = pd_value_string(pd_str_c("[]"));
            pd_propmap_insert(&overlay, PD_KEY_BOX_SHADOWS, &none);
        }
        pd_scene_set_style_overlay(ctx->scene, shadow->node, PD_STYLE_LAYER_PRESENTER, &overlay);
        pd_propmap_free(&overlay);
        pd_scene_set_fill_composited(ctx->scene, shadow->node, shadow->box.fill.some);
    }
    modal->has_shadow_box = has_next;
    modal->shadow_box = next;
    size_t inner_count = inner ? inner->len : 0;
    for (size_t i = 0; i < modal->inner_fills.len; i++) {
        pd_node_id previous = modal->inner_fills.items[i];
        bool kept = false;
        for (size_t k = 0; k < inner_count; k++) {
            if (inner->items[k].node == previous) {
                kept = true;
                break;
            }
        }
        if (!kept) {
            pd_scene_set_fill_composited(ctx->scene, previous, false);
        }
    }
    for (size_t k = 0; k < inner_count; k++) {
        pd_scene_set_fill_composited(ctx->scene, inner->items[k].node, true);
    }
    modal->inner_fills.len = 0;
    for (size_t k = 0; k < inner_count; k++) {
        ids_push(&modal->inner_fills, inner->items[k].node);
    }
    if (modal->has_backdrop) {
        if (shadow) {
            pd_backdrop_box *boxes = pd_xmalloc(sizeof(pd_backdrop_box) * (inner_count + 1));
            boxes[0] = shadow->box;
            for (size_t k = 0; k < inner_count; k++) {
                boxes[k + 1] = inner->items[k].box;
            }
            pd_scene_set_backdrop_boxes(ctx->scene, modal->backdrop, boxes, inner_count + 1);
            free(boxes);
        } else {
            pd_scene_set_backdrop_boxes(ctx->scene, modal->backdrop, NULL, 0);
        }
    }
}

/* Backdrop colour, sheet corners and grabber, and chrome geometry. */
static void style(pd_modals *self, pd_ctx *ctx, pd_node_id id) {
    pd_node_id top_id;
    bool topmost = pd_modals_top(self, &top_id) && top_id == id;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    bool transparent = pd_props_flag_or(props, PD_KEY_MODAL_TRANSPARENT, false);
    int64_t color = transparent ? 0 : pd_props_integer_or(props, PD_KEY_MODAL_BACKDROP_COLOR, DEFAULT_BACKDROP);
    /* `backdropBlurRadius` on a Modal frosts what is behind it, like a CSS
     * `backdrop-filter: blur()` mask. */
    float blur = transparent ? 0.0f : pd_maxf(pd_props_number_or(props, PD_KEY_BACKDROP_BLUR_RADIUS, 0.0f), 0.0f);
    bool sheet = pd_props_integer_or(props, PD_KEY_MODAL_PRESENTATION, 2) == PRESENTATION_SHEET;
    float radius = pd_clampf(pd_props_number_or(props, PD_KEY_BOTTOM_SHEET_CORNER_RADIUS, 20.0f), 0.0f, 128.0f);
    bool shows_handle = sheet && pd_props_flag_or(props, PD_KEY_BOTTOM_SHEET_HANDLE_VISIBLE, true);
    pd_node_id content = 0;
    bool has_content = content_of(ctx, id, &content);
    bool has_content_frame = false;
    pd_rect content_frame = PD_RECT_ZERO;
    if (has_content) {
        const pd_scene_node *content_node = pd_scene_node_get(ctx->scene, content);
        if (content_node) {
            has_content_frame = true;
            content_frame = content_node->frame;
        }
    }
    modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    modal->sheet = sheet;
    if (modal->has_backdrop) {
        pd_scene_set_synthetic_frame(ctx->scene, modal->backdrop, frame);
        pam_value fill = pd_value_integer(color);
        pd_scene_set_prop(ctx->scene, modal->backdrop, PD_KEY_BACKGROUND_COLOR, &fill);
        pam_value blurred = pd_value_float((double)blur);
        pd_scene_set_prop(ctx->scene, modal->backdrop, PD_KEY_BACKDROP_BLUR_RADIUS, blur > 0.0f ? &blurred : NULL);
    }
    int64_t translucent = (int64_t)(((uint64_t)color >> 24) & 0xFF);
    /* Only the topmost dialog: a lower one shows only through the composited
     * backdrop above it, which would keep three window-sized composites for a
     * stack of three. */
    bool composites;
    switch (ctx->scene->environment.backdrop_boxes) {
    case PAM_DESKTOP_BACKDROP_BOXES_TOPMOST: composites = topmost; break;
    case PAM_DESKTOP_BACKDROP_BOXES_ALL: composites = true; break;
    default: composites = false; break;
    }
    painted_box shadow;
    bool has_shadow = false;
    if (composites && blur > 0.0f && !sheet && translucent > 0 && translucent < 255 && has_content) {
        has_shadow = shadow_box(ctx, content, frame, &shadow);
    }
    painted_boxes inner = {NULL, 0, 0};
    if (has_shadow && shadow.box.fill.some) {
        inner_fills(ctx, shadow.node, frame, &inner);
    }
    if (has_content) {
        /* A sheet rounds its top corners and clips its content to them. */
        if (sheet) {
            pd_propmap overlay = {NULL, 0, 0};
            pd_propmap_insert_owned(&overlay, PD_KEY_BORDER_TOP_LEFT_RADIUS, pd_value_float((double)radius));
            pd_propmap_insert_owned(&overlay, PD_KEY_BORDER_TOP_RIGHT_RADIUS, pd_value_float((double)radius));
            pd_propmap_insert_owned(&overlay, PD_KEY_OVERFLOW, pd_value_integer(2));
            pd_scene_set_style_overlay(ctx->scene, content, PD_STYLE_LAYER_PRESENTER, &overlay);
            pd_propmap_free(&overlay);
        } else {
            pd_scene_set_style_overlay(ctx->scene, content, PD_STYLE_LAYER_PRESENTER, NULL);
        }
    }
    if (shows_handle && has_content_frame) {
        pd_rect handle_frame =
            pd_rect_new(content_frame.x + (content_frame.width - 36.0f) / 2.0f, content_frame.y + 10.0f, 36.0f, 4.0f);
        pd_node_id handle;
        if (modal->has_handle) {
            handle = modal->handle;
        } else {
            pd_propmap look = {NULL, 0, 0};
            pd_propmap_insert_owned(&look, PD_KEY_BACKGROUND_COLOR, pd_value_integer(HANDLE_COLOR));
            pd_propmap_insert_owned(&look, PD_KEY_BORDER_RADIUS, pd_value_integer(2));
            pd_propmap_insert_owned(&look, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
            handle = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &look, handle_frame, 1, NULL);
        }
        pd_scene_set_synthetic_frame(ctx->scene, handle, handle_frame);
        modal->has_handle = true;
        modal->handle = handle;
    } else if (modal->has_handle) {
        pd_scene_remove_synthetic(ctx->scene, modal->handle);
        modal->has_handle = false;
    }
    place_shadow(self, ctx, id, has_shadow ? &shadow : NULL, &inner);
    free(inner.items);
}

static void present(pd_modals *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t presentation = pd_props_integer_or(props, PD_KEY_MODAL_PRESENTATION, 2);
    bool sheet = presentation == PRESENTATION_SHEET;
    bool overlay = presentation == PRESENTATION_OVERLAY;
    int64_t animation = pd_props_integer_or(props, PD_KEY_MODAL_ANIMATION_TYPE, ANIMATION_NONE);
    modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    modal->overlay = overlay;
    pd_animator_cancel(ctx->animator, backdrop_owner(id), ctx->now_ms, NULL);
    pd_animator_cancel(ctx->animator, content_owner(id), ctx->now_ms, NULL);
    modal->sheet = sheet;
    modal->animation = animation;
    modal->phase = PHASE_ENTERING;
    if (!modal->has_backdrop && !overlay) {
        pd_propmap backdrop = {NULL, 0, 0};
        /* Below the content, whatever its index. */
        pd_propmap_insert_owned(&backdrop, PD_KEY_Z_INDEX, pd_value_integer(-1));
        pd_action action;
        memset(&action, 0, sizeof action);
        action.kind = PD_ACTION_MODAL_BACKDROP;
        action.node = id;
        modal->backdrop = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &backdrop, PD_RECT_ZERO, 0, &action);
        modal->has_backdrop = true;
    }
    if (!ids_contains(&self->stack, id)) {
        ids_push(&self->stack, id);
    }
    publish(self, ctx);
    pd_scene_set_layer_override(ctx->scene, id, PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_NONE);
    style(self, ctx, id);

    pd_easing backdrop_curve, content_curve;
    uint32_t duration = entrance(animation, sheet, &backdrop_curve, &content_curve);
    if (duration == 0 || ctx->reduced_motion) {
        apply(self, ctx, id, 1.0f, 1.0f);
        modal = pd_idmap_get(&self->modals, id);
        if (modal) {
            modal->phase = PHASE_SHOWN;
        }
    } else {
        apply(self, ctx, id, 0.0f, 0.0f);
        pd_animator_start(ctx->animator, backdrop_owner(id), 0.0f, 1.0f, pd_curve_timing(duration, backdrop_curve), 0,
                          ctx->now_ms);
        pd_animator_start(ctx->animator, content_owner(id), 0.0f, 1.0f, pd_curve_timing(duration, content_curve), 0,
                          ctx->now_ms);
    }
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_MODAL_SHOW, PD_EVENT_MODAL_SHOW, NULL, 0);
}

static void finish_exit(pd_modals *self, pd_ctx *ctx, pd_node_id id) {
    modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    modal->phase = PHASE_HIDDEN;
    bool has_backdrop = modal->has_backdrop, has_handle = modal->has_handle;
    pd_node_id backdrop = modal->backdrop, handle = modal->handle;
    modal->has_backdrop = false;
    modal->has_handle = false;
    if (has_backdrop) {
        pd_scene_remove_synthetic(ctx->scene, backdrop);
    }
    if (has_handle) {
        pd_scene_remove_synthetic(ctx->scene, handle);
    }
    ids_retain_not(&self->stack, id);
    publish(self, ctx);
    pd_node_id content;
    if (content_of(ctx, id, &content)) {
        pd_scene_set_layer_override(ctx->scene, content, PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_NONE);
        pd_scene_set_style_overlay(ctx->scene, content, PD_STYLE_LAYER_PRESENTER, NULL);
    }
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_MODAL_DISMISS, PD_EVENT_MODAL_DISMISS, NULL, 0);
}

/* Starts the exit; the modal leaves the window when it ends. */
static void dismiss(pd_modals *self, pd_ctx *ctx, pd_node_id id) {
    modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    if (modal->phase != PHASE_ENTERING && modal->phase != PHASE_SHOWN) {
        return;
    }
    modal->phase = PHASE_EXITING;
    int64_t animation = modal->animation;
    bool sheet = modal->sheet;
    place_shadow(self, ctx, id, NULL, NULL);
    float backdrop_from = 1.0f, content_from = 1.0f;
    if (!pd_animator_cancel(ctx->animator, backdrop_owner(id), ctx->now_ms, &backdrop_from)) {
        backdrop_from = 1.0f;
    }
    if (!pd_animator_cancel(ctx->animator, content_owner(id), ctx->now_ms, &content_from)) {
        content_from = 1.0f;
    }
    pd_easing backdrop_curve, content_curve;
    uint32_t duration = exit_curves(animation, sheet, &backdrop_curve, &content_curve);
    if (duration == 0 || ctx->reduced_motion) {
        finish_exit(self, ctx, id);
    } else {
        pd_animator_start(ctx->animator, backdrop_owner(id), backdrop_from, 0.0f,
                          pd_curve_timing(duration, backdrop_curve), 0, ctx->now_ms);
        pd_animator_start(ctx->animator, content_owner(id), content_from, 0.0f, pd_curve_timing(duration, content_curve),
                          0, ctx->now_ms);
    }
}

void pd_modals_after_commit(pd_modals *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    size_t total = pd_idmap_len(&self->modals), n = 0, position = 0;
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (total + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->modals, &position, &key, &value)) {
        ids[n++] = key;
    }
    pd_id_vec entering = {NULL, 0, 0};
    for (size_t i = 0; i < n; i++) {
        pd_node_id id = ids[i];
        modal_t *modal = pd_idmap_get(&self->modals, id);
        if (!modal) {
            continue;
        }
        bool sync_now = modal->sync, restyle_now = modal->restyle;
        modal->sync = modal->restyle = false;
        if (sync_now) {
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
            bool visible = node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_VISIBLE, true);
            bool presented = modal->phase == PHASE_ENTERING || modal->phase == PHASE_SHOWN;
            if (visible && !presented) {
                ids_push(&entering, id);
            } else if (!visible && presented) {
                dismiss(self, ctx, id);
            }
        } else if (restyle_now && modal->phase != PHASE_HIDDEN) {
            style(self, ctx, id);
        }
    }
    free(ids);
    /* Modals that appear in the same commit stack in tree order, like dialogs
     * opened one after another (a later sibling on top). */
    if (entering.len > 1) {
        size_t order_count;
        pd_node_id *order = pd_scene_nodes_in_order(ctx->scene, &order_count);
        /* `sort_by_key(position)`: stable; a missing node (None) sorts first. */
        size_t *rank = pd_xmalloc(sizeof(size_t) * entering.len);
        for (size_t i = 0; i < entering.len; i++) {
            rank[i] = 0;
            for (size_t k = 0; k < order_count; k++) {
                if (order[k] == entering.items[i]) {
                    rank[i] = k + 1;
                    break;
                }
            }
        }
        for (size_t i = 1; i < entering.len; i++) {
            pd_node_id id = entering.items[i];
            size_t r = rank[i], j = i;
            while (j > 0 && rank[j - 1] > r) {
                entering.items[j] = entering.items[j - 1];
                rank[j] = rank[j - 1];
                j--;
            }
            entering.items[j] = id;
            rank[j] = r;
        }
        free(rank);
        free(order);
    }
    for (size_t i = 0; i < entering.len; i++) {
        present(self, ctx, entering.items[i]);
    }
    free(entering.items);
}

void pd_modals_on_scroll(pd_modals *self, pd_ctx *ctx, pd_node_id id) {
    bool any_shadow = false;
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->modals, &position, &key, &value)) {
        if (((modal_t *)value)->has_shadow_box) {
            any_shadow = true;
            break;
        }
    }
    if (!any_shadow) {
        return;
    }
    pd_node_id current = id;
    for (int i = 0; i < 64; i++) {
        const modal_t *modal = pd_idmap_get(&self->modals, current);
        if (modal) {
            if (modal->has_shadow_box) {
                style(self, ctx, current);
            }
            return;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
        if (!node || node->parent == current) {
            return;
        }
        current = node->parent;
    }
}

void pd_modals_on_sample(pd_modals *self, pd_ctx *ctx, pd_owner owner, float value, bool finished) {
    pd_node_id id = pd_owner_node(owner);
    const modal_t *modal = pd_idmap_get(&self->modals, id);
    if (!modal) {
        return;
    }
    phase current = modal->phase;
    if (owner.kind == PD_OWNER_MODAL_BACKDROP) {
        apply_backdrop(self, ctx, id, value);
    } else if (owner.kind == PD_OWNER_MODAL_CONTENT) {
        apply_content(self, ctx, id, value);
        if (finished) {
            if (current == PHASE_ENTERING) {
                modal_t *entered = pd_idmap_get(&self->modals, id);
                if (entered) {
                    entered->phase = PHASE_SHOWN;
                }
                style(self, ctx, id);
            } else if (current == PHASE_EXITING) {
                finish_exit(self, ctx, id);
            }
        }
    }
}

/* Moves the content of a sheet by `offset` (0 = resting at its snap). */
static void apply_sheet_offset(const pd_modals *self, pd_ctx *ctx, pd_node_id id, float offset) {
    pd_layer_override value = PD_LAYER_OVERRIDE_NONE;
    if (offset != 0.0f) {
        value.transform = pd_affine_translation(0.0f, offset);
    }
    /* The grabber is chrome of the modal: it travels with the sheet. */
    pd_node_id content;
    if (content_of(ctx, id, &content)) {
        pd_scene_set_layer_override(ctx->scene, content, PD_LAYER_SLOT_PRESENTER, value);
    }
    const modal_t *modal = pd_idmap_get(&self->modals, id);
    if (modal && modal->has_handle) {
        pd_scene_set_layer_override(ctx->scene, modal->handle, PD_LAYER_SLOT_PRESENTER, value);
    }
}

void pd_modals_on_sheet_sample(pd_modals *self, pd_ctx *ctx, pd_node_id id, float offset) {
    const modal_t *modal = pd_idmap_get(&self->modals, id);
    if (modal && modal->phase == PHASE_SHOWN) {
        apply_sheet_offset(self, ctx, id, offset);
    }
}

static void request_close(pd_modals *self, pd_ctx *ctx, pd_node_id id, bool from_backdrop) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t presentation = pd_props_integer_or(props, PD_KEY_MODAL_PRESENTATION, 2);
    bool sheet = presentation == PRESENTATION_SHEET;
    if (sheet && !pd_props_flag_or(props, PD_KEY_BOTTOM_SHEET_DISMISSIBLE, true)) {
        return;
    }
    if (from_backdrop) {
        if (sheet && !pd_props_flag_or(props, PD_KEY_BOTTOM_SHEET_BACKDROP_DISMISS, true)) {
            return;
        }
        if (presentation == PRESENTATION_FULL_SCREEN) {
            return;
        }
    }
    bool notifies_native = pd_scene_node_handles(node, PD_KEY_ON_NATIVE_EVENT);
    /* Close first, then tell PHP: the window never waits for a round trip. */
    dismiss(self, ctx, id);
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_MODAL_REQUEST_CLOSE, PD_EVENT_MODAL_REQUEST_CLOSE, NULL, 0);
    if (notifies_native) {
        pd_wiremap payload = {NULL, 0, 0};
        pd_wiremap_insert_integer(&payload, "action", 1);
        pd_wiremap_insert_boolean(&payload, "dismissed", true);
        size_t length;
        uint8_t *bytes = pd_wiremap_encode(&payload, &length);
        pd_ctx_emit(ctx, id, PD_EVENT_NATIVE, bytes, length);
        free(bytes);
        pd_wiremap_free(&payload);
    }
}

pd_pointer_claim pd_modals_on_pointer(pd_modals *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    switch (pointer->phase) {
    case PAM_DESKTOP_POINTER_DOWN: {
        if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY) {
            return PD_POINTER_NOT_SHEET;
        }
        self->has_drag = false;
        pd_node_id id;
        if (!pd_modals_top(self, &id)) {
            return PD_POINTER_NOT_SHEET;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            return PD_POINTER_NOT_SHEET;
        }
        const modal_t *modal = pd_idmap_get(&self->modals, id);
        if (!modal) {
            return PD_POINTER_NOT_SHEET;
        }
        if (!modal->sheet || modal->phase != PHASE_SHOWN ||
            !pd_props_flag_or(pd_scene_node_props(node), PD_KEY_BOTTOM_SHEET_DRAG_ENABLED, true)) {
            return PD_POINTER_NOT_SHEET;
        }
        pd_node_id content;
        if (!content_of(ctx, id, &content)) {
            return PD_POINTER_NOT_SHEET;
        }
        const pd_scene_node *content_node = pd_scene_node_get(ctx->scene, content);
        if (!content_node) {
            return PD_POINTER_NOT_SHEET;
        }
        pd_rect frame = content_node->frame;
        bool inside = pointer->position.x >= frame.x && pointer->position.x <= pd_rect_right(frame) &&
                      pointer->position.y >= frame.y && pointer->position.y <= frame.y + SHEET_GRIP;
        if (inside) {
            pd_animator_cancel(ctx->animator, sheet_owner(id), ctx->now_ms, NULL);
            self->has_drag = true;
            self->drag.modal = id;
            self->drag.start_y = pointer->position.y;
            self->drag.last_y = pointer->position.y;
            self->drag.last_ms = ctx->now_ms;
            self->drag.velocity = 0.0f;
            self->drag.moving = false;
        }
        return PD_POINTER_NOT_SHEET;
    }
    case PAM_DESKTOP_POINTER_MOVE: {
        if (!self->has_drag) {
            return PD_POINTER_NOT_SHEET;
        }
        pd_sheet_drag *drag = &self->drag;
        uint64_t elapsed = ctx->now_ms > drag->last_ms ? ctx->now_ms - drag->last_ms : 0;
        if (elapsed > 0) {
            float instant = (pointer->position.y - drag->last_y) * 1000.0f / (float)elapsed;
            drag->velocity = drag->velocity * 0.4f + instant * 0.6f;
            drag->last_ms = ctx->now_ms;
        }
        drag->last_y = pointer->position.y;
        float travel = pointer->position.y - drag->start_y;
        bool started = !drag->moving && pd_absf(travel) >= SHEET_DRAG_SLOP;
        if (!drag->moving && !started) {
            return PD_POINTER_NOT_SHEET;
        }
        drag->moving = true;
        pd_node_id id = drag->modal;
        /* The sheet cannot grow while it is held: upward travel only hints. */
        apply_sheet_offset(self, ctx, id, travel > 0.0f ? travel : travel * 0.25f);
        return started ? PD_POINTER_TAKEN : PD_POINTER_KEPT;
    }
    case PAM_DESKTOP_POINTER_UP:
    case PAM_DESKTOP_POINTER_CANCEL: {
        bool had = self->has_drag;
        self->has_drag = false;
        if (!had || !self->drag.moving) {
            return PD_POINTER_NOT_SHEET;
        }
        pd_sheet_drag drag = self->drag;
        pd_node_id id = drag.modal;
        float travel = pointer->position.y - drag.start_y;
        float offset = travel > 0.0f ? travel : travel * 0.25f;
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            return PD_POINTER_NOT_SHEET;
        }
        pd_props props = pd_scene_node_props(node);
        float surface = pd_maxf(node->frame.height, 1.0f);
        const uint8_t *bytes = NULL;
        size_t length = 0;
        bool present = pd_props_bytes(props, PD_KEY_BOTTOM_SHEET_SNAP_POINTS, &bytes, &length);
        size_t snap_count;
        float *snaps = pd_modal_snap_points(bytes, length, present, &snap_count);
        int64_t wanted = pd_props_integer_or(props, PD_KEY_BOTTOM_SHEET_INDEX, 0);
        size_t index = wanted < 0 ? 0 : (size_t)wanted;
        size_t last = snap_count > 0 ? snap_count - 1 : 0;
        if (index > last) {
            index = last;
        }
        bool dismissible = pd_props_flag_or(props, PD_KEY_BOTTOM_SHEET_DISMISSIBLE, true);
        float current = index < snap_count ? snaps[index] : 1.0f;
        float projected = current - (travel + drag.velocity * 0.12f) / surface;
        bool cancelled = pointer->phase == PAM_DESKTOP_POINTER_CANCEL;
        if (!cancelled && dismissible && index == 0 && projected < current * 0.55f) {
            free(snaps);
            pd_ctx_emit_if(ctx, id, PD_KEY_ON_BOTTOM_SHEET_DISMISS, PD_EVENT_BOTTOM_SHEET_DISMISS, NULL, 0);
            /* The exit starts from where the sheet was released. */
            apply_sheet_offset(self, ctx, id, 0.0f);
            request_close(self, ctx, id, false);
            return PD_POINTER_KEPT;
        }
        if (!cancelled && snap_count > 0) {
            size_t nearest = 0;
            float best = pd_absf(snaps[0] - projected);
            for (size_t i = 1; i < snap_count; i++) {
                float distance = pd_absf(snaps[i] - projected);
                if (pd_f32_total_cmp(distance, best) < 0) {
                    best = distance;
                    nearest = i;
                }
            }
            pd_wiremap payload = {NULL, 0, 0};
            pd_wiremap_insert_integer(&payload, "index", (int64_t)nearest);
            pd_wiremap_insert_float(&payload, "position", (double)snaps[nearest]);
            size_t encoded_length;
            uint8_t *encoded = pd_wiremap_encode(&payload, &encoded_length);
            pd_ctx_emit_if(ctx, id, PD_KEY_ON_BOTTOM_SHEET_CHANGE, PD_EVENT_BOTTOM_SHEET_CHANGE, encoded,
                           encoded_length);
            free(encoded);
            pd_wiremap_free(&payload);
        }
        free(snaps);
        if (ctx->reduced_motion) {
            apply_sheet_offset(self, ctx, id, 0.0f);
        } else {
            pd_animator_start(ctx->animator, sheet_owner(id), offset, 0.0f,
                              pd_curve_timing(SHEET_SETTLE_MS, PD_EASING_EASE_OUT), 0, ctx->now_ms);
        }
        return PD_POINTER_KEPT;
    }
    default: return PD_POINTER_NOT_SHEET;
    }
}

bool pd_modals_request_close_top(pd_modals *self, pd_ctx *ctx) {
    pd_node_id id;
    if (!pd_modals_top(self, &id)) {
        return false;
    }
    request_close(self, ctx, id, false);
    return true;
}

void pd_modals_backdrop_pressed(pd_modals *self, pd_ctx *ctx, pd_node_id id) { request_close(self, ctx, id, true); }

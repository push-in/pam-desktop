/* The retained scene (scene.rs). */
#include "pd_scene.h"

#include <float.h>
#include <stdlib.h>

#include "pd_backend_view.h"
#include "pd_frame_dump.h"

/* ---- small vectors ----------------------------------------------------------- */

static void ids_push(pd_id_vec *v, pd_node_id id) { PD_VEC_PUSH(v->items, v->len, v->cap, id); }

static void ids_free(pd_id_vec *v) {
    free(v->items);
    v->items = NULL;
    v->len = v->cap = 0;
}

static bool ids_contains(const pd_id_vec *v, pd_node_id id) {
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] == id) {
            return true;
        }
    }
    return false;
}

/* `retain(|x| *x != id)` */
static void ids_remove_all(pd_id_vec *v, pd_node_id id) {
    size_t kept = 0;
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] != id) {
            v->items[kept++] = v->items[i];
        }
    }
    v->len = kept;
}

/* Removes the first occurrence; true when found. */
static bool ids_remove_first(pd_id_vec *v, pd_node_id id) {
    for (size_t i = 0; i < v->len; i++) {
        if (v->items[i] == id) {
            memmove(&v->items[i], &v->items[i + 1], sizeof(pd_node_id) * (v->len - i - 1));
            v->len--;
            return true;
        }
    }
    return false;
}

static void ids_assign(pd_id_vec *v, const pd_node_id *ids, size_t count) {
    v->len = 0;
    PD_VEC_RESERVE(v->items, v->len, v->cap, count);
    if (count) {
        memcpy(v->items, ids, sizeof(pd_node_id) * count);
    }
    v->len = count;
}

static bool ids_equal(const pd_id_vec *v, const pd_node_id *ids, size_t count) {
    return v->len == count && (count == 0 || memcmp(v->items, ids, sizeof(pd_node_id) * count) == 0);
}

/* ---- small value types ------------------------------------------------------- */

const pd_layer_override PD_LAYER_OVERRIDE_NONE = {1.0f, {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}, false};
const pd_layer_override PD_LAYER_OVERRIDE_HIDDEN = {1.0f, {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}, true};

bool pd_layer_override_eq(const pd_layer_override *a, const pd_layer_override *b) {
    return a->opacity == b->opacity && pd_affine_eq(a->transform, b->transform) && a->hidden == b->hidden;
}

bool pd_layer_override_is_none(const pd_layer_override *o) { return pd_layer_override_eq(o, &PD_LAYER_OVERRIDE_NONE); }

bool pd_action_eq(const pd_action *a, const pd_action *b) {
    if (a->kind != b->kind) {
        return false;
    }
    switch (a->kind) {
    case PD_ACTION_TAB_SELECT: return a->node == b->node && a->index == b->index;
    case PD_ACTION_CHROME: return a->command == b->command;
    default: return a->node == b->node;
    }
}

const uint16_t PD_TRANSITION_STYLES[4] = {PD_KEY_BACKGROUND_COLOR, PD_KEY_TEXT_COLOR, PD_KEY_BORDER_COLOR,
                                          PD_KEY_BORDER_RADIUS};

bool pd_style_value_eq(pd_style_value a, pd_style_value b) {
    if (a.kind != b.kind) {
        return false;
    }
    return a.kind == PD_STYLE_COLOR ? a.color == b.color : a.length == b.length;
}

bool pd_opt_style_value_eq(pd_opt_style_value a, pd_opt_style_value b) {
    return a.some == b.some && (!a.some || pd_style_value_eq(a.value, b.value));
}

static uint32_t mix_channel(uint32_t from, uint32_t to, uint32_t shift, float t) {
    float a = (float)((from >> shift) & 0xFF);
    float b = (float)((to >> shift) & 0xFF);
    return pd_f32_as_u32(pd_roundf(a + (b - a) * t)) << shift;
}

pd_style_value pd_style_value_mix(pd_style_value from, pd_style_value to, float t) {
    t = pd_clampf(t, 0.0f, 1.0f);
    if (from.kind == PD_STYLE_COLOR && to.kind == PD_STYLE_COLOR) {
        pd_style_value out = {PD_STYLE_COLOR, 0, 0.0f};
        out.color = mix_channel(from.color, to.color, 24, t) | mix_channel(from.color, to.color, 16, t) |
                    mix_channel(from.color, to.color, 8, t) | mix_channel(from.color, to.color, 0, t);
        return out;
    }
    if (from.kind == PD_STYLE_LENGTH && to.kind == PD_STYLE_LENGTH) {
        pd_style_value out = {PD_STYLE_LENGTH, 0, from.length + (to.length - from.length) * t};
        return out;
    }
    return to;
}

pam_value pd_style_value_to_prop(pd_style_value value) {
    return value.kind == PD_STYLE_COLOR ? pd_value_integer((int64_t)value.color) : pd_value_float((double)value.length);
}

bool pd_motion_values_eq(const pd_motion_values *a, const pd_motion_values *b) {
    for (int i = 0; i < PD_MOTION_PROPERTY_COUNT; i++) {
        if (a->has[i] != b->has[i] || (a->has[i] && a->value[i] != b->value[i])) {
            return false;
        }
    }
    return true;
}

bool pd_motion_values_is_empty(const pd_motion_values *m) {
    for (int i = 0; i < PD_MOTION_PROPERTY_COUNT; i++) {
        if (m->has[i]) {
            return false;
        }
    }
    return true;
}

bool pd_motion_values_get(const pd_motion_values *m, pd_motion_property property, float *out) {
    if (!m->has[property]) {
        return false;
    }
    *out = m->value[property];
    return true;
}

void pd_motion_values_set(pd_motion_values *m, pd_motion_property property, bool has, float value) {
    m->has[property] = has;
    m->value[property] = has ? value : 0.0f;
}

uint16_t pd_motion_prop_key(pd_motion_property property) {
    switch (property) {
    case PD_MOTION_OPACITY: return PD_KEY_OPACITY;
    case PD_MOTION_TRANSLATE_X: return PD_KEY_TRANSLATION_X;
    case PD_MOTION_TRANSLATE_Y: return PD_KEY_TRANSLATION_Y;
    case PD_MOTION_SCALE_X: return PD_KEY_SCALE_X;
    case PD_MOTION_SCALE_Y: return PD_KEY_SCALE_Y;
    default: return PD_KEY_ROTATION;
    }
}

static bool motion_property(uint16_t key, pd_motion_property *out) {
    switch (key) {
    case PD_KEY_OPACITY: *out = PD_MOTION_OPACITY; return true;
    case PD_KEY_TRANSLATION_X: *out = PD_MOTION_TRANSLATE_X; return true;
    case PD_KEY_TRANSLATION_Y: *out = PD_MOTION_TRANSLATE_Y; return true;
    case PD_KEY_SCALE_X: *out = PD_MOTION_SCALE_X; return true;
    case PD_KEY_SCALE_Y: *out = PD_MOTION_SCALE_Y; return true;
    case PD_KEY_ROTATION: *out = PD_MOTION_ROTATE; return true;
    default: return false;
    }
}

float pd_motion_default(pd_motion_property property) {
    switch (property) {
    case PD_MOTION_OPACITY:
    case PD_MOTION_SCALE_X:
    case PD_MOTION_SCALE_Y: return 1.0f;
    default: return 0.0f;
    }
}

void pd_text_content_free(pd_text_content *content) { pd_text_block_free(&content->block); }

const char PD_TERMINAL_CAPTURED_KEYS[] = "Tab,Escape,Enter,Backspace,Delete,Insert,ArrowUp,ArrowDown,ArrowLeft,ArrowRight,"
                                         "Home,End,PageUp,PageDown,F1,F2,F3,F4,F5,F6,F7,F8,F9,F10,F11,F12";

/* ---- nodes -------------------------------------------------------------------- */

bool pd_scene_node_handles(const pd_scene_node *node, uint16_t key) { return pd_propmap_contains(&node->props, key); }

bool pd_scene_node_is_text_bearing(const pd_scene_node *node) {
    return node->kind == PD_KIND_TEXT || node->kind == PD_KIND_BUTTON;
}

bool pd_scene_node_is_synthetic(const pd_scene_node *node) { return (node->id & PD_SYNTHETIC_BIT) != 0; }

bool pd_scene_node_is_pressable(const pd_scene_node *node) {
    return node->has_action || node->kind == PD_KIND_BUTTON || node->kind == PD_KIND_PRESSABLE ||
           node->kind == PD_KIND_SWITCH || pd_scene_node_handles(node, PD_KEY_ON_PRESS) ||
           pd_scene_node_handles(node, PD_KEY_ON_LONG_PRESS) || pd_scene_node_handles(node, PD_KEY_ON_PRESS_IN) ||
           pd_scene_node_handles(node, PD_KEY_ON_PRESS_OUT) || pd_scene_node_handles(node, PD_KEY_ON_DOUBLE_TAP);
}

pam_desktop_view_class pd_view_class(uint8_t kind, pd_props props) {
    switch (kind) {
    case PD_KIND_SCROLL:
    case PD_KIND_LIST:
    case PD_KIND_SECTION_LIST:
    case PD_KIND_VIRTUAL_LIST: return PAM_DESKTOP_VIEW_SCROLL;
    case PD_KIND_INPUT:
        return pd_props_flag_or(props, PD_KEY_MULTILINE, false) ? PAM_DESKTOP_VIEW_TEXT_AREA : PAM_DESKTOP_VIEW_INPUT;
    case PD_KIND_CANVAS:
    case PD_KIND_DRAWING_CANVAS:
    case PD_KIND_TERMINAL: return PAM_DESKTOP_VIEW_SURFACE;
    case PD_KIND_MEDIA: return PAM_DESKTOP_VIEW_MEDIA;
    case PD_KIND_WEB_VIEW: return PAM_DESKTOP_VIEW_WEB_VIEW;
    default: return PAM_DESKTOP_VIEW_BOX;
    }
}

pd_dirty pd_dirty_for(uint16_t key) {
    switch (key) {
    case PD_KEY_BACKGROUND_COLOR:
    case PD_KEY_BORDER_RADIUS:
    case PD_KEY_BORDER_TOP_LEFT_RADIUS:
    case PD_KEY_BORDER_TOP_RIGHT_RADIUS:
    case PD_KEY_BORDER_BOTTOM_RIGHT_RADIUS:
    case PD_KEY_BORDER_BOTTOM_LEFT_RADIUS:
    case PD_KEY_BORDER_COLOR:
    case PD_KEY_BORDER_LEFT_COLOR:
    case PD_KEY_BORDER_TOP_COLOR:
    case PD_KEY_BORDER_RIGHT_COLOR:
    case PD_KEY_BORDER_BOTTOM_COLOR:
    case PD_KEY_BORDER_STYLE:
    case PD_KEY_SHADOW_OFFSET_X:
    case PD_KEY_SHADOW_OFFSET_Y:
    case PD_KEY_SHADOW_BLUR_RADIUS:
    case PD_KEY_SHADOW_SPREAD_RADIUS:
    case PD_KEY_SHADOW_COLOR:
    case PD_KEY_BOX_SHADOWS:
    case PD_KEY_ELEVATION:
    case PD_KEY_BACKGROUND_GRADIENT:
    case PD_KEY_BORDER_GRADIENT:
    case PD_KEY_OVERFLOW:
    case PD_KEY_BLUR_RADIUS:
    case PD_KEY_FILTER_COLOR_MATRIX:
    case PD_KEY_BACKDROP_BLUR_RADIUS:
    case PD_KEY_BACKDROP_COLOR_MATRIX: return PD_DIRTY_DECORATION;
    case PD_KEY_BORDER_WIDTH:
    case PD_KEY_BORDER_LEFT_WIDTH:
    case PD_KEY_BORDER_TOP_WIDTH:
    case PD_KEY_BORDER_RIGHT_WIDTH:
    case PD_KEY_BORDER_BOTTOM_WIDTH: return PD_DIRTY_DECORATION | PD_DIRTY_TEXT;
    case PD_KEY_PADDING:
    case PD_KEY_PADDING_HORIZONTAL:
    case PD_KEY_PADDING_VERTICAL:
    case PD_KEY_PADDING_LEFT:
    case PD_KEY_PADDING_TOP:
    case PD_KEY_PADDING_RIGHT:
    case PD_KEY_PADDING_BOTTOM: return PD_DIRTY_TEXT | PD_DIRTY_CONFIG;
    case PD_KEY_OPACITY:
    case PD_KEY_TRANSLATION_X:
    case PD_KEY_TRANSLATION_Y:
    case PD_KEY_TRANSLATION_X_PERCENT:
    case PD_KEY_TRANSLATION_Y_PERCENT:
    case PD_KEY_SCALE_X:
    case PD_KEY_SCALE_Y:
    case PD_KEY_ROTATION:
    case PD_KEY_TRANSFORM_ORIGIN_X:
    case PD_KEY_TRANSFORM_ORIGIN_Y:
    case PD_KEY_VISIBLE: return PD_DIRTY_LAYER;
    case PD_KEY_TEXT:
    case PD_KEY_TEXT_COLOR:
    case PD_KEY_FONT_SIZE:
    case PD_KEY_FONT_WEIGHT:
    case PD_KEY_FONT_STYLE:
    case PD_KEY_FONT_FAMILY:
    case PD_KEY_LETTER_SPACING:
    case PD_KEY_LINE_HEIGHT:
    case PD_KEY_TEXT_ALIGN:
    case PD_KEY_NUMBER_OF_LINES:
    case PD_KEY_TEXT_DECORATION:
    case PD_KEY_TEXT_TRANSFORM:
    case PD_KEY_TEXT_SPANS:
    case PD_KEY_TEXT_SPAN_BOXES:
    case PD_KEY_TEXT_ELLIPSIZE_MODE:
    case PD_KEY_TEXT_SHADOW_OFFSET_X:
    case PD_KEY_TEXT_SHADOW_OFFSET_Y:
    case PD_KEY_TEXT_SHADOW_RADIUS:
    case PD_KEY_TEXT_SHADOW_COLOR:
    case PD_KEY_FONT_FEATURE_SETTINGS:
    case PD_KEY_FONT_SMOOTHING:
    case PD_KEY_TEXT_ALLOW_FONT_SCALING:
    case PD_KEY_TEXT_MAX_FONT_SIZE_MULTIPLIER:
    case PD_KEY_TEXT_SELECTABLE:
    case PD_KEY_WIDTH:
    case PD_KEY_MIN_WIDTH:
    case PD_KEY_FLEX_GROW:
    case PD_KEY_ALIGN_SELF: return PD_DIRTY_TEXT;
    case PD_KEY_ALIGN_ITEMS:
    case PD_KEY_JUSTIFY_CONTENT:
    case PD_KEY_FLEX_DIRECTION: return PD_DIRTY_CHILD_TEXT;
    case PD_KEY_Z_INDEX: return PD_DIRTY_ORDER;
    default: return PD_DIRTY_CONFIG;
    }
}

static void node_free(pd_scene_node *node) {
    pd_propmap_free(&node->props);
    ids_free(&node->children);
    pd_decoration_free(&node->decoration);
    free(node);
}

/* ---- per-node side tables ---------------------------------------------------- */

typedef struct style_layers {
    bool has[PD_STYLE_LAYERS];
    pd_propmap maps[PD_STYLE_LAYERS];
} style_layers;

static void style_layers_free(style_layers *layers) {
    for (int i = 0; i < PD_STYLE_LAYERS; i++) {
        pd_propmap_free(&layers->maps[i]);
        layers->has[i] = false;
    }
}

typedef struct backdrop_list {
    pd_backdrop_box *items;
    size_t len;
} backdrop_list;

static inline pd_scene_node *node_at(const pd_scene *scene, pd_node_id id) {
    pd_scene_node **slot = pd_idmap_get(&scene->nodes, id);
    return slot ? *slot : NULL;
}

static void remove_style_layers(pd_scene *scene, pd_node_id id) {
    style_layers removed;
    if (pd_idmap_remove(&scene->style_overlays, id, &removed)) {
        style_layers_free(&removed);
    }
}

static void remove_backdrop(pd_scene *scene, pd_node_id id) {
    backdrop_list removed;
    if (pd_idmap_remove(&scene->backdrop_boxes, id, &removed)) {
        free(removed.items);
    }
}

/* ---- scene --------------------------------------------------------------------- */

void pd_scene_init(pd_scene *scene) {
    memset(scene, 0, sizeof *scene);
    pd_idmap_init(&scene->nodes, sizeof(pd_scene_node *));
    pd_idmap_init(&scene->layer_overrides, sizeof(pd_layer_override) * PD_LAYER_SLOTS);
    pd_idmap_init(&scene->unpainted_text, 0);
    pd_idmap_init(&scene->motion, sizeof(pd_motion_values));
    pd_idmap_init(&scene->style_overlays, sizeof(style_layers));
    pd_idmap_init(&scene->scroll_offsets, sizeof(pd_point));
    pd_idmap_init(&scene->backdrop_boxes, sizeof(backdrop_list));
    pd_idmap_init(&scene->composited_fills, 0);
    scene->environment.scale = 1.0f;
    scene->environment.font_scale = 1.0f;
    scene->environment.backdrop_boxes = PAM_DESKTOP_BACKDROP_BOXES_NONE;
}

static void free_nodes(pd_scene *scene) {
    size_t position = 0;
    void *value;
    while (pd_idmap_next(&scene->nodes, &position, NULL, &value)) {
        node_free(*(pd_scene_node **)value);
    }
}

void pd_scene_free(pd_scene *scene) {
    free_nodes(scene);
    pd_idmap_free(&scene->nodes);
    size_t position = 0;
    void *value;
    while (pd_idmap_next(&scene->style_overlays, &position, NULL, &value)) {
        style_layers_free(value);
    }
    position = 0;
    while (pd_idmap_next(&scene->backdrop_boxes, &position, NULL, &value)) {
        free(((backdrop_list *)value)->items);
    }
    pd_idmap_free(&scene->layer_overrides);
    pd_idmap_free(&scene->unpainted_text);
    pd_idmap_free(&scene->motion);
    pd_idmap_free(&scene->style_overlays);
    pd_idmap_free(&scene->scroll_offsets);
    pd_idmap_free(&scene->backdrop_boxes);
    pd_idmap_free(&scene->composited_fills);
    ids_free(&scene->touched);
    ids_free(&scene->removed);
    free(scene->changes);
    ids_free(&scene->overlays);
    ids_free(&scene->passive_overlays);
    ids_free(&scene->host_overlays);
    ids_free(&scene->window_roots);
    memset(scene, 0, sizeof *scene);
}

static void push_change(pd_scene *scene, pd_change change) {
    PD_VEC_PUSH(scene->changes, scene->change_count, scene->change_cap, change);
}

static pd_change change_of(pd_change_kind kind, pd_node_id id) {
    pd_change change;
    memset(&change, 0, sizeof change);
    change.kind = kind;
    change.id = id;
    return change;
}

const pd_scene_node *pd_scene_node_get(const pd_scene *scene, pd_node_id id) { return node_at(scene, id); }

const pd_scene_node *pd_scene_nodes_next(const pd_scene *scene, size_t *position) {
    void *value;
    if (!pd_idmap_next(&scene->nodes, position, NULL, &value)) {
        return NULL;
    }
    return *(pd_scene_node **)value;
}

static pd_props overlaid(const pd_scene *scene, const pd_scene_node *node) {
    const style_layers *layers = pd_idmap_get(&scene->style_overlays, node->id);
    if (!layers) {
        return pd_props_new(&node->props);
    }
    return pd_props_with_overlays(&node->props, layers->has[2] ? &layers->maps[2] : NULL,
                                  layers->has[0] ? &layers->maps[0] : NULL, layers->has[1] ? &layers->maps[1] : NULL);
}

static bool text_content(const pd_scene *scene, const pd_scene_node *node, pd_props props, pd_text_content *out);

bool pd_scene_text_insets(const pd_scene *scene, pd_node_id id, pd_insets *out) {
    const pd_scene_node *node = node_at(scene, id);
    pd_text_content content;
    if (!node || !text_content(scene, node, overlaid(scene, node), &content)) {
        return false;
    }
    *out = content.insets;
    pd_text_content_free(&content);
    return true;
}

pd_node_id *pd_scene_nodes_in_order(const pd_scene *scene, size_t *count) {
    pd_id_vec order = {NULL, 0, 0}, pending = {NULL, 0, 0};
    ids_push(&pending, scene->root);
    while (pending.len) {
        pd_node_id id = pending.items[--pending.len];
        const pd_scene_node *node = node_at(scene, id);
        if (!node) {
            continue;
        }
        ids_push(&order, id);
        for (size_t i = node->children.len; i-- > 0;) {
            ids_push(&pending, node->children.items[i]);
        }
    }
    ids_free(&pending);
    *count = order.len;
    return order.items;
}

pd_change *pd_scene_take_changes(pd_scene *scene, size_t *count) {
    pd_change *changes = scene->changes;
    *count = scene->change_count;
    scene->changes = NULL;
    scene->change_count = scene->change_cap = 0;
    return changes;
}

void pd_scene_touch(pd_scene *scene, pd_node_id id, pd_dirty dirty) {
    pd_scene_node *node = node_at(scene, id);
    if (node) {
        if (node->dirty == 0) {
            ids_push(&scene->touched, id);
        }
        node->dirty |= dirty;
    }
}

void pd_scene_invalidate_all(pd_scene *scene) {
    pd_id_vec ids = {NULL, 0, 0};
    size_t position = 0;
    uint64_t key;
    while (pd_idmap_next(&scene->nodes, &position, &key, NULL)) {
        ids_push(&ids, key);
    }
    for (size_t i = 0; i < ids.len; i++) {
        pd_scene_touch(scene, ids.items[i], PD_DIRTY_FRAME | PD_DIRTY_TEXT | PD_DIRTY_LAYER);
    }
    ids_free(&ids);
}

static void collect_post_order(const pd_scene *scene, pd_node_id id, pd_id_vec *output) {
    const pd_scene_node *node = node_at(scene, id);
    if (node) {
        for (size_t i = 0; i < node->children.len; i++) {
            collect_post_order(scene, node->children.items[i], output);
        }
        ids_push(output, id);
    }
}

void pd_scene_clear(pd_scene *scene, pam_desktop_backend *backend) {
    pd_id_vec ids = {NULL, 0, 0};
    if (pd_idmap_contains(&scene->nodes, scene->root)) {
        collect_post_order(scene, scene->root, &ids);
    }
    pd_idmap known;
    pd_idmap_init(&known, 0);
    for (size_t i = 0; i < ids.len; i++) {
        pd_idmap_insert(&known, ids.items[i], NULL, NULL);
    }
    size_t position = 0;
    uint64_t key;
    while (pd_idmap_next(&scene->nodes, &position, &key, NULL)) {
        if (!pd_idmap_contains(&known, key)) {
            ids_push(&ids, key);
        }
    }
    pd_idmap_free(&known);
    backend->vtable->set_window_overlays(backend->self, PAM_DESKTOP_MAIN_WINDOW, NULL, 0);
    backend->vtable->set_window_root(backend->self, PAM_DESKTOP_MAIN_WINDOW, false, 0);
    for (size_t i = 0; i < ids.len; i++) {
        const pd_scene_node *node = node_at(scene, ids.items[i]);
        if (node) {
            pd_change change = change_of(PD_CHANGE_REMOVED, ids.items[i]);
            change.node_kind = node->kind;
            push_change(scene, change);
        }
        backend->vtable->destroy_view(backend->self, ids.items[i]);
    }
    ids_free(&ids);
    free_nodes(scene);
    pd_idmap_clear(&scene->nodes);
    scene->touched.len = 0;
    scene->removed.len = 0;
    pd_idmap_clear(&scene->layer_overrides);
    pd_idmap_clear(&scene->unpainted_text);
    pd_idmap_clear(&scene->motion);
    position = 0;
    void *value;
    while (pd_idmap_next(&scene->style_overlays, &position, NULL, &value)) {
        style_layers_free(value);
    }
    pd_idmap_clear(&scene->style_overlays);
    pd_idmap_clear(&scene->scroll_offsets);
    scene->overlays.len = 0;
    scene->passive_overlays.len = 0;
    scene->host_overlays.len = 0;
    scene->window_roots.len = 0;
    scene->has_pointer_root = false;
    scene->pointer_root = 0;
    scene->overlays_dirty = false;
    scene->root = 0;
    scene->root_dirty = false;
}

static void set_frame(pd_scene *scene, pd_node_id id, pd_rect frame) {
    pd_scene_node *node = node_at(scene, id);
    if (!node || pd_rect_eq(node->frame, frame)) {
        return;
    }
    node->frame = frame;
    push_change(scene, change_of(PD_CHANGE_FRAME, id));
    pd_scene_touch(scene, id, PD_DIRTY_FRAME | PD_DIRTY_LAYER);
    for (size_t i = 0; i < node->children.len; i++) {
        pd_scene_touch(scene, node->children.items[i], PD_DIRTY_FRAME);
    }
}

static void scene_remove(pd_scene *scene, pd_node_id id);

/* Takes `props`. */
static void scene_insert(pd_scene *scene, pd_node_id id, pd_node_id parent, uint32_t index, uint8_t kind,
                         pd_propmap props, const pd_action *action) {
    if (pd_idmap_contains(&scene->nodes, id)) {
        scene_remove(scene, id);
    }
    pd_scene_node *node = pd_xcalloc(1, sizeof *node);
    node->id = id;
    node->kind = kind;
    node->parent = parent;
    node->index = index;
    node->props = props;
    node->frame = PD_RECT_ZERO;
    node->view_class = pd_view_class(kind, pd_props_new(&node->props));
    pd_decoration_init(&node->decoration);
    node->layer = pd_layer_state_default();
    if (action) {
        node->has_action = true;
        node->action = *action;
    }
    node->pushed_cursor = PD_CURSOR_DEFAULT;
    pd_scene_node *previous;
    if (pd_idmap_insert(&scene->nodes, id, &node, &previous)) {
        node_free(previous);
    }
    pd_scene_touch(scene, id, PD_DIRTY_ALL);
    pd_change created = change_of(PD_CHANGE_CREATED, id);
    created.node_kind = kind;
    push_change(scene, created);
    pd_scene_node *parent_node = node_at(scene, parent);
    if (parent_node) {
        ids_push(&parent_node->children, id);
        pd_scene_touch(scene, parent, PD_DIRTY_CHILDREN);
        push_change(scene, change_of(PD_CHANGE_CHILDREN, parent));
    }
}

static void scene_remove(pd_scene *scene, pd_node_id id) {
    pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return;
    }
    pd_node_id parent = node->parent;
    pd_scene_node *parent_node = node_at(scene, parent);
    if (parent_node) {
        ids_remove_all(&parent_node->children, id);
        pd_scene_touch(scene, parent, PD_DIRTY_CHILDREN);
        push_change(scene, change_of(PD_CHANGE_CHILDREN, parent));
    }
    pd_id_vec subtree = {NULL, 0, 0};
    collect_post_order(scene, id, &subtree);
    for (size_t i = 0; i < subtree.len; i++) {
        pd_node_id removed = subtree.items[i];
        pd_scene_node *gone;
        if (pd_idmap_remove(&scene->nodes, removed, &gone)) {
            pd_change change = change_of(PD_CHANGE_REMOVED, removed);
            change.node_kind = gone->kind;
            push_change(scene, change);
            node_free(gone);
        }
        pd_idmap_remove(&scene->layer_overrides, removed, NULL);
        pd_idmap_remove(&scene->unpainted_text, removed, NULL);
        pd_idmap_remove(&scene->motion, removed, NULL);
        remove_style_layers(scene, removed);
        pd_idmap_remove(&scene->scroll_offsets, removed, NULL);
        remove_backdrop(scene, removed);
        pd_idmap_remove(&scene->composited_fills, removed, NULL);
        if (ids_remove_first(&scene->overlays, removed)) {
            scene->overlays_dirty = true;
        }
        ids_remove_all(&scene->passive_overlays, removed);
        if (ids_remove_first(&scene->host_overlays, removed)) {
            scene->overlays_dirty = true;
        }
        ids_push(&scene->removed, removed);
    }
    ids_free(&subtree);
    if (scene->root == id) {
        scene->root = 0;
        scene->root_dirty = true;
    }
}

static void styled_values(const pd_scene *scene, pd_node_id id, pd_opt_style_value out[4]);

static void scene_update(pd_scene *scene, pd_node_id id, uint16_t key, const pam_value *value) {
    pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return;
    }
    float previous = 0.0f;
    const pam_value *current = pd_propmap_get(&node->props, key);
    bool has_previous = current && pd_value_as_number(current, &previous);
    int position = -1;
    for (int i = 0; i < 4; i++) {
        if (PD_TRANSITION_STYLES[i] == key) {
            position = i;
        }
    }
    pd_opt_style_value style_before = {false, {PD_STYLE_COLOR, 0, 0.0f}};
    if (position >= 0) {
        pd_opt_style_value values[4];
        styled_values(scene, id, values);
        style_before = values[position];
    }
    if (value) {
        if (current && pd_value_equal(current, value)) {
            return;
        }
        pd_propmap_insert(&node->props, key, value);
    } else if (!pd_propmap_remove(&node->props, key)) {
        return;
    }
    pd_change updated = change_of(PD_CHANGE_UPDATED, id);
    updated.key = key;
    push_change(scene, updated);
    if (position >= 0) {
        pd_opt_style_value values[4];
        styled_values(scene, id, values);
        if (!pd_opt_style_value_eq(style_before, values[position])) {
            pd_change style = change_of(PD_CHANGE_STYLE, id);
            style.key = key;
            style.style_previous = style_before;
            push_change(scene, style);
        }
    }
    pd_motion_property property;
    if (motion_property(key, &property)) {
        pd_change motion = change_of(PD_CHANGE_MOTION, id);
        motion.property = property;
        motion.has_previous = has_previous;
        motion.previous = has_previous ? previous : 0.0f;
        push_change(scene, motion);
    }
    pd_dirty dirty = pd_dirty_for(key);
    pd_node_id parent = node->parent;
    if (dirty & PD_DIRTY_CHILD_TEXT) {
        pd_id_vec children = {NULL, 0, 0};
        ids_assign(&children, node->children.items, node->children.len);
        for (size_t i = 0; i < children.len; i++) {
            pd_scene_touch(scene, children.items[i], PD_DIRTY_TEXT);
        }
        ids_free(&children);
    }
    if (dirty & PD_DIRTY_ORDER) {
        pd_scene_touch(scene, parent, PD_DIRTY_CHILDREN);
    }
    pd_scene_touch(scene, id, dirty);
}

static void reparent(pd_scene *scene, pd_node_id id, pd_node_id parent, uint32_t index) {
    pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return;
    }
    pd_node_id old_parent = node->parent;
    if (old_parent != parent) {
        pd_scene_node *old = node_at(scene, old_parent);
        if (old) {
            ids_remove_all(&old->children, id);
        }
        pd_scene_node *fresh = node_at(scene, parent);
        if (fresh) {
            ids_push(&fresh->children, id);
        }
        pd_scene_touch(scene, old_parent, PD_DIRTY_CHILDREN);
        push_change(scene, change_of(PD_CHANGE_CHILDREN, old_parent));
    }
    node->parent = parent;
    node->index = index;
    pd_scene_touch(scene, parent, PD_DIRTY_CHILDREN);
    push_change(scene, change_of(PD_CHANGE_CHILDREN, parent));
    pd_scene_touch(scene, id, PD_DIRTY_FRAME | PD_DIRTY_TEXT);
}

void pd_scene_apply(pd_scene *scene, const pam_mutation *mutations, size_t count) {
    scene->stats.batches += 1;
    scene->stats.mutations += count;
    for (size_t i = 0; i < count; i++) {
        const pam_mutation *m = &mutations[i];
        switch (m->kind) {
        case PAM_MUTATION_CREATE: {
            const pam_node *node = m->u.node;
            scene_insert(scene, node->id, node->parent, node->index, node->kind,
                         pd_propmap_from_properties(node->properties, node->property_count), NULL);
            break;
        }
        case PAM_MUTATION_REMOVE: scene_remove(scene, m->id); break;
        case PAM_MUTATION_UPDATE: scene_update(scene, m->id, m->key, m->has_value ? m->u.value : NULL); break;
        case PAM_MUTATION_MOVE: reparent(scene, m->id, m->parent, m->index); break;
        case PAM_MUTATION_LAYOUT:
            set_frame(scene, m->id, pd_rect_new(m->u.frame.x, m->u.frame.y, m->u.frame.width, m->u.frame.height));
            break;
        case PAM_MUTATION_SET_ROOT:
            if (scene->root != m->id) {
                scene->root = m->id;
                scene->root_dirty = true;
            }
            break;
        default: break;
        }
    }
}

/* ---- chrome created by the core -------------------------------------------- */

pd_node_id pd_scene_add_synthetic(pd_scene *scene, pd_node_id parent, uint8_t kind, pd_propmap *props, pd_rect frame,
                                  uint32_t order, const pd_action *action) {
    scene->next_synthetic += 1;
    pd_node_id id = PD_SYNTHETIC_BIT | scene->next_synthetic;
    pd_propmap taken = *props;
    memset(props, 0, sizeof *props);
    scene_insert(scene, id, parent, PD_SYNTHETIC_INDEX_BASE + order, kind, taken, action);
    set_frame(scene, id, frame);
    return id;
}

void pd_scene_set_prop(pd_scene *scene, pd_node_id id, uint16_t key, const pam_value *value) {
    scene_update(scene, id, key, value);
}

void pd_scene_set_synthetic_frame(pd_scene *scene, pd_node_id id, pd_rect frame) { set_frame(scene, id, frame); }

void pd_scene_remove_synthetic(pd_scene *scene, pd_node_id id) {
    if (id & PD_SYNTHETIC_BIT) {
        scene_remove(scene, id);
    }
}

/* ---- overrides --------------------------------------------------------------- */

void pd_scene_set_layer_override(pd_scene *scene, pd_node_id id, pd_layer_slot slot, pd_layer_override value) {
    if (!pd_idmap_contains(&scene->nodes, id)) {
        return;
    }
    bool inserted;
    pd_layer_override *slots = pd_idmap_entry(&scene->layer_overrides, id, &inserted);
    if (inserted) {
        for (int i = 0; i < PD_LAYER_SLOTS; i++) {
            slots[i] = PD_LAYER_OVERRIDE_NONE;
        }
    }
    if (pd_layer_override_eq(&slots[slot], &value)) {
        return;
    }
    slots[slot] = value;
    bool all_none = true;
    for (int i = 0; i < PD_LAYER_SLOTS; i++) {
        all_none = all_none && pd_layer_override_is_none(&slots[i]);
    }
    if (all_none) {
        pd_idmap_remove(&scene->layer_overrides, id, NULL);
    }
    pd_scene_touch(scene, id, PD_DIRTY_LAYER);
}

void pd_scene_set_text_painted(pd_scene *scene, pd_node_id id, bool painted) {
    bool changed = painted ? pd_idmap_remove(&scene->unpainted_text, id, NULL)
                           : !pd_idmap_insert(&scene->unpainted_text, id, NULL, NULL);
    if (changed) {
        pd_scene_touch(scene, id, PD_DIRTY_TEXT);
    }
}

pd_layer_override pd_scene_layer_override(const pd_scene *scene, pd_node_id id, pd_layer_slot slot) {
    const pd_layer_override *slots = pd_idmap_get(&scene->layer_overrides, id);
    return slots ? slots[slot] : PD_LAYER_OVERRIDE_NONE;
}

void pd_scene_set_motion(pd_scene *scene, pd_node_id id, pd_motion_values values) {
    if (!pd_idmap_contains(&scene->nodes, id)) {
        return;
    }
    if (pd_motion_values_is_empty(&values)) {
        if (!pd_idmap_remove(&scene->motion, id, NULL)) {
            return;
        }
    } else {
        pd_motion_values previous;
        if (pd_idmap_insert(&scene->motion, id, &values, &previous) && pd_motion_values_eq(&previous, &values)) {
            return;
        }
    }
    pd_scene_touch(scene, id, PD_DIRTY_LAYER);
}

pd_motion_values pd_scene_motion(const pd_scene *scene, pd_node_id id) {
    const pd_motion_values *values = pd_idmap_get(&scene->motion, id);
    pd_motion_values none;
    memset(&none, 0, sizeof none);
    return values ? *values : none;
}

float pd_scene_displayed(const pd_scene *scene, pd_node_id id, pd_motion_property property) {
    const pd_motion_values *values = pd_idmap_get(&scene->motion, id);
    float value;
    if (values && pd_motion_values_get(values, property, &value)) {
        return value;
    }
    pd_props props;
    if (pd_scene_effective_props(scene, id, &props) && pd_props_number(props, pd_motion_prop_key(property), &value)) {
        return value;
    }
    return pd_motion_default(property);
}

static void overlaid_motion(const pd_scene *scene, pd_node_id id, float out[PD_MOTION_PROPERTY_COUNT]) {
    pd_props props;
    bool has = pd_scene_effective_props(scene, id, &props);
    for (int i = 0; i < PD_MOTION_PROPERTY_COUNT; i++) {
        float value;
        out[i] = has && pd_props_number(props, pd_motion_prop_key((pd_motion_property)i), &value)
                     ? value
                     : pd_motion_default((pd_motion_property)i);
    }
}

static bool propmap_option_eq(const pd_propmap *a, const pd_propmap *b) {
    if (!a || !b) {
        return a == b;
    }
    return pd_propmap_equal(a, b);
}

void pd_scene_set_style_overlay(pd_scene *scene, pd_node_id id, pd_style_layer layer, pd_propmap *overlay) {
    pd_propmap taken = {NULL, 0, 0};
    bool has_overlay = false;
    if (overlay) {
        taken = *overlay;
        memset(overlay, 0, sizeof *overlay);
        has_overlay = !pd_propmap_is_empty(&taken);
        if (!has_overlay) {
            pd_propmap_free(&taken);
        }
    }
    if (!pd_idmap_contains(&scene->nodes, id)) {
        pd_propmap_free(&taken);
        return;
    }
    const pd_propmap *current = pd_scene_style_overlay(scene, id, layer);
    if (propmap_option_eq(current, has_overlay ? &taken : NULL)) {
        pd_propmap_free(&taken);
        return;
    }
    bool tracked = layer != PD_STYLE_LAYER_TRANSITION;
    float before[PD_MOTION_PROPERTY_COUNT], after[PD_MOTION_PROPERTY_COUNT];
    pd_opt_style_value styles_before[4], styles_after[4];
    overlaid_motion(scene, id, before);
    styled_values(scene, id, styles_before);
    bool inserted;
    style_layers *layers = pd_idmap_entry(&scene->style_overlays, id, &inserted);
    pd_propmap_free(&layers->maps[layer]);
    layers->has[layer] = has_overlay;
    layers->maps[layer] = taken;
    if (!layers->has[0] && !layers->has[1] && !layers->has[2]) {
        remove_style_layers(scene, id);
    }
    overlaid_motion(scene, id, after);
    styled_values(scene, id, styles_after);
    for (int position = 0; position < 4; position++) {
        if (tracked && !pd_opt_style_value_eq(styles_before[position], styles_after[position])) {
            pd_change change = change_of(PD_CHANGE_STYLE, id);
            change.key = PD_TRANSITION_STYLES[position];
            change.style_previous = styles_before[position];
            push_change(scene, change);
        }
    }
    for (int position = 0; position < PD_MOTION_PROPERTY_COUNT; position++) {
        if (tracked && before[position] != after[position]) {
            pd_change change = change_of(PD_CHANGE_MOTION, id);
            change.property = (pd_motion_property)position;
            change.has_previous = true;
            change.previous = before[position];
            push_change(scene, change);
        }
    }
    pd_scene_touch(scene, id, PD_DIRTY_DECORATION | PD_DIRTY_TEXT | PD_DIRTY_LAYER);
    const pd_scene_node *node = node_at(scene, id);
    if (node) {
        pd_scene_touch(scene, node->parent, PD_DIRTY_CHILDREN);
    }
}

const pd_propmap *pd_scene_style_overlay(const pd_scene *scene, pd_node_id id, pd_style_layer layer) {
    const style_layers *layers = pd_idmap_get(&scene->style_overlays, id);
    return layers && layers->has[layer] ? &layers->maps[layer] : NULL;
}

static void styled_values(const pd_scene *scene, pd_node_id id, pd_opt_style_value out[4]) {
    const pd_scene_node *node = node_at(scene, id);
    for (int i = 0; i < 4; i++) {
        out[i].some = false;
        out[i].value.kind = PD_STYLE_COLOR;
        out[i].value.color = 0;
        out[i].value.length = 0.0f;
    }
    if (!node) {
        return;
    }
    const style_layers *layers = pd_idmap_get(&scene->style_overlays, id);
    pd_props props = layers ? pd_props_with_overlays(&node->props, layers->has[0] ? &layers->maps[0] : NULL,
                                                     layers->has[1] ? &layers->maps[1] : NULL, NULL)
                            : pd_props_new(&node->props);
    for (int i = 0; i < 4; i++) {
        uint16_t key = PD_TRANSITION_STYLES[i];
        if (key == PD_KEY_BORDER_RADIUS) {
            float length;
            if (pd_props_number(props, key, &length)) {
                out[i].some = true;
                out[i].value.kind = PD_STYLE_LENGTH;
                out[i].value.length = length;
            }
        } else {
            int64_t argb;
            if (pd_props_integer(props, key, &argb)) {
                out[i].some = true;
                out[i].value.kind = PD_STYLE_COLOR;
                out[i].value.color = (uint32_t)argb;
            }
        }
    }
}

pd_opt_style_value pd_scene_styled_value(const pd_scene *scene, pd_node_id id, uint16_t key) {
    pd_opt_style_value values[4];
    for (int i = 0; i < 4; i++) {
        if (PD_TRANSITION_STYLES[i] == key) {
            styled_values(scene, id, values);
            return values[i];
        }
    }
    pd_opt_style_value none = {false, {PD_STYLE_COLOR, 0, 0.0f}};
    return none;
}

static bool backdrop_eq(const pd_backdrop_box *a, size_t a_len, const pd_backdrop_box *b, size_t b_len) {
    if (a_len != b_len) {
        return false;
    }
    for (size_t i = 0; i < a_len; i++) {
        if (!pd_backdrop_box_eq(&a[i], &b[i])) {
            return false;
        }
    }
    return true;
}

void pd_scene_set_backdrop_boxes(pd_scene *scene, pd_node_id id, const pd_backdrop_box *boxes, size_t count) {
    if (!pd_idmap_contains(&scene->nodes, id)) {
        return;
    }
    const backdrop_list *current = pd_idmap_get(&scene->backdrop_boxes, id);
    if (current ? backdrop_eq(current->items, current->len, boxes, count) : count == 0) {
        return;
    }
    if (count == 0) {
        remove_backdrop(scene, id);
    } else {
        backdrop_list list;
        list.items = pd_xmalloc(sizeof(pd_backdrop_box) * count);
        memcpy(list.items, boxes, sizeof(pd_backdrop_box) * count);
        list.len = count;
        backdrop_list previous;
        if (pd_idmap_insert(&scene->backdrop_boxes, id, &list, &previous)) {
            free(previous.items);
        }
    }
    pd_scene_touch(scene, id, PD_DIRTY_DECORATION);
}

const pd_backdrop_box *pd_scene_backdrop_boxes(const pd_scene *scene, pd_node_id id, size_t *count) {
    const backdrop_list *list = pd_idmap_get(&scene->backdrop_boxes, id);
    *count = list ? list->len : 0;
    return list ? list->items : NULL;
}

bool pd_scene_fill_composited(const pd_scene *scene, pd_node_id id) {
    return pd_idmap_contains(&scene->composited_fills, id);
}

void pd_scene_set_fill_composited(pd_scene *scene, pd_node_id id, bool composited) {
    if (!pd_idmap_contains(&scene->nodes, id) || pd_idmap_contains(&scene->composited_fills, id) == composited) {
        return;
    }
    if (composited) {
        pd_idmap_insert(&scene->composited_fills, id, NULL, NULL);
    } else {
        pd_idmap_remove(&scene->composited_fills, id, NULL);
    }
    pd_scene_touch(scene, id, PD_DIRTY_DECORATION);
}

bool pd_scene_effective_props(const pd_scene *scene, pd_node_id id, pd_props *out) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return false;
    }
    *out = overlaid(scene, node);
    return true;
}

void pd_scene_set_overlays(pd_scene *scene, const pd_node_id *overlays, size_t count) {
    if (!ids_equal(&scene->overlays, overlays, count)) {
        ids_assign(&scene->overlays, overlays, count);
        scene->overlays_dirty = true;
    }
}

const pd_node_id *pd_scene_overlays(const pd_scene *scene, size_t *count) {
    *count = scene->overlays.len;
    return scene->overlays.items;
}

void pd_scene_set_passive_overlays(pd_scene *scene, const pd_node_id *passive, size_t count) {
    ids_assign(&scene->passive_overlays, passive, count);
}

void pd_scene_set_window_roots(pd_scene *scene, const pd_node_id *roots, size_t count) {
    ids_assign(&scene->window_roots, roots, count);
}

void pd_scene_set_pointer_root(pd_scene *scene, bool has_root, pd_node_id root) {
    scene->has_pointer_root = has_root && pd_idmap_contains(&scene->nodes, root);
    scene->pointer_root = scene->has_pointer_root ? root : 0;
}

void pd_scene_set_host_overlays(pd_scene *scene, const pd_node_id *overlays, size_t count) {
    if (!ids_equal(&scene->host_overlays, overlays, count)) {
        ids_assign(&scene->host_overlays, overlays, count);
        scene->overlays_dirty = true;
    }
}

bool pd_scene_text_block(const pd_scene *scene, pd_node_id id, pd_text_block *out) {
    const pd_scene_node *node = node_at(scene, id);
    pd_text_content content;
    if (!node || !text_content(scene, node, overlaid(scene, node), &content)) {
        return false;
    }
    *out = content.block;
    return true;
}

void pd_scene_set_scroll_offset(pd_scene *scene, pd_node_id id, pd_point offset) {
    if (pd_idmap_contains(&scene->nodes, id)) {
        pd_idmap_insert(&scene->scroll_offsets, id, &offset, NULL);
    }
}

pd_point pd_scene_scroll_offset(const pd_scene *scene, pd_node_id id) {
    const pd_point *offset = pd_idmap_get(&scene->scroll_offsets, id);
    return offset ? *offset : PD_POINT_ZERO;
}

/* ---- queries ----------------------------------------------------------------- */

typedef struct ordered_child {
    float z;
    uint32_t index;
    pd_node_id id;
} ordered_child;

static int ordered_compare(const ordered_child *left, const ordered_child *right) {
    int order = pd_f32_total_cmp(left->z, right->z);
    if (order) {
        return order;
    }
    return left->index < right->index ? -1 : left->index > right->index ? 1 : 0;
}

/* Stable merge sort (Rust `sort_by`). */
static void merge_sort(ordered_child *items, ordered_child *scratch, size_t count) {
    if (count < 2) {
        return;
    }
    size_t half = count / 2;
    merge_sort(items, scratch, half);
    merge_sort(items + half, scratch, count - half);
    size_t i = 0, j = half, k = 0;
    while (i < half && j < count) {
        scratch[k++] = ordered_compare(&items[j], &items[i]) < 0 ? items[j++] : items[i++];
    }
    while (i < half) {
        scratch[k++] = items[i++];
    }
    while (j < count) {
        scratch[k++] = items[j++];
    }
    memcpy(items, scratch, sizeof(ordered_child) * count);
}

pd_node_id *pd_scene_ordered_children(const pd_scene *scene, pd_node_id id, size_t *count) {
    *count = 0;
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return NULL;
    }
    ordered_child *children = pd_xmalloc(sizeof(ordered_child) * (node->children.len + 1));
    size_t n = 0;
    for (size_t i = 0; i < node->children.len; i++) {
        const pd_scene_node *child = node_at(scene, node->children.items[i]);
        if (!child || child->kind == PD_KIND_MODAL) {
            continue;
        }
        children[n].z = pd_props_number_or(overlaid(scene, child), PD_KEY_Z_INDEX, 0.0f);
        children[n].index = child->index;
        children[n].id = node->children.items[i];
        n++;
    }
    ordered_child *scratch = pd_xmalloc(sizeof(ordered_child) * (n + 1));
    merge_sort(children, scratch, n);
    free(scratch);
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (n + 1));
    for (size_t i = 0; i < n; i++) {
        ids[i] = children[i].id;
    }
    free(children);
    *count = n;
    return ids;
}

bool pd_scene_is_within(const pd_scene *scene, pd_node_id id, pd_node_id ancestor) {
    pd_node_id current = id;
    for (;;) {
        if (current == ancestor) {
            return true;
        }
        const pd_scene_node *node = node_at(scene, current);
        if (node && node->parent != 0) {
            current = node->parent;
        } else {
            return false;
        }
    }
}

bool pd_scene_is_effectively_visible(const pd_scene *scene, pd_node_id id) {
    pd_node_id current = id;
    for (;;) {
        const pd_scene_node *node = node_at(scene, current);
        if (!node || !node->layer.visible) {
            return false;
        }
        if (node->kind == PD_KIND_MODAL) {
            return ids_contains(&scene->overlays, current) || ids_contains(&scene->window_roots, current);
        }
        if (node->parent == 0) {
            return true;
        }
        current = node->parent;
    }
}

static bool named(const pd_scene *scene, pd_node_id id, pd_str reference) {
    const pd_scene_node *node = node_at(scene, id);
    pd_str text;
    return node && pd_props_text(pd_scene_node_props(node), PD_KEY_NATIVE_REF, &text) && pd_str_eq(text, reference);
}

bool pd_scene_find_native_ref(const pd_scene *scene, pd_node_id scope, pd_str reference, pd_node_id *out) {
    pd_id_vec stack = {NULL, 0, 0};
    ids_push(&stack, scope);
    while (stack.len) {
        pd_node_id current = stack.items[--stack.len];
        if (named(scene, current, reference)) {
            ids_free(&stack);
            *out = current;
            return true;
        }
        const pd_scene_node *node = node_at(scene, current);
        if (node) {
            for (size_t i = node->children.len; i-- > 0;) {
                ids_push(&stack, node->children.items[i]);
            }
        }
    }
    ids_free(&stack);
    size_t position = 0;
    uint64_t key;
    while (pd_idmap_next(&scene->nodes, &position, &key, NULL)) {
        if (named(scene, key, reference)) {
            *out = key;
            return true;
        }
    }
    return false;
}

bool pd_scene_plain_text(const pd_scene *scene, pd_node_id id, pd_string *out) {
    const pd_scene_node *node = node_at(scene, id);
    pd_text_content content;
    if (!node || !text_content(scene, node, overlaid(scene, node), &content)) {
        return false;
    }
    pd_text_block_plain_text(&content.block, out);
    pd_text_content_free(&content);
    return true;
}

float pd_scene_visible_fraction(const pd_scene *scene, pd_node_id id, pd_size viewport) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return 0.0f;
    }
    float area = node->frame.width * node->frame.height;
    if (area <= 0.0f || !pd_scene_is_effectively_visible(scene, id)) {
        return 0.0f;
    }
    pd_point origin = pd_scene_window_origin(scene, id);
    float left = pd_maxf(origin.x, 0.0f), top = pd_maxf(origin.y, 0.0f);
    float right = pd_minf(origin.x + node->frame.width, viewport.width);
    float bottom = pd_minf(origin.y + node->frame.height, viewport.height);
    pd_node_id current = node->parent;
    const pd_scene_node *ancestor;
    while ((ancestor = node_at(scene, current)) != NULL) {
        if (ancestor->view_class == PAM_DESKTOP_VIEW_SCROLL || ancestor->decoration.clip) {
            pd_point at = pd_scene_window_origin(scene, current);
            left = pd_maxf(left, at.x);
            top = pd_maxf(top, at.y);
            right = pd_minf(right, at.x + ancestor->frame.width);
            bottom = pd_minf(bottom, at.y + ancestor->frame.height);
        }
        current = ancestor->parent;
    }
    return pd_clampf(pd_maxf(right - left, 0.0f) * pd_maxf(bottom - top, 0.0f) / area, 0.0f, 1.0f);
}

bool pd_scene_visible_rect(const pd_scene *scene, pd_node_id id, pd_rect *out) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return false;
    }
    pd_point origin = pd_scene_window_origin(scene, id);
    float left = origin.x, top = origin.y;
    float right = origin.x + node->frame.width, bottom = origin.y + node->frame.height;
    pd_node_id current = node->parent;
    const pd_scene_node *ancestor;
    while ((ancestor = node_at(scene, current)) != NULL) {
        if (ancestor->view_class == PAM_DESKTOP_VIEW_SCROLL || ancestor->decoration.clip) {
            pd_point at = pd_scene_window_origin(scene, current);
            left = pd_maxf(left, at.x);
            top = pd_maxf(top, at.y);
            right = pd_minf(right, at.x + ancestor->frame.width);
            bottom = pd_minf(bottom, at.y + ancestor->frame.height);
        }
        current = ancestor->parent;
    }
    if (right <= left || bottom <= top) {
        return false;
    }
    *out = pd_rect_new(left, top, right - left, bottom - top);
    return true;
}

static bool hit_test_node(const pd_scene *scene, pd_node_id id, pd_point point, pd_node_id *out) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return false;
    }
    if (!node->layer.visible || node->layer.opacity <= 0.0f) {
        return false;
    }
    int64_t pointer_events = pd_props_integer_or(pd_scene_node_props(node), PD_KEY_POINTER_EVENTS, 1);
    if (pointer_events == 2) {
        return false;
    }
    if (!pd_affine_is_identity(&node->layer.transform)) {
        pd_point origin = pd_rect_origin(node->frame);
        pd_affine inverse;
        if (!pd_affine_invert(&node->layer.transform, &inverse)) {
            return false;
        }
        pd_point local = pd_affine_apply(&inverse, pd_point_new(point.x - origin.x, point.y - origin.y));
        point = pd_point_new(local.x + origin.x, local.y + origin.y);
    }
    bool inside = pd_rect_contains(node->frame, point);
    bool clips = node->decoration.clip || node->view_class == PAM_DESKTOP_VIEW_SCROLL;
    if (!inside && clips) {
        return false;
    }
    if (pointer_events != 4) {
        const pd_point *offset = pd_idmap_get(&scene->scroll_offsets, id);
        pd_point child_point = offset ? pd_point_offset(point, offset->x, offset->y) : point;
        size_t count;
        pd_node_id *children = pd_scene_ordered_children(scene, id, &count);
        for (size_t i = count; i-- > 0;) {
            if (hit_test_node(scene, children[i], child_point, out)) {
                free(children);
                return true;
            }
        }
        free(children);
    }
    if (inside && pointer_events != 3) {
        *out = id;
        return true;
    }
    return false;
}

bool pd_scene_hit_test(const pd_scene *scene, pd_point point, pd_node_id *out) {
    if (scene->has_pointer_root) {
        return hit_test_node(scene, scene->pointer_root, point, out);
    }
    for (size_t i = scene->host_overlays.len; i-- > 0;) {
        if (hit_test_node(scene, scene->host_overlays.items[i], point, out)) {
            return true;
        }
    }
    for (size_t i = scene->overlays.len; i-- > 0;) {
        pd_node_id overlay = scene->overlays.items[i];
        if (ids_contains(&scene->passive_overlays, overlay)) {
            if (hit_test_node(scene, overlay, point, out)) {
                return true;
            }
            continue;
        }
        if (!hit_test_node(scene, overlay, point, out)) {
            *out = overlay;
        }
        return true;
    }
    return hit_test_node(scene, scene->root, point, out);
}

/* ---- accessibility ----------------------------------------------------------- */

static void descendant_text(const pd_scene *scene, pd_node_id id, pd_string *label) {
    pd_id_vec stack = {NULL, 0, 0};
    ids_push(&stack, id);
    int visited = 0;
    while (stack.len) {
        pd_node_id current = stack.items[--stack.len];
        visited += 1;
        if (visited > 64 || label->len > 240) {
            break;
        }
        const pd_scene_node *node = node_at(scene, current);
        if (!node) {
            continue;
        }
        if (current != id && pd_scene_node_is_text_bearing(node)) {
            pd_str text = pd_props_text_or_empty(pd_scene_node_props(node), PD_KEY_TEXT);
            if (text.len) {
                if (label->len) {
                    pd_string_push(label, ", ", 2);
                }
                pd_string_push_str(label, text);
                continue;
            }
        }
        for (size_t i = node->children.len; i-- > 0;) {
            ids_push(&stack, node->children.items[i]);
        }
    }
    ids_free(&stack);
}

static uint64_t push_accessibility(pd_scene *scene, pam_desktop_backend *backend, pd_node_id id) {
    pd_scene_node *node = node_at(scene, id);
    if (!node || pd_scene_node_is_synthetic(node)) {
        return 0;
    }
    bool pressable = pd_scene_node_is_pressable(node);
    pd_accessibility resolved;
    bool has = pd_accessibility_resolve(node->kind, pd_scene_node_props(node), pressable, &resolved);
    if (has && pressable && resolved.label.len == 0 && !pd_scene_node_is_text_bearing(node) && !resolved.hidden) {
        pd_string label = {NULL, 0, 0};
        descendant_text(scene, id, &label);
        pd_string_free(&resolved.label);
        resolved.label = label;
    }
    uint64_t fingerprint = has ? pd_accessibility_fingerprint(&resolved) : 0;
    if (fingerprint == node->pushed_accessibility) {
        if (has) {
            pd_accessibility_free(&resolved);
        }
        return 0;
    }
    if (has) {
        pd_view_arena arena = {NULL, 0, 0};
        pam_desktop_accessibility view;
        pd_view_accessibility(&arena, &resolved, &view);
        backend->vtable->set_accessibility(backend->self, id, &view);
        pd_view_arena_free(&arena);
        pd_accessibility_free(&resolved);
    } else {
        backend->vtable->set_accessibility(backend->self, id, NULL);
    }
    node->pushed_accessibility = fingerprint;
    return 1;
}

static bool unnamed_pressable_ancestor(const pd_scene *scene, pd_node_id id, pd_node_id *out) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node || !pd_scene_node_is_text_bearing(node)) {
        return false;
    }
    pd_node_id current = node->parent;
    for (int i = 0; i < 8; i++) {
        const pd_scene_node *ancestor = node_at(scene, current);
        if (!ancestor) {
            return false;
        }
        if (pd_scene_node_is_pressable(ancestor) && !pd_scene_node_is_text_bearing(ancestor)) {
            if (pd_scene_node_handles(ancestor, PD_KEY_ACCESSIBILITY_LABEL)) {
                return false;
            }
            *out = current;
            return true;
        }
        current = ancestor->parent;
    }
    return false;
}

/* ---- geometry ---------------------------------------------------------------- */

pd_point pd_scene_window_origin(const pd_scene *scene, pd_node_id id) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return PD_POINT_ZERO;
    }
    return pd_scene_window_point(scene, id, pd_rect_origin(node->frame));
}

pd_point pd_scene_window_point(const pd_scene *scene, pd_node_id id, pd_point point) {
    pd_node_id current = id;
    const pd_scene_node *node;
    while ((node = node_at(scene, current)) != NULL) {
        if (!pd_affine_is_identity(&node->layer.transform)) {
            pd_point origin = pd_rect_origin(node->frame);
            pd_point moved = pd_affine_apply(&node->layer.transform, pd_point_new(point.x - origin.x, point.y - origin.y));
            point = pd_point_new(moved.x + origin.x, moved.y + origin.y);
        }
        if (node->parent == 0) {
            break;
        }
        const pd_point *offset = pd_idmap_get(&scene->scroll_offsets, node->parent);
        if (offset) {
            point = pd_point_offset(point, -offset->x, -offset->y);
        }
        current = node->parent;
    }
    return point;
}

static pd_rect relative_frame(const pd_scene *scene, const pd_scene_node *node) {
    float scale = scene->environment.scale;
    pd_rect own = pd_rect_snapped(node->frame, scale);
    if (node->kind == PD_KIND_MODAL) {
        return own;
    }
    const pd_scene_node *parent = node_at(scene, node->parent);
    if (parent) {
        pd_point origin = pd_rect_origin(pd_rect_snapped(parent->frame, scale));
        return pd_rect_translate(own, -origin.x, -origin.y);
    }
    return own;
}

/* ---- text -------------------------------------------------------------------- */

static pd_text_align text_align(const pd_scene *scene, const pd_scene_node *node, pd_props props) {
    int64_t align;
    if (pd_props_integer(props, PD_KEY_TEXT_ALIGN, &align)) {
        switch (align) {
        case 2: return PD_ALIGN_CENTER;
        case 3: return PD_ALIGN_END;
        case 4: return PD_ALIGN_JUSTIFY;
        default: return PD_ALIGN_START;
        }
    }
    if (node->kind == PD_KIND_BUTTON) {
        return PD_ALIGN_CENTER;
    }
    const pd_scene_node *parent = node_at(scene, node->parent);
    if (!parent) {
        return PD_ALIGN_START;
    }
    bool allocated = pd_props_has(props, PD_KEY_WIDTH) || pd_props_has(props, PD_KEY_MIN_WIDTH) ||
                     pd_props_number_or(props, PD_KEY_FLEX_GROW, 0.0f) > 0.0f;
    if (allocated) {
        return PD_ALIGN_START;
    }
    pd_props parent_props = pd_scene_node_props(parent);
    int64_t default_direction = parent->kind == PD_KIND_ROW ? 2 : 1;
    int64_t direction = pd_props_integer_or(parent_props, PD_KEY_FLEX_DIRECTION, default_direction);
    int64_t alignment;
    if (direction == 1 || direction == 3) {
        int64_t authored;
        if (!pd_props_integer(props, PD_KEY_ALIGN_SELF, &authored) || authored == 4) {
            alignment = pd_props_integer_or(parent_props, PD_KEY_ALIGN_ITEMS, 4);
        } else {
            alignment = authored;
        }
    } else {
        alignment = pd_props_integer_or(parent_props, PD_KEY_JUSTIFY_CONTENT, 1);
    }
    switch (alignment) {
    case 2: return PD_ALIGN_CENTER;
    case 3: return PD_ALIGN_END;
    default: return PD_ALIGN_START;
    }
}

static void layout_border(const pd_scene *scene, const pd_scene_node *node, float out[4]);

static bool text_content(const pd_scene *scene, const pd_scene_node *node, pd_props props, pd_text_content *out) {
    if (!pd_scene_node_is_text_bearing(node)) {
        return false;
    }
    pd_text_source source = pd_text_source_from_props(node->kind, props, scene->environment.font_scale);
    if (source.text.len == 0) {
        return false;
    }
    memset(out, 0, sizeof *out);
    pd_color shadow_color;
    if (!pd_props_color(props, PD_KEY_TEXT_SHADOW_COLOR, &shadow_color)) {
        shadow_color = PD_COLOR_TRANSPARENT;
    }
    pd_opt_color color = {false, PD_COLOR_TRANSPARENT};
    color.some = pd_props_color(props, PD_KEY_TEXT_COLOR, &color.value);
    pd_text_block *block = &out->block;
    pd_text_block_init(block);
    pd_text_source_styled(&source, color, pd_props_integer_or(props, PD_KEY_TEXT_DECORATION, 1), block);
    block->align = text_align(scene, node, props);
    block->wrap = pd_text_wrap_from_break_strategy(source.break_strategy);
    block->hyphens = source.hyphenation > 1;
    block->max_lines = source.max_lines;
    int64_t mode;
    if (pd_props_integer(props, PD_KEY_TEXT_ELLIPSIZE_MODE, &mode)) {
        block->ellipsize = mode == 2 ? PD_ELLIPSIZE_HEAD : mode == 3 ? PD_ELLIPSIZE_MIDDLE
                                                       : mode == 4 ? PD_ELLIPSIZE_CLIP
                                                                   : PD_ELLIPSIZE_TAIL;
    } else {
        block->ellipsize = PD_ELLIPSIZE_TAIL;
    }
    block->line_height = source.line_height * source.font_scale;
    if (!pd_color_is_transparent(shadow_color)) {
        block->has_shadow = true;
        block->shadow.offset = pd_point_new(pd_props_number_or(props, PD_KEY_TEXT_SHADOW_OFFSET_X, 0.0f),
                                            pd_props_number_or(props, PD_KEY_TEXT_SHADOW_OFFSET_Y, 0.0f));
        block->shadow.radius = pd_maxf(pd_props_number_or(props, PD_KEY_TEXT_SHADOW_RADIUS, 0.0f), 0.0f);
        block->shadow.color = shadow_color;
    }
    block->selectable = pd_props_flag_or(props, PD_KEY_TEXT_SELECTABLE, false);
    block->antialiased = pd_str_eq_c(pd_props_text_or_empty(props, PD_KEY_FONT_SMOOTHING), "antialiased");
    pd_insets padding = pd_props_padding(props);
    float border[4];
    layout_border(scene, node, border);
    out->insets = pd_insets_new(padding.left + border[0], padding.top + border[1], padding.right + border[2],
                                padding.bottom + border[3]);
    out->vertical = PAM_DESKTOP_VERTICAL_CENTER;
    int64_t level;
    out->is_inline = pd_props_integer(props, PD_KEY_INLINE_LEVEL, &level) && level == 1;
    return true;
}

static pd_layer_state resolve_layer(const pd_scene *scene, const pd_scene_node *node, pd_props props) {
    pd_size size = pd_rect_size(node->frame);
    pd_layer_state layer;
    const pd_motion_values *motion = pd_idmap_get(&scene->motion, node->id);
    if (!motion) {
        layer.opacity = pd_clampf(pd_props_number_or(props, PD_KEY_OPACITY, 1.0f), 0.0f, 1.0f);
        layer.transform = pd_resolve_transform(props, size);
        layer.visible = pd_props_flag_or(props, PD_KEY_VISIBLE, true);
    } else {
#define MOTION_OR(property, key, fallback)                                                                             \
    (motion->has[property] ? motion->value[property] : pd_props_number_or(props, key, fallback))
        float translate_x = MOTION_OR(PD_MOTION_TRANSLATE_X, PD_KEY_TRANSLATION_X, 0.0f) +
                            pd_props_number_or(props, PD_KEY_TRANSLATION_X_PERCENT, 0.0f) / 100.0f * size.width;
        float translate_y = MOTION_OR(PD_MOTION_TRANSLATE_Y, PD_KEY_TRANSLATION_Y, 0.0f) +
                            pd_props_number_or(props, PD_KEY_TRANSLATION_Y_PERCENT, 0.0f) / 100.0f * size.height;
        layer.opacity = pd_clampf(MOTION_OR(PD_MOTION_OPACITY, PD_KEY_OPACITY, 1.0f), 0.0f, 1.0f);
        float scale_x = MOTION_OR(PD_MOTION_SCALE_X, PD_KEY_SCALE_X, 1.0f);
        float scale_y = MOTION_OR(PD_MOTION_SCALE_Y, PD_KEY_SCALE_Y, 1.0f);
        float rotate = MOTION_OR(PD_MOTION_ROTATE, PD_KEY_ROTATION, 0.0f);
#undef MOTION_OR
        layer.transform =
            pd_compose_transform(translate_x, translate_y, scale_x, scale_y, rotate, pd_transform_origin(props, size));
        layer.visible = pd_props_flag_or(props, PD_KEY_VISIBLE, true);
    }
    const pd_layer_override *slots = pd_idmap_get(&scene->layer_overrides, node->id);
    if (slots) {
        for (int i = 0; i < PD_LAYER_SLOTS; i++) {
            layer.opacity *= pd_clampf(slots[i].opacity, 0.0f, 1.0f);
            if (!pd_affine_is_identity(&slots[i].transform)) {
                layer.transform = pd_affine_then(&layer.transform, &slots[i].transform);
            }
            layer.visible = layer.visible && !slots[i].hidden;
        }
    }
    return layer;
}

/* ---- collapsed borders (CSS 2.1 §17.6.2) ------------------------------------- */

typedef struct candidate {
    bool some;
    float width;
    pd_color color;
    uint8_t rank;
} candidate;

static bool table_role(const pd_scene *scene, pd_node_id id, int64_t *out) {
    const pd_scene_node *node = node_at(scene, id);
    return node && pd_props_integer(pd_scene_node_props(node), PD_KEY_TABLE_DISPLAY, out);
}

static bool has_table_role(const pd_scene *scene, pd_node_id id, int64_t role) {
    int64_t value;
    return table_role(scene, id, &value) && value == role;
}

static void shown_children(const pd_scene *scene, pd_node_id id, pd_id_vec *out) {
    out->len = 0;
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) {
        const pd_scene_node *child = node_at(scene, node->children.items[i]);
        if (child && pd_props_flag_or(pd_scene_node_props(child), PD_KEY_VISIBLE, true)) {
            ids_push(out, node->children.items[i]);
        }
    }
}

/* The collapsing table a cell, row or row group belongs to, with its rows. */
static bool collapsing_table(const pd_scene *scene, pd_node_id id, pd_node_id *table, pd_id_vec *rows) {
    const pd_scene_node *start = node_at(scene, id);
    if (!start) {
        return false;
    }
    pd_node_id current = start->parent;
    for (int i = 0; i < 3; i++) {
        const pd_scene_node *node = node_at(scene, current);
        if (!node) {
            return false;
        }
        if (has_table_role(scene, current, 1)) {
            int64_t collapse;
            if (!pd_props_integer(pd_scene_node_props(node), PD_KEY_BORDER_COLLAPSE, &collapse) || collapse != 2) {
                return false;
            }
            if (rows) {
                rows->len = 0;
                pd_id_vec shown = {NULL, 0, 0}, nested = {NULL, 0, 0};
                shown_children(scene, current, &shown);
                for (size_t k = 0; k < shown.len; k++) {
                    if (has_table_role(scene, shown.items[k], 3)) {
                        ids_push(rows, shown.items[k]);
                    } else {
                        shown_children(scene, shown.items[k], &nested);
                        for (size_t n = 0; n < nested.len; n++) {
                            ids_push(rows, nested.items[n]);
                        }
                    }
                }
                ids_free(&shown);
                ids_free(&nested);
            }
            *table = current;
            return true;
        }
        current = node->parent;
    }
    return false;
}

static candidate make_candidate(const pd_scene *scene, bool has_id, pd_node_id id, int side, uint8_t rank) {
    candidate c = {false, 0.0f, PD_COLOR_TRANSPARENT, 0};
    const pd_scene_node *node = has_id ? node_at(scene, id) : NULL;
    if (!node) {
        return c;
    }
    pd_decoration decoration = pd_decoration_resolve(node->kind, overlaid(scene, node));
    c.some = true;
    c.width = decoration.border.widths[side];
    c.color = decoration.border.colors[side];
    c.rank = rank;
    pd_decoration_free(&decoration);
    return c;
}

static candidate widest(const candidate *candidates, size_t count) {
    candidate best = {false, 0.0f, PD_COLOR_TRANSPARENT, 0};
    for (size_t i = 0; i < count; i++) {
        const candidate *c = &candidates[i];
        if (!c->some) {
            continue;
        }
        if (best.some && (best.width > c->width || (best.width == c->width && best.rank >= c->rank))) {
            continue;
        }
        if (c->width > 0.0f) {
            best = *c;
        }
    }
    if (!best.some) {
        candidate none = {true, 0.0f, PD_COLOR_TRANSPARENT, 0};
        return none;
    }
    return best;
}

static bool id_at(const pd_scene *scene, bool has_row, pd_node_id row, size_t column, pd_node_id *out) {
    if (!has_row) {
        return false;
    }
    pd_id_vec cells = {NULL, 0, 0};
    shown_children(scene, row, &cells);
    bool found = column < cells.len;
    if (found) {
        *out = cells.items[column];
    }
    ids_free(&cells);
    return found;
}

static bool cell_lines(const pd_scene *scene, pd_node_id cell, candidate lines[4], bool outer[4]) {
    const pd_scene_node *node = node_at(scene, cell);
    if (!node || !has_table_role(scene, cell, 4)) {
        return false;
    }
    pd_node_id row = node->parent;
    pd_node_id table;
    pd_id_vec rows = {NULL, 0, 0}, cells = {NULL, 0, 0};
    bool ok = false;
    if (!collapsing_table(scene, cell, &table, &rows)) {
        goto done;
    }
    size_t r = 0, c = 0;
    bool found = false;
    for (size_t i = 0; i < rows.len; i++) {
        if (rows.items[i] == row) {
            r = i;
            found = true;
            break;
        }
    }
    if (!found) {
        goto done;
    }
    shown_children(scene, row, &cells);
    found = false;
    for (size_t i = 0; i < cells.len; i++) {
        if (cells.items[i] == cell) {
            c = i;
            found = true;
            break;
        }
    }
    if (!found) {
        goto done;
    }
    enum { LEFT = 0, TOP = 1, RIGHT = 2, BOTTOM = 3 };
    const uint8_t cell_rank = 2, row_rank = 1, table_rank = 0;
    bool has_previous = r > 0;
    pd_node_id previous = has_previous ? rows.items[r - 1] : 0;
    bool has_next = r + 1 < rows.len;
    pd_node_id next = has_next ? rows.items[r + 1] : 0;
    pd_node_id at_id = 0;
    bool has_at;

    has_at = id_at(scene, has_previous, previous, c, &at_id);
    candidate top_set[5] = {
        make_candidate(scene, has_at, at_id, BOTTOM, cell_rank),
        make_candidate(scene, true, cell, TOP, cell_rank),
        make_candidate(scene, has_previous, previous, BOTTOM, row_rank),
        make_candidate(scene, true, row, TOP, row_rank),
        make_candidate(scene, r == 0, table, TOP, table_rank),
    };
    has_at = id_at(scene, has_next, next, c, &at_id);
    candidate bottom_set[5] = {
        make_candidate(scene, true, cell, BOTTOM, cell_rank),
        make_candidate(scene, has_at, at_id, TOP, cell_rank),
        make_candidate(scene, true, row, BOTTOM, row_rank),
        make_candidate(scene, has_next, next, TOP, row_rank),
        make_candidate(scene, !has_next, table, BOTTOM, table_rank),
    };
    bool last = c + 1 == cells.len;
    candidate left_set[4] = {
        make_candidate(scene, c > 0, c > 0 ? cells.items[c - 1] : 0, RIGHT, cell_rank),
        make_candidate(scene, true, cell, LEFT, cell_rank),
        make_candidate(scene, c == 0, row, LEFT, row_rank),
        make_candidate(scene, c == 0, table, LEFT, table_rank),
    };
    candidate right_set[4] = {
        make_candidate(scene, true, cell, RIGHT, cell_rank),
        make_candidate(scene, c + 1 < cells.len, c + 1 < cells.len ? cells.items[c + 1] : 0, LEFT, cell_rank),
        make_candidate(scene, last, row, RIGHT, row_rank),
        make_candidate(scene, last, table, RIGHT, table_rank),
    };
    lines[LEFT] = widest(left_set, 4);
    lines[TOP] = widest(top_set, 5);
    lines[RIGHT] = widest(right_set, 4);
    lines[BOTTOM] = widest(bottom_set, 5);
    outer[0] = c == 0;
    outer[1] = r == 0;
    outer[2] = last;
    outer[3] = !has_next;
    ok = true;
done:
    ids_free(&rows);
    ids_free(&cells);
    return ok;
}

static bool follows(float edge, float width, float scale) {
    return pd_roundf((edge - width / 2.0f) * scale) >= pd_roundf(edge * scale);
}

static bool collapsed_border(const pd_scene *scene, pd_node_id id, pd_border *out) {
    int64_t role;
    if (!table_role(scene, id, &role)) {
        return false;
    }
    if (role == 4) {
        candidate lines[4];
        bool outer[4];
        if (!cell_lines(scene, id, lines, outer)) {
            return false;
        }
        const pd_scene_node *node = node_at(scene, id);
        if (!node) {
            return false;
        }
        pd_rect frame = node->frame;
        float scale = pd_maxf(scene->environment.scale, FLT_EPSILON);
        bool paints[4] = {
            outer[0] || follows(frame.x, lines[0].width, scale),
            outer[1] || follows(frame.y, lines[1].width, scale),
            outer[2] || !follows(frame.x + frame.width, lines[2].width, scale),
            outer[3] || !follows(frame.y + frame.height, lines[3].width, scale),
        };
        memset(out, 0, sizeof *out);
        for (int side = 0; side < 4; side++) {
            if (paints[side]) {
                out->widths[side] = lines[side].width;
                out->colors[side] = lines[side].color;
            }
        }
        return true;
    }
    if (role >= 1 && role <= 3) {
        pd_node_id table;
        bool belongs = collapsing_table(scene, id, &table, NULL);
        if (!belongs) {
            const pd_scene_node *node = node_at(scene, id);
            int64_t collapse;
            belongs = role == 1 && node &&
                      pd_props_integer(pd_scene_node_props(node), PD_KEY_BORDER_COLLAPSE, &collapse) && collapse == 2;
        }
        if (belongs) {
            memset(out, 0, sizeof *out);
            return true;
        }
        return false;
    }
    return false;
}

static void layout_border(const pd_scene *scene, const pd_scene_node *node, float out[4]) {
    candidate lines[4];
    bool outer[4];
    if (cell_lines(scene, node->id, lines, outer)) {
        for (int i = 0; i < 4; i++) {
            out[i] = lines[i].width / 2.0f;
        }
    } else {
        memcpy(out, node->decoration.border.widths, sizeof(float) * 4);
    }
}

/* ---- flush --------------------------------------------------------------------- */

static bool scroll_config_eq(const pam_desktop_scroll_config *a, const pam_desktop_scroll_config *b) {
    return a->horizontal == b->horizontal && a->both == b->both && a->enabled == b->enabled &&
           a->shows_indicators == b->shows_indicators && a->has_scrollbar_thickness == b->has_scrollbar_thickness &&
           (!a->has_scrollbar_thickness || a->scrollbar_thickness == b->scrollbar_thickness) &&
           a->has_scrollbar_color == b->has_scrollbar_color &&
           (!a->has_scrollbar_color || memcmp(&a->scrollbar_color, &b->scrollbar_color, sizeof(pam_desktop_color)) == 0) &&
           a->has_scrollbar_track == b->has_scrollbar_track &&
           (!a->has_scrollbar_track || memcmp(&a->scrollbar_track, &b->scrollbar_track, sizeof(pam_desktop_color)) == 0) &&
           a->reserved_gutter == b->reserved_gutter && a->thumb_inset == b->thumb_inset;
}

static bool text_geometry_eq(pam_desktop_text_geometry a, pam_desktop_text_geometry b) {
    return a.wrap_width == b.wrap_width && a.offset_x == b.offset_x && a.offset_y == b.offset_y && a.height == b.height;
}

static void push_decoration(pam_desktop_backend *backend, pd_node_id id, const pd_decoration *decoration) {
    pd_view_arena arena = {NULL, 0, 0};
    pam_desktop_decoration view;
    pd_view_decoration(&arena, decoration, &view);
    backend->vtable->set_decoration(backend->self, id, &view);
    pd_view_arena_free(&arena);
}

static pam_desktop_scroll_config scroll_config(pd_props props) {
    pam_desktop_scroll_config config;
    memset(&config, 0, sizeof config);
    config.horizontal = pd_props_flag_or(props, PD_KEY_SCROLL_HORIZONTAL, false) ||
                        pd_props_flag_or(props, PD_KEY_LIST_HORIZONTAL, false);
    config.both = pd_props_flag_or(props, PD_KEY_SCROLL_BOTH_AXES, false);
    config.enabled = pd_props_flag_or(props, PD_KEY_SCROLL_ENABLED, true);
    config.shows_indicators = pd_props_flag_or(props, PD_KEY_SHOWS_SCROLL_INDICATOR, true);
    float thickness;
    int64_t width;
    bool has_width = pd_props_integer(props, PD_KEY_SCROLLBAR_WIDTH, &width);
    bool has_thickness = pd_props_number(props, PD_KEY_SCROLLBAR_THICKNESS, &thickness);
    if (has_thickness) {
        config.has_scrollbar_thickness = true;
        config.scrollbar_thickness = thickness;
    } else if (has_width && width == 2) {
        config.has_scrollbar_thickness = true;
        config.scrollbar_thickness = PAM_DESKTOP_SCROLLBAR_GUTTER_THIN;
    } else if (has_width && width == 3) {
        config.has_scrollbar_thickness = true;
        config.scrollbar_thickness = 0.0f;
    }
    pd_color color;
    if (pd_props_color(props, PD_KEY_SCROLLBAR_COLOR, &color)) {
        config.has_scrollbar_color = true;
        config.scrollbar_color = pd_view_color(color);
    }
    if (pd_props_color(props, PD_KEY_SCROLLBAR_TRACK_COLOR, &color)) {
        config.has_scrollbar_track = true;
        config.scrollbar_track = pd_view_color(color);
    }
    int64_t gutter;
    bool authored_bar = (has_width && width == 2) || (has_thickness && thickness > 0.0f) ||
                        (config.has_scrollbar_color && (has_width ? width : 1) == 1 && !has_thickness);
    config.reserved_gutter = (pd_props_integer(props, PD_KEY_SCROLLBAR_GUTTER, &gutter) ? gutter : 1) >= 2 ||
                             (authored_bar && !pd_props_flag_or(props, PD_KEY_LIST_HORIZONTAL, false));
    config.thumb_inset = !has_thickness && has_width && width == 2 ? 2.0f : 0.0f;
    return config;
}

void pd_scene_flush(pd_scene *scene, pam_desktop_backend *backend, pd_window_id window) {
    const pam_desktop_backend_vtable *vt = backend->vtable;
    void *self = backend->self;
    uint64_t commands = 0;
    bool dump_frames = false;
    if (pd_frame_dump_enabled()) {
        for (size_t i = 0; i < scene->touched.len && !dump_frames; i++) {
            const pd_scene_node *node = node_at(scene, scene->touched.items[i]);
            dump_frames = node && (node->dirty & PD_DIRTY_FRAME);
        }
    }

    /* 1. Views of removed nodes (children before their parents). */
    for (size_t i = 0; i < scene->removed.len; i++) {
        vt->destroy_view(self, scene->removed.items[i]);
        commands += 1;
    }
    scene->removed.len = 0;

    pd_id_vec touched = scene->touched;
    memset(&scene->touched, 0, sizeof scene->touched);

    /* 2. New views, parents first. */
    for (size_t i = 0; i < touched.len; i++) {
        const pd_scene_node *node = node_at(scene, touched.items[i]);
        if (node && (node->dirty & PD_DIRTY_CREATED)) {
            vt->create_view(self, touched.items[i], node->view_class);
            commands += 1;
        }
    }

    /* 3. Paint state. */
    pd_id_vec relabel = {NULL, 0, 0};
    for (size_t t = 0; t < touched.len; t++) {
        pd_node_id id = touched.items[t];
        pd_scene_node *node = node_at(scene, id);
        if (!node) {
            continue;
        }
        pd_dirty dirty = node->dirty;
        if (dirty & PD_DIRTY_DECORATION) {
            pd_decoration decoration = pd_decoration_resolve(node->kind, overlaid(scene, node));
            pd_border border;
            if (collapsed_border(scene, id, &border)) {
                decoration.border = border;
            }
            decoration.fill_composited = pd_idmap_contains(&scene->composited_fills, id);
            const backdrop_list *shadows = pd_idmap_get(&scene->backdrop_boxes, id);
            if (shadows) {
                pd_decoration_set_backdrop_boxes(&decoration, shadows->items, shadows->len);
            }
            if ((dirty & PD_DIRTY_CREATED) || !pd_decoration_eq(&decoration, &node->decoration)) {
                if (!((dirty & PD_DIRTY_CREATED) && pd_decoration_is_plain(&decoration))) {
                    push_decoration(backend, id, &decoration);
                    commands += 1;
                }
                pd_decoration_free(&node->decoration);
                node->decoration = decoration;
            } else {
                pd_decoration_free(&decoration);
            }
        }
        pd_props props = overlaid(scene, node);
        if ((dirty & PD_DIRTY_TEXT) && pd_scene_node_is_text_bearing(node)) {
            pd_text_content content;
            bool has_content =
                !pd_idmap_contains(&scene->unpainted_text, id) && text_content(scene, node, props, &content);
            if (has_content || node->has_text) {
                if (has_content) {
                    pd_view_arena arena = {NULL, 0, 0};
                    pam_desktop_text_content view;
                    pd_view_text_content(&arena, &content, &view);
                    vt->set_text(self, id, &view);
                    pd_view_arena_free(&arena);
                } else {
                    vt->set_text(self, id, NULL);
                }
                commands += 1;
            }
            if (has_content) {
                pd_text_content_free(&content);
            }
            node->has_text = has_content;
        }
        props = overlaid(scene, node);
        if (dirty & PD_DIRTY_LAYER) {
            pd_layer_state layer = resolve_layer(scene, node, props);
            if (!pd_layer_state_eq(layer, node->layer)) {
                pam_desktop_layer_state view = pd_view_layer(layer);
                vt->set_layer(self, id, &view);
                commands += 1;
                node->layer = layer;
            }
        }
        if (dirty & PD_DIRTY_CONFIG) {
            pd_props own = pd_scene_node_props(node);
            bool selectable = pd_scene_node_is_text_bearing(node) && pd_props_flag_or(own, PD_KEY_TEXT_SELECTABLE, false);
            pd_str cursor_name;
            pd_cursor cursor = pd_props_text(own, PD_KEY_CURSOR, &cursor_name)
                                   ? pd_cursor_parse(cursor_name)
                                   : (selectable ? PD_CURSOR_TEXT : PD_CURSOR_DEFAULT);
            pd_str tooltip;
            bool has_tooltip = pd_props_text(own, PD_KEY_TOOLTIP, &tooltip) && tooltip.len > 0;
            bool cursor_changed = cursor != node->pushed_cursor;
            bool tooltip_changed = has_tooltip || node->has_tooltip;
            if (cursor_changed) {
                vt->set_cursor(self, id, (pam_desktop_cursor)cursor);
                commands += 1;
            }
            if (tooltip_changed) {
                if (has_tooltip) {
                    pd_view_arena arena = {NULL, 0, 0};
                    pam_desktop_str text = pd_view_str(&arena, tooltip);
                    vt->set_tooltip(self, id, &text);
                    pd_view_arena_free(&arena);
                } else {
                    vt->set_tooltip(self, id, NULL);
                }
                commands += 1;
            }
            if (cursor_changed || tooltip_changed) {
                node->pushed_cursor = cursor;
                node->has_tooltip = has_tooltip;
            }
        }
        if (dirty & PD_DIRTY_CONFIG) {
            commands += push_accessibility(scene, backend, id);
            pd_props own = pd_scene_node_props(node);
            pd_str keys = pd_str_c("");
            if (node->kind == PD_KIND_TERMINAL) {
                keys = pd_str_c(PD_TERMINAL_CAPTURED_KEYS);
            } else if (pd_scene_node_handles(node, PD_KEY_ON_KEY_DOWN) && pd_props_flag_or(own, PD_KEY_ENABLED, true)) {
                pd_str capture;
                if (pd_props_text(own, PD_KEY_CAPTURE_KEYS, &capture) && capture.len <= 512) {
                    keys = capture;
                }
            }
            if (vt->set_key_capture) {
                pd_view_arena arena = {NULL, 0, 0};
                vt->set_key_capture(self, id, pd_view_str(&arena, keys));
                pd_view_arena_free(&arena);
            }
            if (node->kind == PD_KIND_TERMINAL && vt->set_text_input) {
                vt->set_text_input(self, id, true);
            }
            int64_t mode = pd_props_integer_or(own, PD_KEY_POINTER_EVENTS, 1);
            if (vt->set_pointer_events) {
                vt->set_pointer_events(self, id, !(mode == 2 || mode == 3), !(mode == 2 || mode == 4));
            }
        }
        if (dirty & PD_DIRTY_TEXT) {
            pd_node_id ancestor;
            if (unnamed_pressable_ancestor(scene, id, &ancestor) && !ids_contains(&relabel, ancestor)) {
                ids_push(&relabel, ancestor);
            }
        }
        if ((dirty & PD_DIRTY_CONFIG) &&
            (node->view_class == PAM_DESKTOP_VIEW_BOX || node->kind == PD_KIND_TERMINAL)) {
            bool focusable = (pd_scene_node_is_pressable(node) || node->kind == PD_KIND_TERMINAL) &&
                             pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true);
            if (focusable != node->pushed_focusable) {
                vt->set_focusable(self, id, focusable);
                commands += 1;
                node->pushed_focusable = focusable;
            }
        }
    }

    for (size_t i = 0; i < relabel.len; i++) {
        commands += push_accessibility(scene, backend, relabel.items[i]);
    }
    ids_free(&relabel);

    /* 4. Structure. */
    for (size_t t = 0; t < touched.len; t++) {
        const pd_scene_node *node = node_at(scene, touched.items[t]);
        if (node && (node->dirty & PD_DIRTY_CHILDREN)) {
            size_t count;
            pd_node_id *children = pd_scene_ordered_children(scene, touched.items[t], &count);
            vt->set_children(self, touched.items[t], children, count);
            free(children);
            commands += 1;
        }
    }
    if (scene->root_dirty) {
        scene->root_dirty = false;
        bool has_root = pd_idmap_contains(&scene->nodes, scene->root);
        vt->set_window_root(self, window, has_root, has_root ? scene->root : 0);
        commands += 1;
    }
    if (scene->overlays_dirty) {
        scene->overlays_dirty = false;
        if (scene->host_overlays.len == 0) {
            vt->set_window_overlays(self, window, scene->overlays.items, scene->overlays.len);
        } else {
            pd_id_vec stacked = {NULL, 0, 0};
            for (size_t i = 0; i < scene->overlays.len; i++) {
                ids_push(&stacked, scene->overlays.items[i]);
            }
            for (size_t i = 0; i < scene->host_overlays.len; i++) {
                ids_push(&stacked, scene->host_overlays.items[i]);
            }
            vt->set_window_overlays(self, window, stacked.items, stacked.len);
            ids_free(&stacked);
        }
        commands += 1;
    }

    /* 5. Geometry. */
    for (size_t t = 0; t < touched.len; t++) {
        pd_node_id id = touched.items[t];
        pd_scene_node *node = node_at(scene, id);
        if (!node || !(node->dirty & PD_DIRTY_FRAME)) {
            continue;
        }
        pd_rect frame = relative_frame(scene, node);
        if (!node->has_pushed_frame || !pd_rect_eq(node->pushed_frame, frame)) {
            vt->set_frame(self, id, pd_view_rect(frame));
            commands += 1;
            node->has_pushed_frame = true;
            node->pushed_frame = frame;
        }
        pd_border border;
        if (collapsed_border(scene, id, &border) && !pd_border_eq(&node->decoration.border, &border)) {
            pd_decoration decoration = pd_decoration_clone(&node->decoration);
            decoration.border = border;
            push_decoration(backend, id, &decoration);
            commands += 1;
            pd_decoration_free(&node->decoration);
            node->decoration = decoration;
        }
        if (pd_scene_node_is_text_bearing(node) || node->kind == PD_KIND_INPUT) {
            pd_insets padding = pd_props_padding(overlaid(scene, node));
            float widths[4];
            layout_border(scene, node, widths);
            float width = pd_maxf(node->frame.width - padding.left - padding.right - widths[0] - widths[2], 0.0f);
            float scale = pd_maxf(scene->environment.scale, FLT_EPSILON);
            pam_desktop_text_geometry wrap;
            wrap.wrap_width = width;
            wrap.offset_x = node->frame.x - pd_roundf(node->frame.x * scale) / scale;
            wrap.offset_y = node->frame.y - pd_roundf(node->frame.y * scale) / scale;
            wrap.height = node->frame.height;
            if (!node->has_pushed_wrap || !text_geometry_eq(node->pushed_wrap, wrap)) {
                if (vt->set_text_geometry) {
                    vt->set_text_geometry(self, id, wrap);
                }
                commands += 1;
                node->has_pushed_wrap = true;
                node->pushed_wrap = wrap;
            }
        }
    }

    /* 6. Scroll views: behaviour and content extent. */
    pd_id_vec scrolls = {NULL, 0, 0};
    for (size_t t = 0; t < touched.len; t++) {
        pd_node_id id = touched.items[t];
        const pd_scene_node *node = node_at(scene, id);
        if (!node) {
            continue;
        }
        if (node->view_class == PAM_DESKTOP_VIEW_SCROLL && !ids_contains(&scrolls, id)) {
            ids_push(&scrolls, id);
        }
        if (node->dirty & (PD_DIRTY_FRAME | PD_DIRTY_CREATED)) {
            const pd_scene_node *parent = node_at(scene, node->parent);
            if (parent && parent->view_class == PAM_DESKTOP_VIEW_SCROLL && !ids_contains(&scrolls, parent->id)) {
                ids_push(&scrolls, parent->id);
            }
        }
    }
    for (size_t s = 0; s < scrolls.len; s++) {
        pd_node_id id = scrolls.items[s];
        pd_scene_node *node = node_at(scene, id);
        if (!node) {
            continue;
        }
        pam_desktop_scroll_config config = scroll_config(pd_scene_node_props(node));
        pd_size content = pd_scene_content_size(scene, id);
        if (!node->has_pushed_scroll || !scroll_config_eq(&node->pushed_scroll, &config)) {
            vt->set_scroll_config(self, id, &config);
            commands += 1;
        }
        if (!node->has_pushed_content || !pd_size_eq(node->pushed_content, content)) {
            vt->set_scroll_content(self, id, pd_view_size(content));
            commands += 1;
        }
        node->has_pushed_scroll = true;
        node->pushed_scroll = config;
        node->has_pushed_content = true;
        node->pushed_content = content;
    }
    ids_free(&scrolls);

    for (size_t t = 0; t < touched.len; t++) {
        pd_scene_node *node = node_at(scene, touched.items[t]);
        if (node) {
            node->dirty = PD_DIRTY_NONE;
        }
    }
    ids_free(&touched);
    scene->stats.commands += commands;
    if (dump_frames) {
        pd_frame_dump_write(scene, (uint64_t)window);
    }
}

pd_size pd_scene_content_size(const pd_scene *scene, pd_node_id id) {
    const pd_scene_node *node = node_at(scene, id);
    if (!node) {
        return PD_SIZE_ZERO;
    }
    pd_insets padding = pd_props_padding(pd_scene_node_props(node));
    pd_size size = PD_SIZE_ZERO;
    for (size_t i = 0; i < node->children.len; i++) {
        const pd_scene_node *child = node_at(scene, node->children.items[i]);
        if (child) {
            size.width = pd_maxf(size.width, pd_rect_right(child->frame) - node->frame.x);
            size.height = pd_maxf(size.height, pd_rect_bottom(child->frame) - node->frame.y);
        }
    }
    return pd_size_new(size.width + padding.right, size.height + padding.bottom);
}

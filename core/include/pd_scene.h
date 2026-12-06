/* The retained scene (scene.rs): every node the engine mounted plus the
 * chrome the core synthesizes, their resolved paint state, and the minimal
 * set of backend commands after each batch of mutations.
 *
 * Ownership: the scene owns its nodes; pointers it returns (nodes, slices)
 * stay valid until the next call that mutates the scene. Arrays returned
 * through `size_t *count` out-parameters are malloc'd and owned by the caller
 * (free()). */
#ifndef PD_SCENE_H
#define PD_SCENE_H

#include "pam_desktop_backend.h"
#include "pam_desktop_engine.h"
#include "pam_native_protocol.h"
#include "pd_keys.h"
#include "pd_accessibility.h"
#include "pd_base.h"
#include "pd_cursor.h"
#include "pd_geometry.h"
#include "pd_hash.h"
#include "pd_props.h"
#include "pd_style.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t pd_node_id;
typedef uint32_t pd_window_id;

/* Ids of nodes created by the core itself (PHP ids are positive i64). */
#define PD_SYNTHETIC_BIT ((pd_node_id)1 << 63)
/* Synthetic children are ordered after every engine child. */
#define PD_SYNTHETIC_INDEX_BASE ((uint32_t)1 << 30)

/* What must be pushed to the backend for a node (`Dirty`). */
enum {
    PD_DIRTY_NONE = 0,
    PD_DIRTY_CREATED = 1 << 0,
    PD_DIRTY_CHILDREN = 1 << 1,
    PD_DIRTY_FRAME = 1 << 2,
    PD_DIRTY_DECORATION = 1 << 3,
    PD_DIRTY_LAYER = 1 << 4,
    PD_DIRTY_TEXT = 1 << 5,
    PD_DIRTY_CONFIG = 1 << 6,
    PD_DIRTY_ORDER = 1 << 7,
    PD_DIRTY_CHILD_TEXT = 1 << 8,
    PD_DIRTY_ALL = 0x7F
};
typedef uint16_t pd_dirty;

/* Which backend state a property feeds. */
pd_dirty pd_dirty_for(uint16_t key);
/* The native object that backs each node kind. */
pam_desktop_view_class pd_view_class(uint8_t kind, pd_props props);

/* What a press on a synthetic node does (`Action`). */
typedef enum pd_action_kind {
    PD_ACTION_TAB_SELECT = 0, /* host, index */
    PD_ACTION_MODAL_BACKDROP, /* modal (in `node`) */
    PD_ACTION_NAVIGATION_BACK, /* host */
    PD_ACTION_TOGGLE,          /* id (in `node`) */
    PD_ACTION_CHROME           /* command */
} pd_action_kind;

typedef struct pd_action {
    pd_action_kind kind;
    pd_node_id node; /* host, modal or id */
    uint32_t index;
    uint16_t command;
} pd_action;

bool pd_action_eq(const pd_action *a, const pd_action *b);

/* Compositing applied on top of what the node's properties say. */
typedef struct pd_layer_override {
    float opacity; /* multiplies the node's opacity */
    pd_affine transform;
    bool hidden;
} pd_layer_override;

extern const pd_layer_override PD_LAYER_OVERRIDE_NONE;
extern const pd_layer_override PD_LAYER_OVERRIDE_HIDDEN;
bool pd_layer_override_eq(const pd_layer_override *a, const pd_layer_override *b);
bool pd_layer_override_is_none(const pd_layer_override *o);

typedef enum pd_layer_slot { PD_LAYER_SLOT_PRESENTER = 0, PD_LAYER_SLOT_INTERACTION = 1 } pd_layer_slot;
#define PD_LAYER_SLOTS 2

typedef enum pd_style_layer {
    PD_STYLE_LAYER_INTERACTION = 0,
    PD_STYLE_LAYER_PRESENTER = 1,
    PD_STYLE_LAYER_TRANSITION = 2
} pd_style_layer;
#define PD_STYLE_LAYERS 3

/* The styles an implicit transition can animate. */
extern const uint16_t PD_TRANSITION_STYLES[4];

typedef enum pd_style_value_kind { PD_STYLE_COLOR = 0, PD_STYLE_LENGTH } pd_style_value_kind;
typedef struct pd_style_value {
    pd_style_value_kind kind;
    uint32_t color;
    float length;
} pd_style_value;
typedef struct pd_opt_style_value {
    bool some;
    pd_style_value value;
} pd_opt_style_value;

bool pd_style_value_eq(pd_style_value a, pd_style_value b);
bool pd_opt_style_value_eq(pd_opt_style_value a, pd_opt_style_value b);
pd_style_value pd_style_value_mix(pd_style_value from, pd_style_value to, float t);
pam_value pd_style_value_to_prop(pd_style_value value);

/* animator.rs `MotionProperty`. */
typedef enum pd_motion_property {
    PD_MOTION_OPACITY = 0,
    PD_MOTION_TRANSLATE_X,
    PD_MOTION_TRANSLATE_Y,
    PD_MOTION_SCALE_X,
    PD_MOTION_SCALE_Y,
    PD_MOTION_ROTATE
} pd_motion_property;
#define PD_MOTION_PROPERTY_COUNT 6

/* Presentation values an animation writes over a node's own properties. */
typedef struct pd_motion_values {
    bool has[PD_MOTION_PROPERTY_COUNT];
    float value[PD_MOTION_PROPERTY_COUNT];
} pd_motion_values;

bool pd_motion_values_eq(const pd_motion_values *a, const pd_motion_values *b);
bool pd_motion_values_is_empty(const pd_motion_values *m);
bool pd_motion_values_get(const pd_motion_values *m, pd_motion_property property, float *out);
void pd_motion_values_set(pd_motion_values *m, pd_motion_property property, bool has, float value);
uint16_t pd_motion_prop_key(pd_motion_property property);
float pd_motion_default(pd_motion_property property);

typedef enum pd_change_kind {
    PD_CHANGE_CREATED = 0, /* id, node_kind */
    PD_CHANGE_REMOVED,     /* id, node_kind */
    PD_CHANGE_UPDATED,     /* id, key */
    PD_CHANGE_MOTION,      /* id, property, has_previous/previous */
    PD_CHANGE_STYLE,       /* id, key, style_previous */
    PD_CHANGE_CHILDREN,    /* id */
    PD_CHANGE_FRAME        /* id */
} pd_change_kind;

typedef struct pd_change {
    pd_change_kind kind;
    pd_node_id id;
    uint8_t node_kind;
    uint16_t key;
    pd_motion_property property;
    bool has_previous;
    float previous;
    pd_opt_style_value style_previous;
} pd_change;

/* Text painted inside a box (backend.rs `TextContent`, owned). */
typedef struct pd_text_content {
    pd_text_block block;
    pd_insets insets;
    pam_desktop_vertical_align vertical;
    bool is_inline;
} pd_text_content;

void pd_text_content_free(pd_text_content *content);

typedef struct pd_id_vec {
    pd_node_id *items;
    size_t len, cap;
} pd_id_vec;

typedef struct pd_scene_node {
    pd_node_id id;
    uint8_t kind;
    pd_node_id parent;
    uint32_t index;
    pd_propmap props;
    pd_id_vec children;
    pd_rect frame; /* engine frame in window (root) coordinates */
    pam_desktop_view_class view_class;
    pd_decoration decoration;
    pd_layer_state layer; /* final compositing state */
    bool has_action;
    pd_action action;
    /* private bookkeeping */
    pd_dirty dirty;
    bool has_pushed_frame;
    pd_rect pushed_frame;
    bool has_pushed_wrap;
    pam_desktop_text_geometry pushed_wrap;
    bool has_text;
    bool has_pushed_content;
    pd_size pushed_content;
    bool has_pushed_scroll;
    pam_desktop_scroll_config pushed_scroll;
    bool pushed_focusable;
    pd_cursor pushed_cursor;
    bool has_tooltip;
    uint64_t pushed_accessibility;
} pd_scene_node;

static inline pd_props pd_scene_node_props(const pd_scene_node *node) { return pd_props_new(&node->props); }
bool pd_scene_node_handles(const pd_scene_node *node, uint16_t key);
bool pd_scene_node_is_text_bearing(const pd_scene_node *node);
bool pd_scene_node_is_synthetic(const pd_scene_node *node);
bool pd_scene_node_is_pressable(const pd_scene_node *node);

typedef struct pd_environment {
    float scale;
    float font_scale;
    pam_desktop_backdrop_boxes backdrop_boxes;
} pd_environment;

typedef struct pd_scene_stats {
    uint64_t batches;
    uint64_t mutations;
    uint64_t commands;
} pd_scene_stats;

typedef struct pd_scene {
    pd_idmap nodes; /* pd_scene_node * */
    pd_node_id root;
    bool root_dirty;
    pd_id_vec touched;
    pd_id_vec removed;
    pd_change *changes;
    size_t change_count, change_cap;
    pd_idmap layer_overrides;  /* pd_layer_override[PD_LAYER_SLOTS] */
    pd_idmap unpainted_text;   /* () */
    pd_idmap motion;           /* pd_motion_values */
    pd_idmap style_overlays;   /* pd_style_layers */
    pd_idmap scroll_offsets;   /* pd_point */
    pd_idmap backdrop_boxes;   /* pd_backdrop_list */
    pd_idmap composited_fills; /* () */
    pd_id_vec overlays;
    pd_id_vec passive_overlays;
    pd_id_vec host_overlays;
    pd_id_vec window_roots;
    bool has_pointer_root;
    pd_node_id pointer_root;
    bool overlays_dirty;
    uint64_t next_synthetic;
    pd_environment environment;
    pd_scene_stats stats;
} pd_scene;

void pd_scene_init(pd_scene *scene);
void pd_scene_free(pd_scene *scene);

static inline pd_node_id pd_scene_root(const pd_scene *scene) { return scene->root; }
static inline size_t pd_scene_len(const pd_scene *scene) { return pd_idmap_len(&scene->nodes); }
static inline bool pd_scene_is_empty(const pd_scene *scene) { return pd_scene_len(scene) == 0; }
const pd_scene_node *pd_scene_node_get(const pd_scene *scene, pd_node_id id);
/* `nodes()`: hash-map order. Start with *position = 0. */
const pd_scene_node *pd_scene_nodes_next(const pd_scene *scene, size_t *position);
bool pd_scene_text_insets(const pd_scene *scene, pd_node_id id, pd_insets *out);
pd_node_id *pd_scene_nodes_in_order(const pd_scene *scene, size_t *count);
/* The changes recorded since the last call (caller frees). */
pd_change *pd_scene_take_changes(pd_scene *scene, size_t *count);
void pd_scene_touch(pd_scene *scene, pd_node_id id, pd_dirty dirty);
void pd_scene_invalidate_all(pd_scene *scene);
void pd_scene_clear(pd_scene *scene, pam_desktop_backend *backend);
/* Mutations are borrowed (values are copied). */
void pd_scene_apply(pd_scene *scene, const pam_mutation *mutations, size_t count);

/* Takes `props` (left empty). `action` may be NULL. */
pd_node_id pd_scene_add_synthetic(pd_scene *scene, pd_node_id parent, uint8_t kind, pd_propmap *props, pd_rect frame,
                                  uint32_t order, const pd_action *action);
/* `value` is copied; NULL removes the property. */
void pd_scene_set_prop(pd_scene *scene, pd_node_id id, uint16_t key, const pam_value *value);
void pd_scene_set_synthetic_frame(pd_scene *scene, pd_node_id id, pd_rect frame);
void pd_scene_remove_synthetic(pd_scene *scene, pd_node_id id);

void pd_scene_set_layer_override(pd_scene *scene, pd_node_id id, pd_layer_slot slot, pd_layer_override value);
void pd_scene_set_text_painted(pd_scene *scene, pd_node_id id, bool painted);
pd_layer_override pd_scene_layer_override(const pd_scene *scene, pd_node_id id, pd_layer_slot slot);
void pd_scene_set_motion(pd_scene *scene, pd_node_id id, pd_motion_values values);
pd_motion_values pd_scene_motion(const pd_scene *scene, pd_node_id id);
float pd_scene_displayed(const pd_scene *scene, pd_node_id id, pd_motion_property property);
/* Takes `overlay` (left empty); NULL removes the layer. */
void pd_scene_set_style_overlay(pd_scene *scene, pd_node_id id, pd_style_layer layer, pd_propmap *overlay);
const pd_propmap *pd_scene_style_overlay(const pd_scene *scene, pd_node_id id, pd_style_layer layer);
pd_opt_style_value pd_scene_styled_value(const pd_scene *scene, pd_node_id id, uint16_t key);
/* Copies `boxes`. */
void pd_scene_set_backdrop_boxes(pd_scene *scene, pd_node_id id, const pd_backdrop_box *boxes, size_t count);
const pd_backdrop_box *pd_scene_backdrop_boxes(const pd_scene *scene, pd_node_id id, size_t *count);
bool pd_scene_fill_composited(const pd_scene *scene, pd_node_id id);
void pd_scene_set_fill_composited(pd_scene *scene, pd_node_id id, bool composited);
bool pd_scene_effective_props(const pd_scene *scene, pd_node_id id, pd_props *out);
void pd_scene_set_overlays(pd_scene *scene, const pd_node_id *overlays, size_t count);
const pd_node_id *pd_scene_overlays(const pd_scene *scene, size_t *count);
void pd_scene_set_passive_overlays(pd_scene *scene, const pd_node_id *passive, size_t count);
void pd_scene_set_window_roots(pd_scene *scene, const pd_node_id *roots, size_t count);
void pd_scene_set_pointer_root(pd_scene *scene, bool has_root, pd_node_id root);
void pd_scene_set_host_overlays(pd_scene *scene, const pd_node_id *overlays, size_t count);
/* The paragraph a text node shows, exactly as the backend receives it. */
bool pd_scene_text_block(const pd_scene *scene, pd_node_id id, pd_text_block *out);
void pd_scene_set_scroll_offset(pd_scene *scene, pd_node_id id, pd_point offset);
pd_point pd_scene_scroll_offset(const pd_scene *scene, pd_node_id id);

pd_node_id *pd_scene_ordered_children(const pd_scene *scene, pd_node_id id, size_t *count);
bool pd_scene_is_within(const pd_scene *scene, pd_node_id id, pd_node_id ancestor);
bool pd_scene_is_effectively_visible(const pd_scene *scene, pd_node_id id);
bool pd_scene_find_native_ref(const pd_scene *scene, pd_node_id scope, pd_str reference, pd_node_id *out);
/* Appends the node's plain text to `out`. */
bool pd_scene_plain_text(const pd_scene *scene, pd_node_id id, pd_string *out);
float pd_scene_visible_fraction(const pd_scene *scene, pd_node_id id, pd_size viewport);
/* The part of the node its scrolling and clipping ancestors leave in view,
   in window coordinates (false: none of it). */
bool pd_scene_visible_rect(const pd_scene *scene, pd_node_id id, pd_rect *out);
bool pd_scene_hit_test(const pd_scene *scene, pd_point point, pd_node_id *out);
pd_point pd_scene_window_origin(const pd_scene *scene, pd_node_id id);
pd_point pd_scene_window_point(const pd_scene *scene, pd_node_id id, pd_point point);
void pd_scene_flush(pd_scene *scene, pam_desktop_backend *backend, pd_window_id window);
pd_size pd_scene_content_size(const pd_scene *scene, pd_node_id id);

/* terminal.rs: keys a focused terminal sends to the remote end. */
extern const char PD_TERMINAL_CAPTURED_KEYS[];

#ifdef __cplusplus
}
#endif

#endif

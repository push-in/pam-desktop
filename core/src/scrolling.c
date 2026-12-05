/* Scroll views and lists (scrolling.rs). */
#include "pd_scrolling.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>

#include "ctl_util.h"
#include "pd_rust_fmt.h"
#include "str_ops.h"

/* No offset for this long means the scroll gesture ended. */
#define REST_MS 140u
#define WINDOW_REPEAT_MS 250u
#define REQUEST_GLIDE_MS 250u
#define REFRESH_FALLBACK_MS 600u
#define STRING_ROW_HEIGHT 48.0f

typedef struct section_offset {
    pd_string section;
    float offset;
} section_offset;

typedef struct scroll {
    bool horizontal;
    bool inverted;
    bool inverted_placed;
    pd_point offset;
    float max;
    bool has_gesture;
    float gesture;
    bool has_last_step;
    uint64_t last_step_at;
    float last_step;
    float velocity;
    bool end_armed;
    float end_content;
    float end_viewport;
    bool has_page;
    int64_t page;
    bool has_request;
    int64_t request;
    bool has_pending_offset;
    pd_point pending_offset;
    bool offset_applied_once;
    bool anchored_to_end;
    bool has_initial_index;
    int64_t initial_index;
    bool at_end;
    bool has_window_report;
    pd_string window_report;
    uint64_t window_report_at;
    section_offset *section_offsets;
    size_t section_offset_len, section_offset_cap;
    pd_string active_section;
    pd_id_vec rows;
    bool sync;
    bool request_changed;
    bool offset_changed;
    bool items_changed;
    bool report;
} scroll;

typedef struct refresh {
    bool has_indicator;
    pd_node_id indicator;
    bool has_backdrop;
    pd_node_id backdrop;
    bool requested;
    bool sync;
} refresh;

typedef struct layout_entry {
    bool has_frame;
    pd_rect frame;
} layout_entry;

struct pd_scrolling {
    pd_idmap scrolls;          /* scroll * */
    pd_idmap refreshes;        /* refresh * */
    pd_idmap sticky;           /* pd_node_id: sticky node -> its scroll view */
    pd_idmap layout_listeners; /* layout_entry */
    bool layout_dirty;
    bool dirty;
};

static void scroll_destroy(scroll *s) {
    pd_string_free(&s->window_report);
    for (size_t i = 0; i < s->section_offset_len; i++) {
        pd_string_free(&s->section_offsets[i].section);
    }
    free(s->section_offsets);
    pd_string_free(&s->active_section);
    pdx_ids_free(&s->rows);
    free(s);
}

static scroll *scroll_get(const pd_scrolling *self, pd_node_id id) {
    scroll **slot = pd_idmap_get(&self->scrolls, id);
    return slot ? *slot : NULL;
}

static refresh *refresh_get(const pd_scrolling *self, pd_node_id id) {
    refresh **slot = pd_idmap_get(&self->refreshes, id);
    return slot ? *slot : NULL;
}

pd_scrolling *pd_scrolling_new(void) {
    pd_scrolling *self = pd_xcalloc(1, sizeof *self);
    pd_idmap_init(&self->scrolls, sizeof(scroll *));
    pd_idmap_init(&self->refreshes, sizeof(refresh *));
    pd_idmap_init(&self->sticky, sizeof(pd_node_id));
    pd_idmap_init(&self->layout_listeners, sizeof(layout_entry));
    return self;
}

void pd_scrolling_free(pd_scrolling *self) {
    if (!self) {
        return;
    }
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->scrolls, &position, &key, &value)) {
        scroll_destroy(*(scroll **)value);
    }
    position = 0;
    while (pd_idmap_next(&self->refreshes, &position, &key, &value)) {
        free(*(refresh **)value);
    }
    pd_idmap_free(&self->scrolls);
    pd_idmap_free(&self->refreshes);
    pd_idmap_free(&self->sticky);
    pd_idmap_free(&self->layout_listeners);
    free(self);
}

static bool is_scrollable(uint8_t kind) {
    return kind == PD_KIND_SCROLL || kind == PD_KIND_LIST || kind == PD_KIND_SECTION_LIST ||
           kind == PD_KIND_VIRTUAL_LIST;
}

static float axis(pd_point point, bool horizontal) { return horizontal ? point.x : point.y; }

static bool nearest_scroll(const pd_scene *scene, pd_node_id id, pd_node_id *out) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return false;
    }
    pd_node_id current = node->parent;
    while ((node = pd_scene_node_get(scene, current)) != NULL) {
        if (node->view_class == PAM_DESKTOP_VIEW_SCROLL) {
            *out = current;
            return true;
        }
        current = node->parent;
    }
    return false;
}

/* CSS `position: sticky` (PositionType 4). */
static bool is_css_sticky(pd_props props) {
    int64_t value;
    return pd_props_integer(props, PD_KEY_POSITION_TYPE, &value) && value == 4;
}

static bool finite_number(pd_props props, uint16_t key, float *out) {
    return pd_props_number(props, key, out) && isfinite(*out);
}

pd_point pd_scrolling_css_sticky_shift(const pd_scene *scene, pd_node_id id, pd_rect viewport, pd_point offset,
                                       bool horizontal) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return pd_point_new(0.0f, 0.0f);
    }
    const pd_scene_node *parent = pd_scene_node_get(scene, node->parent);
    if (!parent) {
        return pd_point_new(0.0f, 0.0f);
    }
    pd_props props = pd_scene_node_props(node);
    uint16_t start = horizontal ? PD_KEY_LEFT : PD_KEY_TOP;
    uint16_t end = horizontal ? PD_KEY_RIGHT : PD_KEY_BOTTOM;
    float position, size, parent_start, parent_size, view_start, view_size, scrolled;
    if (horizontal) {
        position = node->frame.x;
        size = node->frame.width;
        parent_start = parent->frame.x;
        parent_size = parent->frame.width;
        view_start = viewport.x;
        view_size = viewport.width;
        scrolled = offset.x;
    } else {
        position = node->frame.y;
        size = node->frame.height;
        parent_start = parent->frame.y;
        parent_size = parent->frame.height;
        view_start = viewport.y;
        view_size = viewport.height;
        scrolled = offset.y;
    }
    /* Room inside the containing block before and after the box. */
    float room_before = parent_start - position;
    float room_after = parent_start + parent_size - (position + size);
    float shift = 0.0f;
    float inset;
    if (finite_number(props, end, &inset)) {
        float limit = view_start + scrolled + view_size - inset;
        shift = pd_maxf(pd_minf(shift, limit - (position + size)), pd_minf(room_before, 0.0f));
    }
    if (finite_number(props, start, &inset)) {
        float limit = view_start + scrolled + inset;
        shift = pd_minf(pd_maxf(shift, limit - position), pd_maxf(room_after, 0.0f));
    }
    return horizontal ? pd_point_new(shift, 0.0f) : pd_point_new(0.0f, shift);
}

/* Moves a sticky box by `shift` without a new layout; a moved box draws
 * above the content it covers and takes its clicks. */
static void pin(pd_ctx *ctx, pd_node_id id, pd_point shift) {
    pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
    layer.transform = pd_affine_translation(shift.x, shift.y);
    pd_scene_set_layer_override(ctx->scene, id, PD_LAYER_SLOT_PRESENTER, layer);
    if (shift.x != 0.0f || shift.y != 0.0f) {
        pd_propmap overlay = {NULL, 0, 0};
        pd_propmap_insert_owned(&overlay, PD_KEY_Z_INDEX, pd_value_integer(1000000));
        pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, &overlay);
        pd_propmap_free(&overlay);
    } else {
        pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, NULL);
    }
}

/* Viewport length, content length and largest offset on the scroll axis. */
static void extents(const pd_scene *scene, pd_node_id id, bool horizontal, float *viewport, float *content,
                    float *max) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        *viewport = *content = *max = 0.0f;
        return;
    }
    pd_size size = pd_scene_content_size(scene, id);
    *viewport = horizontal ? node->frame.width : node->frame.height;
    *content = horizontal ? size.width : size.height;
    *max = pd_maxf(*content - *viewport, 0.0f);
}

static float extent_max(const pd_scene *scene, pd_node_id id, bool horizontal) {
    float viewport, content, max;
    extents(scene, id, horizontal, &viewport, &content, &max);
    return max;
}

static bool is_inverted(const pd_scene *scene, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    return node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_LIST_INVERTED, false);
}

/* Converts between the logical offset of an inverted list and the native one. */
static float mirrored(const pd_scene *scene, pd_node_id id, bool horizontal, float offset) {
    if (is_inverted(scene, id)) {
        return pd_maxf(extent_max(scene, id, horizontal) - offset, 0.0f);
    }
    return offset;
}

static void push_scroll_to(pd_ctx *ctx, pd_node_id id, pd_point offset, bool animated) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_SCROLL_TO;
    command.has_id = true;
    command.id = id;
    command.point.x = offset.x;
    command.point.y = offset.y;
    command.flag = animated;
    pd_host_commands_push(ctx->commands, &command);
}

static pd_owner scroll_owner(pd_node_id id) { return pd_owner_make(PD_OWNER_SCROLL, id, 0); }

bool pd_scrolling_on_wheel(pd_scrolling *self, pd_ctx *ctx, pd_point position, pd_point delta) {
    (void)self;
    if (!isfinite(delta.x) || !isfinite(delta.y)) {
        return false;
    }
    pd_node_id current = 0;
    if (!pd_scene_hit_test(ctx->scene, position, &current)) {
        current = 0;
    }
    const pd_scene_node *node;
    while ((node = pd_scene_node_get(ctx->scene, current)) != NULL) {
        pd_node_id parent = node->parent;
        pd_props props = pd_scene_node_props(node);
        bool scroll_view = node->view_class == PAM_DESKTOP_VIEW_SCROLL;
        if (scroll_view && pd_props_flag_or(props, PD_KEY_SCROLL_ENABLED, true) &&
            pd_props_flag_or(props, PD_KEY_SCROLL_BOTH_AXES, false)) {
            /* `overflow: auto`: the wheel moves both axes of one viewport. */
            pd_point offset = pd_scene_scroll_offset(ctx->scene, current);
            pd_point target = pd_point_new(pd_clampf(offset.x + delta.x, 0.0f, extent_max(ctx->scene, current, true)),
                                           pd_clampf(offset.y + delta.y, 0.0f, extent_max(ctx->scene, current, false)));
            if (fabsf(target.x - offset.x) > 0.01f || fabsf(target.y - offset.y) > 0.01f) {
                pd_animator_cancel(ctx->animator, scroll_owner(current), ctx->now_ms, NULL);
                push_scroll_to(ctx, current, target, false);
                return true;
            }
        } else if (scroll_view && pd_props_flag_or(props, PD_KEY_SCROLL_ENABLED, true)) {
            bool horizontal = pd_props_flag_or(props, PD_KEY_SCROLL_HORIZONTAL, false) ||
                              pd_props_flag_or(props, PD_KEY_LIST_HORIZONTAL, false);
            float amount = axis(delta, horizontal);
            pd_point offset = pd_scene_scroll_offset(ctx->scene, current);
            float before = axis(offset, horizontal);
            float after = pd_clampf(before + amount, 0.0f, extent_max(ctx->scene, current, horizontal));
            if (fabsf(after - before) > 0.01f) {
                pd_animator_cancel(ctx->animator, scroll_owner(current), ctx->now_ms, NULL);
                push_scroll_to(ctx, current, horizontal ? pd_point_new(after, offset.y) : pd_point_new(offset.x, after),
                               false);
                return true;
            }
        }
        current = parent;
    }
    return false;
}

static void watch(pd_scrolling *self, const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node || pd_scene_node_is_synthetic(node)) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    if (pd_props_flag_or(props, PD_KEY_STICKY_HEADER, false) || is_css_sticky(props)) {
        pd_node_id owner;
        if (nearest_scroll(ctx->scene, id, &owner)) {
            pd_idmap_insert(&self->sticky, id, &owner, NULL);
            scroll *s = scroll_get(self, owner);
            if (s) {
                s->sync = true;
            }
            self->dirty = true;
        }
    } else if (pd_idmap_remove(&self->sticky, id, NULL)) {
        self->dirty = true;
    }
    if (pd_scene_node_handles(node, PD_KEY_ON_LAYOUT)) {
        bool inserted;
        pd_idmap_entry(&self->layout_listeners, id, &inserted);
        self->layout_dirty = true;
        self->dirty = true;
    } else {
        pd_idmap_remove(&self->layout_listeners, id, NULL);
    }
}

void pd_scrolling_on_change(pd_scrolling *self, pd_ctx *ctx, const pd_change *change) {
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (is_scrollable(change->node_kind)) {
            scroll *s = pd_xcalloc(1, sizeof *s);
            s->end_armed = true;
            s->sync = true;
            s->request_changed = true;
            s->offset_changed = true;
            s->items_changed = true;
            scroll *old;
            if (pd_idmap_insert(&self->scrolls, id, &s, &old)) {
                scroll_destroy(old);
            }
            self->dirty = true;
        } else if (change->node_kind == PD_KIND_REFRESH_CONTROL) {
            refresh *r = pd_xcalloc(1, sizeof *r);
            r->sync = true;
            refresh *old;
            if (pd_idmap_insert(&self->refreshes, id, &r, &old)) {
                free(old);
            }
            self->dirty = true;
        }
        watch(self, ctx, id);
        return;
    case PD_CHANGE_REMOVED: {
        scroll *s;
        if (pd_idmap_remove(&self->scrolls, id, &s)) {
            scroll_destroy(s);
        }
        refresh *r;
        if (pd_idmap_remove(&self->refreshes, id, &r)) {
            free(r);
        }
        pd_idmap_remove(&self->sticky, id, NULL);
        pd_idmap_remove(&self->layout_listeners, id, NULL);
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_SCROLL_REST, id));
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LIST_WINDOW, id));
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_REFRESH_FALLBACK, id));
        return;
    }
    case PD_CHANGE_UPDATED: {
        uint16_t key = change->key;
        if (key == PD_KEY_STICKY_HEADER || key == PD_KEY_POSITION_TYPE || key == PD_KEY_ON_LAYOUT) {
            watch(self, ctx, id);
        }
        scroll *s = scroll_get(self, id);
        if (s) {
            if (key == PD_KEY_SCROLL_REQUEST) {
                s->request_changed = true;
            } else if (key == PD_KEY_SCROLL_CONTENT_OFFSET_X || key == PD_KEY_SCROLL_CONTENT_OFFSET_Y) {
                s->offset_changed = true;
            } else if (key == PD_KEY_ITEMS || key == PD_KEY_SECTION_ITEMS || key == PD_KEY_LIST_ROW_HEIGHT ||
                       key == PD_KEY_TEXT_COLOR) {
                s->items_changed = true;
            }
            s->sync = true;
            self->dirty = true;
        } else {
            refresh *r = refresh_get(self, id);
            if (r) {
                r->sync = true;
                self->dirty = true;
            }
        }
        return;
    }
    case PD_CHANGE_FRAME: {
        if (pd_idmap_contains(&self->layout_listeners, id)) {
            self->layout_dirty = true;
            self->dirty = true;
        }
        /* The view, a row or anything inside its content moved. */
        pd_node_id owner = id;
        bool has_owner = pd_idmap_contains(&self->scrolls, id) || nearest_scroll(ctx->scene, id, &owner);
        scroll *s = has_owner ? scroll_get(self, owner) : NULL;
        if (s) {
            s->sync = true;
            self->dirty = true;
        }
        refresh *r = refresh_get(self, id);
        if (r) {
            r->sync = true;
            self->dirty = true;
        }
        return;
    }
    case PD_CHANGE_CHILDREN: {
        scroll *s = scroll_get(self, id);
        if (s) {
            s->sync = true;
            self->dirty = true;
        }
        return;
    }
    default:
        return;
    }
}

static void sync(pd_scrolling *self, pd_ctx *ctx, pd_node_id id);
static void sync_refresh(pd_scrolling *self, pd_ctx *ctx, pd_node_id id);
static void after_offset(pd_scrolling *self, pd_ctx *ctx, pd_node_id id);

/* `Layout`: the frame relative to the parent, on mount and on change. */
static void report_layouts(pd_scrolling *self, pd_ctx *ctx) {
    pd_id_vec ids = {NULL, 0, 0};
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->layout_listeners, &position, &key, &value)) {
        pdx_ids_push(&ids, key);
    }
    for (size_t i = 0; i < ids.len; i++) {
        pd_node_id id = ids.items[i];
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        const pd_scene_node *parent = pd_scene_node_get(ctx->scene, node->parent);
        pd_point origin = parent ? pd_rect_origin(parent->frame) : PD_POINT_ZERO;
        pd_rect frame = pd_rect_new(node->frame.x - origin.x, node->frame.y - origin.y, node->frame.width,
                                    node->frame.height);
        const layout_entry *last = pd_idmap_get(&self->layout_listeners, id);
        if (last && last->has_frame && pd_rect_eq(last->frame, frame)) {
            continue;
        }
        layout_entry entry = {true, frame};
        pd_idmap_insert(&self->layout_listeners, id, &entry, NULL);
        pd_wiremap map = {NULL, 0, 0};
        pd_wiremap_insert_float(&map, "x", (double)frame.x);
        pd_wiremap_insert_float(&map, "y", (double)frame.y);
        pd_wiremap_insert_float(&map, "width", (double)frame.width);
        pd_wiremap_insert_float(&map, "height", (double)frame.height);
        pdx_emit_map(ctx, id, PD_EVENT_LAYOUT, &map);
    }
    pdx_ids_free(&ids);
}

void pd_scrolling_after_commit(pd_scrolling *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    pd_id_vec ids = {NULL, 0, 0};
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->scrolls, &position, &key, &value)) {
        if ((*(scroll **)value)->sync) {
            pdx_ids_push(&ids, key);
        }
    }
    for (size_t i = 0; i < ids.len; i++) {
        sync(self, ctx, ids.items[i]);
    }
    ids.len = 0;
    position = 0;
    while (pd_idmap_next(&self->refreshes, &position, &key, &value)) {
        if ((*(refresh **)value)->sync) {
            pdx_ids_push(&ids, key);
        }
    }
    for (size_t i = 0; i < ids.len; i++) {
        sync_refresh(self, ctx, ids.items[i]);
    }
    pdx_ids_free(&ids);
    if (self->layout_dirty) {
        self->layout_dirty = false;
        report_layouts(self, ctx);
    }
}

static void jump(pd_ctx *ctx, pd_node_id id, bool horizontal, float target) {
    target = mirrored(ctx->scene, id, horizontal, target);
    push_scroll_to(ctx, id, horizontal ? pd_point_new(target, 0.0f) : pd_point_new(0.0f, target), false);
}

static void scroll_to(pd_ctx *ctx, pd_node_id id, bool horizontal, float target, bool animated, uint32_t duration,
                      pd_easing easing) {
    float current = mirrored(ctx->scene, id, horizontal, axis(pd_scene_scroll_offset(ctx->scene, id), horizontal));
    if (animated && !ctx->reduced_motion && fabsf(current - target) > 0.5f) {
        pd_animator_start(ctx->animator, scroll_owner(id), current, target,
                          pd_curve_timing(duration > 1 ? duration : 1, easing), 0, ctx->now_ms);
    } else {
        pd_animator_cancel(ctx->animator, scroll_owner(id), ctx->now_ms, NULL);
        jump(ctx, id, horizontal, target);
    }
}

void pd_scrolling_on_sample(pd_scrolling *self, pd_ctx *ctx, pd_node_id id, float value) {
    scroll *s = scroll_get(self, id);
    if (s) {
        jump(ctx, id, s->horizontal, value);
    }
}

/* `(row index, rows covered, start, extent)` of every shown cell of a list. */
typedef struct row_start {
    uint32_t index, covered;
    float start, extent;
} row_start;

static row_start *row_starts(const pd_scene *scene, pd_node_id id, bool horizontal, size_t *count) {
    *count = 0;
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return NULL;
    }
    float origin = axis(pd_rect_origin(node->frame), horizontal);
    row_start *rows = NULL;
    size_t len = 0, cap = 0;
    for (size_t i = 0; i < node->children.len; i++) {
        const pd_scene_node *child = pd_scene_node_get(scene, node->children.items[i]);
        if (!child || pd_scene_node_is_synthetic(child) || !child->layer.visible) {
            continue;
        }
        pd_props props = pd_scene_node_props(child);
        uint32_t covered = 1;
        if (pd_props_flag_or(props, PD_KEY_LIST_PLACEHOLDER, false)) {
            covered = (uint32_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_LIST_PLACEHOLDER_ROWS, 1), 1,
                                              (int64_t)UINT32_MAX);
        }
        float start = horizontal ? child->frame.x : child->frame.y;
        float extent = horizontal ? child->frame.width : child->frame.height;
        row_start row = {child->index, covered, start - origin, extent};
        PD_VEC_PUSH(rows, len, cap, row);
    }
    /* `sort_by_key` is stable. */
    for (size_t i = 1; i < len; i++) {
        row_start row = rows[i];
        size_t j = i;
        while (j > 0 && rows[j - 1].index > row.index) {
            rows[j] = rows[j - 1];
            j--;
        }
        rows[j] = row;
    }
    *count = len;
    return rows;
}

static bool find_test_id(const pd_scene *scene, pd_node_id root, pd_str test_id, pd_node_id *out) {
    pd_node_id *queue = NULL;
    size_t head = 0, len = 0, cap = 0;
    PD_VEC_PUSH(queue, len, cap, root);
    bool found = false;
    while (head < len) {
        pd_node_id id = queue[head++];
        const pd_scene_node *node = pd_scene_node_get(scene, id);
        if (!node) {
            break;
        }
        pd_str text;
        if (id != root && pd_props_text(pd_scene_node_props(node), PD_KEY_TEST_ID, &text) && pd_str_eq(text, test_id)) {
            *out = id;
            found = true;
            break;
        }
        for (size_t i = 0; i < node->children.len; i++) {
            PD_VEC_PUSH(queue, len, cap, node->children.items[i]);
        }
    }
    free(queue);
    return found;
}

/* Rows of the active section are shown; the others stay mounted but hidden. */
static void apply_sections(pd_ctx *ctx, pd_node_id id, scroll *s, pd_str active) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_id_vec children = {NULL, 0, 0};
    for (size_t i = 0; i < node->children.len; i++) {
        pdx_ids_push(&children, node->children.items[i]);
    }
    bool sectioned = false;
    for (size_t i = 0; i < children.len; i++) {
        const pd_scene_node *child = pd_scene_node_get(ctx->scene, children.items[i]);
        pd_str section;
        if (!child || !pd_props_text(pd_scene_node_props(child), PD_KEY_LIST_SECTION, &section)) {
            continue;
        }
        sectioned = true;
        pd_layer_override layer = pd_str_eq(section, active) ? PD_LAYER_OVERRIDE_NONE : PD_LAYER_OVERRIDE_HIDDEN;
        pd_scene_set_layer_override(ctx->scene, children.items[i], PD_LAYER_SLOT_PRESENTER, layer);
    }
    pdx_ids_free(&children);
    if (sectioned && !pd_str_eq(pd_string_view(&s->active_section), active)) {
        /* Each section remembers where it was left. */
        float offset = axis(s->offset, s->horizontal);
        pd_string previous = s->active_section;
        memset(&s->active_section, 0, sizeof s->active_section);
        pd_string_push_str(&s->active_section, active);
        size_t kept = 0;
        for (size_t i = 0; i < s->section_offset_len; i++) {
            if (pd_str_eq(pd_string_view(&s->section_offsets[i].section), pd_string_view(&previous))) {
                pd_string_free(&s->section_offsets[i].section);
            } else {
                s->section_offsets[kept++] = s->section_offsets[i];
            }
        }
        s->section_offset_len = kept;
        section_offset entry = {previous, offset};
        PD_VEC_PUSH(s->section_offsets, s->section_offset_len, s->section_offset_cap, entry);
        for (size_t i = 0; i < s->section_offset_len; i++) {
            if (pd_str_eq(pd_string_view(&s->section_offsets[i].section), active)) {
                jump(ctx, id, s->horizontal, s->section_offsets[i].offset);
                break;
            }
        }
    }
}

static bool read_u32(const uint8_t *bytes, size_t len, size_t *offset, uint32_t *out) {
    if (*offset > len || len - *offset < 4) {
        return false;
    }
    const uint8_t *p = bytes + *offset;
    *out = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    *offset += 4;
    return true;
}

bool pd_scrolling_decode_sections(const uint8_t *bytes, size_t len, pd_section_entry **entries, size_t *count) {
    *entries = NULL;
    *count = 0;
    size_t offset = 0;
    uint32_t sections;
    if (!read_u32(bytes, len, &offset, &sections) || sections > 10000) {
        return false;
    }
    pd_section_entry *items = NULL;
    size_t n = 0, cap = 0;
    for (uint32_t s = 0; s < sections; s++) {
        uint32_t length;
        if (!read_u32(bytes, len, &offset, &length) || len - offset < length ||
            !pd_utf8_valid((const char *)bytes + offset, length)) {
            free(items);
            return false;
        }
        pd_section_entry title = {pd_str_make((const char *)bytes + offset, length), true};
        PD_VEC_PUSH(items, n, cap, title);
        offset += length;
        uint32_t item_count;
        if (!read_u32(bytes, len, &offset, &item_count) || n + (size_t)item_count > 100000) {
            free(items);
            return false;
        }
        for (uint32_t i = 0; i < item_count; i++) {
            if (!read_u32(bytes, len, &offset, &length) || len - offset < length ||
                !pd_utf8_valid((const char *)bytes + offset, length)) {
                free(items);
                return false;
            }
            pd_section_entry item = {pd_str_make((const char *)bytes + offset, length), false};
            PD_VEC_PUSH(items, n, cap, item);
            offset += length;
        }
    }
    if (offset != len) {
        free(items);
        return false;
    }
    *entries = items;
    *count = n;
    return true;
}

/* `List` and `SectionList` carry only strings: the host draws one text row each. */
static void build_string_rows(pd_ctx *ctx, pd_node_id id, scroll *s) {
    for (size_t i = 0; i < s->rows.len; i++) {
        pd_scene_remove_synthetic(ctx->scene, s->rows.items[i]);
    }
    s->rows.len = 0;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    float row_height = pd_maxf(pd_props_number_or(props, PD_KEY_LIST_ROW_HEIGHT, STRING_ROW_HEIGHT), 1.0f);
    int64_t color;
    bool has_color = pd_props_integer(props, PD_KEY_TEXT_COLOR, &color);
    /* The entries point into the node's property, which the synthetic rows
     * do not touch: copy them before the scene changes. */
    pd_section_entry *entries = NULL;
    size_t entry_count = 0;
    pd_string_list list = {NULL, 0};
    bool has_list = false;
    const uint8_t *bytes;
    size_t length;
    if (node->kind == PD_KIND_SECTION_LIST) {
        if (pd_props_bytes(props, PD_KEY_SECTION_ITEMS, &bytes, &length) &&
            !pd_scrolling_decode_sections(bytes, length, &entries, &entry_count)) {
            entries = NULL;
            entry_count = 0;
        }
    } else if (pd_props_bytes(props, PD_KEY_ITEMS, &bytes, &length) &&
               pd_decode_string_list(bytes, length, &list)) {
        has_list = true;
        entries = pd_xmalloc(sizeof *entries * (list.len ? list.len : 1));
        for (size_t i = 0; i < list.len; i++) {
            entries[i].text = list.items[i];
            entries[i].header = false;
        }
        entry_count = list.len;
    }
    pd_string *texts = pd_xcalloc(entry_count ? entry_count : 1, sizeof *texts);
    for (size_t i = 0; i < entry_count; i++) {
        pd_string_push_str(&texts[i], entries[i].text);
    }
    for (size_t position = 0; position < entry_count; position++) {
        pd_propmap row = {NULL, 0, 0};
        pam_value text = pd_value_string(pd_string_view(&texts[position]));
        pd_propmap_insert(&row, PD_KEY_TEXT, &text);
        pd_propmap_insert_owned(&row, PD_KEY_PADDING_HORIZONTAL, pd_value_integer(20));
        pd_propmap_insert_owned(&row, PD_KEY_NUMBER_OF_LINES, pd_value_integer(1));
        pd_propmap_insert_owned(&row, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
        if (entries[position].header) {
            pd_propmap_insert_owned(&row, PD_KEY_FONT_SIZE, pd_value_integer(13));
            pd_propmap_insert_owned(&row, PD_KEY_FONT_WEIGHT, pd_value_integer(700));
            pd_propmap_insert_owned(&row, PD_KEY_LETTER_SPACING, pd_value_float(0.455));
            pd_propmap_insert_owned(&row, PD_KEY_TEXT_COLOR, pd_value_integer(0xFF006C49));
            pd_propmap_insert_owned(&row, PD_KEY_BACKGROUND_COLOR, pd_value_integer(0x1800875A));
        } else {
            pd_propmap_insert_owned(&row, PD_KEY_FONT_SIZE, pd_value_integer(16));
            if (has_color) {
                pd_propmap_insert_owned(&row, PD_KEY_TEXT_COLOR, pd_value_integer(color));
            }
        }
        pd_rect row_frame =
            pd_rect_new(frame.x, frame.y + (float)position * row_height, frame.width, row_height);
        pd_node_id added =
            pd_scene_add_synthetic(ctx->scene, id, PD_KIND_TEXT, &row, row_frame, (uint32_t)position, NULL);
        pd_propmap_free(&row);
        pdx_ids_push(&s->rows, added);
    }
    for (size_t i = 0; i < entry_count; i++) {
        pd_string_free(&texts[i]);
    }
    free(texts);
    free(entries);
    if (has_list) {
        pd_string_list_free(&list);
    }
}

/* Re-evaluates a scroll view after its content, frame or props changed. */
static void sync(pd_scrolling *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    uint8_t kind = node->kind;
    bool horizontal = pd_props_flag_or(props, PD_KEY_SCROLL_HORIZONTAL, false) ||
                      pd_props_flag_or(props, PD_KEY_LIST_HORIZONTAL, false);
    bool anchor_to_end = pd_props_flag_or(props, PD_KEY_SCROLL_ANCHOR_TO_END, false);
    bool maintain = pd_props_flag_or(props, PD_KEY_SCROLL_MAINTAIN_VISIBLE_CONTENT_POSITION, false);
    float anchor_threshold = pd_maxf(pd_props_number_or(props, PD_KEY_SCROLL_AUTO_SCROLL_TO_END_THRESHOLD, 24.0f), 0.0f);
    bool follow_end = pd_props_flag_or(props, PD_KEY_LIST_FOLLOW_END_ON_RESIZE, true) && kind == PD_KIND_VIRTUAL_LIST;
    bool stack_from_end = pd_props_flag_or(props, PD_KEY_LIST_STACK_FROM_END, false);
    int64_t initial_index = pd_props_integer_or(props, PD_KEY_LIST_INITIAL_SCROLL_INDEX, 0);
    int64_t request_token;
    bool has_request_token = pd_props_integer(props, PD_KEY_SCROLL_REQUEST, &request_token);
    pd_string request_test_id = {NULL, 0, 0};
    pd_string_push_str(&request_test_id, pd_props_text_or_empty(props, PD_KEY_SCROLL_TARGET_TEST_ID));
    float request_offset = pd_props_number_or(props, PD_KEY_SCROLL_TARGET_OFFSET, -1.0f);
    int64_t alignment = pd_props_integer_or(props, PD_KEY_SCROLL_TARGET_ALIGNMENT, 1);
    bool animated = pd_props_flag_or(props, PD_KEY_SCROLL_ANIMATED, false);
    float content_x, content_y;
    bool has_content_x = pd_props_number(props, PD_KEY_SCROLL_CONTENT_OFFSET_X, &content_x);
    bool has_content_y = pd_props_number(props, PD_KEY_SCROLL_CONTENT_OFFSET_Y, &content_y);
    uint32_t glide_ms = (uint32_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_SCROLL_OFFSET_ANIMATION_MS, 0), 0, 2000);
    pd_string active_section = {NULL, 0, 0};
    pd_string_push_str(&active_section, pd_props_text_or_empty(props, PD_KEY_LIST_ACTIVE_SECTION));
    pd_rect frame = node->frame;
    bool inverted = pd_props_flag_or(props, PD_KEY_LIST_INVERTED, false) && kind != PD_KIND_SCROLL;
    pd_id_vec rows = {NULL, 0, 0};
    if (inverted) {
        for (size_t i = 0; i < node->children.len; i++) {
            pdx_ids_push(&rows, node->children.items[i]);
        }
    }

    scroll *s = scroll_get(self, id);
    if (!s) {
        pd_string_free(&request_test_id);
        pd_string_free(&active_section);
        pdx_ids_free(&rows);
        return;
    }
    s->sync = false;
    s->horizontal = horizontal;
    if (s->inverted && !inverted) {
        node = pd_scene_node_get(ctx->scene, id);
        pd_id_vec children = {NULL, 0, 0};
        for (size_t i = 0; node && i < node->children.len; i++) {
            pdx_ids_push(&children, node->children.items[i]);
        }
        for (size_t i = 0; i < children.len; i++) {
            pd_scene_set_layer_override(ctx->scene, children.items[i], PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_NONE);
        }
        pdx_ids_free(&children);
    }
    s->inverted = inverted;
    bool items_changed = s->items_changed;
    s->items_changed = false;
    if (items_changed && (kind == PD_KIND_LIST || kind == PD_KIND_SECTION_LIST)) {
        build_string_rows(ctx, id, s);
        s->end_armed = true;
    }
    if (kind == PD_KIND_VIRTUAL_LIST) {
        apply_sections(ctx, id, s, pd_string_view(&active_section));
    }

    float viewport, content, max;
    extents(ctx->scene, id, horizontal, &viewport, &content, &max);
    float previous_max = s->max;
    float offset_before = axis(s->offset, horizontal);
    s->max = max;
    bool has_target = false;
    float wanted_target = 0.0f;
    bool target_glides = false;
    uint32_t target_duration = 0;
    pd_easing target_easing = PD_EASING_MAKE_LINEAR;
#define SET_TARGET(value, glides, duration, easing)                                                                    \
    do {                                                                                                               \
        has_target = true;                                                                                             \
        wanted_target = (value);                                                                                       \
        target_glides = (glides);                                                                                      \
        target_duration = (duration);                                                                                  \
        target_easing = (easing);                                                                                      \
    } while (0)

    if (inverted) {
        /* Rows are laid out from the start by the engine and shown from the
         * end: each one moves to its mirrored place. */
        float extent = pd_maxf(content, viewport);
        for (size_t i = 0; i < rows.len; i++) {
            const pd_scene_node *child = pd_scene_node_get(ctx->scene, rows.items[i]);
            if (!child) {
                continue;
            }
            pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
            if (horizontal) {
                layer.transform =
                    pd_affine_translation(extent - 2.0f * (child->frame.x - frame.x) - child->frame.width, 0.0f);
            } else {
                layer.transform =
                    pd_affine_translation(0.0f, extent - 2.0f * (child->frame.y - frame.y) - child->frame.height);
            }
            pd_scene_set_layer_override(ctx->scene, rows.items[i], PD_LAYER_SLOT_PRESENTER, layer);
        }
        /* The logical offset holds while content is added at the far end. */
        if ((max != previous_max || !s->inverted_placed) && !s->has_gesture) {
            s->inverted_placed = true;
            jump(ctx, id, horizontal, pd_minf(offset_before, max));
        }
    }

    /* 1. Where the view stays when its content grows or shrinks. */
    if (inverted) {
        /* Anchoring and following the end are not for inverted lists. */
    } else if (kind == PD_KIND_SCROLL) {
        float distance = pd_maxf(previous_max - offset_before, 0.0f);
        if (anchor_to_end && !s->anchored_to_end) {
            s->anchored_to_end = true;
            SET_TARGET(max, false, 0, PD_EASING_MAKE_LINEAR);
        } else if (anchor_to_end && max != previous_max && distance <= anchor_threshold) {
            SET_TARGET(max, false, 0, PD_EASING_MAKE_LINEAR);
        } else if (maintain && max > previous_max) {
            SET_TARGET(offset_before + (max - previous_max), false, 0, PD_EASING_MAKE_LINEAR);
        }
        if (!anchor_to_end) {
            s->anchored_to_end = false;
        }
    } else if ((follow_end || stack_from_end) && !s->has_gesture && max != previous_max) {
        /* A list resting at its end stays there. */
        bool rested_at_end = s->at_end || (stack_from_end && previous_max <= 0.0f);
        if (rested_at_end && offset_before >= previous_max - 1.0f && max > 0.0f) {
            SET_TARGET(max, false, 0, PD_EASING_MAKE_LINEAR);
        }
    }

    /* 2. `contentOffset`: applied once its content can reach it. */
    if (s->offset_changed) {
        s->offset_changed = false;
        if (!has_content_x && !has_content_y) {
            s->has_pending_offset = false;
        } else {
            s->has_pending_offset = true;
            s->pending_offset = pd_point_new(pd_maxf(has_content_x ? content_x : 0.0f, 0.0f),
                                             pd_maxf(has_content_y ? content_y : 0.0f, 0.0f));
        }
    }
    if (s->has_pending_offset) {
        float wanted = axis(s->pending_offset, horizontal);
        if (wanted <= max || content > viewport) {
            s->has_pending_offset = false;
            bool glides = glide_ms > 0 && s->offset_applied_once;
            s->offset_applied_once = true;
            SET_TARGET(pd_minf(wanted, max), glides, glide_ms, PD_EASING_EASE_IN_OUT);
        }
    }

    /* 3. The initial row of a list, once it has rows. */
    if (kind == PD_KIND_VIRTUAL_LIST && initial_index > 0 &&
        !(s->has_initial_index && s->initial_index == initial_index)) {
        size_t start_count;
        row_start *starts = row_starts(ctx->scene, id, horizontal, &start_count);
        if (start_count > 0) {
            s->has_initial_index = true;
            s->initial_index = initial_index;
            s->at_end = true;
            const row_start *row = &starts[start_count - 1];
            for (size_t i = 0; i < start_count; i++) {
                if (initial_index >= (int64_t)starts[i].index &&
                    initial_index < (int64_t)starts[i].index + (int64_t)starts[i].covered) {
                    row = &starts[i];
                    break;
                }
            }
            SET_TARGET(pd_minf(row->start, max), false, 0, PD_EASING_MAKE_LINEAR);
        }
        free(starts);
    }

    /* 4. A scroll request (a new token) wins over everything above. */
    bool request_changed = s->request_changed;
    s->request_changed = false;
    if (request_changed && has_request_token && !(s->has_request && s->request == request_token)) {
        s->has_request = true;
        s->request = request_token;
        float origin = axis(pd_rect_origin(frame), horizontal);
        bool has_wanted = false;
        float wanted = 0.0f, start = 0.0f, extent = 0.0f;
        if (request_test_id.len > 0) {
            pd_node_id found;
            const pd_scene_node *target = NULL;
            if (find_test_id(ctx->scene, id, pd_string_view(&request_test_id), &found)) {
                target = pd_scene_node_get(ctx->scene, found);
            }
            if (target) {
                start = (horizontal ? target->frame.x : target->frame.y) - origin;
                extent = horizontal ? target->frame.width : target->frame.height;
                has_wanted = true;
            }
        } else if (request_offset >= 0.0f) {
            start = request_offset;
            extent = 0.0f;
            has_wanted = true;
        } else if (kind == PD_KIND_SCROLL) {
            wanted = max;
            has_wanted = true;
            goto have_wanted;
        }
        if (has_wanted) {
            float adjust = 0.0f;
            if (alignment == 2) {
                adjust = pd_maxf((viewport - extent) / 2.0f, 0.0f);
            } else if (alignment == 3) {
                adjust = pd_maxf(viewport - extent, 0.0f);
            }
            wanted = pd_clampf(start - adjust, 0.0f, max);
        }
    have_wanted:
        if (has_wanted) {
            SET_TARGET(wanted, animated, REQUEST_GLIDE_MS, PD_EASING_EASE_OUT);
        }
    }
#undef SET_TARGET

    if (has_target && fabsf(wanted_target - offset_before) > 0.01f) {
        scroll_to(ctx, id, horizontal, wanted_target, target_glides, target_duration, target_easing);
    }
    pd_string_free(&request_test_id);
    pd_string_free(&active_section);
    pdx_ids_free(&rows);
    after_offset(self, ctx, id);
}

/* ---- offsets ------------------------------------------------------------------------------- */

static pdx_bytes phase_payload(const pd_scene *scene, pd_node_id id, const scroll *s, float velocity) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    pd_size size = node ? pd_rect_size(node->frame) : PD_SIZE_ZERO;
    pd_size content = pd_scene_content_size(scene, id);
    float velocity_x = s->horizontal ? velocity : 0.0f;
    float velocity_y = s->horizontal ? 0.0f : velocity;
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_float(&map, "x", (double)s->offset.x);
    pd_wiremap_insert_float(&map, "y", (double)s->offset.y);
    pd_wiremap_insert_float(&map, "velocityX", (double)velocity_x);
    pd_wiremap_insert_float(&map, "velocityY", (double)velocity_y);
    pd_wiremap_insert_integer(&map, "page", s->has_page ? s->page : 0);
    pd_wiremap_insert_float(&map, "contentWidth", (double)pd_maxf(content.width, size.width));
    pd_wiremap_insert_float(&map, "contentHeight", (double)pd_maxf(content.height, size.height));
    pd_wiremap_insert_float(&map, "layoutWidth", (double)size.width);
    pd_wiremap_insert_float(&map, "layoutHeight", (double)size.height);
    return pdx_encode(&map);
}

static void emit_bytes_if(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t kind, pdx_bytes bytes) {
    pd_ctx_emit_if(ctx, node, marker, kind, bytes.ptr, bytes.len);
    pdx_bytes_free(&bytes);
}

void pd_scrolling_on_scroll(pd_scrolling *self, pd_ctx *ctx, pd_node_id id, pd_point offset) {
    pd_scene_set_scroll_offset(ctx->scene, id, offset);
    scroll *s = scroll_get(self, id);
    if (!s) {
        return;
    }
    /* An inverted list reports and reasons in logical offsets. */
    if (s->inverted) {
        float logical = pd_maxf(s->max - axis(offset, s->horizontal), 0.0f);
        offset = s->horizontal ? pd_point_new(logical, 0.0f) : pd_point_new(0.0f, logical);
    }
    float position = axis(offset, s->horizontal);
    float previous = axis(s->offset, s->horizontal);
    s->offset = offset;
    if (fabsf(position - previous) < FLT_EPSILON) {
        return;
    }
    s->report = true;
    /* Offsets the core asked for are not user gestures. */
    bool programmatic = pd_animator_is_running(ctx->animator, scroll_owner(id));
    if (!programmatic) {
        if (s->has_last_step) {
            uint64_t since = ctx->now_ms > s->last_step_at ? ctx->now_ms - s->last_step_at : 0;
            float elapsed = (float)(since > 1 ? since : 1) / 1000.0f;
            s->velocity = (position - s->last_step) / elapsed;
        }
        s->has_last_step = true;
        s->last_step_at = ctx->now_ms;
        s->last_step = position;
        if (!s->has_gesture) {
            s->has_gesture = true;
            s->gesture = previous;
            emit_bytes_if(ctx, id, PD_KEY_ON_SCROLL_BEGIN_DRAG, PD_EVENT_SCROLL_BEGIN_DRAG,
                          phase_payload(ctx->scene, id, s, 0.0f));
        }
        pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_SCROLL_REST, id), ctx->now_ms + REST_MS);
    }
    after_offset(self, ctx, id);
}

static void pin_sticky(pd_scrolling *self, pd_ctx *ctx, pd_node_id id);
static void report_window(pd_scrolling *self, pd_ctx *ctx, pd_node_id id);

/* Everything that depends on the offset: sticky headers, end reached,
 * pages and the list window. */
static void after_offset(pd_scrolling *self, pd_ctx *ctx, pd_node_id id) {
    pin_sticky(self, ctx, id);
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    float threshold = pd_clampf(pd_props_number_or(props, PD_KEY_END_REACHED_THRESHOLD, 0.5f), 0.0f, 10.0f);
    float snap = pd_props_number_or(props, PD_KEY_SCROLL_SNAP_INTERVAL, 0.0f);
    bool windowed = pd_props_flag_or(props, PD_KEY_LIST_WINDOWED, false);
    scroll *s = scroll_get(self, id);
    if (!s) {
        return;
    }
    float viewport, content, max;
    extents(ctx->scene, id, s->horizontal, &viewport, &content, &max);
    float offset = axis(s->offset, s->horizontal);
    s->at_end = max > 0.0f && offset >= max - 1.0f;

    /* EndReached fires once and re-arms when the content or viewport changes. */
    if (s->end_content != content || s->end_viewport != viewport) {
        s->end_content = content;
        s->end_viewport = viewport;
        s->end_armed = true;
    }
    if (s->end_armed && content > 0.0f && viewport > 0.0f && content - (offset + viewport) <= viewport * threshold) {
        s->end_armed = false;
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_END_REACHED, PD_EVENT_END_REACHED, NULL, 0);
    }

    float extent = snap > 0.0f ? snap : viewport;
    int64_t page = 0;
    if (extent > 0.0f) {
        page = pd_f32_as_i64(roundf(offset / extent));
        if (page < 0) {
            page = 0;
        }
    }
    if (s->has_page && s->page != page) {
        int64_t previous = s->page;
        s->page = page;
        pd_wiremap map = {NULL, 0, 0};
        pd_wiremap_insert_integer(&map, "page", page);
        pd_wiremap_insert_integer(&map, "previousPage", previous);
        pdx_emit_map_if(ctx, id, PD_KEY_ON_PAGE_CHANGE, PD_EVENT_PAGE_CHANGE, &map);
    } else if (!s->has_page) {
        /* The first observation only records the page. */
        s->has_page = true;
        s->page = page;
    }
    if (windowed) {
        report_window(self, ctx, id);
    }
}

typedef struct header_entry {
    pd_node_id id;
    float top, height;
} header_entry;

/* Sticky headers pin to the top of their viewport and are pushed out by
 * the next one; CSS `position: sticky` boxes follow their insets. */
static void pin_sticky(pd_scrolling *self, pd_ctx *ctx, pd_node_id id) {
    scroll *s = scroll_get(self, id);
    if (!s) {
        return;
    }
    bool horizontal = s->horizontal;
    pd_point offset = s->offset;
    const pd_scene_node *view = pd_scene_node_get(ctx->scene, id);
    if (!view) {
        return;
    }
    pd_rect viewport = view->frame;
    pd_id_vec css = {NULL, 0, 0};
    size_t position = 0;
    uint64_t node_id;
    void *value;
    while (pd_idmap_next(&self->sticky, &position, &node_id, &value)) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, node_id);
        if (*(pd_node_id *)value == id && node && is_css_sticky(pd_scene_node_props(node))) {
            pdx_ids_push(&css, node_id);
        }
    }
    for (size_t i = 0; i < css.len; i++) {
        pd_point shift = pd_scrolling_css_sticky_shift(ctx->scene, css.items[i], viewport, offset, horizontal);
        pin(ctx, css.items[i], shift);
    }
    pdx_ids_free(&css);
    if (horizontal) {
        return;
    }
    float origin = viewport.y;
    header_entry *headers = NULL;
    size_t len = 0, cap = 0;
    position = 0;
    while (pd_idmap_next(&self->sticky, &position, &node_id, &value)) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, node_id);
        if (*(pd_node_id *)value == id && node && !is_css_sticky(pd_scene_node_props(node))) {
            header_entry entry = {node_id, node->frame.y - origin, node->frame.height};
            PD_VEC_PUSH(headers, len, cap, entry);
        }
    }
    if (len == 0) {
        return;
    }
    /* `sort_by(total_cmp)` is stable. */
    for (size_t i = 1; i < len; i++) {
        header_entry entry = headers[i];
        size_t j = i;
        while (j > 0 && pd_f32_total_cmp(headers[j - 1].top, entry.top) > 0) {
            headers[j] = headers[j - 1];
            j--;
        }
        headers[j] = entry;
    }
    float scrolled = offset.y;
    for (size_t i = 0; i < len; i++) {
        header_entry entry = headers[i];
        float next = i + 1 < len ? headers[i + 1].top : INFINITY;
        float shift = scrolled <= entry.top
                          ? 0.0f
                          : pd_minf(scrolled - entry.top, pd_maxf(next - entry.top - entry.height, 0.0f));
        pin(ctx, entry.id, pd_point_new(0.0f, shift));
    }
    free(headers);
}

static uint32_t row_at(const row_start *rows, size_t count, float position) {
    const row_start *row = &rows[count - 1];
    for (size_t i = 0; i < count; i++) {
        if (position < rows[i].start + rows[i].extent) {
            row = &rows[i];
            break;
        }
    }
    float into = pd_maxf(position - row->start, 0.0f);
    float each = row->extent / (float)row->covered;
    uint32_t inside = 0;
    if (each > 0.0f) {
        inside = pd_f32_as_u32(floorf(into / each));
        if (inside > row->covered - 1) {
            inside = row->covered - 1;
        }
    }
    return row->index + inside;
}

/* Windowed lists build rows on demand: tell PHP which rows are on screen
 * whenever an unbuilt one comes near. */
static void report_window(pd_scrolling *self, pd_ctx *ctx, pd_node_id id) {
    scroll *s = scroll_get(self, id);
    if (!s) {
        return;
    }
    size_t count;
    row_start *rows = row_starts(ctx->scene, id, s->horizontal, &count);
    if (count == 0) {
        free(rows);
        return;
    }
    float viewport, content, max;
    extents(ctx->scene, id, s->horizontal, &viewport, &content, &max);
    float offset = axis(s->offset, s->horizontal);
    float overscan = viewport * 1.5f;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        free(rows);
        return;
    }
    bool placeholder_near = false;
    for (size_t i = 0; i < node->children.len && !placeholder_near; i++) {
        const pd_scene_node *child = pd_scene_node_get(ctx->scene, node->children.items[i]);
        if (!child || !pd_props_flag_or(pd_scene_node_props(child), PD_KEY_LIST_PLACEHOLDER, false)) {
            continue;
        }
        float start = child->frame.y - node->frame.y;
        placeholder_near =
            start < offset + viewport + overscan && start + child->frame.height > offset - overscan;
    }
    if (!placeholder_near) {
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_LIST_WINDOW, id));
        free(rows);
        return;
    }
    uint32_t first = row_at(rows, count, offset);
    uint32_t last = row_at(rows, count, offset + viewport - 0.5f);
    if (last < first) {
        last = first;
    }
    uint32_t total = 0;
    for (size_t i = 0; i < count; i++) {
        total += rows[i].covered;
    }
    free(rows);
    char buffer[64];
    int n = snprintf(buffer, sizeof buffer, "@%u,%u,%u", first, last, total);
    pd_str payload = pd_str_make(buffer, (size_t)n);
    bool repeated = s->has_window_report && pd_str_eq(pd_string_view(&s->window_report), payload) &&
                    (ctx->now_ms > s->window_report_at ? ctx->now_ms - s->window_report_at : 0) < WINDOW_REPEAT_MS;
    if (!repeated) {
        s->has_window_report = true;
        s->window_report.len = 0;
        pd_string_push_str(&s->window_report, payload);
        s->window_report_at = ctx->now_ms;
        pd_ctx_emit(ctx, id, PD_EVENT_LIST_WINDOW, (const uint8_t *)buffer, (size_t)n);
    }
    /* Ask again if PHP has not built the rows by then. */
    pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_LIST_WINDOW, id), ctx->now_ms + WINDOW_REPEAT_MS);
}

void pd_scrolling_on_timer(pd_scrolling *self, pd_ctx *ctx, pd_timer timer) {
    pd_node_id id = timer.node;
    switch (timer.kind) {
    case PD_TIMER_SCROLL_REST: {
        scroll *s = scroll_get(self, id);
        if (!s || !s->has_gesture) {
            return;
        }
        s->has_gesture = false;
        float velocity = s->velocity;
        s->velocity = 0.0f;
        s->has_last_step = false;
        pdx_bytes released = phase_payload(ctx->scene, id, s, velocity);
        pdx_bytes rested = phase_payload(ctx->scene, id, s, 0.0f);
        emit_bytes_if(ctx, id, PD_KEY_ON_SCROLL_END_DRAG, PD_EVENT_SCROLL_END_DRAG, released);
        emit_bytes_if(ctx, id, PD_KEY_ON_MOMENTUM_SCROLL_END, PD_EVENT_MOMENTUM_SCROLL_END, rested);
        return;
    }
    case PD_TIMER_LIST_WINDOW:
        report_window(self, ctx, id);
        return;
    case PD_TIMER_REFRESH_FALLBACK: {
        refresh *r = refresh_get(self, id);
        if (r) {
            r->requested = false;
            r->sync = true;
            self->dirty = true;
            sync_refresh(self, ctx, id);
        }
        return;
    }
    default:
        return;
    }
}

void pd_scrolling_flush(pd_scrolling *self, pd_ctx *ctx) {
    pd_id_vec reports = {NULL, 0, 0};
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->scrolls, &position, &key, &value)) {
        if ((*(scroll **)value)->report) {
            pdx_ids_push(&reports, key);
        }
    }
    for (size_t i = 0; i < reports.len; i++) {
        scroll *s = scroll_get(self, reports.items[i]);
        if (!s) {
            continue;
        }
        s->report = false;
        pd_string text = {NULL, 0, 0};
        pd_rust_fmt_f32(&text, axis(s->offset, s->horizontal));
        pd_ctx_emit_if(ctx, reports.items[i], PD_KEY_ON_SCROLL, PD_EVENT_SCROLL, (const uint8_t *)text.ptr, text.len);
        pd_string_free(&text);
    }
    pdx_ids_free(&reports);
}

/* ---- refresh ------------------------------------------------------------------------------- */

/* The spinner of a refresh host: shown while PHP says it is refreshing,
 * or right after the user asked for a refresh. */
static void sync_refresh(pd_scrolling *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    bool refreshing = pd_props_flag_or(props, PD_KEY_REFRESHING, false);
    float offset = pd_props_number_or(props, PD_KEY_REFRESH_PROGRESS_VIEW_OFFSET, 0.0f);
    /* The tint, else the first of the refresh colours, else a neutral grey. */
    int64_t first_color = 0;
    bool has_first_color = false;
    {
        pdx_split it = pdx_split_new(pd_props_text_or_empty(props, PD_KEY_REFRESH_COLORS), ',', 0);
        pd_str first;
        if (pdx_split_next(&it, &first)) {
            has_first_color = pd_parse_i64(pdx_trim(first), &first_color);
        }
    }
    int64_t color;
    if (!pd_props_integer(props, PD_KEY_TINT_COLOR, &color)) {
        color = has_first_color ? first_color : 0xFF8E8E93;
    }
    int64_t background;
    bool has_background = pd_props_integer(props, PD_KEY_REFRESH_PROGRESS_BACKGROUND_COLOR, &background);
    int64_t size_value;
    bool large = pd_props_integer(props, PD_KEY_REFRESH_INDICATOR_SIZE, &size_value) && size_value == 2;
    refresh *r = refresh_get(self, id);
    if (!r) {
        return;
    }
    r->sync = false;
    if (refreshing) {
        r->requested = false;
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_REFRESH_FALLBACK, id));
    }
    bool shown = refreshing || r->requested;
    if (!shown) {
        if (r->has_indicator) {
            r->has_indicator = false;
            pd_scene_remove_synthetic(ctx->scene, r->indicator);
        }
        if (r->has_backdrop) {
            r->has_backdrop = false;
            pd_scene_remove_synthetic(ctx->scene, r->backdrop);
        }
        return;
    }
    float size = large ? 36.0f : 28.0f;
    float padding = has_background ? 6.0f : 0.0f;
    pd_rect disc = pd_rect_new(frame.x + (frame.width - size) / 2.0f - padding, frame.y + 12.0f + offset,
                               size + padding * 2.0f, size + padding * 2.0f);
    if (has_background) {
        pd_node_id backdrop = r->backdrop;
        if (!r->has_backdrop) {
            pd_propmap disc_props = {NULL, 0, 0};
            pd_propmap_insert_owned(&disc_props, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
            /* A hairline keeps a disc of the list's own colour visible. */
            pd_propmap_insert_owned(&disc_props, PD_KEY_BORDER_WIDTH, pd_value_float(1.0));
            pd_propmap_insert_owned(&disc_props, PD_KEY_BORDER_COLOR, pd_value_integer(0x1F000000));
            backdrop = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &disc_props, disc, 0, NULL);
            pd_propmap_free(&disc_props);
        }
        pam_value bg = pd_value_integer(background);
        pd_scene_set_prop(ctx->scene, backdrop, PD_KEY_BACKGROUND_COLOR, &bg);
        pam_value radius = pd_value_float((double)(disc.width / 2.0f));
        pd_scene_set_prop(ctx->scene, backdrop, PD_KEY_BORDER_RADIUS, &radius);
        pd_scene_set_synthetic_frame(ctx->scene, backdrop, disc);
        r->has_backdrop = true;
        r->backdrop = backdrop;
    } else if (r->has_backdrop) {
        pd_scene_remove_synthetic(ctx->scene, r->backdrop);
        r->has_backdrop = false;
    }
    pd_rect indicator_frame = pd_rect_new(disc.x + padding, disc.y + padding, size, size);
    pd_node_id indicator = r->indicator;
    if (!r->has_indicator) {
        pd_propmap spinner = {NULL, 0, 0};
        pd_propmap_insert_owned(&spinner, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
        indicator = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_ACTIVITY_INDICATOR, &spinner, indicator_frame, 1,
                                           NULL);
        pd_propmap_free(&spinner);
    }
    pam_value progress = pd_value_integer(color);
    pd_scene_set_prop(ctx->scene, indicator, PD_KEY_PROGRESS_COLOR, &progress);
    pd_scene_set_synthetic_frame(ctx->scene, indicator, indicator_frame);
    r->has_indicator = true;
    r->indicator = indicator;
}

static bool ascii_ieq(pd_str a, const char *b) {
    size_t n = strlen(b);
    if (a.len != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char x = a.ptr[i], y = b[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

bool pd_scrolling_on_key(pd_scrolling *self, pd_ctx *ctx, const pam_desktop_key_event *key) {
    pd_str name = pd_str_make(key->key.ptr, key->key.len);
    bool chord = key->pressed && !key->repeat &&
                 (pd_str_eq_c(name, "F5") || (ascii_ieq(name, "r") && (key->modifiers.control || key->modifiers.meta) &&
                                               !key->modifiers.alt));
    if (!chord) {
        return false;
    }
    bool found = false;
    pd_node_id id = 0;
    size_t position = 0;
    uint64_t candidate;
    void *value;
    while (pd_idmap_next(&self->refreshes, &position, &candidate, &value)) {
        if (!pd_scene_is_effectively_visible(ctx->scene, candidate)) {
            continue;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, candidate);
        if (node && pd_scene_node_handles(node, PD_KEY_ON_REFRESH) &&
            pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true) &&
            pd_props_flag_or(pd_scene_node_props(node), PD_KEY_REFRESH_ENABLED, true)) {
            id = candidate;
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    refresh *r = refresh_get(self, id);
    if (!r) {
        return false;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (r->requested || (node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_REFRESHING, false))) {
        return true;
    }
    r->requested = true;
    pd_ctx_emit(ctx, id, PD_EVENT_REFRESH, NULL, 0);
    /* Without an answer the spinner returns to its controlled state. */
    pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_REFRESH_FALLBACK, id), ctx->now_ms + REFRESH_FALLBACK_MS);
    sync_refresh(self, ctx, id);
    return true;
}

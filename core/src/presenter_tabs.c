/* presenter/tabs.rs: `TabHost`, one scene per tab and a bar drawn by the host.
 *
 * The bar is made of ordinary scene nodes, so it paints, hit-tests and takes
 * keyboard focus like the rest of the tree on every backend. The engine
 * already lays the scenes out in the area the bar leaves free. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_json.h"
#include "pd_presenter.h"

#define POSITION_TOP 2
#define POSITION_RAIL 3
#define RAIL_ITEM_HEIGHT 64.0f

typedef struct item {
    char *label; /* NUL terminated */
    size_t label_len;
    char *badge; /* NULL when none */
    size_t badge_len;
} item;

typedef struct pd_tab_host {
    bool has_bar;
    pd_node_id bar;
    pd_id_vec cells;
    item *items;
    size_t item_count;
    int64_t position;
    /* 1-based, like the wire. */
    uint32_t selected;
    bool rebuild;
    bool restyle;
    bool relayout;
    bool sync;
} pd_tab_host;

typedef pd_tab_host host_t;

static void items_free(item *items, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(items[i].label);
        free(items[i].badge);
    }
    free(items);
}

static void host_free(host_t *host) {
    free(host->cells.items);
    items_free(host->items, host->item_count);
}

void pd_tabs_init(pd_tabs *self) {
    pd_idmap_init(&self->hosts, sizeof(host_t));
    self->dirty = false;
}

void pd_tabs_free(pd_tabs *self) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->hosts, &position, &key, &value)) {
        host_free(value);
    }
    pd_idmap_free(&self->hosts);
}

/* The first `limit` chars of `text`. */
static char *take_chars(pd_str text, size_t limit, size_t *length) {
    size_t at = 0, taken = 0;
    while (at < text.len && taken < limit) {
        pd_utf8_next(text.ptr, text.len, &at);
        taken++;
    }
    *length = at;
    return pd_xstrndup(text.ptr, at);
}

/* `[{"name": …, "label": …, "badge": …}, …]` */
static item *parse_items(pd_str json, size_t *count) {
    *count = 0;
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        return NULL;
    }
    if (value.kind != PD_JSON_ARRAY) {
        pd_json_free(&value);
        return NULL;
    }
    size_t n = value.u.array.len < 32 ? value.u.array.len : 32;
    item *items = pd_xcalloc(n ? n : 1, sizeof(item));
    for (size_t i = 0; i < n; i++) {
        const pd_json *entry = &value.u.array.items[i];
        pd_str label;
        if (!pd_json_as_str(pd_json_get(entry, "label"), &label)) {
            label = pd_str_c("");
        }
        items[i].label = take_chars(label, 64, &items[i].label_len);
        pd_str badge;
        if (pd_json_as_str(pd_json_get(entry, "badge"), &badge) && badge.len > 0) {
            items[i].badge = take_chars(badge, 12, &items[i].badge_len);
        }
    }
    pd_json_free(&value);
    *count = n;
    return items;
}

static pd_node_id *scenes_of(const pd_ctx *ctx, pd_node_id host, size_t *count) {
    size_t n;
    pd_node_id *children = pd_scene_ordered_children(ctx->scene, host, &n);
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, children[i]);
        if (node && !pd_scene_node_is_synthetic(node)) {
            children[kept++] = children[i];
        }
    }
    *count = kept;
    return children;
}

void pd_tabs_on_change(pd_tabs *self, pd_ctx *ctx, const pd_change *change) {
    (void)ctx;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (change->node_kind == PD_KIND_TAB_HOST) {
            host_t host, previous;
            memset(&host, 0, sizeof host);
            host.rebuild = true;
            host.sync = true;
            if (pd_idmap_insert(&self->hosts, change->id, &host, &previous)) {
                host_free(&previous);
            }
            self->dirty = true;
        }
        break;
    case PD_CHANGE_REMOVED:
        if (change->node_kind == PD_KIND_TAB_HOST) {
            host_t removed;
            if (pd_idmap_remove(&self->hosts, change->id, &removed)) {
                host_free(&removed);
            }
        }
        break;
    case PD_CHANGE_UPDATED: {
        host_t *host = pd_idmap_get(&self->hosts, change->id);
        if (!host) {
            return;
        }
        switch (change->key) {
        case PD_KEY_TAB_ITEMS:
        case PD_KEY_TAB_POSITION: host->rebuild = true; break;
        case PD_KEY_TAB_SELECTED_INDEX:
            host->restyle = true;
            host->sync = true;
            break;
        case PD_KEY_TAB_ACTIVE_COLOR:
        case PD_KEY_TAB_INACTIVE_COLOR:
        case PD_KEY_TAB_BACKGROUND_COLOR:
        case PD_KEY_TAB_INDICATOR_COLOR: host->restyle = true; break;
        default: return;
        }
        self->dirty = true;
        break;
    }
    case PD_CHANGE_CHILDREN: {
        host_t *host = pd_idmap_get(&self->hosts, change->id);
        if (host) {
            host->sync = true;
            self->dirty = true;
        }
        break;
    }
    case PD_CHANGE_FRAME: {
        host_t *host = pd_idmap_get(&self->hosts, change->id);
        if (host) {
            host->relayout = true;
            self->dirty = true;
        }
        break;
    }
    default: break;
    }
}

static void read_selection(pd_tabs *self, const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    int64_t selected = node ? pd_props_integer_or(pd_scene_node_props(node), PD_KEY_TAB_SELECTED_INDEX, 1) : 1;
    host_t *host = pd_idmap_get(&self->hosts, id);
    if (host) {
        host->selected = (uint32_t)(selected < 1 ? 1 : selected > 32 ? 32 : selected);
    }
}

static void set_int(pd_scene *scene, pd_node_id id, uint16_t key, int64_t value) {
    pam_value v = pd_value_integer(value);
    pd_scene_set_prop(scene, id, key, &v);
}

static void restyle(pd_tabs *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t active = pd_props_integer_or(props, PD_KEY_TAB_ACTIVE_COLOR, 0xFF000000);
    int64_t inactive = pd_props_integer_or(props, PD_KEY_TAB_INACTIVE_COLOR, 0xFF777777);
    int64_t background = pd_props_integer_or(props, PD_KEY_TAB_BACKGROUND_COLOR, 0xFFFFFFFF);
    int64_t indicator = pd_props_integer_or(props, PD_KEY_TAB_INDICATOR_COLOR, 0xFF000000);
    const host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host || !host->has_bar) {
        return;
    }
    pd_node_id bar = host->bar;
    bool top = host->position == POSITION_TOP;
    bool rail = host->position == POSITION_RAIL;

    set_int(ctx->scene, bar, PD_KEY_BACKGROUND_COLOR, background);
    /* A hairline separates the bar from the scenes. */
    uint16_t edge = top ? PD_KEY_BORDER_BOTTOM_WIDTH : rail ? PD_KEY_BORDER_RIGHT_WIDTH : PD_KEY_BORDER_TOP_WIDTH;
    set_int(ctx->scene, bar, edge, 1);
    set_int(ctx->scene, bar, PD_KEY_BORDER_COLOR, 0x1F000000);

    for (size_t index = 0; index < host->cells.len; index++) {
        pd_node_id cell = host->cells.items[index];
        const item *it = &host->items[index];
        bool selected = (uint32_t)index + 1 == host->selected;
        pd_string label = {NULL, 0, 0};
        pd_string_push(&label, it->label, it->label_len);
        if (it->badge) {
            pd_string_push(&label, "\n", 1);
            pd_string_push(&label, it->badge, it->badge_len);
        }
        pam_value text = pd_value_string(pd_string_view(&label));
        pd_scene_set_prop(ctx->scene, cell, PD_KEY_TEXT, &text);
        pd_string_free(&label);
        set_int(ctx->scene, cell, PD_KEY_FONT_SIZE, top ? 14 : 12);
        set_int(ctx->scene, cell, PD_KEY_FONT_WEIGHT, selected ? 600 : 500);
        set_int(ctx->scene, cell, PD_KEY_NUMBER_OF_LINES, 2);
        set_int(ctx->scene, cell, PD_KEY_TEXT_ALIGN, 2);
        set_int(ctx->scene, cell, PD_KEY_TEXT_COLOR, selected ? active : inactive);
        set_int(ctx->scene, cell, PD_KEY_ACCESSIBILITY_ROLE, 25);
        pam_value flag = pd_value_boolean(selected);
        pd_scene_set_prop(ctx->scene, cell, PD_KEY_ACCESSIBILITY_SELECTED, &flag);
        /* The selected tab of a top strip carries the indicator line. */
        uint16_t indicator_edge = rail ? PD_KEY_BORDER_LEFT_WIDTH : PD_KEY_BORDER_BOTTOM_WIDTH;
        bool shows_indicator = selected && (top || rail);
        pam_value width = pd_value_integer(2), color = pd_value_integer(indicator);
        pd_scene_set_prop(ctx->scene, cell, indicator_edge, shows_indicator ? &width : NULL);
        pd_scene_set_prop(ctx->scene, cell, PD_KEY_BORDER_COLOR, shows_indicator ? &color : NULL);
    }
}

/* Positions the bar and its cells inside the host frame. */
static void layout(pd_tabs *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_rect frame = node->frame;
    const host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host || !host->has_bar) {
        return;
    }
    float count = (float)(host->cells.len > 1 ? host->cells.len : 1);
    pd_rect bar_frame;
    if (host->position == POSITION_TOP) {
        bar_frame = pd_rect_new(frame.x, frame.y, frame.width, pd_minf(PAM_DESKTOP_TAB_BAR_TOP_HEIGHT, frame.height));
    } else if (host->position == POSITION_RAIL) {
        bar_frame = pd_rect_new(frame.x, frame.y, pd_minf(PAM_DESKTOP_TAB_BAR_RAIL_WIDTH, frame.width), frame.height);
    } else {
        float height = pd_minf(PAM_DESKTOP_TAB_BAR_BOTTOM_HEIGHT, frame.height);
        bar_frame = pd_rect_new(frame.x, pd_rect_bottom(frame) - height, frame.width, height);
    }
    pd_scene_set_synthetic_frame(ctx->scene, host->bar, bar_frame);
    for (size_t index = 0; index < host->cells.len; index++) {
        pd_rect cell_frame;
        if (host->position == POSITION_RAIL) {
            cell_frame = pd_rect_new(bar_frame.x, bar_frame.y + (float)index * RAIL_ITEM_HEIGHT, bar_frame.width,
                                     RAIL_ITEM_HEIGHT);
        } else {
            float width = bar_frame.width / count;
            cell_frame = pd_rect_new(bar_frame.x + (float)index * width, bar_frame.y, width, bar_frame.height);
        }
        pd_scene_set_synthetic_frame(ctx->scene, host->cells.items[index], cell_frame);
    }
}

/* Recreates the bar and its cells (items or position changed). */
static void rebuild(pd_tabs *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    size_t item_count;
    item *items = parse_items(pd_props_text_or_empty(props, PD_KEY_TAB_ITEMS), &item_count);
    int64_t position = pd_props_integer_or(props, PD_KEY_TAB_POSITION, 1);
    host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host) {
        items_free(items, item_count);
        return;
    }
    if (host->has_bar) {
        host->has_bar = false;
        pd_scene_remove_synthetic(ctx->scene, host->bar);
    }
    host->cells.len = 0;
    items_free(host->items, host->item_count);
    host->items = items;
    host->item_count = item_count;
    host->position = position;
    if (host->item_count == 0) {
        return;
    }
    pd_propmap empty = {NULL, 0, 0};
    pd_node_id bar = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_ROW, &empty, PD_RECT_ZERO, 0, NULL);
    set_int(ctx->scene, bar, PD_KEY_ACCESSIBILITY_ROLE, 26);
    host->has_bar = true;
    host->bar = bar;
    for (size_t index = 0; index < host->item_count; index++) {
        pd_action action;
        memset(&action, 0, sizeof action);
        action.kind = PD_ACTION_TAB_SELECT;
        action.node = id;
        action.index = (uint32_t)index + 1;
        pd_propmap props_cell = {NULL, 0, 0};
        pd_node_id cell = pd_scene_add_synthetic(ctx->scene, bar, PD_KIND_BUTTON, &props_cell, PD_RECT_ZERO,
                                                 (uint32_t)index, &action);
        PD_VEC_PUSH(host->cells.items, host->cells.len, host->cells.cap, cell);
    }
    read_selection(self, ctx, id);
    restyle(self, ctx, id);
    layout(self, ctx, id);
}

/* Only the selected scene is visible; the others stay mounted. */
static void sync(pd_tabs *self, pd_ctx *ctx, pd_node_id id) {
    read_selection(self, ctx, id);
    const host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host) {
        return;
    }
    uint32_t selected = host->selected;
    size_t count;
    pd_node_id *scenes = scenes_of(ctx, id, &count);
    for (size_t index = 0; index < count; index++) {
        bool visible = (uint32_t)index + 1 == selected;
        pd_scene_set_layer_override(ctx->scene, scenes[index], PD_LAYER_SLOT_PRESENTER,
                                    visible ? PD_LAYER_OVERRIDE_NONE : PD_LAYER_OVERRIDE_HIDDEN);
    }
    free(scenes);
}

void pd_tabs_after_commit(pd_tabs *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    size_t total = pd_idmap_len(&self->hosts), n = 0, position = 0;
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (total + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->hosts, &position, &key, &value)) {
        ids[n++] = key;
    }
    for (size_t i = 0; i < n; i++) {
        pd_node_id id = ids[i];
        host_t *host = pd_idmap_get(&self->hosts, id);
        if (!host) {
            continue;
        }
        bool rebuild_now = host->rebuild, restyle_now = host->restyle, relayout_now = host->relayout,
             sync_now = host->sync;
        host->rebuild = host->restyle = host->relayout = host->sync = false;
        if (rebuild_now) {
            rebuild(self, ctx, id);
        } else {
            if (restyle_now) {
                read_selection(self, ctx, id);
                restyle(self, ctx, id);
            }
            if (relayout_now) {
                layout(self, ctx, id);
            }
        }
        if (rebuild_now || sync_now) {
            sync(self, ctx, id);
        }
    }
    free(ids);
}

void pd_tabs_select(pd_tabs *self, pd_ctx *ctx, pd_node_id id, uint32_t index) {
    host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host) {
        return;
    }
    if (index == 0 || (size_t)index > host->item_count) {
        return;
    }
    host->selected = index;
    set_int(ctx->scene, id, PD_KEY_TAB_SELECTED_INDEX, (int64_t)index);
    /* `set_prop` is reported as a change of the host; apply it now. */
    restyle(self, ctx, id);
    sync(self, ctx, id);
    char payload[16];
    int n = snprintf(payload, sizeof payload, "%" PRIu32, index);
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_CHANGE, PD_EVENT_CHANGE, (const uint8_t *)payload, (size_t)n);
}

bool pd_tabs_selected(const pd_tabs *self, pd_node_id id, uint32_t *out) {
    const host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host) {
        return false;
    }
    *out = host->selected;
    return true;
}

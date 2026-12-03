/* Element observers (observers.rs): `Intersect` (the node entered or left the
 * screen), `Resize` (its size changed) and `Mutate` (its frame in the parent
 * changed). Each is enabled by its handler marker and reports once when
 * installed. */
#include <stdlib.h>

#include "pd_chrome_controllers.h"
#include "pd_hash.h"
#include "pd_keys.h"

typedef struct watch {
    bool intersect, resize, mutate;
    /* Last values reported; none before the first report. */
    bool has_visible;
    bool visible;
    bool has_size;
    pd_size size;
    bool has_frame;
    pd_rect frame;
} watch;

typedef struct observers {
    pd_idmap watched; /* watch */
    bool dirty;       /* frames or handlers changed since the last evaluation */
} observers;

pd_controller *pd_observers_new(const pd_controller_env *env) {
    (void)env;
    observers *o = pd_xcalloc(1, sizeof *o);
    pd_idmap_init(&o->watched, sizeof(watch));
    return (pd_controller *)o;
}

void pd_observers_free(pd_controller *self) {
    observers *o = (observers *)self;
    pd_idmap_free(&o->watched);
    free(o);
}

void pd_observers_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    observers *o = (observers *)self;
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_UPDATED:
        if (change->key != PD_KEY_ON_INTERSECT && change->key != PD_KEY_ON_RESIZE && change->key != PD_KEY_ON_MUTATE) {
            break;
        }
        /* fall through */
    case PD_CHANGE_CREATED: {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            return;
        }
        bool intersect = pd_scene_node_handles(node, PD_KEY_ON_INTERSECT);
        bool resize = pd_scene_node_handles(node, PD_KEY_ON_RESIZE);
        bool mutate = pd_scene_node_handles(node, PD_KEY_ON_MUTATE);
        if (!(intersect || resize || mutate)) {
            pd_idmap_remove(&o->watched, id, NULL);
            return;
        }
        bool inserted;
        watch *w = pd_idmap_entry(&o->watched, id, &inserted);
        /* A handler that just arrived reports the current state again. */
        if (intersect && !w->intersect) {
            w->has_visible = false;
        }
        if (resize && !w->resize) {
            w->has_size = false;
        }
        if (mutate && !w->mutate) {
            w->has_frame = false;
        }
        w->intersect = intersect;
        w->resize = resize;
        w->mutate = mutate;
        o->dirty = true;
        break;
    }
    case PD_CHANGE_REMOVED:
        pd_idmap_remove(&o->watched, id, NULL);
        break;
    case PD_CHANGE_FRAME:
        o->dirty = pd_idmap_len(&o->watched) > 0;
        break;
    default:
        break;
    }
}

void pd_observers_invalidate(pd_controller *self) {
    observers *o = (observers *)self;
    o->dirty = pd_idmap_len(&o->watched) > 0;
}

static bool rect_eq(pd_rect a, pd_rect b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

static bool rect_is_empty(pd_rect r) { return r.width <= 0.0f || r.height <= 0.0f; }

void pd_observers_evaluate(pd_controller *self, pd_ctx *ctx) {
    observers *o = (observers *)self;
    if (!o->dirty) {
        return;
    }
    o->dirty = false;
    size_t count = pd_idmap_len(&o->watched), at = 0;
    pd_node_id *ids = pd_xmalloc(sizeof *ids * (count ? count : 1));
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&o->watched, &position, &key, &value)) {
        ids[at++] = key;
    }
    for (size_t i = 0; i < at; i++) {
        pd_node_id id = ids[i];
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        pd_rect frame = node->frame;
        const pd_scene_node *parent = pd_scene_node_get(ctx->scene, node->parent);
        float origin_x = parent ? parent->frame.x : 0.0f, origin_y = parent ? parent->frame.y : 0.0f;
        pd_rect relative = pd_rect_new(frame.x - origin_x, frame.y - origin_y, frame.width, frame.height);
        bool visible = pd_scene_visible_fraction(ctx->scene, id, (pd_size){ctx->viewport.width, ctx->viewport.height}) > 0.0f;
        watch *w = pd_idmap_get(&o->watched, id);
        if (!w) {
            continue;
        }
        if (w->intersect && !(w->has_visible && w->visible == visible)) {
            w->has_visible = true;
            w->visible = visible;
            pd_ctx_emit(ctx, id, PD_EVENT_INTERSECT, (const uint8_t *)(visible ? "1" : "0"), 1);
        }
        pd_size size = {frame.width, frame.height};
        if (w->resize && !(w->has_size && w->size.width == size.width && w->size.height == size.height)) {
            /* An empty node has no size worth a first report. */
            bool first = !w->has_size;
            w->has_size = true;
            w->size = size;
            if (!(first && rect_is_empty(frame))) {
                pd_wiremap map = {0};
                pd_wiremap_insert_float(&map, "width", (double)frame.width);
                pd_wiremap_insert_float(&map, "height", (double)frame.height);
                size_t len;
                uint8_t *payload = pd_wiremap_encode(&map, &len);
                pd_ctx_emit(ctx, id, PD_EVENT_RESIZE, payload, len);
                free(payload);
                pd_wiremap_free(&map);
            }
        }
        if (w->mutate && !(w->has_frame && rect_eq(w->frame, relative))) {
            bool first = !w->has_frame;
            w->has_frame = true;
            w->frame = relative;
            if (!(first && rect_is_empty(frame))) {
                pd_wiremap map = {0};
                pd_wiremap_insert_float(&map, "x", (double)relative.x);
                pd_wiremap_insert_float(&map, "y", (double)relative.y);
                pd_wiremap_insert_float(&map, "width", (double)relative.width);
                pd_wiremap_insert_float(&map, "height", (double)relative.height);
                size_t len;
                uint8_t *payload = pd_wiremap_encode(&map, &len);
                pd_ctx_emit(ctx, id, PD_EVENT_MUTATE, payload, len);
                free(payload);
                pd_wiremap_free(&map);
            }
        }
    }
    free(ids);
}

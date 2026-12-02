/* presenter/coverage.rs: `RouteCovered` / `RouteFocused`, nodes that ask to
 * know when the route or tab scene they live in is hidden or shown again. */
#include <stdlib.h>

#include "pd_presenter.h"

void pd_coverage_init(pd_coverage *self) {
    pd_idmap_init(&self->listeners, sizeof(bool));
    self->dirty = false;
}

void pd_coverage_free(pd_coverage *self) { pd_idmap_free(&self->listeners); }

void pd_coverage_on_change(pd_coverage *self, pd_ctx *ctx, const pd_change *change) {
    if (change->kind == PD_CHANGE_CREATED ||
        (change->kind == PD_CHANGE_UPDATED &&
         (change->key == PD_KEY_ON_ROUTE_COVERED || change->key == PD_KEY_ON_ROUTE_FOCUSED))) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, change->id);
        bool listens = node != NULL && (pd_scene_node_handles(node, PD_KEY_ON_ROUTE_COVERED) ||
                                        pd_scene_node_handles(node, PD_KEY_ON_ROUTE_FOCUSED));
        if (listens) {
            /* Listeners start "focused": one mounted in a hidden route hears about it once. */
            bool inserted;
            pd_idmap_entry(&self->listeners, change->id, &inserted); /* zero filled: false */
            self->dirty = true;
        } else {
            pd_idmap_remove(&self->listeners, change->id, NULL);
        }
    } else if (change->kind == PD_CHANGE_REMOVED) {
        pd_idmap_remove(&self->listeners, change->id, NULL);
    }
}

void pd_coverage_invalidate(pd_coverage *self) { self->dirty = pd_idmap_len(&self->listeners) != 0; }

void pd_coverage_evaluate(pd_coverage *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    size_t count = pd_idmap_len(&self->listeners), n = 0, position = 0;
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (count + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->listeners, &position, &key, &value)) {
        ids[n++] = key;
    }
    for (size_t i = 0; i < n; i++) {
        pd_node_id id = ids[i];
        bool covered = !pd_scene_is_effectively_visible(ctx->scene, id);
        bool *reported = pd_idmap_get(&self->listeners, id);
        if (!reported || *reported == covered) {
            continue;
        }
        *reported = covered;
        if (covered) {
            pd_ctx_emit_if(ctx, id, PD_KEY_ON_ROUTE_COVERED, PD_EVENT_ROUTE_COVERED, NULL, 0);
        } else {
            pd_ctx_emit_if(ctx, id, PD_KEY_ON_ROUTE_FOCUSED, PD_EVENT_ROUTE_FOCUSED, NULL, 0);
        }
    }
    free(ids);
}

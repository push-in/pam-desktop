/* testing.rs `Harness` for the C ports of the controller tests: a scene
 * built from a tree, a context over it, and what the controllers emitted. */
#ifndef PD_UNIT_HARNESS_H
#define PD_UNIT_HARNESS_H

#include "pd_animator.h"
#include "pd_context.h"
#include "pd_scene.h"
#include "pd_text.h"
#include "test.h"

typedef struct tree_node {
    uint64_t id, parent;
    uint8_t kind;
    pd_propmap props; /* borrowed by the mutation */
    pd_rect frame;
} tree_node;

typedef struct harness {
    pd_scene scene;
    pd_animator animator;
    pd_timers timers;
    pd_out_events events;
    pd_host_commands commands;
    uint64_t now_ms;
    pam_desktop_size viewport;
} harness;

static inline void harness_init(harness *h, tree_node *nodes, size_t count) {
    memset(h, 0, sizeof *h);
    pd_scene_init(&h->scene);
    pd_animator_init(&h->animator);
    pam_mutation *mutations = pd_xcalloc(count * 2 + 1, sizeof(pam_mutation));
    pam_node *created = pd_xcalloc(count, sizeof(pam_node));
    size_t n = 0;
    mutations[n].kind = PAM_MUTATION_SET_ROOT;
    mutations[n++].id = nodes[0].id;
    for (size_t i = 0; i < count; i++) {
        uint32_t index = 0;
        for (size_t j = 0; j < i; j++) {
            index += nodes[j].parent == nodes[i].parent;
        }
        created[i].id = nodes[i].id;
        created[i].parent = nodes[i].parent;
        created[i].index = index;
        created[i].kind = nodes[i].kind;
        created[i].properties = nodes[i].props.items;
        created[i].property_count = (uint16_t)nodes[i].props.len;
        mutations[n].kind = PAM_MUTATION_CREATE;
        mutations[n++].u.node = &created[i];
    }
    for (size_t i = 0; i < count; i++) {
        mutations[n].kind = PAM_MUTATION_LAYOUT;
        mutations[n].id = nodes[i].id;
        mutations[n].u.frame.x = nodes[i].frame.x;
        mutations[n].u.frame.y = nodes[i].frame.y;
        mutations[n].u.frame.width = nodes[i].frame.width;
        mutations[n++].u.frame.height = nodes[i].frame.height;
    }
    pd_scene_apply(&h->scene, mutations, n);
    free(mutations);
    free(created);
    for (size_t i = 0; i < count; i++) {
        pd_propmap_free(&nodes[i].props);
    }
    h->viewport.width = nodes[0].frame.width;
    h->viewport.height = nodes[0].frame.height;
}

static inline void harness_free(harness *h) {
    pd_scene_free(&h->scene);
    pd_animator_release(&h->animator);
    pd_timers_free(&h->timers);
    pd_out_events_free(&h->events);
    pd_host_commands_free(&h->commands);
}

static inline pd_ctx harness_ctx(harness *h) {
    pd_ctx ctx = {&h->scene, &h->animator, &h->timers, &h->events, &h->commands, h->now_ms, h->viewport, false};
    return ctx;
}

/* `Harness::settle`: feeds the pending scene changes to `react(self, ctx, change)`. */
#define SETTLE(h, react, self)                                                  \
    do {                                                                        \
        size_t count_;                                                          \
        pd_change *changes_ = pd_scene_take_changes(&(h)->scene, &count_);      \
        for (size_t i_ = 0; i_ < count_; i_++) {                                \
            pd_ctx ctx_ = harness_ctx(h);                                       \
            react(self, &ctx_, &changes_[i_]);                                  \
        }                                                                       \
        free(changes_);                                                         \
    } while (0)

/* controllers.rs `measure`: seven units per character, one 18-unit line. */
static inline void measure7(void *context, const pd_text_block *block, float width, pd_text_metrics *out) {
    (void)context;
    (void)width;
    size_t characters = 0;
    for (size_t i = 0; i < block->run_count; i++) {
        const pd_string *text = &block->runs[i].text;
        for (size_t b = 0; b < text->len; b++) {
            characters += ((unsigned char)text->ptr[b] & 0xC0) != 0x80;
        }
    }
    out->width = (float)characters * 7.0f;
    out->height = 18.0f;
    out->first_baseline = 14.0f;
    out->line_count = 1;
}


#endif

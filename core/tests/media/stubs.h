/* Test stand-ins for the interfaces stage 5f assumes from other stages
 * (pd_media_assumed.h): the inbox, the animator's tweens, the worker pool
 * (synchronous), uuid, the sandbox resolution of files.rs and a network
 * that is never there. Linked only into unit_tests and parity_driver. */
#ifndef PD_MEDIA_STUBS_H
#define PD_MEDIA_STUBS_H

#include "pd_media_assumed.h"

/* An inbox that keeps what was posted, oldest first. */
pd_inbox *pd_test_inbox_new(void);
/* The posted items as a list linked through `next` (caller frees each). */
pd_inbound *pd_test_inbox_take(pd_inbox *inbox);

/* animator.rs `Animator` with `Curve::Timing` tweens (Linear, OutCubic). */
struct pd_animator *pd_test_animator_new(void);
void pd_test_animator_free(struct pd_animator *animator);

typedef struct pd_test_sample {
    pd_owner owner;
    float value;
    bool finished;
} pd_test_sample;

/* `Animator::tick(now_ms)`: malloc'd samples, `*count` of them. */
pd_test_sample *pd_test_animator_tick(struct pd_animator *animator, uint64_t now_ms, size_t *count);

#endif

/* Controllers that never react: the stand-ins of every interface in
 * pd_controllers_assumed.h until stages 5c-5h port them (generated from the
 * header; each later stage replaces its part). */
#include <stdlib.h>

#include "pd_controllers_assumed.h"

pd_controller *pd_controls_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_controls_free(pd_controller *self) {
    free(self);
}

void pd_controls_set_dark(pd_controller *self, bool dark) {
}

void pd_controls_refresh(pd_controller *self, pd_ctx *ctx) {
}

void pd_controls_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_controls_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_controls_toggle(pd_controller *self, pd_ctx *ctx, uint64_t id) {
}

void pd_controls_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
}


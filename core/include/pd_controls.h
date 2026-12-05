/* The host-drawn controls (stage 5d): the C port of `Controls` in
 * crates/pam-desktop-ui/src/controls.rs. A Switch gets a synthetic thumb and
 * an animated track; an ActivityIndicator and a loading Button get eight
 * native dots shaded on the frame clock.
 *
 * The runtime-facing functions have the signatures of the `controls` block
 * of the runtime (opaque controller, `_new(env)`, pd_controller.h). */
#ifndef PD_CONTROLS_H
#define PD_CONTROLS_H

#include "pd_context.h"
#include "pd_controller.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `Controls::new(env->dark)` */
pd_controller *pd_controls_new(const pd_controller_env *env);
void pd_controls_free(pd_controller *self);
/* `controls.dark = dark` */
void pd_controls_set_dark(pd_controller *self, bool dark);
void pd_controls_refresh(pd_controller *self, pd_ctx *ctx);
void pd_controls_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_controls_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_controls_toggle(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_controls_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

/* Tests: `Controls::new(dark)` without an environment, and the dots and
 * spinning state of a spinner (ActivityIndicator) or a loading Button
 * (`button` true); NULL / false when the node has none. */
pd_controller *pd_controls_create(bool dark);
const pd_id_vec *pd_controls_dots(const pd_controller *self, uint64_t id, bool button);
bool pd_controls_spinning(const pd_controller *self, uint64_t id, bool button);

#ifdef __cplusplus
}
#endif

#endif

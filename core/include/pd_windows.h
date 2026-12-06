/* Secondary windows (windows.rs): a `Modal` node marked as a window surface
 * is shown as the root of a native window of its own instead of over the
 * main one. The engine lays the node out against the size of that window. */
#ifndef PD_WINDOWS_H
#define PD_WINDOWS_H

#include "pam_desktop_backend.h"
#include "pd_context.h"
#include "pd_controller.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

pd_controller *pd_windows_new(const pd_controller_env *env);
void pd_windows_free(pd_controller *self);
void pd_windows_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_windows_after_commit(pd_controller *self, pd_ctx *ctx);
bool pd_windows_has_resized(const pd_controller *self);
/* Surface sizes that changed since the last call (malloc'd, `*count` items;
 * `has_size` false when the surface closed). */
pd_surface_size *pd_windows_take_resized(pd_controller *self, size_t *count);
/* The node shown in `window`, when it is one of ours. */
bool pd_windows_root_of(const pd_controller *self, pam_desktop_window_id window, uint64_t *root);
/* The user resized a secondary window. */
void pd_windows_on_resized(pd_controller *self, pam_desktop_window_id window, pam_desktop_size size);
/* The user asked to close a secondary window: the application decides. */
void pd_windows_on_close_requested(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window);

#ifdef __cplusplus
}
#endif

#endif

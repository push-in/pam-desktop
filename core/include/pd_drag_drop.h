/* Dragging text between elements (and other applications), dragdrop.rs: a
 * node marked draggable starts a system drag once the pointer moves past the
 * drag threshold; a node that accepts drops receives the text. Typed drags
 * carry an opaque nonce instead of their data. */
#ifndef PD_DRAG_DROP_H
#define PD_DRAG_DROP_H

#include "pam_desktop_backend.h"
#include "pd_context.h"
#include "pd_controller.h"
#include "pd_scrolling.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `DRAG_THRESHOLD`: how far the pointer travels with the button down before a drag starts. */
#define PD_DRAG_THRESHOLD 4.0f

pd_controller *pd_drag_drop_new(const pd_controller_env *env);
void pd_drag_drop_free(pd_controller *self);
/* `DragDrop::default()` in place. */
void pd_drag_drop_reset(pd_controller *self);
/* Watches presses on draggable nodes; true when a drag just started (the
 * press in progress must be cancelled). */
bool pd_drag_drop_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
/* The window of the active typed drag. */
bool pd_drag_drop_window(const pd_controller *self, pam_desktop_window_id *window);
void pd_drag_drop_scroll_tick(pd_controller *self, pd_ctx *ctx, pd_scrolling *scrolling);
void pd_drag_drop_scrolled(pd_controller *self, pd_ctx *ctx);
void pd_drag_drop_on_text_dropped(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window,
                                  pam_desktop_point position, pam_desktop_str text);
void pd_drag_drop_on_motion(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window, bool has_position,
                            pam_desktop_point position);
void pd_drag_drop_on_drag_finished(pd_controller *self, pd_ctx *ctx, uint64_t source);
void pd_drag_drop_cancel(pd_controller *self, pd_ctx *ctx);

#ifdef __cplusplus
}
#endif

#endif

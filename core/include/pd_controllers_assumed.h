/* ASSUMED interfaces of the controllers the runtime drives (stages 5c-5h).
 *
 * runtime.c is the port of runtime.rs: it calls every controller exactly
 * where and in the order the Rust runtime does. The controllers themselves
 * are ported by later sub-stages (5c presenters: navigation, headers, tabs,
 * modals, coverage, shared elements; 5d interaction, gestures, scrolling,
 * motion, animator, controls, drag and drop; 5e inputs, selection, text
 * layouts; 5f images, media, web views, drawings, windows; 5g terminals;
 * 5h error overlay, inspector, toasts, observers, marquees and the
 * core modules). Until then src/controllers_stub.c implements every
 * function here as a controller that never reacts (no state, no output).
 *
 * Each function is the Rust method of the same name (`pd_<controller>_<method>`
 * for `self.<controller>.<method>`). A controller is an opaque pointer made
 * by its `_new` and released by its `_free`.
 *
 * To reconcile at merge time: each later stage replaces its part of
 * controllers_stub.c with its real controller and adjusts the signatures
 * here (the runtime's call sites do not move). */
#ifndef PD_CONTROLLERS_ASSUMED_H
#define PD_CONTROLLERS_ASSUMED_H

#include "pd_context.h"
#include "pd_controller.h"
#include "pd_scrolling.h"
#include "pd_terminals.h"
#include "pd_runtime.h"
#include "pd_shell.h"
#include "pd_scene.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- shared shapes: pd_controller.h ----------------------------------------------- */

/* The Terminals controller on the shared hub (terminal_controller_runtime.c);
 * the rest of its interface is pd_terminals.h. */
pd_controller *pd_terminals_new(const pd_controller_env *env);

/* ---- per controller ------------------------------------------------------------- */

#define PD_CONTROLLER(name)                                                             \
    pd_controller *pd_##name##_new(const pd_controller_env *env);                       \
    void pd_##name##_free(pd_controller *self)

PD_CONTROLLER(controls);
void pd_controls_set_dark(pd_controller *self, bool dark);
void pd_controls_refresh(pd_controller *self, pd_ctx *ctx);
void pd_controls_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_controls_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_controls_toggle(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_controls_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

PD_CONTROLLER(drag_drop);
void pd_drag_drop_reset(pd_controller *self);
bool pd_drag_drop_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
bool pd_drag_drop_window(const pd_controller *self, pam_desktop_window_id *window);
void pd_drag_drop_scroll_tick(pd_controller *self, pd_ctx *ctx, pd_scrolling *scrolling);
void pd_drag_drop_scrolled(pd_controller *self, pd_ctx *ctx);
void pd_drag_drop_on_text_dropped(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window,
                                  pam_desktop_point position, pam_desktop_str text);
void pd_drag_drop_on_motion(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window, bool has_position,
                            pam_desktop_point position);
void pd_drag_drop_on_drag_finished(pd_controller *self, pd_ctx *ctx, uint64_t source);
void pd_drag_drop_cancel(pd_controller *self, pd_ctx *ctx);

PD_CONTROLLER(windows);
void pd_windows_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_windows_after_commit(pd_controller *self, pd_ctx *ctx);
bool pd_windows_has_resized(const pd_controller *self);
pd_surface_size *pd_windows_take_resized(pd_controller *self, size_t *count);
bool pd_windows_root_of(const pd_controller *self, pam_desktop_window_id window, uint64_t *root);
void pd_windows_on_resized(pd_controller *self, pam_desktop_window_id window, pam_desktop_size size);
void pd_windows_on_close_requested(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window);

/* ---- shell: ported by stage 5b, see pd_shell.h ---------------------------------------- */

/* ---- printing.rs (not ported yet) -------------------------------------------------- */

/* `printing::Document::decode`; `error` malloc'd on failure. */
bool pd_print_document_decode(pd_str text, pam_desktop_print_document *out, char **error);
void pd_print_document_free(pam_desktop_print_document *document);

/* runtime_modules.rs `save_file`, `pick_files`, `share_files`: the native
 * dialogs and the sandbox of the files module. */
void pd_runtime_save_file(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply);
void pd_runtime_pick_files(pd_runtime *runtime, bool many, const uint8_t *payload, size_t len, pd_reply reply);
void pd_runtime_share_files(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply);

#undef PD_CONTROLLER

#ifdef __cplusplus
}
#endif

#endif

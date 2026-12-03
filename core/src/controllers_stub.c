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

pd_controller *pd_drag_drop_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_drag_drop_free(pd_controller *self) {
    free(self);
}

void pd_drag_drop_reset(pd_controller *self) {
}

bool pd_drag_drop_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    return false;
}

bool pd_drag_drop_window(const pd_controller *self, pam_desktop_window_id *window) {
    return false;
}

void pd_drag_drop_scroll_tick(pd_controller *self, pd_ctx *ctx, pd_scrolling *scrolling) {
}

void pd_drag_drop_scrolled(pd_controller *self, pd_ctx *ctx) {
}

void pd_drag_drop_on_text_dropped(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window, pam_desktop_point position, pam_desktop_str text) {
}

void pd_drag_drop_on_motion(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window, bool has_position, pam_desktop_point position) {
}

void pd_drag_drop_on_drag_finished(pd_controller *self, pd_ctx *ctx, uint64_t source) {
}

void pd_drag_drop_cancel(pd_controller *self, pd_ctx *ctx) {
}

pd_controller *pd_windows_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_windows_free(pd_controller *self) {
    free(self);
}

void pd_windows_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_windows_after_commit(pd_controller *self, pd_ctx *ctx) {
}

bool pd_windows_has_resized(const pd_controller *self) {
    return false;
}

pd_surface_size *pd_windows_take_resized(pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

bool pd_windows_root_of(const pd_controller *self, pam_desktop_window_id window, uint64_t *root) {
    return false;
}

void pd_windows_on_resized(pd_controller *self, pam_desktop_window_id window, pam_desktop_size size) {
}

void pd_windows_on_close_requested(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window) {
}











bool pd_print_document_decode(pd_str text, pam_desktop_print_document *out, char **error) {
    *error = pd_xstrndup("Native printing is not ported yet", 33);
    memset(out, 0, sizeof *out);
    return false;
}

void pd_print_document_free(pam_desktop_print_document *document) {
}


/* Controllers that never react: the stand-ins of every interface in
 * pd_controllers_assumed.h until stages 5c-5h port them (generated from the
 * header; each later stage replaces its part). */
#include <stdlib.h>

#include "pd_controllers_assumed.h"

struct pd_animator *pd_animator_new(void) {
    return pd_xcalloc(1, 1);
}

void pd_animator_free(struct pd_animator *animator) {
    free(animator);
}

void pd_animator_forget(struct pd_animator *animator, uint64_t node) {
}

bool pd_animator_is_idle(const struct pd_animator *animator) {
    return true;
}

pd_sample *pd_animator_tick(struct pd_animator *animator, uint64_t now_ms, size_t *count) {
    *count = 0;
    return NULL;
}

pd_controller *pd_navigation_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_navigation_free(pd_controller *self) {
    free(self);
}

void pd_navigation_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_navigation_after_commit(pd_controller *self, pd_ctx *ctx) {
}

bool pd_navigation_take_started(pd_controller *self, pd_flight_start *out) {
    return false;
}

void pd_navigation_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
}

pd_controller *pd_headers_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_headers_free(pd_controller *self) {
    free(self);
}

void pd_headers_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_headers_after_commit(pd_controller *self, pd_ctx *ctx, bool dark) {
}

bool pd_headers_search_host(const pd_controller *self, uint64_t node, uint64_t *host) {
    return false;
}

pd_controller *pd_tabs_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_tabs_free(pd_controller *self) {
    free(self);
}

void pd_tabs_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_tabs_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_tabs_select(pd_controller *self, pd_ctx *ctx, uint64_t host, uint32_t index) {
}

pd_controller *pd_modals_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_modals_free(pd_controller *self) {
    free(self);
}

void pd_modals_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_modals_after_commit(pd_controller *self, pd_ctx *ctx) {
}

int pd_modals_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    return -1;
}

bool pd_modals_request_close_top(pd_controller *self, pd_ctx *ctx) {
    return false;
}

void pd_modals_backdrop_pressed(pd_controller *self, pd_ctx *ctx, uint64_t modal) {
}

void pd_modals_on_scroll(pd_controller *self, pd_ctx *ctx, uint64_t id) {
}

void pd_modals_on_sample(pd_controller *self, pd_ctx *ctx, pd_owner owner, float value, bool finished) {
}

void pd_modals_on_sheet_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
}

pd_controller *pd_coverage_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_coverage_free(pd_controller *self) {
    free(self);
}

void pd_coverage_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_coverage_invalidate(pd_controller *self) {
}

void pd_coverage_evaluate(pd_controller *self, pd_ctx *ctx) {
}

pd_controller *pd_interaction_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_interaction_free(pd_controller *self) {
    free(self);
}

void pd_interaction_set_dark(pd_controller *self, bool dark) {
}

void pd_interaction_refresh_defaults(pd_controller *self, pd_ctx *ctx) {
}

void pd_interaction_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_interaction_flush(pd_controller *self, pd_ctx *ctx) {
}

bool pd_interaction_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer, pd_action *action) {
    return false;
}

void pd_interaction_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused) {
}

bool pd_interaction_focused(const pd_controller *self, uint64_t *id) {
    return false;
}

void pd_interaction_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer) {
}

void pd_interaction_on_press_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
}

void pd_interaction_set_keyboard_modality(pd_controller *self, pd_ctx *ctx, bool keyboard) {
}

bool pd_interaction_capture_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key) {
    return false;
}

void pd_interaction_report_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key) {
}

bool pd_interaction_on_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key, pd_action *action) {
    return false;
}

bool pd_interaction_activate(pd_ctx *ctx, uint64_t id, pd_action *action) {
    return false;
}

pd_controller *pd_inputs_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_inputs_free(pd_controller *self) {
    free(self);
}

void pd_inputs_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_inputs_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_inputs_retry_autofocus(pd_controller *self) {
}

void pd_inputs_flush_before_press(pd_controller *self, pd_ctx *ctx) {
}

void pd_inputs_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused) {
}

void pd_inputs_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_input_event *event) {
}

void pd_inputs_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id) {
}

void pd_inputs_set_text(pd_controller *self, pd_ctx *ctx, uint64_t id, pd_str text) {
}

bool pd_inputs_text(const pd_controller *self, uint64_t id, pd_str *out) {
    return false;
}

bool pd_inputs_is_focused(const pd_controller *self, uint64_t id) {
    return false;
}

pd_controller *pd_motion_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_motion_free(pd_controller *self) {
    free(self);
}

void pd_motion_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_motion_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_motion_on_sample(pd_controller *self, pd_ctx *ctx, pd_owner owner, float value, bool finished) {
}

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

pd_controller *pd_scrolling_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_scrolling_free(pd_controller *self) {
    free(self);
}

void pd_scrolling_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_scrolling_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_scrolling_flush(pd_controller *self, pd_ctx *ctx) {
}

void pd_scrolling_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer) {
}

void pd_scrolling_on_scroll(pd_controller *self, pd_ctx *ctx, uint64_t id, pam_desktop_point offset) {
}

void pd_scrolling_on_wheel(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_point delta) {
}

bool pd_scrolling_on_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key) {
    return false;
}

void pd_scrolling_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
}

pd_controller *pd_images_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_images_free(pd_controller *self) {
    free(self);
}

void pd_images_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_images_after_commit(pd_controller *self, pd_ctx *ctx) {
}

pd_natural_size *pd_images_take_natural_sizes(pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

void pd_images_set_suppressed(pd_controller *self, pd_ctx *ctx, uint64_t id, bool hidden) {
}

void pd_images_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item) {
}

void pd_images_loaded(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_size size) {
}

void pd_images_failed(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_str message) {
}

void pd_images_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
}

pd_controller *pd_drawings_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_drawings_free(pd_controller *self) {
    free(self);
}

void pd_drawings_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_drawings_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_drawings_flush(pd_controller *self, pd_ctx *ctx) {
}

void pd_drawings_set_natural_size(pd_controller *self, pd_ctx *ctx, uint64_t id, pd_size size) {
}

bool pd_drawings_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    return false;
}

bool pd_drawings_cancel(pd_controller *self, pd_ctx *ctx) {
    return false;
}

pd_controller *pd_terminals_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_terminals_free(pd_controller *self) {
    free(self);
}

void pd_terminals_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_terminals_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
}

void pd_terminals_on_output(pd_controller *self, pd_ctx *ctx, uint64_t id) {
}

void pd_terminals_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused) {
}

void pd_terminals_on_text(pd_controller *self, pd_ctx *ctx, uint64_t id, pam_desktop_str text) {
}

bool pd_terminals_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    return false;
}

bool pd_terminals_on_wheel(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_point delta) {
    return false;
}

pd_terminal_key_outcome pd_terminals_on_key(pd_controller *self, pd_ctx *ctx, bool has_focused, uint64_t focused, const pam_desktop_key_event *key) {
    pd_terminal_key_outcome none;
    memset(&none, 0, sizeof none);
    return none;
}

void pd_terminals_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer) {
}

void pd_terminal_paste(const char *channel, pam_desktop_str text, bool bracketed) {
}

pd_controller *pd_media_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_media_free(pd_controller *self) {
    free(self);
}

void pd_media_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_media_after_commit(pd_controller *self, pd_ctx *ctx) {
}

pd_poster_change *pd_media_take_poster_changes(pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

void pd_media_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item) {
}

void pd_media_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer, bool has_position, double position, double duration) {
}

void pd_media_on_scroll(pd_controller *self) {
}

void pd_media_evaluate(pd_controller *self, pd_ctx *ctx) {
}

void pd_media_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_media_event *event) {
}

void pd_media_on_bar_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
}

pd_controller *pd_web_views_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_web_views_free(pd_controller *self) {
    free(self);
}

void pd_web_views_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_web_views_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_web_views_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id) {
}

void pd_web_views_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_web_view_event *event) {
}

pd_controller *pd_selection_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_selection_free(pd_controller *self) {
    free(self);
}

void pd_selection_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

bool pd_selection_target(const pd_scene *scene, uint64_t hit, uint64_t *out) {
    return false;
}

void pd_selection_begin(pd_controller *self, pd_ctx *ctx, uint64_t id, uint32_t index, uint8_t clicks, bool extend) {
}

void pd_selection_clear(pd_controller *self, pd_ctx *ctx) {
}

bool pd_selection_is_dragging(const pd_controller *self) {
    return false;
}

bool pd_selection_node(const pd_controller *self, uint64_t *id) {
    return false;
}

void pd_selection_extend(pd_controller *self, pd_ctx *ctx, uint32_t index) {
}

void pd_selection_end(pd_controller *self) {
}

char *pd_selection_text(const pd_controller *self, size_t *len) {
    *len = 0;
    return NULL;
}

void pd_selection_select_all(pd_controller *self, pd_ctx *ctx) {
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

void pd_drag_drop_scroll_tick(pd_controller *self, pd_ctx *ctx, pd_controller *scrolling) {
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

pd_controller *pd_error_overlay_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_error_overlay_free(pd_controller *self) {
    free(self);
}

bool pd_error_overlay_report(pd_controller *self, const char *message, size_t len, uint32_t *delay) {
    return false;
}

void pd_error_overlay_worker_stopped(pd_controller *self) {
}

bool pd_error_overlay_is_visible(const pd_controller *self) {
    return false;
}

bool pd_error_overlay_frame_committed(pd_controller *self) {
    return false;
}

void pd_error_overlay_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure, bool dark) {
}

const uint64_t *pd_error_overlay_roots(const pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

pd_overlay_effect pd_error_overlay_run(pd_controller *self, uint16_t command) {
    pd_overlay_effect none;
    memset(&none, 0, sizeof none);
    return none;
}

bool pd_error_overlay_is_blocking(const pd_controller *self) {
    return false;
}

bool pd_error_overlay_escape(pd_controller *self) {
    return false;
}

void pd_error_overlay_reset(pd_controller *self) {
}

pd_controller *pd_inspector_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_inspector_free(pd_controller *self) {
    free(self);
}

bool pd_inspector_enabled(const pd_controller *self) {
    return false;
}

bool pd_inspector_pointer(pd_controller *self, const pd_scene *scene, const pam_desktop_pointer_event *pointer) {
    return false;
}

void pd_inspector_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
}

const uint64_t *pd_inspector_roots(const pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

void pd_inspector_toggle(pd_controller *self) {
}

pd_controller *pd_toasts_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_toasts_free(pd_controller *self) {
    free(self);
}

void pd_toasts_show(pd_controller *self, pd_ctx *ctx, pd_measure *measure, const struct pd_wiremap *request) {
}

bool pd_toasts_dismiss(pd_controller *self, pd_ctx *ctx) {
    return false;
}

void pd_toasts_remove(pd_controller *self, pd_ctx *ctx) {
}

const uint64_t *pd_toasts_roots(const pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

bool pd_toasts_on_sample(pd_controller *self, pd_ctx *ctx, float value, bool finished) {
    return false;
}

pd_controller *pd_observers_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_observers_free(pd_controller *self) {
    free(self);
}

void pd_observers_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_observers_invalidate(pd_controller *self) {
}

void pd_observers_evaluate(pd_controller *self, pd_ctx *ctx) {
}

pd_controller *pd_gestures_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_gestures_free(pd_controller *self) {
    free(self);
}

void pd_gestures_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_gestures_after_commit(pd_controller *self, pd_ctx *ctx) {
}

void pd_gestures_flush(pd_controller *self, pd_ctx *ctx) {
}

pd_gesture_outcome pd_gestures_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    return PD_GESTURE_IGNORED;
}

void pd_gestures_on_wheel_zoom(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, float delta) {
}

void pd_gestures_on_magnify(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_gesture_phase phase, float scale) {
}

void pd_gestures_on_rotate(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_gesture_phase phase, float radians) {
}

void pd_gestures_on_idle(pd_controller *self, pd_ctx *ctx) {
}

bool pd_gestures_on_hold(pd_controller *self, pd_ctx *ctx) {
    return false;
}

void pd_gestures_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
}

void pd_gestures_on_pose_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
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

pd_controller *pd_text_layouts_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_text_layouts_free(pd_controller *self) {
    free(self);
}

void pd_text_layouts_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_text_layouts_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
}

bool pd_text_layouts_listens(const pd_ctx *ctx, uint64_t id) {
    return false;
}

bool pd_text_layouts_press_down(pd_controller *self, const pd_ctx *ctx, uint64_t id, uint32_t index) {
    return false;
}

bool pd_text_layouts_press_up(pd_controller *self, pd_ctx *ctx, bool located, uint64_t id, uint32_t index) {
    return false;
}

pd_controller *pd_marquees_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_marquees_free(pd_controller *self) {
    free(self);
}

void pd_marquees_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
}

void pd_marquees_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
}

void pd_marquees_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id) {
}

void pd_marquees_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished) {
}

pd_controller *pd_shared_elements_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_shared_elements_free(pd_controller *self) {
    free(self);
}

bool pd_shared_elements_start(pd_controller *self, pd_ctx *ctx, const pd_flight_start *flight) {
    return false;
}

const uint64_t *pd_shared_elements_roots(const pd_controller *self, size_t *count) {
    *count = 0;
    return NULL;
}

bool pd_shared_elements_on_sample(pd_controller *self, pd_ctx *ctx, float value, bool finished) {
    return false;
}

pd_controller *pd_shell_new(const pd_controller_env *env) {
    return pd_xcalloc(1, 1);
}

void pd_shell_free(pd_controller *self) {
    free(self);
}

void pd_shell_emit(pd_controller *self, const char *kind, pd_str id, pd_str data) {
}

void pd_shell_reset(pd_controller *self) {
}

bool pd_shell_intercepts_close(const pd_controller *self) {
    return false;
}

char *pd_shell_shortcut_for(const pd_controller *self, pam_desktop_str key, pam_desktop_modifiers modifiers) {
    return NULL;
}

void pd_shell_desktop_module(pd_runtime *runtime, pd_controller *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_reply_failuref(reply, "Unknown desktop method %.*s", (int)method.len, method.ptr);
}

bool pd_accelerator_parse(pd_str combo, char **key, pam_desktop_modifiers *modifiers) {
    return false;
}

bool pd_context_menu_parse(const uint8_t *bytes, size_t len, pam_desktop_menu *out) {
    return false;
}

void pd_menu_free(pam_desktop_menu *menu) {
}

void pd_core_modules_register(pd_runtime *runtime, const pam_desktop_runtime_config *config) {
}

pd_host_module *pd_linking_new(const char *launch_url) {
    return NULL;
}

void pd_linking_deliver(pd_host_module *linking, pd_str url) {
}

bool pd_print_document_decode(pd_str text, pam_desktop_print_document *out, char **error) {
    *error = pd_xstrndup("Native printing is not ported yet", 33);
    memset(out, 0, sizeof *out);
    return false;
}

void pd_print_document_free(pam_desktop_print_document *document) {
}

void pd_i18n_set_locale(pd_str tag) {
}

char *pd_time_zone(void) {
    return NULL;
}

char *pd_locale_tag(void) {
    return NULL;
}

bool pd_low_power_hint(void) {
    return false;
}

char *pd_open_url(pd_str url) {
    return pd_xstrndup("Opening URLs is not ported yet", 30);
}

bool pd_can_open_url(pd_str url) {
    return false;
}

void pd_runtime_save_file(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_reply_failure(reply, "Saving files is not ported yet");
}

void pd_runtime_pick_files(pd_runtime *runtime, bool many, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_reply_failure(reply, "Picking files is not ported yet");
}

void pd_runtime_share_files(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_reply_failure(reply, "Sharing files is not ported yet");
}

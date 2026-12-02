/* ASSUMED interfaces of the controllers the runtime drives (stages 5c-5h).
 *
 * runtime.c is the port of runtime.rs: it calls every controller exactly
 * where and in the order the Rust runtime does. The controllers themselves
 * are ported by later sub-stages (5c presenters: navigation, headers, tabs,
 * modals, coverage, shared elements; 5d interaction, gestures, scrolling,
 * motion, animator, controls, drag and drop; 5e inputs, selection, text
 * layouts; 5f images, media, web views, drawings, windows; 5g terminals;
 * 5h error overlay, inspector, toasts, observers, marquees, shell and the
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
#include "pd_runtime.h"
#include "pd_scene.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- animator (animator.rs `Animator`, `Owner`, `Sample`; stage 5d) -------------- */

typedef enum pd_owner_kind {
    PD_OWNER_NAVIGATION = 0,
    PD_OWNER_MODAL_BACKDROP,
    PD_OWNER_MODAL_CONTENT,
    PD_OWNER_PRESS,
    PD_OWNER_CONTROL,
    PD_OWNER_SCROLL,
    PD_OWNER_IMAGE,
    PD_OWNER_SHEET_DRAG,
    PD_OWNER_MEDIA_BAR,
    PD_OWNER_GESTURE,
    PD_OWNER_GESTURE_POSE,
    PD_OWNER_MARQUEE,
    PD_OWNER_SHARED_FLIGHT,
    PD_OWNER_TOAST,
    PD_OWNER_TRANSITION,
    PD_OWNER_MOTION,
    PD_OWNER_STYLE
} pd_owner_kind;

typedef struct pd_owner {
    pd_owner_kind kind;
    uint64_t node;
    uint32_t detail; /* the property of Transition/Motion/Style */
} pd_owner;

typedef struct pd_sample {
    pd_owner owner;
    float value;
    bool finished;
} pd_sample;

struct pd_animator *pd_animator_new(void);
void pd_animator_free(struct pd_animator *animator);
void pd_animator_forget(struct pd_animator *animator, uint64_t node);
bool pd_animator_is_idle(const struct pd_animator *animator);
/* malloc'd samples. */
pd_sample *pd_animator_tick(struct pd_animator *animator, uint64_t now_ms, size_t *count);

/* ---- shared shapes ---------------------------------------------------------------- */

typedef struct pd_controller pd_controller; /* every controller is opaque */

typedef struct pd_natural_size {
    uint64_t id;
    pd_size size;
} pd_natural_size;

typedef struct pd_poster_change {
    uint64_t id;
    bool hidden;
} pd_poster_change;

typedef struct pd_surface_size {
    uint64_t surface;
    bool has_size;
    pd_size size;
} pd_surface_size;

/* `navigation.take_started()` */
typedef struct pd_flight_start {
    uint64_t outgoing, incoming;
    bool pop;
    uint32_t duration;
} pd_flight_start;

typedef enum pd_gesture_outcome {
    PD_GESTURE_IGNORED = 0,
    PD_GESTURE_RECOGNISED,
    PD_GESTURE_CONSUMED
} pd_gesture_outcome;

typedef enum pd_terminal_key_kind {
    PD_TERMINAL_KEY_IGNORED = 0,
    PD_TERMINAL_KEY_HANDLED,
    PD_TERMINAL_KEY_COPY, /* text */
    PD_TERMINAL_KEY_PASTE /* channel, bracketed */
} pd_terminal_key_kind;

typedef struct pd_terminal_key_outcome {
    pd_terminal_key_kind kind;
    char *text; /* owned */
    size_t text_len;
    char *channel; /* owned */
    bool bracketed;
} pd_terminal_key_outcome;

typedef enum pd_overlay_effect_kind {
    PD_OVERLAY_EFFECT_NONE = 0,
    PD_OVERLAY_EFFECT_RELOAD,
    PD_OVERLAY_EFFECT_COPY /* text */
} pd_overlay_effect_kind;

typedef struct pd_overlay_effect {
    pd_overlay_effect_kind kind;
    char *text; /* owned */
    size_t text_len;
} pd_overlay_effect;

/* What the controllers that reach other threads need (images, media,
 * terminals). */
typedef struct pd_controller_env {
    const pd_directories *directories;
    struct pd_http_client *http_client;
    pd_inbox *inbox;
    bool development;
    bool dark;
} pd_controller_env;

/* `toast::DISMISS_COMMAND` */
#define PD_TOAST_DISMISS_COMMAND 0xFFFF

/* ---- per controller ------------------------------------------------------------- */

#define PD_CONTROLLER(name)                                                             \
    pd_controller *pd_##name##_new(const pd_controller_env *env);                       \
    void pd_##name##_free(pd_controller *self)

PD_CONTROLLER(navigation);
void pd_navigation_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_navigation_after_commit(pd_controller *self, pd_ctx *ctx);
bool pd_navigation_take_started(pd_controller *self, pd_flight_start *out);
void pd_navigation_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

PD_CONTROLLER(headers);
void pd_headers_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_headers_after_commit(pd_controller *self, pd_ctx *ctx, bool dark);
bool pd_headers_search_host(const pd_controller *self, uint64_t node, uint64_t *host);

PD_CONTROLLER(tabs);
void pd_tabs_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_tabs_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_tabs_select(pd_controller *self, pd_ctx *ctx, uint64_t host, uint32_t index);

PD_CONTROLLER(modals);
void pd_modals_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_modals_after_commit(pd_controller *self, pd_ctx *ctx);
/* -1 None, 0 Some(false), 1 Some(true) */
int pd_modals_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
bool pd_modals_request_close_top(pd_controller *self, pd_ctx *ctx);
void pd_modals_backdrop_pressed(pd_controller *self, pd_ctx *ctx, uint64_t modal);
void pd_modals_on_scroll(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_modals_on_sample(pd_controller *self, pd_ctx *ctx, pd_owner owner, float value, bool finished);
void pd_modals_on_sheet_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);

PD_CONTROLLER(coverage);
void pd_coverage_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_coverage_invalidate(pd_controller *self);
void pd_coverage_evaluate(pd_controller *self, pd_ctx *ctx);

PD_CONTROLLER(interaction);
void pd_interaction_set_dark(pd_controller *self, bool dark);
void pd_interaction_refresh_defaults(pd_controller *self, pd_ctx *ctx);
void pd_interaction_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_interaction_flush(pd_controller *self, pd_ctx *ctx);
bool pd_interaction_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer,
                               pd_action *action);
void pd_interaction_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused);
bool pd_interaction_focused(const pd_controller *self, uint64_t *id);
void pd_interaction_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer);
void pd_interaction_on_press_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);
void pd_interaction_set_keyboard_modality(pd_controller *self, pd_ctx *ctx, bool keyboard);
bool pd_interaction_capture_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key);
void pd_interaction_report_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key);
bool pd_interaction_on_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key, pd_action *action);
/* `Interaction::activate` (an associated function). */
bool pd_interaction_activate(pd_ctx *ctx, uint64_t id, pd_action *action);

PD_CONTROLLER(inputs);
void pd_inputs_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_inputs_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_inputs_retry_autofocus(pd_controller *self);
void pd_inputs_flush_before_press(pd_controller *self, pd_ctx *ctx);
void pd_inputs_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused);
void pd_inputs_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_input_event *event);
void pd_inputs_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_inputs_set_text(pd_controller *self, pd_ctx *ctx, uint64_t id, pd_str text);
/* Borrowed; false when the node is not a known input. */
bool pd_inputs_text(const pd_controller *self, uint64_t id, pd_str *out);
bool pd_inputs_is_focused(const pd_controller *self, uint64_t id);

PD_CONTROLLER(motion);
void pd_motion_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_motion_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_motion_on_sample(pd_controller *self, pd_ctx *ctx, pd_owner owner, float value, bool finished);

PD_CONTROLLER(controls);
void pd_controls_set_dark(pd_controller *self, bool dark);
void pd_controls_refresh(pd_controller *self, pd_ctx *ctx);
void pd_controls_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_controls_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_controls_toggle(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_controls_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

PD_CONTROLLER(scrolling);
void pd_scrolling_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_scrolling_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_scrolling_flush(pd_controller *self, pd_ctx *ctx);
void pd_scrolling_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer);
void pd_scrolling_on_scroll(pd_controller *self, pd_ctx *ctx, uint64_t id, pam_desktop_point offset);
void pd_scrolling_on_wheel(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_point delta);
bool pd_scrolling_on_key(pd_controller *self, pd_ctx *ctx, const pam_desktop_key_event *key);
void pd_scrolling_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);

PD_CONTROLLER(images);
void pd_images_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_images_after_commit(pd_controller *self, pd_ctx *ctx);
/* malloc'd */
pd_natural_size *pd_images_take_natural_sizes(pd_controller *self, size_t *count);
void pd_images_set_suppressed(pd_controller *self, pd_ctx *ctx, uint64_t id, bool hidden);
void pd_images_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item);
void pd_images_loaded(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_size size);
void pd_images_failed(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_str message);
void pd_images_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);

PD_CONTROLLER(drawings);
void pd_drawings_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_drawings_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_drawings_flush(pd_controller *self, pd_ctx *ctx);
void pd_drawings_set_natural_size(pd_controller *self, pd_ctx *ctx, uint64_t id, pd_size size);
bool pd_drawings_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
bool pd_drawings_cancel(pd_controller *self, pd_ctx *ctx);

PD_CONTROLLER(terminals);
void pd_terminals_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_terminals_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure);
void pd_terminals_on_output(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_terminals_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused);
void pd_terminals_on_text(pd_controller *self, pd_ctx *ctx, uint64_t id, pam_desktop_str text);
bool pd_terminals_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
bool pd_terminals_on_wheel(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_point delta);
pd_terminal_key_outcome pd_terminals_on_key(pd_controller *self, pd_ctx *ctx, bool has_focused, uint64_t focused,
                                            const pam_desktop_key_event *key);
void pd_terminals_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer);
/* `terminal::paste` into the shared hub. */
void pd_terminal_paste(const char *channel, pam_desktop_str text, bool bracketed);

PD_CONTROLLER(media);
void pd_media_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_media_after_commit(pd_controller *self, pd_ctx *ctx);
pd_poster_change *pd_media_take_poster_changes(pd_controller *self, size_t *count);
void pd_media_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item);
void pd_media_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer, bool has_position, double position,
                       double duration);
void pd_media_on_scroll(pd_controller *self);
void pd_media_evaluate(pd_controller *self, pd_ctx *ctx);
void pd_media_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_media_event *event);
void pd_media_on_bar_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);

PD_CONTROLLER(web_views);
void pd_web_views_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_web_views_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_web_views_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_web_views_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_web_view_event *event);

PD_CONTROLLER(selection);
void pd_selection_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
/* `TextSelection::target` (an associated function). */
bool pd_selection_target(const pd_scene *scene, uint64_t hit, uint64_t *out);
void pd_selection_begin(pd_controller *self, pd_ctx *ctx, uint64_t id, uint32_t index, uint8_t clicks, bool extend);
void pd_selection_clear(pd_controller *self, pd_ctx *ctx);
bool pd_selection_is_dragging(const pd_controller *self);
bool pd_selection_node(const pd_controller *self, uint64_t *id);
void pd_selection_extend(pd_controller *self, pd_ctx *ctx, uint32_t index);
void pd_selection_end(pd_controller *self);
/* malloc'd, NULL when nothing is selected. */
char *pd_selection_text(const pd_controller *self, size_t *len);
void pd_selection_select_all(pd_controller *self, pd_ctx *ctx);

PD_CONTROLLER(drag_drop);
void pd_drag_drop_reset(pd_controller *self);
bool pd_drag_drop_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
bool pd_drag_drop_window(const pd_controller *self, pam_desktop_window_id *window);
void pd_drag_drop_scroll_tick(pd_controller *self, pd_ctx *ctx, pd_controller *scrolling);
void pd_drag_drop_scrolled(pd_controller *self, pd_ctx *ctx);
void pd_drag_drop_on_text_dropped(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window,
                                  pam_desktop_point position, pam_desktop_str text);
void pd_drag_drop_on_motion(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window, bool has_position,
                            pam_desktop_point position);
void pd_drag_drop_on_drag_finished(pd_controller *self, pd_ctx *ctx, uint64_t source);
void pd_drag_drop_cancel(pd_controller *self, pd_ctx *ctx);

PD_CONTROLLER(error_overlay);
/* Some(delay): production schedules a recovery. */
bool pd_error_overlay_report(pd_controller *self, const char *message, size_t len, uint32_t *delay);
void pd_error_overlay_worker_stopped(pd_controller *self);
bool pd_error_overlay_is_visible(const pd_controller *self);
bool pd_error_overlay_frame_committed(pd_controller *self);
void pd_error_overlay_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure, bool dark);
const uint64_t *pd_error_overlay_roots(const pd_controller *self, size_t *count);
pd_overlay_effect pd_error_overlay_run(pd_controller *self, uint16_t command);
bool pd_error_overlay_is_blocking(const pd_controller *self);
bool pd_error_overlay_escape(pd_controller *self);
void pd_error_overlay_reset(pd_controller *self);

PD_CONTROLLER(inspector);
bool pd_inspector_enabled(const pd_controller *self);
bool pd_inspector_pointer(pd_controller *self, const pd_scene *scene, const pam_desktop_pointer_event *pointer);
void pd_inspector_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure);
const uint64_t *pd_inspector_roots(const pd_controller *self, size_t *count);
void pd_inspector_toggle(pd_controller *self);

PD_CONTROLLER(toasts);
void pd_toasts_show(pd_controller *self, pd_ctx *ctx, pd_measure *measure, const struct pd_wiremap *request);
bool pd_toasts_dismiss(pd_controller *self, pd_ctx *ctx);
void pd_toasts_remove(pd_controller *self, pd_ctx *ctx);
const uint64_t *pd_toasts_roots(const pd_controller *self, size_t *count);
bool pd_toasts_on_sample(pd_controller *self, pd_ctx *ctx, float value, bool finished);

PD_CONTROLLER(observers);
void pd_observers_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_observers_invalidate(pd_controller *self);
void pd_observers_evaluate(pd_controller *self, pd_ctx *ctx);

PD_CONTROLLER(gestures);
void pd_gestures_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_gestures_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_gestures_flush(pd_controller *self, pd_ctx *ctx);
pd_gesture_outcome pd_gestures_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
void pd_gestures_on_wheel_zoom(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, float delta);
void pd_gestures_on_magnify(pd_controller *self, pd_ctx *ctx, pam_desktop_point position,
                            pam_desktop_gesture_phase phase, float scale);
void pd_gestures_on_rotate(pd_controller *self, pd_ctx *ctx, pam_desktop_point position,
                           pam_desktop_gesture_phase phase, float radians);
void pd_gestures_on_idle(pd_controller *self, pd_ctx *ctx);
bool pd_gestures_on_hold(pd_controller *self, pd_ctx *ctx);
void pd_gestures_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);
void pd_gestures_on_pose_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

PD_CONTROLLER(windows);
void pd_windows_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_windows_after_commit(pd_controller *self, pd_ctx *ctx);
bool pd_windows_has_resized(const pd_controller *self);
pd_surface_size *pd_windows_take_resized(pd_controller *self, size_t *count);
bool pd_windows_root_of(const pd_controller *self, pam_desktop_window_id window, uint64_t *root);
void pd_windows_on_resized(pd_controller *self, pam_desktop_window_id window, pam_desktop_size size);
void pd_windows_on_close_requested(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window);

PD_CONTROLLER(text_layouts);
void pd_text_layouts_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_text_layouts_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure);
/* `TextLayouts::listens` (an associated function). */
bool pd_text_layouts_listens(const pd_ctx *ctx, uint64_t id);
bool pd_text_layouts_press_down(pd_controller *self, const pd_ctx *ctx, uint64_t id, uint32_t index);
bool pd_text_layouts_press_up(pd_controller *self, pd_ctx *ctx, bool located, uint64_t id, uint32_t index);

PD_CONTROLLER(marquees);
void pd_marquees_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_marquees_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure);
void pd_marquees_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_marquees_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

PD_CONTROLLER(shared_elements);
bool pd_shared_elements_start(pd_controller *self, pd_ctx *ctx, const pd_flight_start *flight);
const uint64_t *pd_shared_elements_roots(const pd_controller *self, size_t *count);
bool pd_shared_elements_on_sample(pd_controller *self, pd_ctx *ctx, float value, bool finished);

/* ---- shell (runtime_shell.rs `Shell`, the `desktop` module, shell.rs; 5h) ---------- */

PD_CONTROLLER(shell);
void pd_shell_emit(pd_controller *self, const char *kind, pd_str id, pd_str data);
void pd_shell_reset(pd_controller *self);
bool pd_shell_intercepts_close(const pd_controller *self);
/* malloc'd id, NULL when no shortcut matches. */
char *pd_shell_shortcut_for(const pd_controller *self, pam_desktop_str key, pam_desktop_modifiers modifiers);
/* `Runtime::desktop_module` (runtime_shell.rs): menus, tray, shortcuts,
 * dialogs, notifications and window control. */
void pd_shell_desktop_module(pd_runtime *runtime, pd_controller *self, pd_str method, const uint8_t *payload,
                             size_t len, pd_reply reply);
/* `Accelerator::parse` (shell.rs): false when `combo` is not one; `key` malloc'd. */
bool pd_accelerator_parse(pd_str combo, char **key, pam_desktop_modifiers *modifiers);
/* `context_menu` (runtime_shell.rs): the `ContextMenuItems` JSON as a menu
 * (released by pd_menu_free); false when it is not one or is empty. */
bool pd_context_menu_parse(const uint8_t *bytes, size_t len, pam_desktop_menu *out);
void pd_menu_free(pam_desktop_menu *menu);

/* ---- modules (modules/, printing.rs, i18n.rs; stage 5h) ------------------------------- */

/* Registers the core's own modules in Rust's order (timers, storage, device,
 * permissions, cache, background, toast; files, http and image when the
 * configuration has an HTTP client) through pd_runtime_register_module. */
void pd_core_modules_register(pd_runtime *runtime, const pam_desktop_runtime_config *config);
/* `modules::system::Linking`: the `linking` module, which also delivers
 * URLs opened while the application runs. */
pd_host_module *pd_linking_new(const char *launch_url);
void pd_linking_deliver(pd_host_module *linking, pd_str url);
/* `printing::Document::decode`; `error` malloc'd on failure. */
bool pd_print_document_decode(pd_str text, pam_desktop_print_document *out, char **error);
void pd_print_document_free(pam_desktop_print_document *document);
/* `crate::i18n::set_locale` */
void pd_i18n_set_locale(pd_str tag);
/* modules::system: `time_zone`, `locale_tag` (malloc'd), `low_power_hint`,
 * `open_url` (NULL or a malloc'd message), `can_open_url`. */
char *pd_time_zone(void);
char *pd_locale_tag(void);
bool pd_low_power_hint(void);
char *pd_open_url(pd_str url);
bool pd_can_open_url(pd_str url);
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

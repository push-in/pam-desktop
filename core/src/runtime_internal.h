/* The runtime's state, shared by runtime.c, runtime_modules.c and
 * runtime_shell.c (the three files of runtime.rs, runtime_modules.rs and
 * runtime_shell.rs). */
#ifndef PD_RUNTIME_INTERNAL_H
#define PD_RUNTIME_INTERNAL_H

#include "pam_desktop_engine.h"
#include "pd_context.h"
#include "pd_chrome_controllers.h"
#include "pd_controller.h"
#include "pd_controls.h"
#include "pd_drag_drop.h"
#include "pd_printing.h"
#include "pd_shell.h"
#include "pd_windows.h"
#include "pd_core_modules.h"
#include "pd_drawing.h"
#include "pd_gestures.h"
#include "pd_i18n.h"
#include "pd_images.h"
#include "pd_interaction.h"
#include "pd_media.h"
#include "pd_motion.h"
#include "pd_net_modules.h"
#include "pd_scrolling.h"
#include "pd_terminals.h"
#include "pd_webview.h"
#include "pd_driver.h"
#include "pd_inputs.h"
#include "pd_presenter.h"
#include "pd_runtime.h"
#include "pd_scene.h"
#include "pd_selection.h"
#include "pd_textlayout.h"
#include "pd_wiremap.h"

/* runtime_modules.rs `Settings`. */
typedef struct pd_settings {
    char *path;
    uint8_t appearance_mode;
    float text_multiplier;
    float text_max_system;
} pd_settings;

void pd_settings_load(pd_settings *settings, const char *state_directory);
void pd_settings_free(pd_settings *settings);
bool pd_settings_save(const pd_settings *settings);
int8_t pd_settings_forced_dark(const pd_settings *settings); /* PAM_DESKTOP_UNSET, 0, 1 */
float pd_settings_effective_font_scale(const pd_settings *settings, float system);

/* window_memory.rs `WindowMemory`. */
typedef struct pd_window_memory {
    char *path;
    bool has_size;
    pam_desktop_size size;
    bool maximized;
    bool saved_has_size;
    pam_desktop_size saved_size;
    bool saved_maximized;
} pd_window_memory;

void pd_window_memory_load(pd_window_memory *memory, const char *state_directory);
void pd_window_memory_free(pd_window_memory *memory);
bool pd_window_memory_restore(const pd_window_memory *memory, pam_desktop_window_config *config);
void pd_window_memory_resized(pd_window_memory *memory, pam_desktop_size size, pam_desktop_window_state state);
void pd_window_memory_state_changed(pd_window_memory *memory, pam_desktop_window_state state);
/* false with errno set when the file could not be written. */
bool pd_window_memory_save(pd_window_memory *memory);

/* serde_json's formatting of an f32 (shortest round trip). */
void pd_json_write_f32(pd_string *out, float value);

typedef struct pd_measure_context {
    pam_desktop_backend *backend; /* set for the duration of an engine call */
} pd_measure_context;

typedef struct pd_module_entry {
    char *name;
    pd_host_module *module;
} pd_module_entry;

struct pam_desktop_runtime {
    pam_desktop_backend backend;
    PamDesktopEngineHandle *engine;
    pd_scene scene;
    pd_worker *worker; /* NULL: none */
    pd_worker_command worker_command;
    uint64_t generation;
    bool development;
    pd_inbox *inbox;
    pam_desktop_event_queue *events;
    pd_measure_context *measure;
    pam_desktop_window_metrics metrics;
    const char *platform;
    struct pd_animator *animator;
    pd_timers timers;
    /* The ported controllers (a pointer each, see NEW_CONTROLLER in runtime.c)... */
    pd_navigation *navigation;
    pd_headers *headers;
    pd_tabs *tabs;
    pd_modals *modals;
    pd_coverage *coverage;
    pd_shared_elements *shared_elements;
    pd_interaction *interaction;
    pd_gestures *gestures;
    pd_scrolling *scrolling;
    pd_motion *motion;
    pd_inputs *inputs;
    pd_text_selection *selection;
    pd_text_layouts *text_layouts;
    /* ...the ones behind an opaque pointer of their own header... */
    pd_controller *images, *drawings, *terminals, *media, *web_views, *error_overlay, *inspector, *toasts,
        *observers, *marquees, *shell;
    /* ...and the remaining opaque ones. */
    pd_controller *controls, *drag_drop, *windows;
    pd_controller_env controller_env;
    pd_module_entry *modules;
    size_t module_count, module_cap;
    pd_directories directories;
    pd_host_module *linking; /* owned by the registry */
    pd_settings settings;
    bool system_dark;
    float system_font_scale;
    char *app_version;
    char *build_number;
    bool active;
    bool concealed;
    bool hidden;
    uint8_t reported_app_state;
    bool secure_enforced, secure_supported;
    pd_out_events outbox;
    pd_host_commands commands;
    uint64_t started_us;
    bool draining;
    bool quit_requested;
    bool has_armed_wake;
    uint64_t armed_wake;
    bool finished;
    /* The worker said it booted (ready) or sent a frame: PHP runs the application. */
    bool worker_started;
    bool has_window_memory;
    pd_window_memory window_memory;
    pd_driver *driver;
    /* Kept alive for the backend: strings of the main window's config. */
    pam_desktop_runtime_config *config;
};

pd_ctx pd_runtime_ctx(pd_runtime *runtime);
uint64_t pd_runtime_now_ms(const pd_runtime *runtime);
pd_measure pd_runtime_measure(pd_runtime *runtime);
void pd_runtime_send_event(pd_runtime *runtime, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len);
void pd_runtime_send_dimensions(pd_runtime *runtime);
void pd_runtime_relayout(pd_runtime *runtime);
void pd_runtime_update_host_overlays(pd_runtime *runtime);
void pd_runtime_refresh_error_overlay(pd_runtime *runtime);
void pd_runtime_report_app_state(pd_runtime *runtime);
uint8_t pd_runtime_app_state(const pd_runtime *runtime);
void pd_runtime_register_module(pd_runtime *runtime, const char *name, pd_host_module *module);
pd_reply pd_runtime_reply(pd_runtime *runtime, uint64_t request);

/* runtime_modules.c */
void pd_runtime_call_module(pd_runtime *runtime, uint64_t request, pd_str module, pd_str method,
                            const uint8_t *payload, size_t len);
void pd_runtime_call_typed(pd_runtime *runtime, uint64_t request, uint16_t operation, const uint8_t *payload,
                           size_t len);
void pd_runtime_apply_appearance(pd_runtime *runtime);
void pd_runtime_apply_text_scale(pd_runtime *runtime);

/* runtime_shell.c */
void pd_runtime_close_requested(pd_runtime *runtime);
void pd_runtime_window_state_changed(pd_runtime *runtime, pam_desktop_window_state state);
void pd_runtime_files_dropped(pd_runtime *runtime, pam_desktop_point position, pam_desktop_str_list paths);
void pd_runtime_open_context_menu(pd_runtime *runtime, pam_desktop_window_id window, pam_desktop_point position);
bool pd_runtime_open_context_menu_of(pd_runtime *runtime, pam_desktop_window_id window, uint64_t from,
                                     bool has_position, pam_desktop_point position);
void pd_runtime_context_menu_chosen(pd_runtime *runtime, uint64_t node, pd_str id);

/* Small helpers. */
static inline pd_str pd_str_from_abi(pam_desktop_str s) { return pd_str_make(s.ptr, s.len); }
static inline pd_point pd_point_from_abi(pam_desktop_point p) {
    pd_point out = {p.x, p.y};
    return out;
}
static inline pam_desktop_str pd_abi_str(pd_str s) {
    pam_desktop_str out = {s.ptr, s.len};
    return out;
}

/* runtime_modules.rs `save_file`, `pick_files`, `share_files`: the native
 * dialogs and the sandbox of the files module (runtime_modules.c). */
void pd_runtime_save_file(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply);
void pd_runtime_pick_files(pd_runtime *runtime, bool many, const uint8_t *payload, size_t len, pd_reply reply);
void pd_runtime_share_files(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply);

#endif

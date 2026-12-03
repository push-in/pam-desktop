/* The `desktop` module (runtime_shell.rs) and the shell values it decodes
 * (shell.rs): the application menu, tray, shortcuts, file dialogs,
 * notifications and window control, plus the event channel that brings
 * their activations back to PHP. */
#ifndef PD_SHELL_H
#define PD_SHELL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pam_desktop_backend.h"
#include "pd_base.h"
#include "pd_runtime.h"

typedef struct pd_controller pd_controller;
typedef struct pd_controller_env pd_controller_env;

/* `Shell`: the runtime keeps it as an opaque controller. */
pd_controller *pd_shell_new(const pd_controller_env *env);
void pd_shell_free(pd_controller *self);
/* `Shell::emit`: answers the waiting `next` call or queues the event (at
 * most 64; the oldest goes). */
void pd_shell_emit(pd_controller *self, const char *kind, pd_str id, pd_str data);
/* The PHP worker restarted: its listener and registrations are gone. */
void pd_shell_reset(pd_controller *self);
bool pd_shell_intercepts_close(const pd_controller *self);
/* The id of the first app-scoped shortcut `key` + `modifiers` triggers,
 * malloc'd; NULL when none does. */
char *pd_shell_shortcut_for(const pd_controller *self, pam_desktop_str key, pam_desktop_modifiers modifiers);
/* `Runtime::desktop_module`. */
void pd_shell_desktop_module(pd_runtime *runtime, pd_controller *self, pd_str method, const uint8_t *payload,
                             size_t len, pd_reply reply);

/* `state_json`: the window state as PHP reads it (keys sorted), malloc'd. */
char *pd_shell_state_json(pam_desktop_window_state state, pam_desktop_size size, size_t *len);

/* `Accelerator::parse`: false when `combo` is not one; `key` malloc'd.
 * `CmdOrCtrl` is Command when built for macOS, Control elsewhere. */
bool pd_accelerator_parse(pd_str combo, char **key, pam_desktop_modifiers *modifiers);
/* `Accelerator::matches`. */
bool pd_accelerator_matches(pam_desktop_str accelerator_key, pam_desktop_modifiers accelerator_modifiers,
                            pam_desktop_str key, pam_desktop_modifiers modifiers);
/* `parse_menu`: the menu JSON the PHP SDK sends; false when malformed. */
bool pd_menu_parse(pd_str json, pam_desktop_menu *out);
/* `context_menu`: the `ContextMenuItems` JSON; false when it is not one or
 * is empty (the runtime opens no menu then). */
bool pd_context_menu_parse(const uint8_t *bytes, size_t len, pam_desktop_menu *out);
void pd_menu_free(pam_desktop_menu *menu);

#endif

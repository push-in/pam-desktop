/* The Terminals controller (stage 5g): the C port of `Terminals` in
 * crates/pam-desktop-ui/src/terminal.rs. It keeps one emulator per
 * `Terminal` node, binds it to a channel of the terminal hub, paints it as
 * a drawing (`SetDrawing`) and turns pointer, wheel, key and text events
 * into selections, scrolling and bytes for the remote end.
 *
 * The runtime-facing functions have the signatures of the `terminals` block
 * of stage 5b's pd_controllers_assumed.h; the shared types below are copied
 * from there (guarded, so both headers may meet in one translation unit).
 * pd_terminals_new (which needs the runtime's inbox) lives in
 * terminal_controller_runtime.c, built only with the stage 5b runtime;
 * pd_terminals_create is the same controller with an explicit hub and
 * notifier, for tests and other hosts. */
#ifndef PD_TERMINALS_H
#define PD_TERMINALS_H

#include "pam_terminal_hub.h"
#include "pd_context.h"
#include "pd_scene.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PD_CONTROLLER_TYPEDEF
#define PD_CONTROLLER_TYPEDEF
typedef struct pd_controller pd_controller; /* every controller is opaque */
#endif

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

/* `Notify`: "terminal `id` has news", called on the producer's thread; the
 * host answers with pd_terminals_on_output on its UI thread. */
typedef void (*pd_terminals_notify)(void *context, uint64_t id);

/* Terminals::new(hub, notify). The hub must outlive the controller. */
pd_controller *pd_terminals_create(pam_terminal_hub *hub, pd_terminals_notify notify, void *notify_context);
void pd_terminals_free(pd_controller *self);

bool pd_terminals_contains(const pd_controller *self, uint64_t id);
/* The grid size of a terminal, for tests and the inspector. */
bool pd_terminals_grid(const pd_controller *self, uint64_t id, size_t *cols, size_t *rows);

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

/* `terminal::paste`: writes a paste to `hub` in pieces it accepts. */
void pd_terminal_paste_into(pam_terminal_hub *hub, const char *channel, pam_desktop_str text, bool bracketed);
/* `terminal::paste` into the shared hub. */
void pd_terminal_paste(const char *channel, pam_desktop_str text, bool bracketed);
/* Frees the strings of an outcome. */
void pd_terminal_key_outcome_free(pd_terminal_key_outcome *outcome);

/* The list a SetDrawing command of a terminal carries (payload of
 * PD_COMMAND_SET_DRAWING; `apply` hands it to the backend). */
typedef struct pd_terminal_drawing {
    pam_desktop_draw_command *items;
    size_t len;
} pd_terminal_drawing;

#ifdef __cplusplus
}
#endif

#endif

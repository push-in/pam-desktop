/* Text inputs (inputs.rs): the controlled-value protocol between PHP and a
 * native text control.
 *
 * The control owns the text while the user types. PHP hears about edits
 * according to the input's sync mode, and values coming back from PHP are
 * compared against what was sent so a stale echo never overwrites newer
 * keystrokes. */
#ifndef PD_INPUTS_H
#define PD_INPUTS_H

#include "pam_desktop_backend.h"
#include "pd_context.h"
#include "pd_geometry.h"
#include "pd_input_config.h"
#include "pd_scene.h"
#include "pd_text.h"
#include "pd_hash.h"
#include "pd_input_config.h"
#include "pd_input_format.h"
#include "pd_props.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PD_INPUT_SYNC_NATIVE 1
#define PD_INPUT_SYNC_DEBOUNCED 2
#define PD_INPUT_SYNC_IMMEDIATE 3
#define PD_INPUT_SYNC_ON_BLUR 4
#define PD_INPUT_SYNC_ON_SUBMIT 5

/* Values sent to PHP that may still come back as an echo. */
#define PD_INPUT_IN_FLIGHT_LIMIT 64
#define PD_INPUT_IN_FLIGHT_WINDOW_MS 3000

typedef struct pd_input_in_flight {
    pd_string text;
    uint64_t sent_ms;
} pd_input_in_flight;

/* One input node (`Input`). */
typedef struct pd_input {
    pd_string text; /* text currently in the native control */
    pd_input_in_flight *in_flight; /* oldest first (VecDeque) */
    size_t in_flight_len, in_flight_cap;
    bool focused;
    bool pending; /* an edit PHP has not heard about yet */
    bool has_last_sent;
    pd_string last_sent;
    bool has_config;
    pd_input_config config;
    bool autofocused;
    bool reconfigure;
    bool value_changed;
    bool selection_changed;
} pd_input;

typedef struct pd_inputs {
    pd_idmap inputs; /* pd_input */
    bool dirty;
} pd_inputs;

void pd_inputs_init(pd_inputs *inputs);
void pd_inputs_free(pd_inputs *inputs);

void pd_inputs_on_change(pd_inputs *inputs, pd_ctx *ctx, const pd_change *change);
void pd_inputs_after_commit(pd_inputs *inputs, pd_ctx *ctx);
/* A route or modal became visible: pending auto-focus requests retry. */
void pd_inputs_retry_autofocus(pd_inputs *inputs);
void pd_inputs_on_event(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id, const pam_desktop_input_event *event);
/* Returns whether `id` is an input (focus events of other nodes are not ours). */
bool pd_inputs_on_focus(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id, bool focused);
void pd_inputs_on_timer(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id);
/* A press elsewhere must observe exactly what the focused editor shows. */
void pd_inputs_flush_before_press(pd_inputs *inputs, pd_ctx *ctx);
bool pd_inputs_is_focused(const pd_inputs *inputs, pd_node_id id);
/* The text the native control shows; false when `id` is not an input. */
bool pd_inputs_text(const pd_inputs *inputs, pd_node_id id, pd_str *out);
/* Replaces the text from the host side (`view-ref.clear`). */
void pd_inputs_set_text(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id, pd_str text);

/* Module-private in Rust (`format_of`, `resolve_config`), exposed for tests. */
pd_format pd_inputs_format_of(pd_props props);
pd_input_config pd_inputs_resolve_config(pd_props props, bool multiline, float font_scale);

#ifdef __cplusplus
}
#endif

#endif

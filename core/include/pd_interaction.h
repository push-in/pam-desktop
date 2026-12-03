/* Pointer and keyboard interaction (interaction.rs), implemented once for
 * every backend: hit testing, the press state machine of the protocol
 * (press, long press, double tap, retention), hover, focus and state styles.
 *
 * Method names follow the Rust ones (`Interaction::on_pointer` is
 * `pd_interaction_on_pointer`). Optional results are a bool plus an out
 * parameter. */
#ifndef PD_INTERACTION_H
#define PD_INTERACTION_H

#include "pd_context_assumed.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_interaction pd_interaction;

pd_interaction *pd_interaction_new(bool dark);
void pd_interaction_free(pd_interaction *self);
/* `pub dark` */
void pd_interaction_set_dark(pd_interaction *self, bool dark);

void pd_interaction_on_change(pd_interaction *self, pd_ctx *ctx, const pd_change *change);
/* Appearance changed (dark mode): default buttons follow. */
void pd_interaction_refresh_defaults(pd_interaction *self, pd_ctx *ctx);
/* True (and `*action`) when a press on chrome triggered a core action. */
bool pd_interaction_on_pointer(pd_interaction *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer,
                               pd_action *action);
void pd_interaction_on_timer(pd_interaction *self, pd_ctx *ctx, pd_timer timer);
/* Frame-clock sample of the press feedback (0 released, 1 pressed). */
void pd_interaction_on_press_sample(pd_interaction *self, pd_ctx *ctx, pd_node_id id, float amount);
/* Sends what was coalesced during this drain (pointer moves). */
void pd_interaction_flush(pd_interaction *self, pd_ctx *ctx);
void pd_interaction_set_keyboard_modality(pd_interaction *self, pd_ctx *ctx, bool keyboard);
void pd_interaction_on_focus(pd_interaction *self, pd_ctx *ctx, pd_node_id id, bool focused);
bool pd_interaction_focused(const pd_interaction *self, pd_node_id *id);
bool pd_interaction_capture_key(pd_interaction *self, pd_ctx *ctx, const pam_desktop_key_event *key);
bool pd_interaction_on_key(pd_interaction *self, pd_ctx *ctx, const pam_desktop_key_event *key, pd_action *action);
/* `Interaction::activate`: presses a node without a pointer. */
bool pd_interaction_activate(pd_ctx *ctx, pd_node_id focused, pd_action *action);
void pd_interaction_report_key(pd_interaction *self, pd_ctx *ctx, const pam_desktop_key_event *key);
/* Drops keyboard focus (a route change, a modal opening). */
void pd_interaction_blur(pd_interaction *self, pd_ctx *ctx);

/* ---- for the unit tests: `StateStyles::parse` ------------------------------------- */

typedef struct pd_state_style {
    uint8_t state;
    pd_propmap props;
} pd_state_style;

typedef struct pd_state_styles {
    pd_state_style *states;
    size_t len;
    bool group; /* a hover group ("g") */
} pd_state_styles;

pd_state_styles pd_state_styles_parse(pd_str json);
const pd_propmap *pd_state_styles_get(const pd_state_styles *styles, uint8_t state);
void pd_state_styles_free(pd_state_styles *styles);

#ifdef __cplusplus
}
#endif

#endif

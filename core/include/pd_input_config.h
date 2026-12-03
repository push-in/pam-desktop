/* The owned form of backend.rs `InputConfig`: everything a native text field
 * or editor needs besides its text. `pd_input_config_view` lends it to a
 * backend as the ABI struct of pam_desktop_backend.h. */
#ifndef PD_INPUT_CONFIG_H
#define PD_INPUT_CONFIG_H

#include "pam_desktop_backend.h"
#include "pd_base.h"
#include "pd_color.h"
#include "pd_geometry.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_input_config {
    pd_string placeholder;
    pd_opt_color placeholder_color;
    pd_font_spec font;
    pd_opt_color color; /* None: the platform's text color */
    pd_text_align align;
    pam_desktop_vertical_align vertical;
    pd_insets insets; /* padding plus borders */
    float letter_spacing;
    bool has_line_height;
    float line_height;
    bool antialiased;
    bool secure;
    bool editable;
    bool enabled;
    bool has_max_length;
    uint32_t max_length; /* UTF-16 code units */
    pam_desktop_input_purpose purpose;
    pam_desktop_capitalization capitalization;
    bool spellcheck;
    pd_opt_color selection_color;
    pd_opt_color caret_color;
    bool caret_hidden;
    bool context_menu_hidden;
    bool select_on_focus;
    bool submit_on_enter;
} pd_input_config;

/* `InputConfig::default()` */
void pd_input_config_init(pd_input_config *config);
void pd_input_config_free(pd_input_config *config);
pd_input_config pd_input_config_clone(const pd_input_config *config);
/* `PartialEq` (floats compare with `==`). */
bool pd_input_config_eq(const pd_input_config *a, const pd_input_config *b);
/* Borrows `config` as the backend ABI struct (valid while `config` lives). */
pam_desktop_input_config pd_input_config_view(const pd_input_config *config);

#ifdef __cplusplus
}
#endif

#endif

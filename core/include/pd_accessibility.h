/* What assistive technology is told about a node (accessibility.rs). */
#ifndef PD_ACCESSIBILITY_H
#define PD_ACCESSIBILITY_H

#include "pd_base.h"
#include "pd_props.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Declaration order of Rust's `Role` (the discriminant is hashed). */
typedef enum pd_role {
    PD_ROLE_GENERIC = 0,
    PD_ROLE_BUTTON,
    PD_ROLE_TEXT_INPUT,
    PD_ROLE_IMAGE,
    PD_ROLE_SWITCH,
    PD_ROLE_SLIDER,
    PD_ROLE_ALERT,
    PD_ROLE_CHECKBOX,
    PD_ROLE_COMBO_BOX,
    PD_ROLE_HEADING,
    PD_ROLE_LINK,
    PD_ROLE_MENU,
    PD_ROLE_MENU_BAR,
    PD_ROLE_MENU_ITEM,
    PD_ROLE_PROGRESS_BAR,
    PD_ROLE_RADIO,
    PD_ROLE_RADIO_GROUP,
    PD_ROLE_SCROLL_BAR,
    PD_ROLE_SEARCH,
    PD_ROLE_SPIN_BUTTON,
    PD_ROLE_SUMMARY,
    PD_ROLE_TAB,
    PD_ROLE_TAB_LIST,
    PD_ROLE_TEXT,
    PD_ROLE_TIMER,
    PD_ROLE_TOGGLE_BUTTON,
    PD_ROLE_TOOLBAR,
    PD_ROLE_GRID,
    PD_ROLE_LIST,
    PD_ROLE_LIST_ITEM,
    PD_ROLE_DIALOG
} pd_role;

bool pd_role_is_checkable(pd_role role);

typedef enum pd_checked { PD_UNCHECKED = 0, PD_CHECKED, PD_MIXED } pd_checked;
typedef enum pd_live_region { PD_LIVE_OFF = 0, PD_LIVE_POLITE, PD_LIVE_ASSERTIVE } pd_live_region;

typedef struct pd_a11y_action {
    pd_string name;
    pd_string label;
} pd_a11y_action;

/* Rust `Option<T>` fields use `has_*`. */
typedef struct pd_accessibility {
    pd_role role;
    bool hidden;
    bool hide_descendants;
    pd_string label;
    pd_string hint;
    pd_string identifier;
    pd_string value_text;
    bool has_range;
    float range[3]; /* minimum, maximum, now */
    bool has_checked;
    pd_checked checked;
    bool has_selected;
    bool selected;
    bool has_expanded;
    bool expanded;
    bool disabled;
    bool busy;
    pd_live_region live;
    pd_a11y_action *actions;
    size_t action_count;
} pd_accessibility;

void pd_accessibility_free(pd_accessibility *a);
pd_accessibility pd_accessibility_clone(const pd_accessibility *a);
bool pd_accessibility_eq(const pd_accessibility *a, const pd_accessibility *b);
/* Changes whenever anything a backend maps changes; never 0. */
uint64_t pd_accessibility_fingerprint(const pd_accessibility *a);
/* `AccessibilityActions` JSON; NULL (count 0) when invalid. Caller frees each
 * action's strings and the array. */
pd_a11y_action *pd_accessibility_parse_actions(pd_str json, size_t *count);
/* Returns false (None) when there is nothing to say beyond a plain view. */
bool pd_accessibility_resolve(uint8_t kind, pd_props props, bool pressable, pd_accessibility *out);

#ifdef __cplusplus
}
#endif

#endif

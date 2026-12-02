/* Accessibility resolved from protocol properties (accessibility.rs). */
#include "pd_accessibility.h"

#include <stdlib.h>

#include "pd_hash.h"
#include "pd_json.h"

static bool role_from_wire(int64_t value, pd_role *out) {
    switch (value) {
    case 1: *out = PD_ROLE_GENERIC; return true;
    case 2:
    case 11:
    case 12: *out = PD_ROLE_BUTTON; return true;
    case 3: *out = PD_ROLE_TEXT_INPUT; return true;
    case 4: *out = PD_ROLE_IMAGE; return true;
    case 5: *out = PD_ROLE_SWITCH; return true;
    case 6: *out = PD_ROLE_SLIDER; return true;
    case 7: *out = PD_ROLE_ALERT; return true;
    case 8: *out = PD_ROLE_CHECKBOX; return true;
    case 9: *out = PD_ROLE_COMBO_BOX; return true;
    case 10: *out = PD_ROLE_HEADING; return true;
    case 13: *out = PD_ROLE_LINK; return true;
    case 14: *out = PD_ROLE_MENU; return true;
    case 15: *out = PD_ROLE_MENU_BAR; return true;
    case 16: *out = PD_ROLE_MENU_ITEM; return true;
    case 18: *out = PD_ROLE_PROGRESS_BAR; return true;
    case 19: *out = PD_ROLE_RADIO; return true;
    case 20: *out = PD_ROLE_RADIO_GROUP; return true;
    case 21: *out = PD_ROLE_SCROLL_BAR; return true;
    case 22: *out = PD_ROLE_SEARCH; return true;
    case 23: *out = PD_ROLE_SPIN_BUTTON; return true;
    case 24: *out = PD_ROLE_SUMMARY; return true;
    case 25: *out = PD_ROLE_TAB; return true;
    case 26: *out = PD_ROLE_TAB_LIST; return true;
    case 27: *out = PD_ROLE_TEXT; return true;
    case 28: *out = PD_ROLE_TIMER; return true;
    case 29: *out = PD_ROLE_TOGGLE_BUTTON; return true;
    case 30: *out = PD_ROLE_TOOLBAR; return true;
    case 31: *out = PD_ROLE_GRID; return true;
    case 32: *out = PD_ROLE_LIST; return true;
    case 33: *out = PD_ROLE_LIST_ITEM; return true;
    default: return false;
    }
}

bool pd_role_is_checkable(pd_role role) {
    return role == PD_ROLE_SWITCH || role == PD_ROLE_CHECKBOX || role == PD_ROLE_RADIO || role == PD_ROLE_TOGGLE_BUTTON;
}

static pd_string string_from(pd_str text) {
    pd_string s = {NULL, 0, 0};
    pd_string_push_str(&s, text);
    return s;
}

void pd_accessibility_free(pd_accessibility *a) {
    pd_string_free(&a->label);
    pd_string_free(&a->hint);
    pd_string_free(&a->identifier);
    pd_string_free(&a->value_text);
    for (size_t i = 0; i < a->action_count; i++) {
        pd_string_free(&a->actions[i].name);
        pd_string_free(&a->actions[i].label);
    }
    free(a->actions);
    memset(a, 0, sizeof *a);
}

pd_accessibility pd_accessibility_clone(const pd_accessibility *a) {
    pd_accessibility out = *a;
    out.label = string_from(pd_string_view(&a->label));
    out.hint = string_from(pd_string_view(&a->hint));
    out.identifier = string_from(pd_string_view(&a->identifier));
    out.value_text = string_from(pd_string_view(&a->value_text));
    out.actions = NULL;
    if (a->action_count) {
        out.actions = pd_xmalloc(sizeof(pd_a11y_action) * a->action_count);
        for (size_t i = 0; i < a->action_count; i++) {
            out.actions[i].name = string_from(pd_string_view(&a->actions[i].name));
            out.actions[i].label = string_from(pd_string_view(&a->actions[i].label));
        }
    }
    return out;
}

static bool string_eq(const pd_string *a, const pd_string *b) { return pd_str_eq(pd_string_view(a), pd_string_view(b)); }

bool pd_accessibility_eq(const pd_accessibility *a, const pd_accessibility *b) {
    if (a->role != b->role || a->hidden != b->hidden || a->hide_descendants != b->hide_descendants ||
        !string_eq(&a->label, &b->label) || !string_eq(&a->hint, &b->hint) ||
        !string_eq(&a->identifier, &b->identifier) || !string_eq(&a->value_text, &b->value_text) ||
        a->has_range != b->has_range || a->has_checked != b->has_checked || a->has_selected != b->has_selected ||
        a->has_expanded != b->has_expanded || a->disabled != b->disabled || a->busy != b->busy || a->live != b->live ||
        a->action_count != b->action_count) {
        return false;
    }
    if (a->has_range &&
        (a->range[0] != b->range[0] || a->range[1] != b->range[1] || a->range[2] != b->range[2])) {
        return false;
    }
    if ((a->has_checked && a->checked != b->checked) || (a->has_selected && a->selected != b->selected) ||
        (a->has_expanded && a->expanded != b->expanded)) {
        return false;
    }
    for (size_t i = 0; i < a->action_count; i++) {
        if (!string_eq(&a->actions[i].name, &b->actions[i].name) ||
            !string_eq(&a->actions[i].label, &b->actions[i].label)) {
            return false;
        }
    }
    return true;
}

uint64_t pd_accessibility_fingerprint(const pd_accessibility *a) {
    pd_sip13 h;
    pd_sip13_init(&h);
    pd_hash_discriminant(&h, a->role);
    pd_hash_bool(&h, a->hidden);
    pd_hash_bool(&h, a->hide_descendants);
    pd_hash_bool(&h, a->disabled);
    pd_hash_bool(&h, a->busy);
    pd_hash_str(&h, pd_string_view(&a->label));
    pd_hash_str(&h, pd_string_view(&a->hint));
    pd_hash_str(&h, pd_string_view(&a->identifier));
    pd_hash_str(&h, pd_string_view(&a->value_text));
    pd_hash_discriminant(&h, a->has_range ? 1 : 0);
    if (a->has_range) {
        pd_hash_u32(&h, pd_f32_bits(a->range[0]));
        pd_hash_u32(&h, pd_f32_bits(a->range[1]));
        pd_hash_u32(&h, pd_f32_bits(a->range[2]));
    }
    pd_hash_discriminant(&h, a->has_checked ? 1 : 0);
    if (a->has_checked) {
        pd_hash_discriminant(&h, a->checked);
    }
    pd_hash_discriminant(&h, a->has_selected ? 1 : 0);
    if (a->has_selected) {
        pd_hash_bool(&h, a->selected);
    }
    pd_hash_discriminant(&h, a->has_expanded ? 1 : 0);
    if (a->has_expanded) {
        pd_hash_bool(&h, a->expanded);
    }
    pd_hash_discriminant(&h, a->live);
    pd_hash_usize(&h, a->action_count);
    for (size_t i = 0; i < a->action_count; i++) {
        pd_hash_str(&h, pd_string_view(&a->actions[i].name));
        pd_hash_str(&h, pd_string_view(&a->actions[i].label));
    }
    uint64_t value = pd_sip13_finish(&h);
    return value > 1 ? value : 1;
}

static bool valid_action_name(pd_str name) {
    if (name.len > 64 || name.len == 0) {
        return false;
    }
    if (!(name.ptr[0] >= 'a' && name.ptr[0] <= 'z')) {
        return false;
    }
    for (size_t i = 0; i < name.len; i++) {
        char c = name.ptr[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static void free_actions(pd_a11y_action *actions, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pd_string_free(&actions[i].name);
        pd_string_free(&actions[i].label);
    }
    free(actions);
}

pd_a11y_action *pd_accessibility_parse_actions(pd_str json, size_t *count) {
    *count = 0;
    if (json.len == 0 || json.len > 4096) {
        return NULL;
    }
    pd_json root;
    if (!pd_json_parse(json, &root)) {
        return NULL;
    }
    if (root.kind != PD_JSON_ARRAY || root.u.array.len == 0 || root.u.array.len > 8) {
        pd_json_free(&root);
        return NULL;
    }
    pd_a11y_action *actions = pd_xmalloc(sizeof(pd_a11y_action) * root.u.array.len);
    size_t n = 0;
    for (size_t i = 0; i < root.u.array.len; i++) {
        const pd_json *entry = &root.u.array.items[i];
        pd_str name, label;
        if (entry->kind != PD_JSON_OBJECT || entry->u.object.len != 2 ||
            !pd_json_as_str(pd_json_get(entry, "name"), &name) || !pd_json_as_str(pd_json_get(entry, "label"), &label)) {
            goto reject;
        }
        if (!valid_action_name(name) || label.len == 0 || label.len > 128) {
            goto reject;
        }
        for (size_t k = 0; k < n; k++) {
            if (pd_str_eq(pd_string_view(&actions[k].name), name)) {
                goto reject;
            }
        }
        actions[n].name = string_from(name);
        actions[n].label = string_from(label);
        n++;
    }
    pd_json_free(&root);
    *count = n;
    return actions;
reject:
    free_actions(actions, n);
    pd_json_free(&root);
    return NULL;
}

bool pd_accessibility_resolve(uint8_t kind, pd_props props, bool pressable, pd_accessibility *out) {
    memset(out, 0, sizeof *out);
    int64_t authored_value;
    bool authored = pd_props_integer(props, PD_KEY_ACCESSIBILITY_ROLE, &authored_value);
    int64_t importance = pd_props_integer_or(props, PD_KEY_ACCESSIBILITY_IMPORTANCE, 1);
    pd_str label = pd_props_text_or_empty(props, PD_KEY_ACCESSIBILITY_LABEL);
    pd_role default_role;
    switch (kind) {
    case PD_KIND_TEXT: default_role = PD_ROLE_TEXT; break;
    case PD_KIND_BUTTON: default_role = PD_ROLE_BUTTON; break;
    case PD_KIND_INPUT: default_role = PD_ROLE_TEXT_INPUT; break;
    case PD_KIND_IMAGE: default_role = PD_ROLE_IMAGE; break;
    case PD_KIND_SWITCH: default_role = PD_ROLE_SWITCH; break;
    case PD_KIND_ACTIVITY_INDICATOR: default_role = PD_ROLE_PROGRESS_BAR; break;
    case PD_KIND_MODAL: default_role = PD_ROLE_DIALOG; break;
    case PD_KIND_LIST:
    case PD_KIND_SECTION_LIST:
    case PD_KIND_VIRTUAL_LIST: default_role = PD_ROLE_LIST; break;
    default: default_role = pressable ? PD_ROLE_BUTTON : PD_ROLE_GENERIC; break;
    }
    pd_role role = default_role;
    bool has_role = true;
    if (authored) {
        has_role = role_from_wire(authored_value, &role);
    }
    bool accessible;
    bool has_accessible = pd_props_flag(props, PD_KEY_ACCESSIBLE, &accessible);
    bool hidden = !has_role || importance == 3 || importance == 4 || (has_accessible && !accessible);
    /* A picture without a description is decoration. */
    if (kind == PD_KIND_IMAGE && !authored && label.len == 0 && !(has_accessible && accessible)) {
        hidden = true;
    }
    if (!has_role) {
        role = PD_ROLE_GENERIC;
    }
    out->role = role;
    out->hidden = hidden;
    out->hide_descendants = importance == 4;

    int64_t state;
    if (pd_props_integer(props, PD_KEY_ACCESSIBILITY_CHECKED_STATE, &state)) {
        out->has_checked = true;
        out->checked = state == 2 ? PD_CHECKED : state == 3 ? PD_MIXED : PD_UNCHECKED;
    } else if (pd_role_is_checkable(role)) {
        bool on;
        if (!pd_props_flag(props, PD_KEY_CHECKED, &on) && !pd_props_flag(props, PD_KEY_VALUE, &on)) {
            on = false;
        }
        out->has_checked = true;
        out->checked = on ? PD_CHECKED : PD_UNCHECKED;
    }
    float minimum, maximum, now;
    if (pd_props_number(props, PD_KEY_ACCESSIBILITY_VALUE_MIN, &minimum) &&
        pd_props_number(props, PD_KEY_ACCESSIBILITY_VALUE_MAX, &maximum) &&
        pd_props_number(props, PD_KEY_ACCESSIBILITY_VALUE_NOW, &now) && minimum <= now && now <= maximum) {
        out->has_range = true;
        out->range[0] = minimum;
        out->range[1] = maximum;
        out->range[2] = now;
    }
    if (pd_props_has(props, PD_KEY_ON_ACCESSIBILITY_ACTION)) {
        out->actions = pd_accessibility_parse_actions(pd_props_text_or_empty(props, PD_KEY_ACCESSIBILITY_ACTIONS), &out->action_count);
    }
    out->label = string_from(label);
    out->hint = string_from(pd_props_text_or_empty(props, PD_KEY_ACCESSIBILITY_HINT));
    out->identifier = string_from(pd_props_text_or_empty(props, PD_KEY_TEST_ID));
    out->value_text = string_from(pd_props_text_or_empty(props, PD_KEY_ACCESSIBILITY_VALUE_TEXT));
    bool flag;
    if (pd_props_flag(props, PD_KEY_ACCESSIBILITY_SELECTED, &flag) || pd_props_flag(props, PD_KEY_SELECTED, &flag)) {
        out->has_selected = true;
        out->selected = flag;
    }
    if (pd_props_flag(props, PD_KEY_ACCESSIBILITY_EXPANDED, &flag)) {
        out->has_expanded = true;
        out->expanded = flag;
    }
    out->disabled = pd_props_flag(props, PD_KEY_ENABLED, &flag) && !flag;
    out->busy = (pd_props_flag(props, PD_KEY_ACCESSIBILITY_BUSY, &flag) && flag) ||
                (pd_props_flag(props, PD_KEY_LOADING, &flag) && flag);
    int64_t live = pd_props_integer_or(props, PD_KEY_ACCESSIBILITY_LIVE_REGION, 1);
    out->live = live == 2 ? PD_LIVE_POLITE : live == 3 ? PD_LIVE_ASSERTIVE : PD_LIVE_OFF;

    pd_accessibility plain;
    memset(&plain, 0, sizeof plain);
    if (pd_accessibility_eq(out, &plain)) {
        pd_accessibility_free(out);
        return false;
    }
    return true;
}

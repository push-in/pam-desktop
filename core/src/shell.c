/* The `desktop` module (runtime_shell.rs) and the shell values it decodes
 * (shell.rs `Accelerator`, `parse_menu`; runtime_shell.rs `context_menu`,
 * `parse_filters`, `notification_actions`). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_frame_dump.h"
#include "pd_json.h"
#include "pd_shell.h"
#include "pd_unicode.h"
#include "pd_trace.h"
#include "runtime_internal.h"

#define MAX_PENDING_EVENTS 64
#define MAX_MENU_DEPTH 6
#define MAX_MENU_ITEMS 512

typedef struct pending_event {
    uint8_t *bytes;
    size_t len;
} pending_event;

typedef struct shell {
    pending_event pending[MAX_PENDING_EVENTS]; /* ring */
    size_t head, count;
    bool has_waiter;
    pd_reply waiter;
    bool intercepts_close;
    pam_desktop_shortcut *shortcuts;
    size_t shortcut_count;
} shell;

/* ---- text helpers ---------------------------------------------------------------------- */

/* `text.chars().take(n)`. */
static pd_str take_chars(pd_str text, size_t n) {
    size_t offset = 0;
    for (size_t i = 0; i < n && offset < text.len; i++) {
        pd_utf8_next(text.ptr, text.len, &offset);
    }
    return pd_str_make(text.ptr, offset);
}

static pam_desktop_str dup_str(pd_str text) { return pd_str_dup(text.ptr, text.len); }

static bool is_white_space(uint32_t c) {
    return (c >= 9 && c <= 13) || c == 32 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* `str::trim`. */
static pd_str trim(pd_str text) {
    size_t start = 0;
    while (start < text.len) {
        size_t next = start;
        if (!is_white_space(pd_utf8_next(text.ptr, text.len, &next))) {
            break;
        }
        start = next;
    }
    size_t end = text.len;
    while (end > start) {
        size_t previous = end;
        if (!is_white_space(pd_utf8_prev(text.ptr, &previous))) {
            break;
        }
        end = previous;
    }
    return pd_str_make(text.ptr + start, end - start);
}

static char *ascii_lower(pd_str text) {
    char *lower = pd_xstrndup(text.ptr, text.len);
    for (size_t i = 0; i < text.len; i++) {
        if (lower[i] >= 'A' && lower[i] <= 'Z') {
            lower[i] = (char)(lower[i] - 'A' + 'a');
        }
    }
    return lower;
}

static bool json_text(const pd_json *object, const char *key, pd_str *out) {
    const pd_json *value = pd_json_get(object, key);
    return value && pd_json_as_str(value, out);
}

/* `get(key).and_then(as_bool)`: -1 unset, 0, 1. */
static int json_flag(const pd_json *object, const char *key) {
    const pd_json *value = pd_json_get(object, key);
    return value && value->kind == PD_JSON_BOOL ? value->u.boolean : -1;
}

/* ---- accelerators (shell.rs) --------------------------------------------------------------- */

/* `Accelerator::key_name`; malloc'd, NULL when not a key. */
static char *key_name(pd_str token) {
    char *lower = ascii_lower(token);
    size_t len = token.len;
    if (len == 4 && strncmp(lower, "key", 3) == 0) {
        char *letter = pd_xstrndup(lower + 3, 1);
        free(lower);
        return letter;
    }
    if (len == 6 && strncmp(lower, "digit", 5) == 0) {
        char *digit = pd_xstrndup(lower + 5, 1);
        free(lower);
        return digit;
    }
    static const char *const NAMES[][2] = {
        {"enter", "Enter"},     {"return", "Enter"},       {"esc", "Escape"},       {"escape", "Escape"},
        {"space", " "},         {"spacebar", " "},         {"tab", "Tab"},          {"backspace", "Backspace"},
        {"delete", "Delete"},   {"del", "Delete"},         {"insert", "Insert"},    {"up", "ArrowUp"},
        {"arrowup", "ArrowUp"}, {"down", "ArrowDown"},     {"arrowdown", "ArrowDown"}, {"left", "ArrowLeft"},
        {"arrowleft", "ArrowLeft"}, {"right", "ArrowRight"}, {"arrowright", "ArrowRight"}, {"home", "Home"},
        {"end", "End"},         {"pageup", "PageUp"},      {"pagedown", "PageDown"}, {"plus", "+"},
        {"minus", "-"},         {"comma", ","},            {"period", "."},          {"slash", "/"},
    };
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) {
        if (strcmp(lower, NAMES[i][0]) == 0) {
            free(lower);
            return pd_xstrndup(NAMES[i][1], strlen(NAMES[i][1]));
        }
    }
    /* `rest.parse::<u8>()`: an optional `+`, then digits, at most 255. */
    if (len >= 2 && lower[0] == 'f') {
        const char *rest = lower + 1;
        if (*rest == '+') {
            rest++;
        }
        bool digits = *rest != 0;
        unsigned value = 0;
        for (const char *p = rest; *p && digits; p++) {
            if (*p < '0' || *p > '9') {
                digits = false;
            } else {
                value = value * 10 + (unsigned)(*p - '0');
                if (value > 255) {
                    digits = false;
                }
            }
        }
        if (digits) {
            free(lower);
            if (value < 1 || value > 24) {
                return NULL;
            }
            char name[4];
            snprintf(name, sizeof name, "F%u", value);
            return pd_xstrndup(name, strlen(name));
        }
    }
    free(lower);
    size_t offset = 0;
    uint32_t c = pd_utf8_next(token.ptr, token.len, &offset);
    if (token.len == 0 || offset != token.len || c <= 0x1F || (c >= 0x7F && c <= 0x9F)) {
        return NULL;
    }
    /* `char::to_lowercase` (one char may become several). */
    uint32_t lowered[3];
    size_t count = pd_char_to_lowercase(c, lowered);
    pd_string key = {0};
    for (size_t i = 0; i < count; i++) {
        pd_string_push_char(&key, lowered[i]);
    }
    return pd_string_finish(&key);
}

bool pd_accelerator_parse(pd_str combo, char **key_out, pam_desktop_modifiers *modifiers_out) {
    pam_desktop_modifiers modifiers;
    memset(&modifiers, 0, sizeof modifiers);
    char *key = NULL;
    pd_str text = trim(combo);
    if (text.len == 1 && text.ptr[0] == '+') {
        key = pd_xstrndup("+", 1);
        text.len = 0;
    } else if (text.len >= 2 && text.ptr[text.len - 1] == '+' && text.ptr[text.len - 2] == '+') {
        key = pd_xstrndup("+", 1);
        text.len -= 2;
    }
    if (text.len > 0) {
        size_t start = 0;
        for (;;) {
            size_t end = start;
            while (end < text.len && text.ptr[end] != '+') {
                end++;
            }
            pd_str token = trim(pd_str_make(text.ptr + start, end - start));
            if (token.len == 0) {
                free(key);
                return false;
            }
            char *lower = ascii_lower(token);
            if (!strcmp(lower, "cmdorctrl") || !strcmp(lower, "commandorcontrol") || !strcmp(lower, "mod")) {
#ifdef __APPLE__
                modifiers.meta = true;
#else
                modifiers.control = true;
#endif
            } else if (!strcmp(lower, "cmd") || !strcmp(lower, "command") || !strcmp(lower, "meta") ||
                       !strcmp(lower, "super") || !strcmp(lower, "win")) {
                modifiers.meta = true;
            } else if (!strcmp(lower, "ctrl") || !strcmp(lower, "control")) {
                modifiers.control = true;
            } else if (!strcmp(lower, "alt") || !strcmp(lower, "option") || !strcmp(lower, "opt")) {
                modifiers.alt = true;
            } else if (!strcmp(lower, "shift")) {
                modifiers.shift = true;
            } else {
                if (key) {
                    free(lower);
                    free(key);
                    return false;
                }
                key = key_name(token);
                if (!key) {
                    free(lower);
                    return false;
                }
            }
            free(lower);
            if (end >= text.len) {
                break;
            }
            start = end + 1;
        }
    }
    if (!key) {
        return false;
    }
    *key_out = key;
    *modifiers_out = modifiers;
    return true;
}

static bool ascii_eq_ignore_case(pam_desktop_str a, pam_desktop_str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i], y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

bool pd_accelerator_matches(pam_desktop_str accelerator_key, pam_desktop_modifiers accelerator_modifiers,
                            pam_desktop_str key, pam_desktop_modifiers modifiers) {
    return accelerator_modifiers.shift == modifiers.shift && accelerator_modifiers.control == modifiers.control &&
           accelerator_modifiers.alt == modifiers.alt && accelerator_modifiers.meta == modifiers.meta &&
           ascii_eq_ignore_case(accelerator_key, key);
}

static bool parse_accelerator_into(pd_str text, pam_desktop_accelerator *out) {
    char *key = NULL;
    if (!pd_accelerator_parse(text, &key, &out->modifiers)) {
        return false;
    }
    out->key.ptr = key;
    out->key.len = strlen(key);
    return true;
}

/* ---- menus ------------------------------------------------------------------------------- */

static void free_nodes(pam_desktop_menu_node *nodes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pam_desktop_menu_node *node = &nodes[i];
        pd_str_release(&node->id);
        pd_str_release(&node->label);
        if (node->has_accelerator) {
            pd_str_release(&node->accelerator.key);
        }
        free_nodes((pam_desktop_menu_node *)node->children, node->child_count);
    }
    free(nodes);
}

void pd_menu_free(pam_desktop_menu *menu) {
    free_nodes((pam_desktop_menu_node *)menu->nodes, menu->count);
    menu->nodes = NULL;
    menu->count = 0;
}

static int8_t menu_role(pd_str name) {
    static const char *const ROLES[] = {"quit",  "about",    "preferences", "undo",           "redo",        "cut",
                                        "copy",  "paste",    "selectAll",   "minimize",       "zoom",        "toggleFullScreen",
                                        "closeWindow", "hide", "hideOthers", "showAll"};
    for (size_t i = 0; i < sizeof ROLES / sizeof *ROLES; i++) {
        if (pd_str_eq_c(name, ROLES[i])) {
            return (int8_t)i;
        }
    }
    return PAM_DESKTOP_UNSET;
}

static pam_desktop_menu_node empty_node(pam_desktop_menu_node_kind kind) {
    pam_desktop_menu_node node;
    memset(&node, 0, sizeof node);
    node.kind = kind;
    node.id = pd_str_dup("", 0);
    node.label = pd_str_dup("", 0);
    node.checked = PAM_DESKTOP_UNSET;
    node.role = PAM_DESKTOP_UNSET;
    return node;
}

/* `parse_menu_level`. */
static bool parse_menu_level(const pd_json *value, size_t depth, size_t *budget, pam_desktop_menu_node **nodes_out,
                             size_t *count_out) {
    if (depth > MAX_MENU_DEPTH || !pd_json_is_array(value)) {
        return false;
    }
    size_t total = pd_json_len(value);
    pam_desktop_menu_node *nodes = pd_xcalloc(total ? total : 1, sizeof *nodes);
    size_t count = 0;
    for (size_t i = 0; i < total; i++) {
        const pd_json *entry = pd_json_at(value, i);
        if (*budget == 0) {
            free_nodes(nodes, count);
            return false;
        }
        *budget -= 1;
        if (json_flag(entry, "separator") == 1) {
            nodes[count++] = empty_node(PAM_DESKTOP_MENU_SEPARATOR);
            continue;
        }
        pd_str label = pd_str_c("");
        json_text(entry, "label", &label);
        label = take_chars(label, 256);
        int enabled = json_flag(entry, "enabled");
        const pd_json *children = pd_json_get(entry, "children");
        if (children) {
            pam_desktop_menu_node node = empty_node(PAM_DESKTOP_MENU_SUBMENU);
            pd_str_release(&node.label);
            node.label = dup_str(label);
            node.enabled = enabled != 0;
            pam_desktop_menu_node *sub = NULL;
            size_t sub_count = 0;
            if (!parse_menu_level(children, depth + 1, budget, &sub, &sub_count)) {
                pd_str_release(&node.id);
                pd_str_release(&node.label);
                free_nodes(nodes, count);
                return false;
            }
            node.children = sub;
            node.child_count = sub_count;
            nodes[count++] = node;
            continue;
        }
        pd_str role_name;
        int8_t role = json_text(entry, "role", &role_name) ? menu_role(role_name) : PAM_DESKTOP_UNSET;
        pd_str id = pd_str_c("");
        json_text(entry, "id", &id);
        if (id.len == 0 && role == PAM_DESKTOP_UNSET) {
            free_nodes(nodes, count);
            return false;
        }
        pam_desktop_menu_node node = empty_node(PAM_DESKTOP_MENU_ITEM);
        pd_str_release(&node.id);
        pd_str_release(&node.label);
        node.id = dup_str(id);
        node.label = dup_str(label);
        pd_str shortcut;
        if (json_text(entry, "shortcut", &shortcut) && shortcut.len > 0) {
            node.has_accelerator = parse_accelerator_into(shortcut, &node.accelerator);
        }
        node.enabled = enabled != 0;
        int checked = json_flag(entry, "checked");
        node.checked = checked < 0 ? PAM_DESKTOP_UNSET : (int8_t)checked;
        node.role = role;
        node.destructive = json_flag(entry, "destructive") == 1;
        nodes[count++] = node;
    }
    *nodes_out = nodes;
    *count_out = count;
    return true;
}

bool pd_menu_parse(pd_str json, pam_desktop_menu *out) {
    memset(out, 0, sizeof *out);
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        return false;
    }
    size_t budget = MAX_MENU_ITEMS;
    pam_desktop_menu_node *nodes = NULL;
    size_t count = 0;
    bool ok = parse_menu_level(&value, 0, &budget, &nodes, &count);
    pd_json_free(&value);
    if (ok) {
        out->nodes = nodes;
        out->count = count;
    }
    return ok;
}

/* `context_menu_level`; an entry that does not decode is left out. */
static bool context_menu_level(const pd_json *value, size_t depth, pam_desktop_menu_node **nodes_out,
                               size_t *count_out) {
    if (!pd_json_is_array(value) || depth > 3) {
        return false;
    }
    size_t total = pd_json_len(value);
    if (total > 64) {
        total = 64;
    }
    pam_desktop_menu_node *nodes = pd_xcalloc(total ? total : 1, sizeof *nodes);
    size_t count = 0;
    for (size_t i = 0; i < total; i++) {
        const pd_json *entry = pd_json_at(value, i);
        if (json_flag(entry, "separator") == 1) {
            nodes[count++] = empty_node(PAM_DESKTOP_MENU_SEPARATOR);
            continue;
        }
        pd_str title;
        if (!json_text(entry, "title", &title)) {
            continue;
        }
        title = take_chars(title, 256);
        bool enabled = json_flag(entry, "disabled") != 1;
        const pd_json *children = pd_json_get(entry, "children");
        if (children) {
            pam_desktop_menu_node *sub = NULL;
            size_t sub_count = 0;
            if (!context_menu_level(children, depth + 1, &sub, &sub_count)) {
                continue;
            }
            pam_desktop_menu_node node = empty_node(PAM_DESKTOP_MENU_SUBMENU);
            pd_str_release(&node.label);
            node.label = dup_str(title);
            node.enabled = enabled;
            node.children = sub;
            node.child_count = sub_count;
            nodes[count++] = node;
            continue;
        }
        pd_str id;
        if (!json_text(entry, "id", &id)) {
            continue;
        }
        pam_desktop_menu_node node = empty_node(PAM_DESKTOP_MENU_ITEM);
        pd_str_release(&node.id);
        pd_str_release(&node.label);
        node.id = dup_str(id);
        node.label = dup_str(title);
        pd_str shortcut;
        if (json_text(entry, "shortcut", &shortcut)) {
            node.has_accelerator = parse_accelerator_into(shortcut, &node.accelerator);
        }
        node.enabled = enabled;
        int checked = json_flag(entry, "checked");
        node.checked = checked < 0 ? PAM_DESKTOP_UNSET : (int8_t)checked;
        node.destructive = json_flag(entry, "destructive") == 1;
        nodes[count++] = node;
    }
    *nodes_out = nodes;
    *count_out = count;
    return true;
}

bool pd_context_menu_parse(const uint8_t *bytes, size_t len, pam_desktop_menu *out) {
    memset(out, 0, sizeof *out);
    if (!pd_utf8_valid((const char *)bytes, len)) {
        return false;
    }
    pd_json value;
    if (!pd_json_parse(pd_str_make((const char *)bytes, len), &value)) {
        return false;
    }
    pam_desktop_menu_node *nodes = NULL;
    size_t count = 0;
    bool ok = context_menu_level(&value, 0, &nodes, &count);
    pd_json_free(&value);
    if (!ok) {
        return false;
    }
    if (count == 0) {
        free_nodes(nodes, 0);
        return false;
    }
    out->nodes = nodes;
    out->count = count;
    return true;
}

/* ---- file filters and notification actions -------------------------------------------------- */

static void free_filters(pam_desktop_file_filter *filters, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pd_str_release(&filters[i].name);
        for (size_t j = 0; j < filters[i].extensions.count; j++) {
            pd_str_release((pam_desktop_str *)&filters[i].extensions.items[j]);
        }
        free((void *)filters[i].extensions.items);
    }
    free(filters);
}

/* `parse_filters`. */
static pam_desktop_file_filter *parse_filters(pd_str json, size_t *count_out) {
    *count_out = 0;
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        return NULL;
    }
    if (!pd_json_is_array(&value)) {
        pd_json_free(&value);
        return NULL;
    }
    size_t total = pd_json_len(&value);
    if (total > 32) {
        total = 32;
    }
    pam_desktop_file_filter *filters = pd_xcalloc(total ? total : 1, sizeof *filters);
    size_t count = 0;
    for (size_t i = 0; i < total; i++) {
        const pd_json *entry = pd_json_at(&value, i);
        pd_str name;
        if (!json_text(entry, "name", &name)) {
            continue;
        }
        const pd_json *list = pd_json_get(entry, "extensions");
        if (!pd_json_is_array(list)) {
            continue;
        }
        pam_desktop_str *extensions = pd_xcalloc(64, sizeof *extensions);
        size_t extension_count = 0;
        for (size_t j = 0; j < pd_json_len(list) && extension_count < 64; j++) {
            pd_str extension;
            if (!pd_json_as_str(pd_json_at(list, j), &extension)) {
                continue;
            }
            while (extension.len > 0 && extension.ptr[0] == '.') {
                extension.ptr++;
                extension.len--;
            }
            if (extension.len == 0 || extension.len > 16) {
                continue;
            }
            bool safe = true;
            for (size_t k = 0; k < extension.len && safe; k++) {
                char c = extension.ptr[k];
                safe = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '*';
            }
            if (!safe) {
                continue;
            }
            char *lower = ascii_lower(extension);
            extensions[extension_count].ptr = lower;
            extensions[extension_count].len = extension.len;
            extension_count++;
        }
        if (extension_count == 0) {
            free(extensions);
            continue;
        }
        filters[count].name = dup_str(take_chars(name, 128));
        filters[count].extensions.items = extensions;
        filters[count].extensions.count = extension_count;
        count++;
    }
    pd_json_free(&value);
    *count_out = count;
    return filters;
}

static void free_actions(pam_desktop_notification_action *actions, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pd_str_release(&actions[i].id);
        pd_str_release(&actions[i].label);
    }
    free(actions);
}

/* `notification_actions`: at most three buttons. */
static pam_desktop_notification_action *notification_actions(pd_str json, size_t *count_out) {
    *count_out = 0;
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        return NULL;
    }
    pam_desktop_notification_action *actions = pd_xcalloc(3, sizeof *actions);
    size_t count = 0;
    if (pd_json_is_array(&value)) {
        for (size_t i = 0; i < pd_json_len(&value) && count < 3; i++) {
            const pd_json *entry = pd_json_at(&value, i);
            pd_str id, label;
            if (!json_text(entry, "id", &id) || !json_text(entry, "label", &label)) {
                continue;
            }
            id = take_chars(id, 64);
            label = take_chars(label, 64);
            if (id.len == 0 || label.len == 0) {
                continue;
            }
            actions[count].id = dup_str(id);
            actions[count].label = dup_str(label);
            count++;
        }
    }
    pd_json_free(&value);
    *count_out = count;
    return actions;
}

/* ---- the shell --------------------------------------------------------------------------- */

pd_controller *pd_shell_new(const pd_controller_env *env) {
    (void)env;
    return (pd_controller *)pd_xcalloc(1, sizeof(shell));
}

static void clear_shortcuts(shell *self) {
    for (size_t i = 0; i < self->shortcut_count; i++) {
        pd_str_release(&self->shortcuts[i].id);
        pd_str_release(&self->shortcuts[i].accelerator.key);
    }
    free(self->shortcuts);
    self->shortcuts = NULL;
    self->shortcut_count = 0;
}

void pd_shell_reset(pd_controller *controller) {
    shell *self = (shell *)controller;
    if (self->has_waiter) {
        self->has_waiter = false;
        pd_reply_drop(self->waiter);
    }
    while (self->count > 0) {
        free(self->pending[self->head].bytes);
        self->head = (self->head + 1) % MAX_PENDING_EVENTS;
        self->count--;
    }
    self->head = 0;
    self->intercepts_close = false;
    clear_shortcuts(self);
}

void pd_shell_free(pd_controller *controller) {
    if (!controller) {
        return;
    }
    pd_shell_reset(controller);
    free(controller);
}

void pd_shell_emit(pd_controller *controller, const char *kind, pd_str id, pd_str data) {
    shell *self = (shell *)controller;
    pd_wiremap event = {0};
    pd_wiremap_insert_text(&event, "type", pd_str_c(kind));
    pd_wiremap_insert_text(&event, "id", id);
    pd_wiremap_insert_text(&event, "data", data);
    size_t len = 0;
    uint8_t *bytes = pd_wiremap_encode(&event, &len);
    pd_wiremap_free(&event);
    if (self->has_waiter) {
        self->has_waiter = false;
        pd_reply_send(self->waiter, PD_MODULE_SUCCESS, bytes, len);
        free(bytes);
        return;
    }
    if (self->count == MAX_PENDING_EVENTS) {
        free(self->pending[self->head].bytes);
        self->head = (self->head + 1) % MAX_PENDING_EVENTS;
        self->count--;
    }
    pending_event *slot = &self->pending[(self->head + self->count) % MAX_PENDING_EVENTS];
    slot->bytes = bytes;
    slot->len = len;
    self->count++;
}

bool pd_shell_intercepts_close(const pd_controller *controller) {
    return ((const shell *)controller)->intercepts_close;
}

char *pd_shell_shortcut_for(const pd_controller *controller, pam_desktop_str key, pam_desktop_modifiers modifiers) {
    const shell *self = (const shell *)controller;
    for (size_t i = 0; i < self->shortcut_count; i++) {
        const pam_desktop_shortcut *shortcut = &self->shortcuts[i];
        if (!shortcut->global &&
            pd_accelerator_matches(shortcut->accelerator.key, shortcut->accelerator.modifiers, key, modifiers)) {
            return pd_xstrndup(shortcut->id.ptr, shortcut->id.len);
        }
    }
    return NULL;
}

/* ---- the `desktop` module ------------------------------------------------------------------- */

static bool request_map(const uint8_t *payload, size_t len, pd_wiremap *out, const char **error) {
    memset(out, 0, sizeof *out);
    if (len == 0) {
        return true;
    }
    pd_wiremap_error status = pd_wiremap_decode(payload, len, out);
    if (status != PD_WIREMAP_OK) {
        *error = pd_wiremap_error_text(status);
        pd_wiremap_free(out);
        memset(out, 0, sizeof *out);
        return false;
    }
    return true;
}

static pd_str text_or(const pd_wiremap *request, const char *key, const char *fallback) {
    pd_str text;
    return pd_wiremap_text(request, key, &text) ? text : pd_str_c(fallback);
}

/* -1 unset, else 0 or 1. */
static int boolean_of(const pd_wiremap *request, const char *key) {
    bool value = false;
    return pd_wiremap_boolean(request, key, &value) ? value : -1;
}

/* `request.number(key).map(|value| value as f32).filter(is_finite)`. */
static bool number_of(const pd_wiremap *request, const char *key, float *out) {
    double value = 0;
    if (!pd_wiremap_number(request, key, &value)) {
        return false;
    }
    *out = (float)value;
    return isfinite(*out);
}

static bool size_of(const pd_wiremap *request, pam_desktop_size *out) {
    float width = 0, height = 0;
    if (!number_of(request, "width", &width) || !number_of(request, "height", &height) || !(width >= 1.0f) ||
        !(height >= 1.0f)) {
        return false;
    }
    out->width = fminf(width, 16384.0f);
    out->height = fminf(height, 16384.0f);
    return true;
}

static void stop(pd_runtime *runtime) {
    if (runtime->worker) {
        pd_worker_shutdown(runtime->worker);
    }
    runtime->finished = true;
}

/* `Runtime::window_method`. */
static void window_method(pd_runtime *runtime, shell *self, const pd_wiremap *request, pd_reply reply) {
    pam_desktop_window_command command;
    memset(&command, 0, sizeof command);
    command.text.ptr = "";
    pd_str name = text_or(request, "command", "");
    int enabled = boolean_of(request, "enabled");
    if (pd_str_eq_c(name, "title")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_TITLE;
        pd_str title = take_chars(text_or(request, "title", ""), 512);
        command.text.ptr = title.ptr;
        command.text.len = title.len;
    } else if (pd_str_eq_c(name, "size")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_SIZE;
        if (!size_of(request, &command.size)) {
            pd_reply_failure(reply, "A window size needs a width and a height");
            return;
        }
    } else if (pd_str_eq_c(name, "minSize")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_MIN_SIZE;
        command.has_value = size_of(request, &command.size);
    } else if (pd_str_eq_c(name, "resizable")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_RESIZABLE;
        command.flag = enabled != 0;
    } else if (pd_str_eq_c(name, "minimize")) {
        command.kind = PAM_DESKTOP_WINDOW_MINIMIZE;
    } else if (pd_str_eq_c(name, "maximize")) {
        command.kind = PAM_DESKTOP_WINDOW_MAXIMIZE;
    } else if (pd_str_eq_c(name, "restore")) {
        command.kind = PAM_DESKTOP_WINDOW_RESTORE;
    } else if (pd_str_eq_c(name, "fullScreen")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_FULL_SCREEN;
        command.flag = enabled != 0;
    } else if (pd_str_eq_c(name, "focus")) {
        command.kind = PAM_DESKTOP_WINDOW_FOCUS;
    } else if (pd_str_eq_c(name, "center")) {
        command.kind = PAM_DESKTOP_WINDOW_CENTER;
    } else if (pd_str_eq_c(name, "alwaysOnTop")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP;
        command.flag = enabled != 0;
    } else if (pd_str_eq_c(name, "show")) {
        command.kind = PAM_DESKTOP_WINDOW_SHOW;
    } else if (pd_str_eq_c(name, "hide")) {
        command.kind = PAM_DESKTOP_WINDOW_HIDE;
    } else if (pd_str_eq_c(name, "progress")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_PROGRESS;
        float value = 0;
        if (number_of(request, "value", &value)) {
            command.has_value = true;
            command.progress = fminf(fmaxf(value, 0.0f), 1.0f);
        }
    } else if (pd_str_eq_c(name, "badge")) {
        command.kind = PAM_DESKTOP_WINDOW_SET_BADGE;
        float count = 0;
        if (number_of(request, "count", &count) && count >= 1.0f) {
            command.has_value = true;
            command.badge = (uint32_t)fminf(count, 99999.0f);
        }
    } else if (pd_str_eq_c(name, "interceptClose")) {
        self->intercepts_close = enabled != 0;
        pd_reply_done(reply);
        return;
    } else if (pd_str_eq_c(name, "close")) {
        pd_reply_done(reply);
        stop(runtime);
        return;
    } else {
        pd_reply_failuref(reply, "Unknown window command %.*s", (int)name.len, name.ptr);
        return;
    }
    /* A hidden window puts the application in the background. */
    if (command.kind == PAM_DESKTOP_WINDOW_HIDE) {
        runtime->hidden = true;
    } else if (command.kind == PAM_DESKTOP_WINDOW_SHOW || command.kind == PAM_DESKTOP_WINDOW_FOCUS) {
        runtime->hidden = false;
    }
    runtime->backend.vtable->window_command(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &command);
    pd_runtime_report_app_state(runtime);
    pd_reply_done(reply);
}

static void menu_method(pd_runtime *runtime, const pd_wiremap *request, pd_reply reply) {
    pam_desktop_menu menu;
    if (!pd_menu_parse(text_or(request, "items", "[]"), &menu)) {
        pd_reply_failure(reply, "The application menu is malformed");
        return;
    }
    runtime->backend.vtable->set_menu_bar(runtime->backend.self, menu);
    pd_menu_free(&menu);
    pd_reply_done(reply);
}

static void tray_method(pd_runtime *runtime, const pd_wiremap *request, pd_reply reply) {
    if (boolean_of(request, "visible") == 0) {
        runtime->backend.vtable->set_tray(runtime->backend.self, NULL);
        pd_reply_done(reply);
        return;
    }
    pam_desktop_tray_config tray;
    memset(&tray, 0, sizeof tray);
    if (!pd_menu_parse(text_or(request, "items", "[]"), &tray.menu)) {
        pd_reply_failure(reply, "The tray menu is malformed");
        return;
    }
    pd_str icon;
    if (pd_wiremap_text(request, "icon", &icon) && icon.len > 0) {
        tray.has_icon = true;
        tray.icon.ptr = icon.ptr;
        tray.icon.len = icon.len;
    } else {
        tray.icon.ptr = "";
    }
    pd_str tooltip = take_chars(text_or(request, "tooltip", ""), 256);
    tray.tooltip.ptr = tooltip.ptr;
    tray.tooltip.len = tooltip.len;
    runtime->backend.vtable->set_tray(runtime->backend.self, &tray);
    pd_menu_free(&tray.menu);
    pd_reply_done(reply);
}

static void shortcuts_method(pd_runtime *runtime, shell *self, const pd_wiremap *request, pd_reply reply) {
    pd_json entries;
    if (!pd_json_parse(text_or(request, "items", "[]"), &entries)) {
        pd_reply_failure(reply, "Shortcuts are malformed");
        return;
    }
    if (!pd_json_is_array(&entries)) {
        pd_json_free(&entries);
        pd_reply_failure(reply, "Shortcuts are malformed");
        return;
    }
    size_t total = pd_json_len(&entries);
    if (total > 256) {
        total = 256;
    }
    pam_desktop_shortcut *shortcuts = pd_xcalloc(total ? total : 1, sizeof *shortcuts);
    size_t count = 0;
    for (size_t i = 0; i < total; i++) {
        const pd_json *entry = pd_json_at(&entries, i);
        pd_str id = pd_str_c("");
        json_text(entry, "id", &id);
        pd_str combo;
        pam_desktop_accelerator accelerator;
        memset(&accelerator, 0, sizeof accelerator);
        bool parsed = json_text(entry, "shortcut", &combo) && parse_accelerator_into(combo, &accelerator);
        if (!parsed || id.len == 0) {
            if (parsed) {
                pd_str_release(&accelerator.key);
            }
            for (size_t j = 0; j < count; j++) {
                pd_str_release(&shortcuts[j].id);
                pd_str_release(&shortcuts[j].accelerator.key);
            }
            free(shortcuts);
            pd_json_free(&entries);
            pd_reply_failure(reply, "A shortcut needs an id and a valid key combination");
            return;
        }
        shortcuts[count].id = dup_str(id);
        shortcuts[count].accelerator = accelerator;
        shortcuts[count].global = json_flag(entry, "global") == 1;
        count++;
    }
    pd_json_free(&entries);
    runtime->backend.vtable->set_shortcuts(runtime->backend.self, shortcuts, count);
    clear_shortcuts(self);
    self->shortcuts = shortcuts;
    self->shortcut_count = count;
    pd_reply_done(reply);
}

static void push_bool(pd_string *out, const char *key, bool value) {
    pd_string_push(out, key, strlen(key));
    pd_string_push(out, value ? "true" : "false", value ? 4 : 5);
}

char *pd_shell_state_json(pam_desktop_window_state state, pam_desktop_size size, size_t *len) {
    /* serde_json::json! sorts the keys. */
    pd_string json = {0};
    push_bool(&json, "{\"focused\":", state.focused);
    push_bool(&json, ",\"fullScreen\":", state.full_screen);
    pd_string_push(&json, ",\"height\":", 10);
    pd_json_write_f32(&json, size.height);
    push_bool(&json, ",\"maximized\":", state.maximized);
    push_bool(&json, ",\"minimized\":", state.minimized);
    pd_string_push(&json, ",\"width\":", 9);
    pd_json_write_f32(&json, size.width);
    pd_string_push(&json, "}", 1);
    *len = json.len;
    return json.ptr;
}

typedef struct files_choice {
    pd_reply reply;
} files_choice;

static void files_chosen(void *context, const pam_desktop_str *paths, size_t count) {
    files_choice *choice = context;
    pd_string json = {0};
    pd_string_push(&json, "[", 1);
    for (size_t i = 0; i < count; i++) {
        if (i > 0) {
            pd_string_push(&json, ",", 1);
        }
        size_t len = 0;
        char *text = pd_utf8_lossy((const uint8_t *)paths[i].ptr, paths[i].len, &len);
        pd_json_write_str(&json, pd_str_make(text, len));
        free(text);
    }
    pd_string_push(&json, "]", 1);
    pd_wiremap map = {0};
    pd_wiremap_insert_text(&map, "paths", pd_str_make(json.ptr, json.len));
    pd_reply_map(choice->reply, &map);
    pd_wiremap_free(&map);
    pd_string_free(&json);
    free(choice);
}

static void dialog_method(pd_runtime *runtime, pd_str method, const pd_wiremap *request, pd_reply reply) {
    pam_desktop_file_dialog_config config;
    memset(&config, 0, sizeof config);
    if (pd_str_eq_c(method, "saveFile")) {
        config.kind = PAM_DESKTOP_FILE_DIALOG_SAVE;
    } else if (pd_str_eq_c(method, "selectFolder")) {
        config.kind = PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER;
    } else {
        config.kind =
            boolean_of(request, "multiple") == 1 ? PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE : PAM_DESKTOP_FILE_DIALOG_OPEN;
    }
    pd_str title = take_chars(text_or(request, "title", ""), 256);
    pd_str name = take_chars(text_or(request, "defaultName", ""), 255);
    config.title.ptr = title.ptr;
    config.title.len = title.len;
    config.default_name.ptr = name.ptr;
    config.default_name.len = name.len;
    pd_str directory;
    config.directory.ptr = "";
    if (pd_wiremap_text(request, "directory", &directory) && directory.len > 0) {
        config.has_directory = true;
        config.directory.ptr = directory.ptr;
        config.directory.len = directory.len;
    }
    size_t filter_count = 0;
    pam_desktop_file_filter *filters = parse_filters(text_or(request, "filters", "[]"), &filter_count);
    config.filters = filters;
    config.filter_count = filter_count;
    files_choice *choice = pd_xmalloc(sizeof *choice);
    choice->reply = reply;
    runtime->backend.vtable->pick_files(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &config, files_chosen, choice);
    free_filters(filters, filter_count);
}

static void notify_method(pd_runtime *runtime, const pd_wiremap *request, pd_reply reply) {
    pd_str title = take_chars(text_or(request, "title", ""), 256);
    if (title.len == 0) {
        pd_reply_failure(reply, "A notification needs a title");
        return;
    }
    pam_desktop_notification_config config;
    memset(&config, 0, sizeof config);
    pd_str id = take_chars(text_or(request, "id", ""), 128);
    pd_str body = take_chars(text_or(request, "body", ""), 4096);
    config.id.ptr = id.ptr;
    config.id.len = id.len;
    config.title.ptr = title.ptr;
    config.title.len = title.len;
    config.body.ptr = body.ptr;
    config.body.len = body.len;
    size_t action_count = 0;
    pam_desktop_notification_action *actions =
        notification_actions(text_or(request, "actions", "[]"), &action_count);
    config.actions = actions;
    config.action_count = action_count;
    runtime->backend.vtable->notify(runtime->backend.self, &config);
    free_actions(actions, action_count);
    pd_reply_done(reply);
}

void pd_shell_desktop_module(pd_runtime *runtime, pd_controller *controller, pd_str method, const uint8_t *payload,
                             size_t len, pd_reply reply) {
    shell *self = (shell *)controller;
    pd_wiremap request;
    const char *error = NULL;
    if (!request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    if (pd_str_eq_c(method, "next")) {
        /* The event channel: one long poll at a time, re-armed by PHP. */
        if (self->count > 0) {
            pending_event event = self->pending[self->head];
            self->head = (self->head + 1) % MAX_PENDING_EVENTS;
            self->count--;
            pd_reply_send(reply, PD_MODULE_SUCCESS, event.bytes, event.len);
            free(event.bytes);
        } else if (self->has_waiter) {
            pd_reply_failure(reply, "Only one desktop event listener can wait at a time");
        } else {
            self->has_waiter = true;
            self->waiter = reply;
        }
    } else if (pd_str_eq_c(method, "menu")) {
        menu_method(runtime, &request, reply);
    } else if (pd_str_eq_c(method, "tray")) {
        tray_method(runtime, &request, reply);
    } else if (pd_str_eq_c(method, "shortcuts")) {
        shortcuts_method(runtime, self, &request, reply);
    } else if (pd_str_eq_c(method, "window")) {
        window_method(runtime, self, &request, reply);
    } else if (pd_str_eq_c(method, "windowState")) {
        pam_desktop_window_state state;
        memset(&state, 0, sizeof state);
        runtime->backend.vtable->window_state(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &state);
        size_t json_len = 0;
        char *json = pd_shell_state_json(state, runtime->metrics.size, &json_len);
        pd_wiremap map = {0};
        pd_wiremap_insert_text(&map, "state", pd_str_make(json, json_len));
        pd_reply_map(reply, &map);
        pd_wiremap_free(&map);
        free(json);
    } else if (pd_str_eq_c(method, "openFile") || pd_str_eq_c(method, "saveFile") ||
               pd_str_eq_c(method, "selectFolder")) {
        dialog_method(runtime, method, &request, reply);
    } else if (pd_str_eq_c(method, "notify")) {
        notify_method(runtime, &request, reply);
    } else if (pd_str_eq_c(method, "quit")) {
        pd_reply_done(reply);
        stop(runtime);
    } else {
        pd_reply_failuref(reply, "Unknown desktop method %.*s", (int)method.len, method.ptr);
    }
    pd_wiremap_free(&request);
}

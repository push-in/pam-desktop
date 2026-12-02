/* The runtime's side of the desktop shell (runtime_shell.rs): closing the
 * main window, window state, dropped files and context menus. The `desktop`
 * module itself and the shell's event channel are assumed
 * (pd_controllers_assumed.h). */
#include <stdio.h>
#include <stdlib.h>

#include "pd_frame_dump.h"
#include "pd_keys.h"
#include "runtime_internal.h"

/* The user asked to close the main window. */
void pd_runtime_close_requested(pd_runtime *runtime) {
    if (pd_shell_intercepts_close(runtime->shell) && runtime->worker) {
        /* PHP decides (unsaved changes…) and closes through `window close`. */
        pd_shell_emit(runtime->shell, "window", pd_str_c("close-requested"), pd_str_c("{}"));
        return;
    }
    if (runtime->worker) {
        pd_worker_shutdown(runtime->worker);
    }
    runtime->finished = true;
}

static void push_bool(pd_string *out, const char *key, bool value) {
    pd_string_push(out, key, strlen(key));
    pd_string_push(out, value ? "true" : "false", value ? 4 : 5);
}

void pd_runtime_window_state_changed(pd_runtime *runtime, pam_desktop_window_state state) {
    /* serde_json::json! sorts the keys. */
    pd_string json = {0};
    push_bool(&json, "{\"focused\":", state.focused);
    push_bool(&json, ",\"fullScreen\":", state.full_screen);
    pd_string_push(&json, ",\"height\":", 10);
    pd_json_write_f32(&json, runtime->metrics.size.height);
    push_bool(&json, ",\"maximized\":", state.maximized);
    push_bool(&json, ",\"minimized\":", state.minimized);
    pd_string_push(&json, ",\"width\":", 9);
    pd_json_write_f32(&json, runtime->metrics.size.width);
    pd_string_push(&json, "}", 1);
    pd_shell_emit(runtime->shell, "window", pd_str_c("state"), pd_str_make(json.ptr, json.len));
    pd_string_free(&json);
}

static void push_paths(pd_string *out, pam_desktop_str_list paths) {
    pd_string_push(out, "[", 1);
    for (size_t i = 0; i < paths.count; i++) {
        if (i > 0) {
            pd_string_push(out, ",", 1);
        }
        /* `path.display()`: lossy UTF-8. */
        size_t len = 0;
        char *text = pd_utf8_lossy((const uint8_t *)paths.items[i].ptr, paths.items[i].len, &len);
        pd_json_write_str(out, pd_str_make(text, len));
        free(text);
    }
    pd_string_push(out, "]", 1);
}

void pd_runtime_files_dropped(pd_runtime *runtime, pam_desktop_point position, pam_desktop_str_list paths) {
    /* The element under the pointer (or an ancestor) may take the drop. */
    pd_point point = {position.x, position.y};
    uint64_t current = 0;
    bool has_current = pd_scene_hit_test(&runtime->scene, point, &current);
    while (has_current) {
        const pd_scene_node *node = pd_scene_node_get(&runtime->scene, current);
        if (!node) {
            break;
        }
        if (pd_scene_node_handles(node, PD_KEY_ON_FILES_DROP)) {
            pd_string json = {0};
            push_paths(&json, paths);
            pd_point origin = pd_scene_window_origin(&runtime->scene, current);
            pd_wiremap payload = {0};
            pd_wiremap_insert_text(&payload, "paths", pd_str_make(json.ptr, json.len));
            pd_wiremap_insert_float(&payload, "x", (double)(position.x - origin.x));
            pd_wiremap_insert_float(&payload, "y", (double)(position.y - origin.y));
            size_t len = 0;
            uint8_t *bytes = pd_wiremap_encode(&payload, &len);
            pd_runtime_send_event(runtime, current, PD_EVENT_FILES_DROP, bytes, len);
            free(bytes);
            pd_wiremap_free(&payload);
            pd_string_free(&json);
            return;
        }
        has_current = node->parent != 0;
        current = node->parent;
    }
    pd_string data = {0};
    pd_string_push(&data, "{\"paths\":", 9);
    push_paths(&data, paths);
    pd_string_push(&data, ",\"x\":", 5);
    pd_json_write_f32(&data, position.x);
    pd_string_push(&data, ",\"y\":", 5);
    pd_json_write_f32(&data, position.y);
    pd_string_push(&data, "}", 1);
    pd_shell_emit(runtime->shell, "drop", pd_str_c("files"), pd_str_make(data.ptr, data.len));
    pd_string_free(&data);
}

/* A secondary click: opens the node's context menu, if it has one. */
void pd_runtime_open_context_menu(pd_runtime *runtime, pam_desktop_window_id window, pam_desktop_point position) {
    pd_point point = {position.x, position.y};
    uint64_t hit;
    if (pd_scene_hit_test(&runtime->scene, point, &hit)) {
        pd_runtime_open_context_menu_of(runtime, window, hit, true, position);
    }
}

typedef struct context_menu_choice {
    pd_inbox *inbox;
    uint64_t node;
} context_menu_choice;

static void context_menu_done(void *context, const pam_desktop_str *id) {
    context_menu_choice *choice = context;
    if (id) {
        pd_inbound *item = pd_inbound_new(PD_INBOUND_CONTEXT_MENU);
        item->node = choice->node;
        item->text = pd_xstrndup(id->ptr ? id->ptr : "", id->len);
        item->text_len = id->len;
        pd_inbox_post(choice->inbox, item);
    }
    pd_inbox_release(choice->inbox);
    free(choice);
}

/* Opens the menu declared by `from` or its nearest ancestor, at `position`
 * or else in the middle of the element. Answers whether a menu opened. */
bool pd_runtime_open_context_menu_of(pd_runtime *runtime, pam_desktop_window_id window, uint64_t from,
                                     bool has_position, pam_desktop_point position) {
    uint64_t current = from;
    const uint8_t *bytes = NULL;
    size_t len = 0;
    const pd_scene_node *node;
    for (;;) {
        node = pd_scene_node_get(&runtime->scene, current);
        if (!node) {
            return false;
        }
        if (pd_props_bytes(pd_scene_node_props(node), PD_KEY_CONTEXT_MENU_ITEMS, &bytes, &len)) {
            break;
        }
        if (node->parent == 0) {
            return false;
        }
        current = node->parent;
    }
    uint64_t target = current;
    pam_desktop_menu menu;
    if (!pd_context_menu_parse(bytes, len, &menu)) {
        return false;
    }
    if (!has_position) {
        pd_point origin = pd_scene_window_origin(&runtime->scene, target);
        position.x = origin.x + node->frame.width / 2.0f;
        position.y = origin.y + node->frame.height / 2.0f;
    }
    context_menu_choice *choice = pd_xmalloc(sizeof *choice);
    choice->inbox = pd_inbox_retain(runtime->inbox);
    choice->node = target;
    runtime->backend.vtable->popup_menu(runtime->backend.self, window, position, menu, context_menu_done, choice);
    pd_menu_free(&menu);
    return true;
}

void pd_runtime_context_menu_chosen(pd_runtime *runtime, uint64_t node, pd_str id) {
    const pd_scene_node *found = pd_scene_node_get(&runtime->scene, node);
    if (found && pd_scene_node_handles(found, PD_KEY_ON_MENU_ACTION)) {
        pd_wiremap payload = {0};
        pd_wiremap_insert_text(&payload, "id", id);
        size_t len = 0;
        uint8_t *bytes = pd_wiremap_encode(&payload, &len);
        pd_runtime_send_event(runtime, node, PD_EVENT_MENU_ACTION, bytes, len);
        free(bytes);
        pd_wiremap_free(&payload);
    }
}

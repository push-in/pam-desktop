/* Desktop shell on GTK: the menu bar, context menus, file dialogs,
   notifications, window commands and drag and drop of files. Port of
   crates/pam-desktop-gtk/src/shell.rs. */
#include "gtk_backend.h"

#include <string.h>

/* GTK accelerator syntax (`<Control><Shift>n`) of a portable accelerator. */
char *pgtk_accelerator_string(const pam_desktop_accelerator *accelerator)
{
    GString *text = g_string_new(NULL);
    if (accelerator->modifiers.control)
        g_string_append(text, "<Control>");
    if (accelerator->modifiers.alt)
        g_string_append(text, "<Alt>");
    if (accelerator->modifiers.shift)
        g_string_append(text, "<Shift>");
    if (accelerator->modifiers.meta)
        g_string_append(text, "<Super>");
    static const char *const names[][2] = {
        {"Enter", "Return"},   {"ArrowLeft", "Left"},     {"ArrowRight", "Right"},     {"ArrowUp", "Up"},
        {"ArrowDown", "Down"}, {"PageUp", "Page_Up"},     {"PageDown", "Page_Down"},   {"Backspace", "BackSpace"},
        {" ", "space"},        {"+", "plus"},             {"-", "minus"},              {",", "comma"},
        {".", "period"},       {"/", "slash"},
    };
    const char *key = accelerator->key.ptr;
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        if (strcmp(key, names[i][0]) == 0) {
            key = names[i][1];
            break;
        }
    g_string_append(text, key);
    return g_string_free(text, FALSE);
}

/* The `maximized` / `fullscreened` property setters of gtk-rs. */
static void set_property_flag(GtkWindow *window, const char *property, bool value)
{
    g_object_set(window, property, (gboolean)value, NULL);
}

/* ---- menus --------------------------------------------------------------- */

/* What choosing an item does: report the id, or a role. */
typedef struct {
    bool is_role;
    int role;
    const char *id;
} Activation;

typedef struct {
    int refs;
    void (*activate)(void *data, const Activation *activation);
    void *data;
    GDestroyNotify destroy;
} Handler;

static Handler *handler_new(void (*activate)(void *, const Activation *), void *data, GDestroyNotify destroy)
{
    Handler *handler = g_new0(Handler, 1);
    handler->refs = 1;
    handler->activate = activate;
    handler->data = data;
    handler->destroy = destroy;
    return handler;
}

static void handler_unref(Handler *handler)
{
    if (--handler->refs > 0)
        return;
    if (handler->destroy)
        handler->destroy(handler->data);
    g_free(handler);
}

typedef struct {
    Handler *handler;
    Activation activation;
    char *id;
} ItemAction;

static void item_action_free(gpointer data, GClosure *closure)
{
    ItemAction *item = data;
    handler_unref(item->handler);
    g_free(item->id);
    g_free(item);
}

static void item_activated(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    ItemAction *item = data;
    /* Check items flip at once; PHP confirms with the next menu. */
    GVariant *state = g_action_get_state(G_ACTION(action));
    if (state) {
        if (g_variant_is_of_type(state, G_VARIANT_TYPE_BOOLEAN))
            g_simple_action_set_state(action, g_variant_new_boolean(!g_variant_get_boolean(state)));
        g_variant_unref(state);
    }
    item->handler->activate(item->handler->data, &item->activation);
}

typedef struct {
    char *detailed;
    char *accelerator;
} Accel;

static void accel_clear(gpointer data)
{
    Accel *accel = data;
    g_free(accel->detailed);
    g_free(accel->accelerator);
}

/* Builds a GMenu and registers one action per item in `group` under names
   `item<n>`; appends the accelerators to install. */
static GMenu *build_menu(const pam_desktop_menu_node *nodes, size_t count, GActionMap *group, const char *scope,
                         uint32_t *counter, Handler *on_activate, GArray *accelerators)
{
    GMenu *menu = g_menu_new();
    GMenu *section = g_menu_new();
    for (size_t i = 0; i < count; i++) {
        const pam_desktop_menu_node *node = &nodes[i];
        switch (node->kind) {
        case PAM_DESKTOP_MENU_SEPARATOR:
            g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
            g_object_unref(section);
            section = g_menu_new();
            break;
        case PAM_DESKTOP_MENU_SUBMENU: {
            GMenu *submenu = build_menu(node->children, node->child_count, group, scope, counter, on_activate,
                                        accelerators);
            g_menu_append_submenu(section, node->label.ptr, G_MENU_MODEL(submenu));
            g_object_unref(submenu);
            break;
        }
        case PAM_DESKTOP_MENU_ITEM: {
            *counter += 1;
            char *name = g_strdup_printf("item%u", *counter);
            ItemAction *item = g_new0(ItemAction, 1);
            item->handler = on_activate;
            on_activate->refs++;
            item->id = g_strndup(node->id.ptr, node->id.len);
            item->activation.is_role = node->role != PAM_DESKTOP_UNSET;
            item->activation.role = node->role;
            item->activation.id = item->id;
            GSimpleAction *action = node->checked != PAM_DESKTOP_UNSET
                                        ? g_simple_action_new_stateful(name, NULL, g_variant_new_boolean(node->checked == 1))
                                        : g_simple_action_new(name, NULL);
            g_simple_action_set_enabled(action, node->enabled);
            g_signal_connect_data(action, "activate", G_CALLBACK(item_activated), item, item_action_free, 0);
            g_action_map_add_action(group, G_ACTION(action));
            g_object_unref(action);
            char *detailed = g_strdup_printf("%s.%s", scope, name);
            char *label = pam_desktop_i18n_menu_label(node->label.ptr, node->role, NULL);
            GMenuItem *entry = g_menu_item_new(label, detailed);
            free(label);
            if (node->has_accelerator) {
                char *accelerator = pgtk_accelerator_string(&node->accelerator);
                /* A popover menu shows the `accel` attribute beside the label. */
                g_menu_item_set_attribute_value(entry, "accel", g_variant_new_string(accelerator));
                Accel accel = {g_strdup(detailed), accelerator};
                g_array_append_val(accelerators, accel);
            }
            g_menu_append_item(section, entry);
            g_object_unref(entry);
            g_free(detailed);
            g_free(name);
            break;
        }
        }
    }
    g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
    g_object_unref(section);
    return menu;
}

/* ---- the shell ------------------------------------------------------------- */

struct PgtkShell {
    GtkApplication *application;
    pam_desktop_event_queue *events;
    /* Action names and accelerators of the current menu bar. */
    GPtrArray *menu_actions;
    GPtrArray *menu_accelerators;
};

static void notification_activated(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    if (!parameter || !g_variant_is_of_type(parameter, G_VARIANT_TYPE_STRING))
        return;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED};
    gsize len;
    const char *id = g_variant_get_string(parameter, &len);
    event.u.notification_activated.id = (pam_desktop_str){id, len};
    event.u.notification_activated.action = NULL;
    pam_desktop_event_queue_push(data, &event);
}

static void notification_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    if (!parameter || !g_variant_is_of_type(parameter, G_VARIANT_TYPE("(ss)")))
        return;
    const char *id, *button;
    g_variant_get(parameter, "(&s&s)", &id, &button);
    pam_desktop_str chosen = pgtk_str_from(button);
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED};
    event.u.notification_activated.id = pgtk_str_from(id);
    event.u.notification_activated.action = &chosen;
    pam_desktop_event_queue_push(data, &event);
}

PgtkShell *pgtk_shell_new(GtkApplication *application, pam_desktop_event_queue *events)
{
    PgtkShell *shell = g_new0(PgtkShell, 1);
    shell->application = g_object_ref(application);
    shell->events = events;
    shell->menu_actions = g_ptr_array_new_with_free_func(g_free);
    shell->menu_accelerators = g_ptr_array_new_with_free_func(g_free);
    /* One action reports every activated notification. */
    GSimpleAction *action = g_simple_action_new("notification-activated", G_VARIANT_TYPE_STRING);
    g_signal_connect(action, "activate", G_CALLBACK(notification_activated), events);
    g_action_map_add_action(G_ACTION_MAP(application), G_ACTION(action));
    g_object_unref(action);
    /* And one every button: (notification id, button id). */
    GSimpleAction *button = g_simple_action_new("notification-action", G_VARIANT_TYPE("(ss)"));
    g_signal_connect(button, "activate", G_CALLBACK(notification_action), events);
    g_action_map_add_action(G_ACTION_MAP(application), G_ACTION(button));
    g_object_unref(button);
    return shell;
}

void pgtk_shell_free(PgtkShell *shell)
{
    if (!shell)
        return;
    g_ptr_array_unref(shell->menu_actions);
    g_ptr_array_unref(shell->menu_accelerators);
    g_object_unref(shell->application);
    g_free(shell);
}

typedef struct {
    pam_desktop_event_queue *events;
    GtkWindow *window; /* strong, NULL for none */
    pam_desktop_window_id main;
} RoleContext;

static void role_context_free(gpointer data)
{
    RoleContext *context = data;
    if (context->window)
        g_object_unref(context->window);
    g_free(context);
}

static void push_menu_action(pam_desktop_event_queue *events, const char *id)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_MENU_ACTION};
    event.u.menu_action.id = pgtk_str_from(id);
    pam_desktop_event_queue_push(events, &event);
}

static void role_activate(void *data, const Activation *activation)
{
    RoleContext *context = data;
    if (!activation->is_role) {
        push_menu_action(context->events, activation->id);
        return;
    }
    GtkWindow *window = context->window;
    GtkWidget *focus = window ? gtk_window_get_focus(window) : NULL;
    const char *edit = NULL;
    switch ((pam_desktop_menu_role)activation->role) {
    case PAM_DESKTOP_MENU_ROLE_QUIT:
    case PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW: {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED};
        event.u.window_close_requested.window = context->main;
        pam_desktop_event_queue_push(context->events, &event);
        break;
    }
    case PAM_DESKTOP_MENU_ROLE_UNDO: edit = "text.undo"; break;
    case PAM_DESKTOP_MENU_ROLE_REDO: edit = "text.redo"; break;
    case PAM_DESKTOP_MENU_ROLE_CUT: edit = "clipboard.cut"; break;
    case PAM_DESKTOP_MENU_ROLE_COPY: edit = "clipboard.copy"; break;
    case PAM_DESKTOP_MENU_ROLE_PASTE: edit = "clipboard.paste"; break;
    case PAM_DESKTOP_MENU_ROLE_SELECT_ALL: edit = "selection.select-all"; break;
    case PAM_DESKTOP_MENU_ROLE_MINIMIZE:
        if (window)
            gtk_window_minimize(window);
        break;
    case PAM_DESKTOP_MENU_ROLE_ZOOM:
        if (window)
            set_property_flag(window, "maximized", !gtk_window_is_maximized(window));
        break;
    case PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN:
        if (window)
            set_property_flag(window, "fullscreened", !gtk_window_is_fullscreen(window));
        break;
    /* The application decides what these show. */
    case PAM_DESKTOP_MENU_ROLE_ABOUT: push_menu_action(context->events, "role:about"); break;
    case PAM_DESKTOP_MENU_ROLE_PREFERENCES: push_menu_action(context->events, "role:preferences"); break;
    default: break;
    }
    if (edit && focus)
        gtk_widget_activate_action(focus, edit, NULL);
}

void pgtk_shell_set_menu_bar(PgtkShell *shell, const pam_desktop_menu_node *menu, size_t count, GtkWindow *window,
                             pam_desktop_window_id main)
{
    GActionMap *map = G_ACTION_MAP(shell->application);
    for (guint i = 0; i < shell->menu_actions->len; i++)
        g_action_map_remove_action(map, shell->menu_actions->pdata[i]);
    g_ptr_array_set_size(shell->menu_actions, 0);
    static const char *const none[] = {NULL};
    for (guint i = 0; i < shell->menu_accelerators->len; i++)
        gtk_application_set_accels_for_action(shell->application, shell->menu_accelerators->pdata[i], none);
    g_ptr_array_set_size(shell->menu_accelerators, 0);
    if (count == 0) {
        gtk_application_set_menubar(shell->application, NULL);
        if (window && GTK_IS_APPLICATION_WINDOW(window))
            gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(window), FALSE);
        return;
    }
    RoleContext *context = g_new0(RoleContext, 1);
    context->events = shell->events;
    context->window = window ? g_object_ref(window) : NULL;
    context->main = main;
    Handler *handler = handler_new(role_activate, context, role_context_free);
    uint32_t counter = 0;
    GArray *accelerators = g_array_new(FALSE, FALSE, sizeof(Accel));
    g_array_set_clear_func(accelerators, accel_clear);
    GMenu *model = build_menu(menu, count, map, "app", &counter, handler, accelerators);
    handler_unref(handler);
    for (uint32_t index = 1; index <= counter; index++)
        g_ptr_array_add(shell->menu_actions, g_strdup_printf("item%u", index));
    for (guint i = 0; i < accelerators->len; i++) {
        Accel *accel = &g_array_index(accelerators, Accel, i);
        const char *accels[] = {accel->accelerator, NULL};
        gtk_application_set_accels_for_action(shell->application, accel->detailed, accels);
        g_ptr_array_add(shell->menu_accelerators, g_strdup(accel->detailed));
    }
    g_array_unref(accelerators);
    gtk_application_set_menubar(shell->application, G_MENU_MODEL(model));
    g_object_unref(model);
    if (window && GTK_IS_APPLICATION_WINDOW(window))
        gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(window), TRUE);
}

/* ---- context menus ----------------------------------------------------- */

typedef struct {
    int refs;
    /* NULL once taken. */
    PgtkMenuChosen done;
    void *data;
    GDestroyNotify destroy;
    GPtrArray *silenced; /* GWeakRef* */
} Popup;

static Popup *popup_ref(Popup *popup)
{
    popup->refs++;
    return popup;
}

static void popup_take(Popup *popup, PgtkMenuChosen *done, void **data, GDestroyNotify *destroy)
{
    *done = popup->done;
    *data = popup->data;
    *destroy = popup->destroy;
    popup->done = NULL;
    popup->data = NULL;
    popup->destroy = NULL;
}

static void popup_unref(gpointer data)
{
    Popup *popup = data;
    if (--popup->refs > 0)
        return;
    if (popup->done && popup->destroy)
        popup->destroy(popup->data);
    g_ptr_array_unref(popup->silenced);
    g_free(popup);
}

static void popup_activate(void *data, const Activation *activation)
{
    Popup *popup = data;
    PgtkMenuChosen done;
    void *context;
    GDestroyNotify destroy;
    /* Taken whatever was chosen; only a reported id answers. */
    popup_take(popup, &done, &context, &destroy);
    if (done && !activation->is_role)
        done(context, activation->id);
    if (done && destroy)
        destroy(context);
}

typedef struct {
    GtkPopover *popover;
    Popup *popup;
} Closing;

static void closing_free(gpointer data)
{
    Closing *closing = data;
    g_object_unref(closing->popover);
    popup_unref(closing->popup);
    g_free(closing);
}

static void after_close(gpointer data)
{
    Closing *closing = data;
    PgtkMenuChosen done;
    void *context;
    GDestroyNotify destroy;
    popup_take(closing->popup, &done, &context, &destroy);
    if (done) {
        done(context, NULL);
        if (destroy)
            destroy(context);
    }
    gtk_widget_unparent(GTK_WIDGET(closing->popover));
}

static void popover_closed(GtkPopover *popover, gpointer data)
{
    Popup *popup = data;
    for (guint i = 0; i < popup->silenced->len; i++) {
        GtkWidget *widget = g_weak_ref_get(popup->silenced->pdata[i]);
        if (widget) {
            gtk_widget_set_has_tooltip(widget, TRUE);
            g_object_unref(widget);
        }
    }
    /* The chosen action runs after `closed`: answer "dismissed" only if none did. */
    Closing *closing = g_new0(Closing, 1);
    closing->popover = g_object_ref(popover);
    closing->popup = popup_ref(popup);
    pgtk_idle_once_full(G_PRIORITY_DEFAULT_IDLE, after_close, closing, closing_free);
}

static void popup_closure_unref(gpointer data, GClosure *closure) { popup_unref(data); }

static void weak_ref_free(gpointer data)
{
    g_weak_ref_clear(data);
    g_free(data);
}

void pgtk_shell_popup_menu(PgtkShell *shell, PamView *host, pam_desktop_point position,
                           const pam_desktop_menu_node *menu, size_t count, PgtkMenuChosen done, void *data,
                           GDestroyNotify destroy)
{
    GSimpleActionGroup *group = g_simple_action_group_new();
    Popup *popup = g_new0(Popup, 1);
    popup->refs = 1;
    popup->done = done;
    popup->data = data;
    popup->destroy = destroy;
    popup->silenced = g_ptr_array_new_with_free_func(weak_ref_free);
    Handler *handler = handler_new(popup_activate, popup_ref(popup), popup_unref);
    uint32_t counter = 0;
    GArray *accelerators = g_array_new(FALSE, FALSE, sizeof(Accel));
    g_array_set_clear_func(accelerators, accel_clear);
    GMenu *model = build_menu(menu, count, G_ACTION_MAP(group), "context", &counter, handler, accelerators);
    handler_unref(handler);
    g_array_unref(accelerators);
    gtk_widget_insert_action_group(GTK_WIDGET(host), "context", G_ACTION_GROUP(group));
    g_object_unref(group);
    GtkWidget *popover = gtk_popover_menu_new_from_model(G_MENU_MODEL(model));
    g_object_unref(model);
    gtk_widget_set_parent(popover, GTK_WIDGET(host));
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
    gtk_widget_set_halign(popover, GTK_ALIGN_START);
    GdkRectangle pointing = {pgtk_f32_to_i32(roundf(position.x)), pgtk_f32_to_i32(roundf(position.y)), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &pointing);
    /* A tooltip must not open over the menu: silence the widgets under the
       pointer until the menu closes. */
    GtkWidget *current = gtk_widget_pick(GTK_WIDGET(host), (double)position.x, (double)position.y, GTK_PICK_DEFAULT);
    while (current) {
        if (gtk_widget_get_has_tooltip(current)) {
            gtk_widget_set_has_tooltip(current, FALSE);
            GWeakRef *ref = g_new0(GWeakRef, 1);
            g_weak_ref_init(ref, current);
            g_ptr_array_add(popup->silenced, ref);
        }
        current = gtk_widget_get_parent(current);
    }
    g_signal_connect_data(popover, "closed", G_CALLBACK(popover_closed), popup, popup_closure_unref, 0);
    gtk_popover_popup(GTK_POPOVER(popover));
}

/* ---- file dialogs and notifications ----------------------------------- */

typedef struct {
    PgtkPathsDone done;
    void *data;
} Picked;

static void files_picked(void *data, GFile **files, size_t len)
{
    Picked *picked = data;
    char **paths = g_new0(char *, len + 1);
    size_t count = 0;
    for (size_t i = 0; i < len; i++) {
        char *path = g_file_get_path(files[i]);
        if (path)
            paths[count++] = path;
    }
    picked->done(picked->data, (const char *const *)paths, count);
    g_strfreev(paths);
    g_free(picked);
}

void pgtk_shell_pick_files(PgtkShell *shell, GtkWindow *parent, const pam_desktop_file_dialog_config *config,
                           PgtkPathsDone done, void *data)
{
    GtkFileFilter **filters = g_new0(GtkFileFilter *, config->filter_count + 1);
    for (size_t i = 0; i < config->filter_count; i++) {
        const pam_desktop_file_filter *filter = &config->filters[i];
        GtkFileFilter *entry = gtk_file_filter_new();
        gtk_file_filter_set_name(entry, filter->name.ptr);
        for (size_t e = 0; e < filter->extensions.count; e++) {
            const char *extension = filter->extensions.items[e].ptr;
            if (strcmp(extension, "*") == 0)
                gtk_file_filter_add_pattern(entry, "*");
            else
                gtk_file_filter_add_suffix(entry, extension);
        }
        filters[i] = entry;
    }
    PgtkPick pick = PGTK_PICK_OPEN;
    switch (config->kind) {
    case PAM_DESKTOP_FILE_DIALOG_OPEN: pick = PGTK_PICK_OPEN; break;
    case PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE: pick = PGTK_PICK_OPEN_MULTIPLE; break;
    case PAM_DESKTOP_FILE_DIALOG_SAVE: pick = PGTK_PICK_SAVE; break;
    case PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER: pick = PGTK_PICK_FOLDER; break;
    }
    PgtkFileDialog dialog = {pick,
                             config->title.ptr,
                             config->default_name.ptr,
                             config->has_directory ? g_file_new_for_path(config->directory.ptr) : NULL,
                             filters,
                             config->filter_count};
    Picked *picked = g_new0(Picked, 1);
    picked->done = done;
    picked->data = data;
    pgtk_pick_files(parent, &dialog, files_picked, picked);
    if (dialog.initial_folder)
        g_object_unref(dialog.initial_folder);
    for (size_t i = 0; i < config->filter_count; i++)
        g_object_unref(filters[i]);
    g_free(filters);
}

void pgtk_shell_notify(PgtkShell *shell, const pam_desktop_notification_config *notification)
{
    GNotification *native = g_notification_new(notification->title.ptr);
    if (notification->body.len)
        g_notification_set_body(native, notification->body.ptr);
    g_notification_set_default_action_and_target_value(native, "app.notification-activated",
                                                       g_variant_new_string(notification->id.ptr));
    for (size_t i = 0; i < notification->action_count; i++) {
        const pam_desktop_notification_action *action = &notification->actions[i];
        g_notification_add_button_with_target_value(native, action->label.ptr, "app.notification-action",
                                                    g_variant_new("(ss)", notification->id.ptr, action->id.ptr));
    }
    g_application_send_notification(G_APPLICATION(shell->application),
                                    notification->id.len ? notification->id.ptr : NULL, native);
    g_object_unref(native);
}

/* ---- windows --------------------------------------------------------------- */

/* Progress and count badge on the launcher icon (Unity LauncherEntry API). */
static void launcher_update(GtkWindow *window, GVariantDict *properties)
{
    GtkApplication *application = gtk_window_get_application(window);
    if (!application) {
        g_variant_dict_unref(properties);
        return;
    }
    GDBusConnection *connection = g_application_get_dbus_connection(G_APPLICATION(application));
    const char *id = g_application_get_application_id(G_APPLICATION(application));
    if (!connection || !id) {
        g_variant_dict_unref(properties);
        return;
    }
    char *entry = g_strdup_printf("application://%s.desktop", id);
    uint32_t hash = 5381;
    for (const unsigned char *byte = (const unsigned char *)id; *byte; byte++)
        hash = (hash * 33u) ^ (uint32_t)*byte;
    char *path = g_strdup_printf("/com/canonical/unity/launcherentry/%u", hash);
    GVariant *children[2] = {g_variant_new_string(entry), g_variant_dict_end(properties)};
    g_dbus_connection_emit_signal(connection, NULL, path, "com.canonical.Unity.LauncherEntry", "Update",
                                  g_variant_new_tuple(children, 2), NULL);
    g_variant_dict_unref(properties);
    g_free(path);
    g_free(entry);
}

void pgtk_window_command(GtkWindow *window, PamView *host, const pam_desktop_window_command *command)
{
    switch (command->kind) {
    case PAM_DESKTOP_WINDOW_SET_TITLE: gtk_window_set_title(window, command->text.ptr); break;
    case PAM_DESKTOP_WINDOW_SET_SIZE:
        gtk_window_set_default_size(window, pgtk_f32_to_i32(roundf(command->size.width)),
                                    pgtk_f32_to_i32(roundf(command->size.height)));
        break;
    case PAM_DESKTOP_WINDOW_SET_MIN_SIZE:
        if (command->has_value)
            gtk_widget_set_size_request(GTK_WIDGET(host), pgtk_f32_to_i32(roundf(command->size.width)),
                                        pgtk_f32_to_i32(roundf(command->size.height)));
        else
            gtk_widget_set_size_request(GTK_WIDGET(host), -1, -1);
        break;
    case PAM_DESKTOP_WINDOW_SET_RESIZABLE: gtk_window_set_resizable(window, command->flag); break;
    case PAM_DESKTOP_WINDOW_MINIMIZE: gtk_window_minimize(window); break;
    case PAM_DESKTOP_WINDOW_MAXIMIZE: gtk_window_maximize(window); break;
    case PAM_DESKTOP_WINDOW_RESTORE:
        if (gtk_window_is_fullscreen(window))
            gtk_window_unfullscreen(window);
        else if (gtk_window_is_maximized(window))
            gtk_window_unmaximize(window);
        else
            gtk_window_present(window);
        break;
    case PAM_DESKTOP_WINDOW_SET_FULL_SCREEN: set_property_flag(window, "fullscreened", command->flag); break;
    case PAM_DESKTOP_WINDOW_FOCUS:
    case PAM_DESKTOP_WINDOW_SHOW: gtk_window_present(window); break;
    case PAM_DESKTOP_WINDOW_HIDE: gtk_widget_set_visible(GTK_WIDGET(window), FALSE); break;
    case PAM_DESKTOP_WINDOW_CLOSE: gtk_window_destroy(window); break;
    case PAM_DESKTOP_WINDOW_SET_PROGRESS: {
        GVariantDict *properties = g_variant_dict_new(NULL);
        float progress = command->has_value ? command->progress : 0.0f;
        g_variant_dict_insert(properties, "progress", "d", (double)pgtk_clampf(progress, 0.0f, 1.0f));
        g_variant_dict_insert(properties, "progress-visible", "b", (gboolean)command->has_value);
        launcher_update(window, properties);
        break;
    }
    case PAM_DESKTOP_WINDOW_SET_BADGE: {
        GVariantDict *properties = g_variant_dict_new(NULL);
        uint32_t count = command->has_value ? command->badge : 0;
        g_variant_dict_insert(properties, "count", "x", (gint64)count);
        g_variant_dict_insert(properties, "count-visible", "b", (gboolean)(command->has_value && count > 0));
        launcher_update(window, properties);
        break;
    }
    /* Through the window manager on X11; Wayland gives applications no say. */
    case PAM_DESKTOP_WINDOW_CENTER: pgtk_x11_center(window); break;
    case PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP: pgtk_x11_set_always_on_top(window, command->flag); break;
    }
}

pam_desktop_window_state pgtk_window_state(GtkWindow *window)
{
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
    bool minimized = surface && GDK_IS_TOPLEVEL(surface) &&
                     (gdk_toplevel_get_state(GDK_TOPLEVEL(surface)) & GDK_TOPLEVEL_STATE_MINIMIZED);
    return (pam_desktop_window_state){gtk_window_is_maximized(window), minimized, gtk_window_is_fullscreen(window),
                                      gtk_window_is_active(window)};
}

typedef struct {
    PgtkStateChanged changed;
    void *data;
    GDestroyNotify destroy;
    int refs;
} StateWatch;

static StateWatch *state_watch_ref(StateWatch *watch)
{
    watch->refs++;
    return watch;
}

static void state_watch_unref(gpointer data, GClosure *closure)
{
    StateWatch *watch = data;
    if (--watch->refs > 0)
        return;
    if (watch->destroy)
        watch->destroy(watch->data);
    g_free(watch);
}

typedef struct {
    GWeakRef window;
    StateWatch *watch;
} ToplevelWatch;

static void toplevel_watch_free(gpointer data, GClosure *closure)
{
    ToplevelWatch *toplevel = data;
    g_weak_ref_clear(&toplevel->window);
    state_watch_unref(toplevel->watch, NULL);
    g_free(toplevel);
}

static void toplevel_state(GObject *object, GParamSpec *pspec, gpointer data)
{
    ToplevelWatch *toplevel = data;
    GtkWindow *window = g_weak_ref_get(&toplevel->window);
    if (!window)
        return;
    toplevel->watch->changed(toplevel->watch->data, pgtk_window_state(window));
    g_object_unref(window);
}

static void window_realized(GtkWidget *widget, gpointer data)
{
    StateWatch *watch = data;
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(widget));
    if (!surface || !GDK_IS_TOPLEVEL(surface))
        return;
    ToplevelWatch *toplevel = g_new0(ToplevelWatch, 1);
    g_weak_ref_init(&toplevel->window, widget);
    toplevel->watch = state_watch_ref(watch);
    g_signal_connect_data(surface, "notify::state", G_CALLBACK(toplevel_state), toplevel, toplevel_watch_free, 0);
}

/* GTK exposes minimization through GdkToplevel::state rather than a
   GtkWindow property. Attach after realization so the surface exists. */
void pgtk_watch_toplevel_state(GtkWindow *window, PgtkStateChanged changed, void *data, GDestroyNotify destroy)
{
    StateWatch *watch = g_new0(StateWatch, 1);
    watch->changed = changed;
    watch->data = data;
    watch->destroy = destroy;
    watch->refs = 1;
    g_signal_connect_data(window, "realize", G_CALLBACK(window_realized), watch, state_watch_unref, 0);
}

typedef struct {
    pam_desktop_event_queue *events;
    pam_desktop_window_id id;
} WindowEvents;

static void push_state(void *data, pam_desktop_window_state state)
{
    WindowEvents *target = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED};
    event.u.window_state_changed.window = target->id;
    event.u.window_state_changed.state = state;
    pam_desktop_event_queue_push(target->events, &event);
}

static void window_property(GObject *object, GParamSpec *pspec, gpointer data)
{
    push_state(data, pgtk_window_state(GTK_WINDOW(object)));
}

static WindowEvents *window_events(pam_desktop_event_queue *events, pam_desktop_window_id id)
{
    WindowEvents *target = g_new0(WindowEvents, 1);
    target->events = events;
    target->id = id;
    return target;
}

static void window_events_free(gpointer data, GClosure *closure) { g_free(data); }

/* Reports maximize, minimize, full screen and focus changes. */
void pgtk_watch_window_state(GtkWindow *window, pam_desktop_window_id id, pam_desktop_event_queue *events)
{
    g_signal_connect_data(window, "notify::maximized", G_CALLBACK(window_property), window_events(events, id),
                          window_events_free, 0);
    g_signal_connect_data(window, "notify::fullscreened", G_CALLBACK(window_property), window_events(events, id),
                          window_events_free, 0);
    pgtk_watch_toplevel_state(window, push_state, window_events(events, id), g_free);
}

/* ---- drops -------------------------------------------------------------- */

static gboolean files_dropped(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data)
{
    WindowEvents *where = data;
    if (!G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
        return FALSE;
    GdkFileList *list = g_value_get_boxed(value);
    GSList *files = list ? gdk_file_list_get_files(list) : NULL;
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    for (GSList *item = files; item; item = item->next) {
        char *path = g_file_get_path(item->data);
        if (path)
            g_ptr_array_add(paths, path);
    }
    g_slist_free(files);
    if (paths->len == 0) {
        g_ptr_array_unref(paths);
        return FALSE;
    }
    pam_desktop_str *items = g_new0(pam_desktop_str, paths->len);
    for (guint i = 0; i < paths->len; i++)
        items[i] = pgtk_str_from(paths->pdata[i]);
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FILES_DROPPED};
    event.u.files_dropped.window = where->id;
    event.u.files_dropped.position = (pam_desktop_point){(float)x, (float)y};
    event.u.files_dropped.paths = (pam_desktop_str_list){items, paths->len};
    pam_desktop_event_queue_push(where->events, &event);
    g_free(items);
    g_ptr_array_unref(paths);
    return TRUE;
}

/* Files dragged from the file manager onto the window. */
void pgtk_accept_file_drops(PamView *host, pam_desktop_window_id window, pam_desktop_event_queue *events)
{
    GtkDropTarget *target = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect_data(target, "drop", G_CALLBACK(files_dropped), window_events(events, window),
                          window_events_free, 0);
    gtk_widget_add_controller(GTK_WIDGET(host), GTK_EVENT_CONTROLLER(target));
}

static void push_motion(WindowEvents *where, bool has_position, double x, double y)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_DRAG_MOTION};
    event.u.drag_motion.window = where->id;
    event.u.drag_motion.has_position = has_position;
    event.u.drag_motion.position = (pam_desktop_point){(float)x, (float)y};
    pam_desktop_event_queue_push(where->events, &event);
}

static GdkDragAction text_motion(GtkDropTarget *target, double x, double y, gpointer data)
{
    push_motion(data, true, x, y);
    return GDK_ACTION_COPY;
}

static void text_leave(GtkDropTarget *target, gpointer data) { push_motion(data, false, 0.0, 0.0); }

static gboolean text_dropped(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data)
{
    WindowEvents *where = data;
    if (!G_VALUE_HOLDS_STRING(value))
        return FALSE;
    const char *text = g_value_get_string(value);
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_TEXT_DROPPED};
    event.u.text_dropped.window = where->id;
    event.u.text_dropped.position = (pam_desktop_point){(float)x, (float)y};
    event.u.text_dropped.text = pgtk_str_from(text);
    pam_desktop_event_queue_push(where->events, &event);
    return TRUE;
}

/* Text dragged from the application itself or from another one. */
void pgtk_accept_text_drops(PamView *host, pam_desktop_window_id window, pam_desktop_event_queue *events)
{
    GtkDropTarget *target = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_COPY);
    g_signal_connect_data(target, "enter", G_CALLBACK(text_motion), window_events(events, window),
                          window_events_free, 0);
    g_signal_connect_data(target, "motion", G_CALLBACK(text_motion), window_events(events, window),
                          window_events_free, 0);
    g_signal_connect_data(target, "leave", G_CALLBACK(text_leave), window_events(events, window), window_events_free,
                          0);
    g_signal_connect_data(target, "drop", G_CALLBACK(text_dropped), window_events(events, window),
                          window_events_free, 0);
    gtk_widget_add_controller(GTK_WIDGET(host), GTK_EVENT_CONTROLLER(target));
}

const char *pgtk_cursor_name(pam_desktop_cursor cursor)
{
    switch (cursor) {
    case PAM_DESKTOP_CURSOR_POINTER: return "pointer";
    case PAM_DESKTOP_CURSOR_TEXT: return "text";
    case PAM_DESKTOP_CURSOR_GRAB: return "grab";
    case PAM_DESKTOP_CURSOR_GRABBING: return "grabbing";
    case PAM_DESKTOP_CURSOR_NOT_ALLOWED: return "not-allowed";
    case PAM_DESKTOP_CURSOR_CROSSHAIR: return "crosshair";
    case PAM_DESKTOP_CURSOR_WAIT: return "wait";
    case PAM_DESKTOP_CURSOR_MOVE: return "move";
    case PAM_DESKTOP_CURSOR_RESIZE_HORIZONTAL: return "ew-resize";
    case PAM_DESKTOP_CURSOR_RESIZE_VERTICAL: return "ns-resize";
    default: return NULL;
    }
}

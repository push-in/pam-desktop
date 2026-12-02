/* Global shortcuts: key combinations that reach the application while
   another one has the focus. X11 grabs the keys on the root window (a helper
   thread owns the connection); on Wayland the GlobalShortcuts portal binds
   them. Port of crates/pam-desktop-gtk/src/hotkeys.rs. */
#include "gtk_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb.h>

/* Rust `str::parse::<u32>()`: an optional `+`, then decimal digits only. */
static bool parse_u32(const char *text, uint64_t limit, uint32_t *out)
{
    if (*text == '+')
        text++;
    if (!*text)
        return false;
    uint64_t value = 0;
    for (; *text; text++) {
        if (*text < '0' || *text > '9')
            return false;
        value = value * 10 + (uint64_t)(*text - '0');
        if (value > limit)
            return false;
    }
    *out = (uint32_t)value;
    return true;
}

/* The X keysym of a W3C key name (0: none). */
uint32_t pgtk_keysym(const char *key)
{
    static const struct {
        const char *name;
        uint32_t symbol;
    } names[] = {
        {"Enter", 0xFF0D},    {"Escape", 0xFF1B},    {"Tab", 0xFF09},       {"Backspace", 0xFF08},
        {"Delete", 0xFFFF},   {"Insert", 0xFF63},    {"Home", 0xFF50},      {"End", 0xFF57},
        {"PageUp", 0xFF55},   {"PageDown", 0xFF56},  {"ArrowLeft", 0xFF51}, {"ArrowUp", 0xFF52},
        {"ArrowRight", 0xFF53}, {"ArrowDown", 0xFF54},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        if (strcmp(key, names[i].name) == 0)
            return names[i].symbol;
    uint32_t number;
    if (key[0] == 'F' && parse_u32(key + 1, UINT32_MAX, &number) && number >= 1 && number <= 24)
        return 0xFFBE + number - 1;
    /* Latin-1 keysyms are the character codes themselves. */
    if (key[0] && g_utf8_validate(key, -1, NULL) && !*g_utf8_next_char(key)) {
        gunichar character = g_utf8_get_char(key);
        if (character >= 0x20 && character <= 0xFF)
            return character;
    }
    return 0;
}

/* The name the portal knows a key by (an XKB keysym name), NULL for none. */
static char *keysym_name(const char *key)
{
    static const char *const names[][2] = {
        {"Enter", "Return"},   {"Escape", "Escape"},     {"Tab", "Tab"},           {"Backspace", "BackSpace"},
        {"Delete", "Delete"},  {"Insert", "Insert"},     {"Home", "Home"},         {"End", "End"},
        {"PageUp", "Page_Up"}, {"PageDown", "Page_Down"}, {"ArrowLeft", "Left"},   {"ArrowUp", "Up"},
        {"ArrowRight", "Right"}, {"ArrowDown", "Down"},  {" ", "space"},           {"+", "plus"},
        {"-", "minus"},        {",", "comma"},           {".", "period"},          {"/", "slash"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        if (strcmp(key, names[i][0]) == 0)
            return g_strdup(names[i][1]);
    bool single = key[0] && !key[1] && g_ascii_isalnum(key[0]);
    uint32_t number;
    bool function = key[0] == 'F' && parse_u32(key + 1, 255, &number);
    return single || function ? g_strdup(key) : NULL;
}

/* `CTRL+SHIFT+a`, the trigger syntax of the shortcuts portal (g_free). */
char *pgtk_portal_trigger(const pam_desktop_accelerator *accelerator)
{
    char *name = keysym_name(accelerator->key.ptr);
    if (!name)
        return NULL;
    GString *trigger = g_string_new(NULL);
    if (accelerator->modifiers.control)
        g_string_append(trigger, "CTRL+");
    if (accelerator->modifiers.alt)
        g_string_append(trigger, "ALT+");
    if (accelerator->modifiers.shift)
        g_string_append(trigger, "SHIFT+");
    if (accelerator->modifiers.meta)
        g_string_append(trigger, "LOGO+");
    g_string_append(trigger, name);
    g_free(name);
    return g_string_free(trigger, FALSE);
}

static uint16_t x11_modifiers(pam_desktop_modifiers modifiers)
{
    uint16_t mask = 0;
    if (modifiers.shift)
        mask |= XCB_MOD_MASK_SHIFT;
    if (modifiers.control)
        mask |= XCB_MOD_MASK_CONTROL;
    if (modifiers.alt)
        mask |= XCB_MOD_MASK_1;
    if (modifiers.meta)
        mask |= XCB_MOD_MASK_4;
    return mask;
}

/* ---- shortcut lists ------------------------------------------------------- */

typedef struct {
    char *id;
    pam_desktop_modifiers modifiers;
    char *key;
} Wanted;

static void wanted_clear(gpointer data)
{
    Wanted *wanted = data;
    g_free(wanted->id);
    g_free(wanted->key);
}

static GArray *wanted_new(void)
{
    GArray *list = g_array_new(FALSE, TRUE, sizeof(Wanted));
    g_array_set_clear_func(list, wanted_clear);
    return list;
}

static bool modifiers_eq(pam_desktop_modifiers a, pam_desktop_modifiers b)
{
    return a.shift == b.shift && a.control == b.control && a.alt == b.alt && a.meta == b.meta;
}

static bool wanted_eq(GArray *a, GArray *b)
{
    if (a->len != b->len)
        return false;
    for (guint i = 0; i < a->len; i++) {
        Wanted *x = &g_array_index(a, Wanted, i), *y = &g_array_index(b, Wanted, i);
        if (strcmp(x->id, y->id) != 0 || strcmp(x->key, y->key) != 0 || !modifiers_eq(x->modifiers, y->modifiers))
            return false;
    }
    return true;
}

static GArray *wanted_copy(GArray *source)
{
    GArray *copy = wanted_new();
    for (guint i = 0; i < source->len; i++) {
        Wanted *item = &g_array_index(source, Wanted, i);
        Wanted entry = {g_strdup(item->id), item->modifiers, g_strdup(item->key)};
        g_array_append_val(copy, entry);
    }
    return copy;
}

static pam_desktop_accelerator accelerator_of(const Wanted *wanted)
{
    return (pam_desktop_accelerator){wanted->modifiers, pgtk_str_from(wanted->key)};
}

/* ---- X11 --------------------------------------------------------------- */

typedef struct {
    pam_desktop_event_queue *queue;
    char *id;
} Pressed;

static gboolean deliver_pressed(gpointer data)
{
    Pressed *pressed = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_SHORTCUT};
    event.u.shortcut.id = pgtk_str_from(pressed->id);
    pam_desktop_event_queue_push(pressed->queue, &event);
    return G_SOURCE_REMOVE;
}

static void pressed_free(gpointer data)
{
    Pressed *pressed = data;
    g_free(pressed->id);
    g_free(pressed);
}

typedef struct {
    gint refs;
    gint stop;
    GArray *shortcuts;
    pam_desktop_event_queue *queue;
    GAsyncQueue *window; /* the wake-up window id, once */
} Listen;

static void listen_unref(Listen *listen)
{
    if (!g_atomic_int_dec_and_test(&listen->refs))
        return;
    if (listen->shortcuts)
        g_array_unref(listen->shortcuts);
    g_async_queue_unref(listen->window);
    g_free(listen);
}

typedef struct {
    uint8_t code;
    uint16_t mask;
    char *id;
} Grabbed;

/* Grabs the shortcuts on the root window and reports presses until `stop`
   is set. Runs on its own thread. Answers an error message or NULL. */
static char *x11_listen(Listen *listen)
{
    int screen_number = 0;
    xcb_connection_t *connection = xcb_connect(NULL, &screen_number);
    if (xcb_connection_has_error(connection)) {
        xcb_disconnect(connection);
        return g_strdup("could not connect to the X server");
    }
    const xcb_setup_t *setup = xcb_get_setup(connection);
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screen_number && screens.rem; i++)
        xcb_screen_next(&screens);
    if (!screens.rem) {
        xcb_disconnect(connection);
        return g_strdup("no X screen");
    }
    xcb_window_t root = screens.data->root;
    /* A window of our own receives the message that ends the wait below. */
    xcb_window_t window = xcb_generate_id(connection);
    xcb_create_window(connection, 0, window, root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, 0, 0, NULL);
    g_async_queue_push(listen->window, GUINT_TO_POINTER((guint)window + 1));

    xcb_keycode_t first = setup->min_keycode;
    uint8_t count = (uint8_t)(setup->max_keycode - setup->min_keycode + 1);
    xcb_get_keyboard_mapping_reply_t *mapping =
        xcb_get_keyboard_mapping_reply(connection, xcb_get_keyboard_mapping(connection, first, count), NULL);
    if (!mapping) {
        xcb_disconnect(connection);
        return g_strdup("no keyboard mapping");
    }
    xcb_keysym_t *symbols = xcb_get_keyboard_mapping_keysyms(mapping);
    size_t symbol_count = (size_t)xcb_get_keyboard_mapping_keysyms_length(mapping);
    size_t per_code = MAX((size_t)mapping->keysyms_per_keycode, 1);
    GArray *grabbed = g_array_new(FALSE, FALSE, sizeof(Grabbed));
    /* Caps Lock and Num Lock must not hide a shortcut. */
    static const uint16_t locks[4] = {0, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2};
    for (guint s = 0; s < listen->shortcuts->len; s++) {
        Wanted *shortcut = &g_array_index(listen->shortcuts, Wanted, s);
        uint32_t symbol = pgtk_keysym(shortcut->key);
        bool found = false;
        uint8_t code = 0;
        /* Letters are grabbed by their lower-case symbol: Shift is a modifier of the grab. */
        for (size_t index = 0; symbol && index * per_code < symbol_count && !found; index++) {
            const xcb_keysym_t *chunk = symbols + index * per_code;
            size_t len = MIN(per_code, symbol_count - index * per_code);
            if (chunk[0] == symbol || (len > 1 && chunk[1] == symbol)) {
                found = true;
                code = (uint8_t)(first + (uint8_t)index);
            }
        }
        if (!found) {
            fprintf(stderr, "[pam-desktop] the global shortcut %s names a key this keyboard does not have\n",
                    shortcut->id);
            continue;
        }
        uint16_t mask = x11_modifiers(shortcut->modifiers);
        for (int l = 0; l < 4; l++) {
            /* A combination another application holds is refused by the server. */
            xcb_generic_error_t *error = xcb_request_check(
                connection, xcb_grab_key_checked(connection, 0, root, mask | locks[l], code, XCB_GRAB_MODE_ASYNC,
                                                 XCB_GRAB_MODE_ASYNC));
            if (error) {
                free(error);
                fprintf(stderr, "[pam-desktop] the global shortcut %s is taken by another application\n",
                        shortcut->id);
                break;
            }
        }
        Grabbed entry = {code, mask, shortcut->id};
        g_array_append_val(grabbed, entry);
    }
    free(mapping);
    xcb_flush(connection);
    uint16_t relevant = XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4;
    char *failure = NULL;
    while (!g_atomic_int_get(&listen->stop)) {
        /* Anything else (the message `stop` sends included) only re-checks the flag. */
        xcb_generic_event_t *event = xcb_wait_for_event(connection);
        if (!event) {
            failure = g_strdup("the X connection was lost");
            break;
        }
        if ((event->response_type & 0x7F) == XCB_KEY_PRESS) {
            xcb_key_press_event_t *press = (xcb_key_press_event_t *)event;
            uint16_t state = press->state & relevant;
            for (guint i = 0; i < grabbed->len; i++) {
                Grabbed *entry = &g_array_index(grabbed, Grabbed, i);
                if (entry->code == press->detail && entry->mask == state) {
                    Pressed *pressed = g_new0(Pressed, 1);
                    pressed->queue = listen->queue;
                    pressed->id = g_strdup(entry->id);
                    g_main_context_invoke_full(NULL, G_PRIORITY_DEFAULT, deliver_pressed, pressed, pressed_free);
                    break;
                }
            }
        }
        free(event);
    }
    g_array_unref(grabbed);
    /* Closing the connection releases every grab. */
    xcb_disconnect(connection);
    return failure;
}

static gpointer x11_thread(gpointer data)
{
    Listen *listen = data;
    char *error = x11_listen(listen);
    if (error) {
        fprintf(stderr, "[pam-desktop] global shortcuts stopped: %s\n", error);
        g_free(error);
    }
    listen_unref(listen);
    return NULL;
}

typedef struct {
    Listen *listen;
    bool has_window;
    uint32_t window;
} X11Listener;

static void x11_stop(X11Listener *listener)
{
    g_atomic_int_set(&listener->listen->stop, 1);
    /* Wake the thread out of its wait with a message to its own window. */
    if (listener->has_window) {
        xcb_connection_t *connection = xcb_connect(NULL, NULL);
        if (!xcb_connection_has_error(connection)) {
            xcb_client_message_event_t event;
            memset(&event, 0, sizeof event);
            event.response_type = XCB_CLIENT_MESSAGE;
            event.format = 32;
            event.window = listener->window;
            event.type = XCB_ATOM_STRING;
            xcb_send_event(connection, 0, listener->window, XCB_EVENT_MASK_NO_EVENT, (const char *)&event);
            xcb_flush(connection);
        }
        xcb_disconnect(connection);
    }
    listen_unref(listener->listen);
    g_free(listener);
}

/* ---- the portal ------------------------------------------------------------- */

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define SHORTCUTS "org.freedesktop.portal.GlobalShortcuts"

typedef struct {
    GDBusConnection *connection;
    guint subscriptions[2];
    char *session;
    char *token;
    GArray *bindings; /* Wanted with a trigger in `key` */
    pam_desktop_event_queue *events;
} PortalSession;

static void activated(GDBusConnection *connection, const char *sender, const char *path, const char *interface,
                      const char *signal, GVariant *parameters, gpointer data)
{
    PortalSession *portal = data;
    if (g_variant_n_children(parameters) < 2)
        return;
    GVariant *id = g_variant_get_child_value(parameters, 1);
    if (g_variant_is_of_type(id, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(id, G_VARIANT_TYPE_OBJECT_PATH) ||
        g_variant_is_of_type(id, G_VARIANT_TYPE_SIGNATURE)) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_SHORTCUT};
        event.u.shortcut.id = pgtk_str_from(g_variant_get_string(id, NULL));
        pam_desktop_event_queue_push(portal->events, &event);
    }
    g_variant_unref(id);
}

static void call_reported(GObject *source, GAsyncResult *result, gpointer data)
{
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply)
        g_variant_unref(reply);
    if (error) {
        if (data)
            fprintf(stderr, (const char *)data, error->message);
        g_error_free(error);
    }
}

static void responded(GDBusConnection *connection, const char *sender, const char *path, const char *interface,
                      const char *signal, GVariant *parameters, gpointer data)
{
    PortalSession *portal = data;
    if (portal->session)
        return;
    GVariant *results = g_variant_n_children(parameters) > 1 ? g_variant_get_child_value(parameters, 1) : NULL;
    GVariantDict *dict = g_variant_dict_new(results);
    GVariant *handle = g_variant_dict_lookup_value(dict, "session_handle", NULL);
    g_variant_dict_unref(dict);
    if (results)
        g_variant_unref(results);
    bool textual = handle && (g_variant_is_of_type(handle, G_VARIANT_TYPE_STRING) ||
                              g_variant_is_of_type(handle, G_VARIANT_TYPE_OBJECT_PATH) ||
                              g_variant_is_of_type(handle, G_VARIANT_TYPE_SIGNATURE));
    if (!textual) {
        if (handle)
            g_variant_unref(handle);
        fprintf(stderr, "[pam-desktop] the desktop refused a global shortcuts session\n");
        return;
    }
    portal->session = g_strdup(g_variant_get_string(handle, NULL));
    g_variant_unref(handle);
    GVariantBuilder list;
    g_variant_builder_init(&list, G_VARIANT_TYPE("a(sa{sv})"));
    for (guint i = 0; i < portal->bindings->len; i++) {
        Wanted *binding = &g_array_index(portal->bindings, Wanted, i);
        GVariantDict *options = g_variant_dict_new(NULL);
        g_variant_dict_insert_value(options, "description", g_variant_new_string(binding->id));
        g_variant_dict_insert_value(options, "preferred_trigger", g_variant_new_string(binding->key));
        g_variant_builder_add(&list, "(s@a{sv})", binding->id, g_variant_dict_end(options));
        g_variant_dict_unref(options);
    }
    GVariantDict *options = g_variant_dict_new(NULL);
    char *token = g_strdup_printf("%sb", portal->token);
    g_variant_dict_insert_value(options, "handle_token", g_variant_new_string(token));
    g_free(token);
    if (!g_variant_is_object_path(portal->session)) {
        g_variant_builder_clear(&list);
        g_variant_dict_unref(options);
        return;
    }
    GVariant *arguments = g_variant_new("(o@a(sa{sv})s@a{sv})", portal->session, g_variant_builder_end(&list), "",
                                        g_variant_dict_end(options));
    g_variant_dict_unref(options);
    g_dbus_connection_call(portal->connection, PORTAL, PORTAL_PATH, SHORTCUTS, "BindShortcuts", arguments, NULL,
                           G_DBUS_CALL_FLAGS_NONE, -1, NULL, call_reported,
                           "[pam-desktop] global shortcuts could not be bound: %s\n");
}

/* Opens a session and binds `shortcuts` once it exists. */
static PortalSession *portal_start(GArray *shortcuts, pam_desktop_event_queue *events)
{
    GDBusConnection *connection = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!connection)
        return NULL;
    const char *unique = g_dbus_connection_get_unique_name(connection);
    if (!unique) {
        g_object_unref(connection);
        return NULL;
    }
    while (*unique == ':')
        unique++;
    char *sender = g_strdup(unique);
    g_strdelimit(sender, ".", '_');
    PortalSession *portal = g_new0(PortalSession, 1);
    portal->connection = connection;
    portal->events = events;
    portal->token = g_strdup_printf("pam%d", (int)getpid());
    char *request_path = g_strdup_printf("%s/request/%s/%s", PORTAL_PATH, sender, portal->token);
    g_free(sender);
    /* `Activated(session, shortcut id, timestamp, options)`. */
    portal->subscriptions[0] = g_dbus_connection_signal_subscribe(
        connection, PORTAL, SHORTCUTS, "Activated", PORTAL_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, activated, portal, NULL);
    /* The answer to `CreateSession` carries the session handle: bind then. */
    portal->bindings = wanted_new();
    for (guint i = 0; i < shortcuts->len; i++) {
        Wanted *shortcut = &g_array_index(shortcuts, Wanted, i);
        pam_desktop_accelerator accelerator = accelerator_of(shortcut);
        char *trigger = pgtk_portal_trigger(&accelerator);
        if (!trigger)
            continue;
        Wanted binding = {g_strdup(shortcut->id), shortcut->modifiers, trigger};
        g_array_append_val(portal->bindings, binding);
    }
    portal->subscriptions[1] =
        g_dbus_connection_signal_subscribe(connection, PORTAL, "org.freedesktop.portal.Request", "Response",
                                           request_path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, responded, portal, NULL);
    g_free(request_path);
    GVariantDict *options = g_variant_dict_new(NULL);
    g_variant_dict_insert_value(options, "handle_token", g_variant_new_string(portal->token));
    char *session_token = g_strdup_printf("%ss", portal->token);
    g_variant_dict_insert_value(options, "session_handle_token", g_variant_new_string(session_token));
    g_free(session_token);
    g_dbus_connection_call(connection, PORTAL, PORTAL_PATH, SHORTCUTS, "CreateSession",
                           g_variant_new("(@a{sv})", g_variant_dict_end(options)), NULL, G_DBUS_CALL_FLAGS_NONE, -1,
                           NULL, call_reported, "[pam-desktop] global shortcuts are unavailable on this desktop: %s\n");
    g_variant_dict_unref(options);
    return portal;
}

static void portal_free(PortalSession *portal, bool close)
{
    for (int i = 0; i < 2; i++)
        g_dbus_connection_signal_unsubscribe(portal->connection, portal->subscriptions[i]);
    if (close && portal->session)
        g_dbus_connection_call(portal->connection, PORTAL, portal->session, "org.freedesktop.portal.Session", "Close",
                               NULL, NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, call_reported, NULL);
    g_object_unref(portal->connection);
    g_free(portal->session);
    g_free(portal->token);
    g_array_unref(portal->bindings);
    g_free(portal);
}

/* ---- Hotkeys ------------------------------------------------------------------ */

struct PgtkHotkeys {
    pam_desktop_event_queue *events;
    X11Listener *x11;
    PortalSession *portal;
    GArray *current;
};

PgtkHotkeys *pgtk_hotkeys_new(pam_desktop_event_queue *events)
{
    PgtkHotkeys *hotkeys = g_new0(PgtkHotkeys, 1);
    hotkeys->events = events;
    hotkeys->current = wanted_new();
    return hotkeys;
}

/* Replaces the global shortcuts of the application. */
void pgtk_hotkeys_set(PgtkHotkeys *hotkeys, const pam_desktop_shortcut *shortcuts, size_t count)
{
    GArray *wanted = wanted_new();
    for (size_t i = 0; i < count; i++) {
        if (!shortcuts[i].global)
            continue;
        Wanted entry = {g_strndup(shortcuts[i].id.ptr, shortcuts[i].id.len), shortcuts[i].accelerator.modifiers,
                        g_strndup(shortcuts[i].accelerator.key.ptr, shortcuts[i].accelerator.key.len)};
        g_array_append_val(wanted, entry);
    }
    if (wanted_eq(wanted, hotkeys->current)) {
        g_array_unref(wanted);
        return;
    }
    g_array_unref(hotkeys->current);
    hotkeys->current = wanted_copy(wanted);
    if (hotkeys->x11) {
        x11_stop(hotkeys->x11);
        hotkeys->x11 = NULL;
    }
    if (hotkeys->portal) {
        portal_free(hotkeys->portal, true);
        hotkeys->portal = NULL;
    }
    if (wanted->len == 0) {
        g_array_unref(wanted);
        return;
    }
    GdkDisplay *display = gdk_display_get_default();
    bool x11 = display && g_str_has_prefix(G_OBJECT_TYPE_NAME(display), "GdkX11");
    if (x11) {
        Listen *listen = g_new0(Listen, 1);
        listen->refs = 2;
        listen->shortcuts = wanted;
        listen->queue = hotkeys->events;
        listen->window = g_async_queue_new();
        g_async_queue_ref(listen->window);
        GAsyncQueue *window_queue = listen->window;
        GError *error = NULL;
        GThread *thread = g_thread_try_new("pam-hotkeys", x11_thread, listen, &error);
        if (thread) {
            g_thread_unref(thread);
            X11Listener *listener = g_new0(X11Listener, 1);
            listener->listen = listen;
            /* The thread reports its wake-up window as soon as it connects. */
            gpointer window = g_async_queue_timeout_pop(window_queue, 2 * G_USEC_PER_SEC);
            listener->has_window = window != NULL;
            listener->window = window ? GPOINTER_TO_UINT(window) - 1 : 0;
            hotkeys->x11 = listener;
        } else {
            g_error_free(error);
            listen_unref(listen);
            listen_unref(listen);
        }
        g_async_queue_unref(window_queue);
    } else {
        hotkeys->portal = portal_start(wanted, hotkeys->events);
        g_array_unref(wanted);
    }
}

void pgtk_hotkeys_free(PgtkHotkeys *hotkeys)
{
    if (!hotkeys)
        return;
    if (hotkeys->x11)
        x11_stop(hotkeys->x11);
    /* Dropping the portal session unsubscribes without closing it. */
    if (hotkeys->portal)
        portal_free(hotkeys->portal, false);
    g_array_unref(hotkeys->current);
    g_free(hotkeys);
}

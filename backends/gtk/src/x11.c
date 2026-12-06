/* Window placement and stacking on X11. Port of
   crates/pam-desktop-gtk/src/x11.rs: x11rb is replaced by libxcb loaded with
   dlopen (X11 only, as before; nothing is loaded on Wayland). */
#include "gtk_backend.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <xcb/xcb.h>

static struct {
    bool tried, ok;
    xcb_connection_t *(*connect)(const char *, int *);
    void (*disconnect)(xcb_connection_t *);
    int (*connection_has_error)(xcb_connection_t *);
    const struct xcb_setup_t *(*get_setup)(xcb_connection_t *);
    xcb_screen_iterator_t (*setup_roots_iterator)(const xcb_setup_t *);
    void (*screen_next)(xcb_screen_iterator_t *);
    xcb_intern_atom_cookie_t (*intern_atom)(xcb_connection_t *, uint8_t, uint16_t, const char *);
    xcb_intern_atom_reply_t *(*intern_atom_reply)(xcb_connection_t *, xcb_intern_atom_cookie_t,
                                                  xcb_generic_error_t **);
    xcb_get_geometry_cookie_t (*get_geometry)(xcb_connection_t *, xcb_drawable_t);
    xcb_get_geometry_reply_t *(*get_geometry_reply)(xcb_connection_t *, xcb_get_geometry_cookie_t,
                                                    xcb_generic_error_t **);
    xcb_get_property_cookie_t (*get_property)(xcb_connection_t *, uint8_t, xcb_window_t, xcb_atom_t,
                                              xcb_atom_t, uint32_t, uint32_t);
    xcb_get_property_reply_t *(*get_property_reply)(xcb_connection_t *, xcb_get_property_cookie_t,
                                                    xcb_generic_error_t **);
    void *(*get_property_value)(const xcb_get_property_reply_t *);
    int (*get_property_value_length)(const xcb_get_property_reply_t *);
    xcb_void_cookie_t (*configure_window)(xcb_connection_t *, xcb_window_t, uint16_t, const void *);
    xcb_void_cookie_t (*send_event)(xcb_connection_t *, uint8_t, xcb_window_t, uint32_t, const char *);
    xcb_void_cookie_t (*change_property)(xcb_connection_t *, uint8_t, xcb_window_t, xcb_atom_t,
                                         xcb_atom_t, uint8_t, uint32_t, const void *);
    xcb_get_selection_owner_cookie_t (*get_selection_owner)(xcb_connection_t *, xcb_atom_t);
    xcb_get_selection_owner_reply_t *(*get_selection_owner_reply)(
        xcb_connection_t *, xcb_get_selection_owner_cookie_t, xcb_generic_error_t **);
    int (*flush)(xcb_connection_t *);
} xcb;

static bool load_xcb(void)
{
    if (xcb.tried)
        return xcb.ok;
    xcb.tried = true;
    void *library = dlopen("libxcb.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library)
        return false;
#define LOAD(field, name)                                   \
    do {                                                    \
        *(void **)(&xcb.field) = dlsym(library, name);      \
        if (!xcb.field)                                     \
            return false;                                   \
    } while (0)
    LOAD(connect, "xcb_connect");
    LOAD(disconnect, "xcb_disconnect");
    LOAD(connection_has_error, "xcb_connection_has_error");
    LOAD(get_setup, "xcb_get_setup");
    LOAD(setup_roots_iterator, "xcb_setup_roots_iterator");
    LOAD(screen_next, "xcb_screen_next");
    LOAD(intern_atom, "xcb_intern_atom");
    LOAD(intern_atom_reply, "xcb_intern_atom_reply");
    LOAD(get_geometry, "xcb_get_geometry");
    LOAD(get_geometry_reply, "xcb_get_geometry_reply");
    LOAD(get_property, "xcb_get_property");
    LOAD(get_property_reply, "xcb_get_property_reply");
    LOAD(get_property_value, "xcb_get_property_value");
    LOAD(get_property_value_length, "xcb_get_property_value_length");
    LOAD(configure_window, "xcb_configure_window");
    LOAD(send_event, "xcb_send_event");
    LOAD(change_property, "xcb_change_property");
    LOAD(get_selection_owner, "xcb_get_selection_owner");
    LOAD(get_selection_owner_reply, "xcb_get_selection_owner_reply");
    LOAD(flush, "xcb_flush");
#undef LOAD
    xcb.ok = true;
    return true;
}

/* The X window of a GTK surface; 0 on Wayland and before realization. */
static uint32_t xid(GdkSurface *surface)
{
    GType x11 = g_type_from_name("GdkX11Surface");
    if (!x11 || !g_type_is_a(G_OBJECT_TYPE(surface), x11))
        return 0;
    unsigned long (*get)(void *) = NULL;
    *(void **)(&get) = dlsym(RTLD_DEFAULT, "gdk_x11_surface_get_xid");
    if (!get)
        return 0;
    unsigned long id = get(surface);
    return id > UINT32_MAX ? 0 : (uint32_t)id;
}

/* A connection to the display of the surface and its screen's root. */
static xcb_connection_t *open_display(const char *name, int *screen_out, uint32_t *root)
{
    if (!load_xcb())
        return NULL;
    int screen = 0;
    xcb_connection_t *connection = xcb.connect(name, &screen);
    if (!connection)
        return NULL;
    if (xcb.connection_has_error(connection)) {
        xcb.disconnect(connection);
        return NULL;
    }
    if (root) {
        xcb_screen_iterator_t roots = xcb.setup_roots_iterator(xcb.get_setup(connection));
        for (int i = 0; i < screen && roots.rem; i++)
            xcb.screen_next(&roots);
        if (!roots.rem) {
            xcb.disconnect(connection);
            return NULL;
        }
        *root = roots.data->root;
    }
    if (screen_out)
        *screen_out = screen;
    return connection;
}

static uint32_t atom(xcb_connection_t *connection, const char *name)
{
    xcb_intern_atom_reply_t *reply = xcb.intern_atom_reply(
        connection, xcb.intern_atom(connection, 0, (uint16_t)strlen(name), name), NULL);
    if (!reply)
        return 0;
    uint32_t value = reply->atom;
    free(reply);
    return value;
}

/* Up to `max` CARDINAL/ATOM values of a 32-bit property; the count. */
static size_t property32(xcb_connection_t *connection, uint32_t window, uint32_t property,
                         uint32_t type, uint32_t length, uint32_t *out, size_t max, bool *ok)
{
    xcb_get_property_reply_t *reply = xcb.get_property_reply(
        connection, xcb.get_property(connection, 0, window, property, type, 0, length), NULL);
    *ok = reply != NULL;
    if (!reply)
        return 0;
    size_t count = 0;
    if (reply->format == 32) {
        int bytes = xcb.get_property_value_length(reply);
        const uint32_t *values = xcb.get_property_value(reply);
        for (int i = 0; i < bytes / 4 && count < max; i++)
            out[count++] = values[i];
    }
    free(reply);
    return count;
}

bool pgtk_x11_center(GtkWindow *window)
{
    if (gtk_window_is_maximized(window) || gtk_window_is_fullscreen(window))
        return false;
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
    if (!surface)
        return false;
    uint32_t id = xid(surface);
    if (!id)
        return false;
    GdkDisplay *display = gdk_surface_get_display(surface);
    xcb_connection_t *connection = open_display(gdk_display_get_name(display), NULL, NULL);
    if (!connection)
        return false;
    bool done = false;
    int scale = MAX(gdk_surface_get_scale_factor(surface), 1);
    GdkMonitor *monitor = gdk_display_get_monitor_at_surface(display, surface);
    xcb_get_geometry_reply_t *size = NULL;
    if (monitor)
        size = xcb.get_geometry_reply(connection, xcb.get_geometry(connection, id), NULL);
    if (monitor && size) {
        GdkRectangle area;
        gdk_monitor_get_geometry(monitor, &area);
        uint32_t frame[4] = {0, 0, 0, 0};
        size_t frame_len = 0;
        uint32_t extents = atom(connection, "_NET_FRAME_EXTENTS");
        if (extents) {
            bool ok;
            frame_len = property32(connection, id, extents, XCB_ATOM_CARDINAL, 4, frame, 4, &ok);
        }
#define EXTENT(i) ((size_t)(i) < frame_len ? (int32_t)frame[i] : 0)
        int32_t width = (int32_t)size->width + EXTENT(0) + EXTENT(1);
        int32_t height = (int32_t)size->height + EXTENT(2) + EXTENT(3);
#undef EXTENT
        int32_t x = area.x * scale + (area.width * scale - width) / 2;
        int32_t y = area.y * scale + (area.height * scale - height) / 2;
        uint32_t values[2] = {(uint32_t)x, (uint32_t)y};
        xcb.configure_window(connection, id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, values);
        done = xcb.flush(connection) > 0;
    }
    free(size);
    xcb.disconnect(connection);
    return done;
}

static bool apply_above(GtkWindow *window, bool enabled)
{
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(window));
    if (!surface)
        return false;
    uint32_t id = xid(surface);
    if (!id)
        return false;
    uint32_t root = 0;
    xcb_connection_t *connection =
        open_display(gdk_display_get_name(gdk_surface_get_display(surface)), NULL, &root);
    if (!connection)
        return false;
    bool done = false;
    uint32_t state = atom(connection, "_NET_WM_STATE");
    uint32_t above = state ? atom(connection, "_NET_WM_STATE_ABOVE") : 0;
    if (state && above) {
        if (gtk_widget_get_mapped(GTK_WIDGET(window))) {
            xcb_client_message_event_t message;
            memset(&message, 0, sizeof message);
            message.response_type = XCB_CLIENT_MESSAGE;
            message.format = 32;
            message.window = id;
            message.type = state;
            message.data.data32[0] = enabled ? 1 : 0;
            message.data.data32[1] = above;
            message.data.data32[2] = 0;
            message.data.data32[3] = 1;
            message.data.data32[4] = 0;
            xcb.send_event(connection, 0, root,
                           XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                           (const char *)&message);
            done = xcb.flush(connection) > 0;
        } else {
            uint32_t states[65];
            bool ok;
            size_t count = property32(connection, id, state, XCB_ATOM_ATOM, 64, states, 64, &ok);
            if (ok) {
                size_t kept = 0;
                for (size_t i = 0; i < count; i++)
                    if (states[i] != above)
                        states[kept++] = states[i];
                if (enabled)
                    states[kept++] = above;
                xcb.change_property(connection, XCB_PROP_MODE_REPLACE, id, state, XCB_ATOM_ATOM, 32,
                                    (uint32_t)kept, states);
                done = xcb.flush(connection) > 0;
            }
        }
    }
    xcb.disconnect(connection);
    return done;
}

#define ABOVE "pam-desktop-always-on-top"

static gboolean reapply_above(gpointer data)
{
    GWeakRef *weak = data;
    GtkWindow *window = g_weak_ref_get(weak);
    g_weak_ref_clear(weak);
    g_free(weak);
    if (!window)
        return G_SOURCE_REMOVE;
    if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(window), ABOVE)) == 2)
        apply_above(window, true);
    g_object_unref(window);
    return G_SOURCE_REMOVE;
}

static void mapped(GtkWidget *window, gpointer data)
{
    (void)data;
    GWeakRef *weak = g_new0(GWeakRef, 1);
    g_weak_ref_init(weak, window);
    g_timeout_add(60, reapply_above, weak);
}

void pgtk_x11_set_always_on_top(GtkWindow *window, bool enabled)
{
    /* 0 = never set, 1 = false, 2 = true (the Rust `Cell<bool>`). */
    int wanted = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(window), ABOVE));
    g_object_set_data(G_OBJECT(window), ABOVE, GINT_TO_POINTER(enabled ? 2 : 1));
    if (wanted == 0)
        g_signal_connect(window, "map", G_CALLBACK(mapped), NULL);
    apply_above(window, enabled);
}

int pgtk_x11_xsettings_managed(GdkDisplay *display)
{
    GType x11 = g_type_from_name("GdkX11Display");
    if (!x11 || !g_type_is_a(G_OBJECT_TYPE(display), x11))
        return -1;
    int screen = 0;
    xcb_connection_t *connection = open_display(gdk_display_get_name(display), &screen, NULL);
    if (!connection)
        return -1;
    char name[32];
    snprintf(name, sizeof name, "_XSETTINGS_S%d", screen);
    int managed = -1;
    uint32_t selection = atom(connection, name);
    if (selection) {
        xcb_get_selection_owner_reply_t *reply = xcb.get_selection_owner_reply(
            connection, xcb.get_selection_owner(connection, selection), NULL);
        if (reply) {
            managed = reply->owner != XCB_NONE;
            free(reply);
        }
    }
    xcb.disconnect(connection);
    return managed;
}

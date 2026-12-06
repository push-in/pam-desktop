/* What the desktop says about appearance, text size and motion, and the
   changes of each while the application runs. Port of
   crates/pam-desktop-gtk/src/system.rs. */
#include "gtk_backend.h"

#include <stdlib.h>
#include <string.h>

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define SETTINGS "org.freedesktop.portal.Settings"
#define APPEARANCE "org.freedesktop.appearance"
#define COLOR_SCHEME "color-scheme"

/* GTK_USE_PORTAL=0 keeps the application away from the portal. */
static bool portal_allowed(void)
{
    const char *value = getenv("GTK_USE_PORTAL");
    return !value || strcmp(value, "0") != 0;
}

/* The number inside any nesting of variants (takes `value`). */
bool pgtk_unwrap_number(GVariant *value, uint32_t *out)
{
    g_variant_ref_sink(value);
    for (int i = 0; i < 4; i++) {
        if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32)) {
            *out = g_variant_get_uint32(value);
            g_variant_unref(value);
            return true;
        }
        /* A boxed value and a tuple of one are both containers of one child. */
        if (!g_variant_is_container(value) || g_variant_n_children(value) != 1) {
            g_variant_unref(value);
            return false;
        }
        GVariant *child = g_variant_get_child_value(value, 0);
        g_variant_unref(value);
        value = child;
    }
    g_variant_unref(value);
    return false;
}

/* 1 prefers dark, 2 prefers light, 0 no preference (PAM_DESKTOP_UNSET). */
int8_t pgtk_scheme_is_dark(uint32_t scheme)
{
    return scheme == 1 ? 1 : scheme == 2 ? 0 : PAM_DESKTOP_UNSET;
}

static int8_t portal_prefers_dark(void)
{
    if (!portal_allowed())
        return PAM_DESKTOP_UNSET;
    GDBusConnection *connection = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!connection)
        return PAM_DESKTOP_UNSET;
    /* `ReadOne` replaced `Read` in version 2 of the interface. */
    static const char *methods[2] = {"ReadOne", "Read"};
    GVariant *reply = NULL;
    for (int i = 0; i < 2 && !reply; i++)
        reply = g_dbus_connection_call_sync(connection, PORTAL, PORTAL_PATH, SETTINGS, methods[i],
                                            g_variant_new("(ss)", APPEARANCE, COLOR_SCHEME), NULL,
                                            G_DBUS_CALL_FLAGS_NO_AUTO_START, 250, NULL, NULL);
    g_object_unref(connection);
    uint32_t scheme;
    if (!reply || !pgtk_unwrap_number(reply, &scheme))
        return PAM_DESKTOP_UNSET;
    return pgtk_scheme_is_dark(scheme);
}

static bool theme_is_dark(GtkSettings *settings)
{
    char *name = NULL;
    g_object_get(settings, "gtk-theme-name", &name, NULL);
    if (!name)
        return false;
    char *lower = g_utf8_strdown(name, -1);
    bool dark = strstr(lower, "dark") != NULL;
    g_free(lower);
    g_free(name);
    return dark;
}

bool pgtk_prefers_dark(bool forced)
{
    int8_t portal = portal_prefers_dark();
    if (portal != PAM_DESKTOP_UNSET)
        return portal == 1;
    GtkSettings *settings = gtk_settings_get_default();
    if (!settings)
        return false;
    gboolean prefer = FALSE;
    g_object_get(settings, "gtk-application-prefer-dark-theme", &prefer, NULL);
    return theme_is_dark(settings) || (!forced && prefer);
}

/* GNOME's text scaling factor, published through the Xft DPI. */
float pgtk_font_scale(void)
{
    GtkSettings *settings = gtk_settings_get_default();
    int dpi = 0;
    if (settings)
        g_object_get(settings, "gtk-xft-dpi", &dpi, NULL);
    if (dpi <= 0)
        return 1.0f;
    return pgtk_clampf((float)dpi / 1024.0f / 96.0f, 0.5f, 4.0f);
}

bool pgtk_reduced_motion(void)
{
    GtkSettings *settings = gtk_settings_get_default();
    if (!settings)
        return false;
    gboolean animations = TRUE;
    g_object_get(settings, "gtk-enable-animations", &animations, NULL);
    return !animations;
}

struct PgtkSystemWatch {
    pam_desktop_event_queue *events;
    GDBusConnection *connection;
    guint subscription;
    GtkSettings *settings;
    gulong handlers[3];
    int handler_count;
};

static void setting_changed(GDBusConnection *connection, const char *sender, const char *path, const char *interface,
                            const char *signal, GVariant *parameters, gpointer data)
{
    PgtkSystemWatch *watch = data;
    /* `SettingChanged(namespace, key, value)`. */
    GVariant *key = g_variant_get_child_value(parameters, 1);
    bool scheme = g_variant_is_of_type(key, G_VARIANT_TYPE_STRING) &&
                  strcmp(g_variant_get_string(key, NULL), COLOR_SCHEME) == 0;
    g_variant_unref(key);
    if (!scheme)
        return;
    uint32_t number;
    int8_t dark = PAM_DESKTOP_UNSET;
    if (pgtk_unwrap_number(g_variant_get_child_value(parameters, 2), &number))
        dark = pgtk_scheme_is_dark(number);
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_APPEARANCE_CHANGED};
    event.u.appearance_changed.dark = dark != PAM_DESKTOP_UNSET ? dark == 1 : pgtk_prefers_dark(true);
    pam_desktop_event_queue_push(watch->events, &event);
}

static void metrics_changed(GObject *object, GParamSpec *pspec, gpointer data)
{
    PgtkSystemWatch *watch = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_METRICS_CHANGED};
    pam_desktop_event_queue_push(watch->events, &event);
}

static void theme_changed(GObject *object, GParamSpec *pspec, gpointer data)
{
    PgtkSystemWatch *watch = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_APPEARANCE_CHANGED};
    event.u.appearance_changed.dark = theme_is_dark(GTK_SETTINGS(object));
    pam_desktop_event_queue_push(watch->events, &event);
}

/* Reports the changes of the desktop settings for as long as it lives. */
PgtkSystemWatch *pgtk_system_watch_new(pam_desktop_event_queue *events)
{
    PgtkSystemWatch *watch = g_new0(PgtkSystemWatch, 1);
    watch->events = events;
    if (portal_allowed())
        watch->connection = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (watch->connection)
        watch->subscription = g_dbus_connection_signal_subscribe(
            watch->connection, PORTAL, SETTINGS, "SettingChanged", PORTAL_PATH, APPEARANCE, G_DBUS_SIGNAL_FLAGS_NONE,
            setting_changed, watch, NULL);
    GtkSettings *settings = gtk_settings_get_default();
    if (settings) {
        watch->settings = g_object_ref(settings);
        watch->handlers[watch->handler_count++] =
            g_signal_connect(settings, "notify::gtk-xft-dpi", G_CALLBACK(metrics_changed), watch);
        watch->handlers[watch->handler_count++] =
            g_signal_connect(settings, "notify::gtk-enable-animations", G_CALLBACK(metrics_changed), watch);
        /* Without a portal the theme is all that tells light from dark. */
        if (!watch->connection)
            watch->handlers[watch->handler_count++] =
                g_signal_connect(settings, "notify::gtk-theme-name", G_CALLBACK(theme_changed), watch);
    }
    return watch;
}

void pgtk_system_watch_free(PgtkSystemWatch *watch)
{
    if (!watch)
        return;
    if (watch->settings) {
        for (int i = 0; i < watch->handler_count; i++)
            g_signal_handler_disconnect(watch->settings, watch->handlers[i]);
        g_object_unref(watch->settings);
    }
    if (watch->connection) {
        g_dbus_connection_signal_unsubscribe(watch->connection, watch->subscription);
        g_object_unref(watch->connection);
    }
    g_free(watch);
}

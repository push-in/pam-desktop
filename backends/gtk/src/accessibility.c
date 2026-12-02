/* Maps the core's accessibility description to GTK's accessible API (AT-SPI
   on Linux). Port of crates/pam-desktop-gtk/src/accessibility.rs. */
#include "gtk_backend.h"

#include <string.h>

/* GTK_ACCESSIBLE_ROLE_TOGGLE_BUTTON, new in GTK 4.10. */
#define TOGGLE_BUTTON 78

static void update_property(GtkWidget *widget, GtkAccessibleProperty property, GValue *value)
{
    gtk_accessible_update_property_value(GTK_ACCESSIBLE(widget), 1, &property, value);
    g_value_unset(value);
}

static void update_string(GtkWidget *widget, GtkAccessibleProperty property, const char *text)
{
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_value_set_string(&value, text);
    update_property(widget, property, &value);
}

static void update_state_int(GtkWidget *widget, GtkAccessibleState state, int number)
{
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_INT);
    g_value_set_int(&value, number);
    gtk_accessible_update_state_value(GTK_ACCESSIBLE(widget), 1, &state, &value);
    g_value_unset(&value);
}

static GtkAccessibleRole role(pam_desktop_role role, bool hidden)
{
    if (hidden)
        return GTK_ACCESSIBLE_ROLE_PRESENTATION;
    switch (role) {
    case PAM_DESKTOP_ROLE_BUTTON: return GTK_ACCESSIBLE_ROLE_BUTTON;
    case PAM_DESKTOP_ROLE_TEXT_INPUT: return GTK_ACCESSIBLE_ROLE_TEXT_BOX;
    case PAM_DESKTOP_ROLE_IMAGE: return GTK_ACCESSIBLE_ROLE_IMG;
    case PAM_DESKTOP_ROLE_SWITCH: return GTK_ACCESSIBLE_ROLE_SWITCH;
    case PAM_DESKTOP_ROLE_SLIDER: return GTK_ACCESSIBLE_ROLE_SLIDER;
    case PAM_DESKTOP_ROLE_ALERT: return GTK_ACCESSIBLE_ROLE_ALERT;
    case PAM_DESKTOP_ROLE_CHECKBOX: return GTK_ACCESSIBLE_ROLE_CHECKBOX;
    case PAM_DESKTOP_ROLE_COMBO_BOX: return GTK_ACCESSIBLE_ROLE_COMBO_BOX;
    case PAM_DESKTOP_ROLE_HEADING: return GTK_ACCESSIBLE_ROLE_HEADING;
    case PAM_DESKTOP_ROLE_LINK: return GTK_ACCESSIBLE_ROLE_LINK;
    case PAM_DESKTOP_ROLE_MENU: return GTK_ACCESSIBLE_ROLE_MENU;
    case PAM_DESKTOP_ROLE_MENU_BAR: return GTK_ACCESSIBLE_ROLE_MENU_BAR;
    case PAM_DESKTOP_ROLE_MENU_ITEM: return GTK_ACCESSIBLE_ROLE_MENU_ITEM;
    case PAM_DESKTOP_ROLE_PROGRESS_BAR: return GTK_ACCESSIBLE_ROLE_PROGRESS_BAR;
    case PAM_DESKTOP_ROLE_RADIO: return GTK_ACCESSIBLE_ROLE_RADIO;
    case PAM_DESKTOP_ROLE_RADIO_GROUP: return GTK_ACCESSIBLE_ROLE_RADIO_GROUP;
    case PAM_DESKTOP_ROLE_SCROLL_BAR: return GTK_ACCESSIBLE_ROLE_SCROLLBAR;
    case PAM_DESKTOP_ROLE_SEARCH: return GTK_ACCESSIBLE_ROLE_SEARCH_BOX;
    case PAM_DESKTOP_ROLE_SPIN_BUTTON: return GTK_ACCESSIBLE_ROLE_SPIN_BUTTON;
    case PAM_DESKTOP_ROLE_SUMMARY: return GTK_ACCESSIBLE_ROLE_NOTE;
    case PAM_DESKTOP_ROLE_TAB: return GTK_ACCESSIBLE_ROLE_TAB;
    case PAM_DESKTOP_ROLE_TAB_LIST: return GTK_ACCESSIBLE_ROLE_TAB_LIST;
    case PAM_DESKTOP_ROLE_TEXT: return GTK_ACCESSIBLE_ROLE_LABEL;
    case PAM_DESKTOP_ROLE_TIMER: return GTK_ACCESSIBLE_ROLE_TIMER;
    /* GTK before 4.10 has no toggle button role. */
    case PAM_DESKTOP_ROLE_TOGGLE_BUTTON:
        return gtk_check_version(4, 10, 0) == NULL ? (GtkAccessibleRole)TOGGLE_BUTTON : GTK_ACCESSIBLE_ROLE_BUTTON;
    case PAM_DESKTOP_ROLE_TOOLBAR: return GTK_ACCESSIBLE_ROLE_TOOLBAR;
    case PAM_DESKTOP_ROLE_GRID: return GTK_ACCESSIBLE_ROLE_GRID;
    case PAM_DESKTOP_ROLE_LIST: return GTK_ACCESSIBLE_ROLE_LIST;
    case PAM_DESKTOP_ROLE_LIST_ITEM: return GTK_ACCESSIBLE_ROLE_LIST_ITEM;
    case PAM_DESKTOP_ROLE_DIALOG: return GTK_ACCESSIBLE_ROLE_DIALOG;
    default: return GTK_ACCESSIBLE_ROLE_GROUP;
    }
}

/* Applies `accessibility` (NULL: none) to a view. `text` is what the view
   shows (NULL: none), the name when the description brings none.
   `announced` is the name applied before (owned, replaced), so live regions
   only speak when it changes. `native` marks a platform control. */
void pgtk_accessibility_apply(GtkWidget *widget, const pam_desktop_accessibility *accessibility, const char *text,
                              char **announced, bool native)
{
    pam_desktop_accessibility plain;
    memset(&plain, 0, sizeof plain);
    plain.label = plain.hint = plain.identifier = plain.value_text = pgtk_str_from("");
    plain.checked = plain.selected = plain.expanded = PAM_DESKTOP_UNSET;
    const pam_desktop_accessibility *described = accessibility ? accessibility : &plain;
    GtkAccessibleRole wanted = accessibility ? role(accessibility->role, accessibility->hidden)
                               : text        ? GTK_ACCESSIBLE_ROLE_LABEL /* static text */
                                             : GTK_ACCESSIBLE_ROLE_GROUP;
    /* GTK fixes the role once the accessible context is in use, and native
       controls keep the role they were built with. */
    if (!native) {
        GtkAccessibleRole current;
        g_object_get(widget, "accessible-role", &current, NULL);
        if (current != wanted && !gtk_widget_get_realized(widget))
            g_object_set(widget, "accessible-role", wanted, NULL);
    }
    const char *name = described->label.len ? described->label.ptr : text ? text : "";
    if (!name[0])
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL);
    else
        update_string(widget, GTK_ACCESSIBLE_PROPERTY_LABEL, name);
    if (!described->hint.len)
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION);
    else
        update_string(widget, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, described->hint.ptr);
    if (described->has_range) {
        GtkAccessibleProperty properties[3] = {GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, GTK_ACCESSIBLE_PROPERTY_VALUE_MAX,
                                               GTK_ACCESSIBLE_PROPERTY_VALUE_NOW};
        GValue values[3] = {G_VALUE_INIT, G_VALUE_INIT, G_VALUE_INIT};
        for (int i = 0; i < 3; i++) {
            g_value_init(&values[i], G_TYPE_DOUBLE);
            g_value_set_double(&values[i], (double)described->range[i]);
        }
        gtk_accessible_update_property_value(GTK_ACCESSIBLE(widget), 3, properties, values);
        for (int i = 0; i < 3; i++)
            g_value_unset(&values[i]);
    } else {
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_VALUE_MIN);
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_VALUE_MAX);
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_VALUE_NOW);
    }
    if (!described->value_text.len)
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT);
    else
        update_string(widget, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, described->value_text.ptr);
    if (described->checked != PAM_DESKTOP_UNSET) {
        GtkAccessibleTristate checked = described->checked == PAM_DESKTOP_CHECKED_CHECKED ? GTK_ACCESSIBLE_TRISTATE_TRUE
                                        : described->checked == PAM_DESKTOP_CHECKED_MIXED ? GTK_ACCESSIBLE_TRISTATE_MIXED
                                                                                          : GTK_ACCESSIBLE_TRISTATE_FALSE;
        update_state_int(widget, GTK_ACCESSIBLE_STATE_CHECKED, (int)checked);
    } else {
        gtk_accessible_reset_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_STATE_CHECKED);
    }
    if (described->selected != PAM_DESKTOP_UNSET)
        update_state_int(widget, GTK_ACCESSIBLE_STATE_SELECTED, described->selected ? 1 : 0);
    else
        gtk_accessible_reset_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_STATE_SELECTED);
    if (described->expanded != PAM_DESKTOP_UNSET)
        update_state_int(widget, GTK_ACCESSIBLE_STATE_EXPANDED, described->expanded ? 1 : 0);
    else
        gtk_accessible_reset_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_STATE_EXPANDED);
    GtkAccessibleState states[3] = {GTK_ACCESSIBLE_STATE_DISABLED, GTK_ACCESSIBLE_STATE_BUSY,
                                    GTK_ACCESSIBLE_STATE_HIDDEN};
    gboolean flags[3] = {described->disabled, described->busy, described->hide_descendants};
    GValue values[3] = {G_VALUE_INIT, G_VALUE_INIT, G_VALUE_INIT};
    for (int i = 0; i < 3; i++) {
        g_value_init(&values[i], G_TYPE_BOOLEAN);
        g_value_set_boolean(&values[i], flags[i]);
    }
    gtk_accessible_update_state_value(GTK_ACCESSIBLE(widget), 3, states, values);
    for (int i = 0; i < 3; i++)
        g_value_unset(&values[i]);

    /* Live regions speak their new content. */
    const char *before = *announced ? *announced : "";
    if (described->live != PAM_DESKTOP_LIVE_OFF && name[0] && strcmp(name, before) != 0 &&
        gtk_widget_get_realized(widget))
        pgtk_announce(widget, name, described->live == PAM_DESKTOP_LIVE_ASSERTIVE);
    char *copy = g_strdup(name);
    g_free(*announced);
    *announced = copy;
}

/* Whether a screen reader is running (`org.a11y.Status`), asked at most once
   every few seconds. */
bool pgtk_screen_reader_active(void)
{
    static bool known;
    static gint64 asked;
    static bool active;
    gint64 now = g_get_monotonic_time();
    if (known && now - asked < 5 * G_USEC_PER_SEC)
        return active;
    bool answer = false;
    GDBusConnection *connection = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (connection) {
        GVariant *reply = g_dbus_connection_call_sync(
            connection, "org.a11y.Bus", "/org/a11y/bus", "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.a11y.Status", "ScreenReaderEnabled"), G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NO_AUTO_START, 250, NULL, NULL);
        if (reply) {
            GVariant *boxed = g_variant_get_child_value(reply, 0);
            GVariant *value = g_variant_get_variant(boxed);
            if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN))
                answer = g_variant_get_boolean(value);
            g_variant_unref(value);
            g_variant_unref(boxed);
            g_variant_unref(reply);
        }
        g_object_unref(connection);
    }
    known = true;
    asked = g_get_monotonic_time();
    active = answer;
    return active;
}

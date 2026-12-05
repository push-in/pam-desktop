/* The tray icon. GTK 4 has none of its own, so the application registers a
   StatusNotifierItem (with a com.canonical.dbusmenu menu) on the session
   bus. Port of crates/pam-desktop-gtk/src/tray.rs and of the parts of the
   ksni 0.3 crate it uses (service.rs, dbus_interface.rs, menu/mod.rs). */
#include "gtk_backend.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SNI_PATH "/StatusNotifierItem"
#define MENU_PATH "/MenuBar"
#define SNI_INTERFACE "org.kde.StatusNotifierItem"
#define MENU_INTERFACE "com.canonical.dbusmenu"
#define WATCHER "org.kde.StatusNotifierWatcher"

static const char INTROSPECTION[] =
    "<node>"
    "<interface name='org.kde.StatusNotifierItem'>"
    "<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='ProvideXdgActivationToken'><arg type='s' direction='in'/></method>"
    "<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/>"
    "<property name='IconThemePath' type='s' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='OverlayIconName' type='s' access='read'/>"
    "<property name='OverlayIconPixmap' type='a(iiay)' access='read'/>"
    "<property name='AttentionIconName' type='s' access='read'/>"
    "<property name='AttentionIconPixmap' type='a(iiay)' access='read'/>"
    "<property name='AttentionMovieName' type='s' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<signal name='NewTitle'/><signal name='NewIcon'/><signal name='NewAttentionIcon'/>"
    "<signal name='NewOverlayIcon'/><signal name='NewToolTip'/>"
    "<signal name='NewStatus'><arg type='s'/></signal>"
    "</interface>"
    "<interface name='com.canonical.dbusmenu'>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/>"
    "<arg type='as' direction='in'/><arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='v' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/>"
    "<arg type='u' direction='in'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)' direction='in'/><arg type='ai' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai' direction='in'/><arg type='ai' direction='out'/>"
    "<arg type='ai' direction='out'/></method>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconThemePath' type='as' access='read'/>"
    "<signal name='ItemsPropertiesUpdated'><arg type='a(ia{sv})'/><arg type='a(ias)'/></signal>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "</interface>"
    "</node>";

/* ---- the flattened menu (ksni menu_flatten / RawMenuItem) ---------------- */

typedef struct {
    bool separator;
    char *label;
    bool enabled;
    bool checkmark;
    bool checked;
    /* What a click reports: a role, or the item id. */
    bool clickable;
    int8_t role;
    char *id;
    GArray *children; /* guint indices */
} Raw;

static void raw_clear(gpointer data)
{
    Raw *raw = data;
    g_free(raw->label);
    g_free(raw->id);
    if (raw->children)
        g_array_unref(raw->children);
}

static GArray *raw_list_new(void)
{
    GArray *list = g_array_new(FALSE, TRUE, sizeof(Raw));
    g_array_set_clear_func(list, raw_clear);
    return list;
}

static Raw raw_default(void)
{
    Raw raw;
    memset(&raw, 0, sizeof raw);
    raw.label = g_strdup("");
    raw.enabled = true;
    raw.role = PAM_DESKTOP_UNSET;
    raw.children = g_array_new(FALSE, FALSE, sizeof(guint));
    return raw;
}

/* One owned menu node (TrayConfig keeps a clone of the menu). */
typedef struct Node {
    pam_desktop_menu_node_kind kind;
    char *id;
    char *label;
    bool enabled;
    int8_t checked;
    int8_t role;
    struct Node *children;
    size_t child_count;
} Node;

static Node *nodes_copy(const pam_desktop_menu_node *nodes, size_t count)
{
    Node *copy = g_new0(Node, count + 1);
    for (size_t i = 0; i < count; i++) {
        copy[i].kind = nodes[i].kind;
        copy[i].id = g_strndup(nodes[i].id.ptr, nodes[i].id.len);
        copy[i].label = g_strndup(nodes[i].label.ptr, nodes[i].label.len);
        copy[i].enabled = nodes[i].enabled;
        copy[i].checked = nodes[i].checked;
        copy[i].role = nodes[i].role;
        copy[i].children = nodes_copy(nodes[i].children, nodes[i].child_count);
        copy[i].child_count = nodes[i].child_count;
    }
    return copy;
}

static void nodes_free(Node *nodes, size_t count)
{
    if (!nodes)
        return;
    for (size_t i = 0; i < count; i++) {
        g_free(nodes[i].id);
        g_free(nodes[i].label);
        nodes_free(nodes[i].children, nodes[i].child_count);
    }
    g_free(nodes);
}

/* AppTray::items then menu_flatten: depth-first, children listed in order. */
static void flatten_into(GArray *result, const Node *nodes, size_t count, guint parent)
{
    for (size_t i = 0; i < count; i++) {
        const Node *node = &nodes[i];
        Raw raw = raw_default();
        if (node->kind == PAM_DESKTOP_MENU_SEPARATOR) {
            raw.separator = true;
        } else if (node->kind == PAM_DESKTOP_MENU_SUBMENU) {
            g_free(raw.label);
            raw.label = g_strdup(node->label);
            raw.enabled = node->enabled;
        } else {
            g_free(raw.label);
            raw.label = pam_desktop_i18n_menu_label(node->label, node->role, NULL);
            raw.enabled = node->enabled;
            raw.checkmark = node->checked != PAM_DESKTOP_UNSET;
            raw.checked = node->checked == 1;
            raw.clickable = true;
            raw.role = node->role;
            raw.id = g_strdup(node->id);
        }
        guint index = result->len;
        g_array_append_val(result, raw);
        g_array_append_val(g_array_index(result, Raw, parent).children, index);
        if (node->kind == PAM_DESKTOP_MENU_SUBMENU && node->child_count > 0)
            flatten_into(result, node->children, node->child_count, index);
    }
}

static GArray *menu_flatten(const Node *nodes, size_t count)
{
    GArray *result = raw_list_new();
    Raw root = raw_default();
    g_array_append_val(result, root);
    flatten_into(result, nodes, count, 0);
    return result;
}

static bool filter_allows(const char *const *filter, const char *name)
{
    if (!filter || !filter[0])
        return true;
    for (; *filter; filter++)
        if (strcmp(*filter, name) == 0)
            return true;
    return false;
}

/* RawMenuItem::to_dbus_map: the properties that differ from the defaults. */
static GVariant *to_dbus_map(const Raw *raw, const char *const *filter)
{
    GVariantBuilder map;
    g_variant_builder_init(&map, G_VARIANT_TYPE("a{sv}"));
    if (raw->children->len > 0 && filter_allows(filter, "children-display"))
        g_variant_builder_add(&map, "{sv}", "children-display", g_variant_new_string("submenu"));
    if (raw->separator && filter_allows(filter, "type"))
        g_variant_builder_add(&map, "{sv}", "type", g_variant_new_string("separator"));
    if (raw->label[0] && filter_allows(filter, "label"))
        g_variant_builder_add(&map, "{sv}", "label", g_variant_new_string(raw->label));
    if (!raw->enabled && filter_allows(filter, "enabled"))
        g_variant_builder_add(&map, "{sv}", "enabled", g_variant_new_boolean(FALSE));
    if (raw->checkmark && filter_allows(filter, "toggle-type"))
        g_variant_builder_add(&map, "{sv}", "toggle-type", g_variant_new_string("checkmark"));
    if (raw->checkmark && filter_allows(filter, "toggle-state"))
        g_variant_builder_add(&map, "{sv}", "toggle-state", g_variant_new_int32(raw->checked ? 1 : 0));
    return g_variant_builder_end(&map);
}

/* ---- the tray ---------------------------------------------------------------- */

typedef struct {
    int width, height;
    GBytes *data; /* big-endian ARGB */
} Icon;

struct PgtkTrayHost {
    char *application_id;
    char *title;
    pam_desktop_event_queue *events;
    /* The running service, NULL when none. */
    GDBusConnection *connection;
    char *name;
    guint objects[2];
    guint watcher;
    /* The tray state. */
    char *tooltip;
    Icon *icon; /* NULL: none */
    Node *menu;
    size_t menu_count;
    GArray *flattened;
    int32_t item_id_offset;
    uint32_t revision;
    /* What the bus last saw (ksni's PropertiesMonitor). */
    char *seen_icon_name;
    GBytes *seen_icon;
    char *seen_tool_tip;
};

static guint INSTANCE_COUNTER = 1;

/* The pixels of a PNG as the big-endian ARGB the protocol carries. */
static Icon *load_icon(const char *path)
{
    GdkPixbuf *loaded = gdk_pixbuf_new_from_file_at_scale(path, 64, 64, TRUE, NULL);
    if (!loaded)
        return NULL;
    GdkPixbuf *pixbuf = gdk_pixbuf_add_alpha(loaded, FALSE, 0, 0, 0);
    g_object_unref(loaded);
    if (!pixbuf)
        return NULL;
    int width = gdk_pixbuf_get_width(pixbuf), height = gdk_pixbuf_get_height(pixbuf);
    size_t stride = (size_t)gdk_pixbuf_get_rowstride(pixbuf);
    GBytes *bytes = gdk_pixbuf_read_pixel_bytes(pixbuf);
    gsize len;
    const uint8_t *pixels = g_bytes_get_data(bytes, &len);
    uint8_t *data = g_malloc((size_t)width * (size_t)height * 4 + 1);
    size_t at = 0;
    for (int row = 0; row < height; row++)
        for (int column = 0; column < width; column++) {
            size_t offset = (size_t)row * stride + (size_t)column * 4;
            if (offset + 4 > len) {
                g_free(data);
                g_bytes_unref(bytes);
                g_object_unref(pixbuf);
                return NULL;
            }
            const uint8_t *rgba = pixels + offset;
            data[at++] = rgba[3];
            data[at++] = rgba[0];
            data[at++] = rgba[1];
            data[at++] = rgba[2];
        }
    g_bytes_unref(bytes);
    g_object_unref(pixbuf);
    Icon *icon = g_new0(Icon, 1);
    icon->width = width;
    icon->height = height;
    icon->data = g_bytes_new_take(data, at);
    return icon;
}

static void icon_free(Icon *icon)
{
    if (!icon)
        return;
    g_bytes_unref(icon->data);
    g_free(icon);
}

static GVariant *pixmaps(const Icon *icon)
{
    GVariantBuilder list;
    g_variant_builder_init(&list, G_VARIANT_TYPE("a(iiay)"));
    if (icon)
        g_variant_builder_add(&list, "(ii@ay)", icon->width, icon->height,
                              g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, icon->data, TRUE));
    return g_variant_builder_end(&list);
}

static const char *icon_name(PgtkTrayHost *tray)
{
    /* The themed icon of the application when no picture was given. */
    return tray->icon ? "" : tray->application_id;
}

static const char *tool_tip_title(PgtkTrayHost *tray) { return tray->tooltip[0] ? tray->tooltip : tray->title; }

static void see_properties(PgtkTrayHost *tray)
{
    g_free(tray->seen_icon_name);
    tray->seen_icon_name = g_strdup(icon_name(tray));
    if (tray->seen_icon)
        g_bytes_unref(tray->seen_icon);
    tray->seen_icon = tray->icon ? g_bytes_ref(tray->icon->data) : NULL;
    g_free(tray->seen_tool_tip);
    tray->seen_tool_tip = g_strdup(tool_tip_title(tray));
}

static int index2id(PgtkTrayHost *tray, guint index) { return index == 0 ? 0 : (int)index + tray->item_id_offset; }

/* -1: not found. */
static int id2index(PgtkTrayHost *tray, int id)
{
    if (id < 0)
        return -1;
    if (id == 0)
        return 0;
    if (id <= tray->item_id_offset)
        return -1;
    guint index = (guint)(id - tray->item_id_offset);
    return index < tray->flattened->len ? (int)index : -1;
}

static void emit(PgtkTrayHost *tray, const char *path, const char *interface, const char *signal, GVariant *arguments)
{
    if (tray->connection)
        g_dbus_connection_emit_signal(tray->connection, NULL, path, interface, signal, arguments, NULL);
    else if (arguments)
        g_variant_unref(g_variant_ref_sink(arguments));
}

static bool icons_equal(GBytes *a, const Icon *icon)
{
    GBytes *b = icon ? icon->data : NULL;
    if (!a || !b)
        return a == b;
    return g_bytes_equal(a, b);
}

/* State::update_properties: the signals of what changed. */
static void update_properties(PgtkTrayHost *tray)
{
    bool icon_changed = strcmp(tray->seen_icon_name, icon_name(tray)) != 0 || !icons_equal(tray->seen_icon, tray->icon);
    bool tool_tip_changed = strcmp(tray->seen_tool_tip, tool_tip_title(tray)) != 0;
    see_properties(tray);
    if (icon_changed)
        emit(tray, SNI_PATH, SNI_INTERFACE, "NewIcon", NULL);
    if (tool_tip_changed)
        emit(tray, SNI_PATH, SNI_INTERFACE, "NewToolTip", NULL);
}

static bool raw_children_equal(const Raw *a, const Raw *b)
{
    if (a->children->len != b->children->len)
        return false;
    return a->children->len == 0 ||
           memcmp(a->children->data, b->children->data, a->children->len * sizeof(guint)) == 0;
}

/* State::update_menu: properties or layout updated. */
static void update_menu(PgtkTrayHost *tray, GArray *next)
{
    GVariantBuilder updated, removed;
    g_variant_builder_init(&updated, G_VARIANT_TYPE("a(ia{sv})"));
    g_variant_builder_init(&removed, G_VARIANT_TYPE("a(ias)"));
    bool any_updated = false, any_removed = false, layout_updated = false;
    Raw fallback = raw_default();
    for (guint index = 0; index < next->len; index++) {
        const Raw *old = index < tray->flattened->len ? &g_array_index(tray->flattened, Raw, index) : &fallback;
        const Raw *new = &g_array_index(next, Raw, index);
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        GVariantBuilder gone;
        g_variant_builder_init(&gone, G_VARIANT_TYPE("as"));
        bool props_any = false, gone_any = false;
#define DIFF(changed, is_default, name, value)                                                                         \
    if (changed) {                                                                                                     \
        if (is_default) {                                                                                              \
            g_variant_builder_add(&gone, "s", name);                                                                   \
            gone_any = true;                                                                                           \
        } else {                                                                                                       \
            g_variant_builder_add(&props, "{sv}", name, value);                                                        \
            props_any = true;                                                                                          \
        }                                                                                                              \
    }
        DIFF(old->separator != new->separator, !new->separator, "type",
             g_variant_new_string(new->separator ? "separator" : "standard"));
        DIFF(strcmp(old->label, new->label) != 0, !new->label[0], "label", g_variant_new_string(new->label));
        DIFF(old->enabled != new->enabled, new->enabled, "enabled", g_variant_new_boolean(new->enabled));
        DIFF(old->checkmark != new->checkmark, !new->checkmark, "toggle-type",
             g_variant_new_string(new->checkmark ? "checkmark" : ""));
        int old_state = old->checkmark ? old->checked : -1, new_state = new->checkmark ? new->checked : -1;
        DIFF(old_state != new_state, new_state == -1, "toggle-state", g_variant_new_int32(new_state));
#undef DIFF
        if (props_any) {
            g_variant_builder_add(&updated, "(i@a{sv})", index2id(tray, index), g_variant_builder_end(&props));
            any_updated = true;
        } else {
            g_variant_builder_clear(&props);
        }
        if (gone_any) {
            g_variant_builder_add(&removed, "(i@as)", index2id(tray, index), g_variant_builder_end(&gone));
            any_removed = true;
        } else {
            g_variant_builder_clear(&gone);
        }
        if (!raw_children_equal(old, new)) {
            layout_updated = true;
            break;
        }
    }
    raw_clear(&fallback);
    if (layout_updated) {
        /* The layout changed: bump the id offset to invalidate every item. */
        tray->revision += 1;
        tray->item_id_offset += (int32_t)tray->flattened->len;
        emit(tray, MENU_PATH, MENU_INTERFACE, "LayoutUpdated", g_variant_new("(ui)", tray->revision, 0));
        g_variant_builder_clear(&updated);
        g_variant_builder_clear(&removed);
    } else if (any_updated || any_removed) {
        emit(tray, MENU_PATH, MENU_INTERFACE, "ItemsPropertiesUpdated",
             g_variant_new("(@a(ia{sv})@a(ias))", g_variant_builder_end(&updated), g_variant_builder_end(&removed)));
    } else {
        g_variant_builder_clear(&updated);
        g_variant_builder_clear(&removed);
    }
    g_array_unref(tray->flattened);
    tray->flattened = next;
}

static void update(PgtkTrayHost *tray)
{
    update_properties(tray);
    update_menu(tray, menu_flatten(tray->menu, tray->menu_count));
}

/* What the service reports, handled on the thread that owns the windows. */
static void push_event(PgtkTrayHost *tray, bool activated, const Raw *item)
{
    pam_desktop_backend_event event;
    memset(&event, 0, sizeof event);
    if (activated) {
        event.kind = PAM_DESKTOP_EVENT_TRAY_ACTIVATED;
    } else if (item->role == PAM_DESKTOP_UNSET) {
        event.kind = PAM_DESKTOP_EVENT_MENU_ACTION;
        event.u.menu_action.id = pgtk_str_from(item->id);
    } else {
        switch ((pam_desktop_menu_role)item->role) {
        case PAM_DESKTOP_MENU_ROLE_QUIT:
        case PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW:
            event.kind = PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED;
            event.u.window_close_requested.window = PAM_DESKTOP_MAIN_WINDOW;
            break;
        case PAM_DESKTOP_MENU_ROLE_ABOUT:
            event.kind = PAM_DESKTOP_EVENT_MENU_ACTION;
            event.u.menu_action.id = pgtk_str_from("role:about");
            break;
        case PAM_DESKTOP_MENU_ROLE_PREFERENCES:
            event.kind = PAM_DESKTOP_EVENT_MENU_ACTION;
            event.u.menu_action.id = pgtk_str_from("role:preferences");
            break;
        /* Edit and window roles mean nothing without a focused window. */
        default: return;
        }
    }
    pgtk_push_later(tray->events, &event, G_PRIORITY_DEFAULT);
}

static GVariant *build_layout(PgtkTrayHost *tray, guint index, int depth, int limit, const char *const *filter)
{
    const Raw *item = &g_array_index(tray->flattened, Raw, index);
    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    if (limit < 0 || depth < limit)
        for (guint i = 0; i < item->children->len; i++)
            g_variant_builder_add(
                &children, "v",
                build_layout(tray, g_array_index(item->children, guint, i), depth + 1, limit, filter));
    return g_variant_new("(i@a{sv}@av)", index2id(tray, index), to_dbus_map(item, filter),
                         g_variant_builder_end(&children));
}

static void invalid_args(GDBusMethodInvocation *invocation, const char *message)
{
    g_dbus_method_invocation_return_dbus_error(invocation, "org.freedesktop.DBus.Error.InvalidArgs", message);
}

/* Returns false when the id is unknown. */
static bool menu_event(PgtkTrayHost *tray, bool do_update, int id, const char *event_id, GDBusMethodInvocation *call,
                       bool *failed)
{
    int index = id2index(tray, id);
    if (index < 0)
        return false;
    if (strcmp(event_id, "clicked") == 0) {
        if (id == 0) {
            invalid_args(call, "root menu item is not clickable");
            *failed = true;
            return true;
        }
        const Raw *item = &g_array_index(tray->flattened, Raw, index);
        if (item->clickable)
            push_event(tray, false, item);
        if (do_update)
            update(tray);
    }
    return true;
}

static void method_call(GDBusConnection *connection, const char *sender, const char *path, const char *interface,
                        const char *method, GVariant *parameters, GDBusMethodInvocation *invocation, gpointer data)
{
    PgtkTrayHost *tray = data;
    if (strcmp(interface, SNI_INTERFACE) == 0) {
        if (strcmp(method, "ContextMenu") == 0) {
            g_dbus_method_invocation_return_dbus_error(invocation, "org.freedesktop.DBus.Error.UnknownMethod",
                                                       "Not supported, please use `menu`");
            return;
        }
        if (strcmp(method, "Activate") == 0)
            push_event(tray, true, NULL);
        if (strcmp(method, "Activate") == 0 || strcmp(method, "SecondaryActivate") == 0 ||
            strcmp(method, "Scroll") == 0)
            update(tray);
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    if (strcmp(method, "GetLayout") == 0) {
        gint32 parent, depth;
        const char **filter = NULL;
        g_variant_get(parameters, "(ii^a&s)", &parent, &depth, &filter);
        int index = id2index(tray, parent);
        if (index < 0) {
            g_free(filter);
            invalid_args(invocation, "parentId not found");
            return;
        }
        GVariant *layout = build_layout(tray, (guint)index, 0, depth < 0 ? -1 : depth, filter);
        g_free(filter);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u@(ia{sv}av))", tray->revision, layout));
    } else if (strcmp(method, "GetGroupProperties") == 0) {
        GVariant *ids = g_variant_get_child_value(parameters, 0);
        const char **filter = NULL;
        g_variant_get_child(parameters, 1, "^a&s", &filter);
        GVariantBuilder list;
        g_variant_builder_init(&list, G_VARIANT_TYPE("a(ia{sv})"));
        gsize count = g_variant_n_children(ids);
        if (count == 0) {
            for (guint i = 0; i < tray->flattened->len; i++)
                g_variant_builder_add(&list, "(i@a{sv})", (gint32)i,
                                      to_dbus_map(&g_array_index(tray->flattened, Raw, i), filter));
        } else {
            for (gsize i = 0; i < count; i++) {
                gint32 id;
                g_variant_get_child(ids, i, "i", &id);
                int index = id2index(tray, id);
                if (index >= 0)
                    g_variant_builder_add(&list, "(i@a{sv})", id,
                                          to_dbus_map(&g_array_index(tray->flattened, Raw, index), filter));
            }
        }
        g_variant_unref(ids);
        g_free(filter);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&list)));
    } else if (strcmp(method, "GetProperty") == 0) {
        gint32 id;
        const char *name;
        g_variant_get(parameters, "(i&s)", &id, &name);
        int index = id2index(tray, id);
        if (index < 0) {
            invalid_args(invocation, "id not found");
            return;
        }
        const char *filter[2] = {name, NULL};
        GVariant *map = g_variant_ref_sink(to_dbus_map(&g_array_index(tray->flattened, Raw, index), filter));
        GVariant *value = g_variant_n_children(map) > 0 ? g_variant_get_child_value(map, 0) : NULL;
        g_variant_unref(map);
        if (!value) {
            invalid_args(invocation, "property not found");
            return;
        }
        GVariant *inner = g_variant_get_child_value(value, 1);
        g_variant_unref(value);
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(@v)", inner));
    } else if (strcmp(method, "Event") == 0) {
        gint32 id;
        const char *event_id;
        g_variant_get(parameters, "(i&svu)", &id, &event_id, NULL, NULL);
        bool failed = false;
        if (!menu_event(tray, true, id, event_id, invocation, &failed))
            invalid_args(invocation, "id not found");
        else if (!failed)
            g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (strcmp(method, "EventGroup") == 0) {
        GVariant *events = g_variant_get_child_value(parameters, 0);
        gsize count = g_variant_n_children(events);
        if (count == 0) {
            g_variant_unref(events);
            invalid_args(invocation, "Empty events");
            return;
        }
        gint32 last_id;
        g_variant_get_child(events, count - 1, "(i&svu)", &last_id, NULL, NULL, NULL);
        GVariantBuilder missing;
        g_variant_builder_init(&missing, G_VARIANT_TYPE("ai"));
        gsize not_found = 0;
        for (gsize i = 0; i < count; i++) {
            gint32 id;
            const char *event_id;
            g_variant_get_child(events, i, "(i&svu)", &id, &event_id, NULL, NULL);
            bool failed = false;
            if (!menu_event(tray, id == last_id, id, event_id, invocation, &failed)) {
                g_variant_builder_add(&missing, "i", id);
                not_found++;
            } else if (failed) {
                g_variant_builder_clear(&missing);
                g_variant_unref(events);
                return;
            }
        }
        g_variant_unref(events);
        if (not_found == count) {
            g_variant_builder_clear(&missing);
            invalid_args(invocation, "None of the id in the events can be found");
        } else {
            g_dbus_method_invocation_return_value(invocation, g_variant_new("(@ai)", g_variant_builder_end(&missing)));
        }
    } else if (strcmp(method, "AboutToShow") == 0) {
        gint32 id;
        g_variant_get(parameters, "(i)", &id);
        /* menu_about_to_show is not implemented: no update, and always false. */
        if (id == 0 || id2index(tray, id) >= 0)
            g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", FALSE));
        else
            invalid_args(invocation, "id not found");
    } else if (strcmp(method, "AboutToShowGroup") == 0) {
        GVariant *ids = g_variant_get_child_value(parameters, 0);
        gsize count = g_variant_n_children(ids), not_found = 0;
        GVariantBuilder missing;
        g_variant_builder_init(&missing, G_VARIANT_TYPE("ai"));
        for (gsize i = 0; i < count; i++) {
            gint32 id;
            g_variant_get_child(ids, i, "i", &id);
            if (id != 0 && id2index(tray, id) < 0) {
                g_variant_builder_add(&missing, "i", id);
                not_found++;
            }
        }
        g_variant_unref(ids);
        if (count > 0 && not_found == count) {
            g_variant_builder_clear(&missing);
            invalid_args(invocation, "None of the id in the group can be found");
        } else {
            g_dbus_method_invocation_return_value(
                invocation, g_variant_new("(@ai@ai)", g_variant_new_array(G_VARIANT_TYPE_INT32, NULL, 0),
                                          g_variant_builder_end(&missing)));
        }
    } else {
        g_dbus_method_invocation_return_dbus_error(invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static GVariant *get_property(GDBusConnection *connection, const char *sender, const char *path, const char *interface,
                              const char *property, GError **error, gpointer data)
{
    PgtkTrayHost *tray = data;
    if (strcmp(interface, MENU_INTERFACE) == 0) {
        if (strcmp(property, "Version") == 0)
            return g_variant_new_uint32(3);
        if (strcmp(property, "TextDirection") == 0)
            return g_variant_new_string("ltr");
        if (strcmp(property, "Status") == 0)
            return g_variant_new_string("normal");
        if (strcmp(property, "IconThemePath") == 0)
            return g_variant_new_strv(NULL, 0);
        return NULL;
    }
    if (strcmp(property, "Category") == 0)
        return g_variant_new_string("ApplicationStatus");
    if (strcmp(property, "Id") == 0)
        return g_variant_new_string(tray->application_id);
    if (strcmp(property, "Title") == 0)
        return g_variant_new_string(tray->title);
    if (strcmp(property, "Status") == 0)
        return g_variant_new_string("Active");
    if (strcmp(property, "WindowId") == 0)
        return g_variant_new_int32(0);
    if (strcmp(property, "Menu") == 0)
        return g_variant_new_object_path(MENU_PATH);
    if (strcmp(property, "ItemIsMenu") == 0)
        return g_variant_new_boolean(FALSE);
    if (strcmp(property, "IconName") == 0) {
        g_free(tray->seen_icon_name);
        tray->seen_icon_name = g_strdup(icon_name(tray));
        return g_variant_new_string(icon_name(tray));
    }
    if (strcmp(property, "IconPixmap") == 0) {
        if (tray->seen_icon)
            g_bytes_unref(tray->seen_icon);
        tray->seen_icon = tray->icon ? g_bytes_ref(tray->icon->data) : NULL;
        return pixmaps(tray->icon);
    }
    if (strcmp(property, "OverlayIconPixmap") == 0 || strcmp(property, "AttentionIconPixmap") == 0)
        return pixmaps(NULL);
    if (strcmp(property, "ToolTip") == 0) {
        g_free(tray->seen_tool_tip);
        tray->seen_tool_tip = g_strdup(tool_tip_title(tray));
        return g_variant_new("(s@a(iiay)ss)", "", pixmaps(NULL), tool_tip_title(tray), "");
    }
    /* IconThemePath, OverlayIconName, AttentionIconName, AttentionMovieName. */
    return g_variant_new_string("");
}

static const GDBusInterfaceVTable VTABLE = {method_call, get_property, NULL, {0}};

static void register_item(PgtkTrayHost *tray, bool first, GError **error_out)
{
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_sync(tray->connection, WATCHER, "/StatusNotifierWatcher", WATCHER,
                                                  "RegisterStatusNotifierItem", g_variant_new("(s)", tray->name), NULL,
                                                  G_DBUS_CALL_FLAGS_NONE, -1, NULL, &error);
    if (reply)
        g_variant_unref(reply);
    if (!error)
        return;
    /* A desktop without a tray host must not fail the application (the
       watcher may appear later); watcher_offline keeps the service running. */
    bool unknown = g_dbus_error_is_remote_error(error) &&
                   strcmp(g_dbus_error_get_remote_error(error) ? g_dbus_error_get_remote_error(error) : "",
                          "org.freedesktop.DBus.Error.ServiceUnknown") == 0;
    if (first && !unknown && error_out) {
        g_propagate_error(error_out, error);
        return;
    }
    g_error_free(error);
}

static void watcher_changed(GDBusConnection *connection, const char *sender, const char *path, const char *interface,
                            const char *signal, GVariant *parameters, gpointer data)
{
    PgtkTrayHost *tray = data;
    const char *name, *old_owner, *new_owner;
    g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);
    if (new_owner[0])
        register_item(tray, false, NULL);
}

static void service_stop(PgtkTrayHost *tray)
{
    if (!tray->connection)
        return;
    g_dbus_connection_signal_unsubscribe(tray->connection, tray->watcher);
    for (int i = 0; i < 2; i++)
        g_dbus_connection_unregister_object(tray->connection, tray->objects[i]);
    g_dbus_connection_close_sync(tray->connection, NULL, NULL);
    g_clear_object(&tray->connection);
    g_clear_pointer(&tray->name, g_free);
}

static bool service_start(PgtkTrayHost *tray, GError **error)
{
    char *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, NULL, error);
    if (!address)
        return false;
    tray->connection = g_dbus_connection_new_for_address_sync(
        address, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL,
        NULL, error);
    g_free(address);
    if (!tray->connection)
        return false;
    g_dbus_connection_set_exit_on_close(tray->connection, FALSE);
    GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(INTROSPECTION, NULL);
    tray->objects[0] = g_dbus_connection_register_object(tray->connection, SNI_PATH, info->interfaces[0], &VTABLE,
                                                         tray, NULL, NULL);
    tray->objects[1] = g_dbus_connection_register_object(tray->connection, MENU_PATH, info->interfaces[1], &VTABLE,
                                                         tray, NULL, NULL);
    g_dbus_node_info_unref(info);
    tray->name = g_strdup_printf("org.kde.StatusNotifierItem-%d-%u", (int)getpid(), INSTANCE_COUNTER++);
    GVariant *reply = g_dbus_connection_call_sync(
        tray->connection, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
        g_variant_new("(su)", tray->name, 4u /* DO_NOT_QUEUE */), G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, -1,
        NULL, error);
    if (!reply) {
        service_stop(tray);
        return false;
    }
    g_variant_unref(reply);
    register_item(tray, true, error);
    if (error && *error) {
        service_stop(tray);
        return false;
    }
    tray->watcher = g_dbus_connection_signal_subscribe(
        tray->connection, "org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged", "/org/freedesktop/DBus",
        WATCHER, G_DBUS_SIGNAL_FLAGS_NONE, watcher_changed, tray, NULL);
    return true;
}

PgtkTrayHost *pgtk_tray_new(const char *application_id, const char *title, pam_desktop_event_queue *events)
{
    PgtkTrayHost *tray = g_new0(PgtkTrayHost, 1);
    tray->application_id = g_strdup(application_id);
    tray->title = g_strdup(title);
    tray->events = events;
    tray->tooltip = g_strdup("");
    return tray;
}

static void state_clear(PgtkTrayHost *tray)
{
    icon_free(tray->icon);
    tray->icon = NULL;
    nodes_free(tray->menu, tray->menu_count);
    tray->menu = NULL;
    tray->menu_count = 0;
    if (tray->flattened)
        g_array_unref(tray->flattened);
    tray->flattened = NULL;
    g_clear_pointer(&tray->seen_icon_name, g_free);
    g_clear_pointer(&tray->seen_icon, g_bytes_unref);
    g_clear_pointer(&tray->seen_tool_tip, g_free);
}

/* Shows, updates or removes the tray icon. */
void pgtk_tray_set(PgtkTrayHost *tray, const pam_desktop_tray_config *config)
{
    if (!config) {
        service_stop(tray);
        return;
    }
    Icon *icon = config->has_icon ? load_icon(config->icon.ptr) : NULL;
    if (tray->connection) {
        icon_free(tray->icon);
        tray->icon = icon;
        g_free(tray->tooltip);
        tray->tooltip = g_strndup(config->tooltip.ptr, config->tooltip.len);
        nodes_free(tray->menu, tray->menu_count);
        tray->menu = nodes_copy(config->menu.nodes, config->menu.count);
        tray->menu_count = config->menu.count;
        update(tray);
        return;
    }
    state_clear(tray);
    tray->icon = icon;
    g_free(tray->tooltip);
    tray->tooltip = g_strndup(config->tooltip.ptr, config->tooltip.len);
    tray->menu = nodes_copy(config->menu.nodes, config->menu.count);
    tray->menu_count = config->menu.count;
    tray->flattened = menu_flatten(tray->menu, tray->menu_count);
    tray->item_id_offset = 0;
    tray->revision = 0;
    see_properties(tray);
    GError *error = NULL;
    if (!service_start(tray, &error)) {
        fprintf(stderr, "[pam-desktop] the tray icon is unavailable: %s\n", error ? error->message : "unknown error");
        if (error)
            g_error_free(error);
    }
}

void pgtk_tray_free(PgtkTrayHost *tray)
{
    if (!tray)
        return;
    /* The ksni service thread outlives its handle in Rust; here the
       connection closes with the host (at exit). */
    service_stop(tray);
    state_clear(tray);
    g_free(tray->tooltip);
    g_free(tray->application_id);
    g_free(tray->title);
    g_free(tray);
}

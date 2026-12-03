/* GTK APIs newer than the GTK 4.6 baseline, looked up with dlsym the first
   time they are needed. Port of crates/pam-desktop-gtk/src/compat.rs. */
#include "gtk_backend.h"

#include <dlfcn.h>
#include <string.h>

typedef void (*Ready)(GObject *, GAsyncResult *, gpointer);

/* Declares `static T (*name(void))(args)`: the function when the running
   GTK has it, NULL otherwise; looked up once. */
#define NEWER(ret, name, ...)                                         \
    typedef ret (*name##_fn)(__VA_ARGS__);                            \
    static name##_fn name##_get(void)                                 \
    {                                                                 \
        static gsize once;                                            \
        static name##_fn address;                                     \
        if (g_once_init_enter(&once)) {                               \
            *(void **)(&address) = dlsym(RTLD_DEFAULT, #name);        \
            g_once_init_leave(&once, 1);                              \
        }                                                             \
        return address;                                               \
    }

/* GTK 4.8 */
NEWER(int, gtk_event_controller_scroll_get_unit, void *)
NEWER(void, gtk_picture_set_content_fit, void *, int)
NEWER(void *, gdk_file_list_new_from_array, GFile **, gsize)
/* GTK 4.10 */
NEWER(void, gtk_widget_get_color, void *, GdkRGBA *)
NEWER(void, gtk_snapshot_push_mask, void *, int)
NEWER(void, gtk_snapshot_append_scaled_texture, void *, void *, int, const graphene_rect_t *)
NEWER(GType, gtk_alert_dialog_get_type, void)
NEWER(void, gtk_alert_dialog_choose, void *, void *, void *, Ready, gpointer)
NEWER(int, gtk_alert_dialog_choose_finish, void *, void *, GError **)
NEWER(GType, gtk_file_dialog_get_type, void)
NEWER(void, gtk_file_dialog_open, void *, void *, void *, Ready, gpointer)
NEWER(void *, gtk_file_dialog_open_finish, void *, void *, GError **)
NEWER(void, gtk_file_dialog_open_multiple, void *, void *, void *, Ready, gpointer)
NEWER(void *, gtk_file_dialog_open_multiple_finish, void *, void *, GError **)
NEWER(void, gtk_file_dialog_save, void *, void *, void *, Ready, gpointer)
NEWER(void *, gtk_file_dialog_save_finish, void *, void *, GError **)
NEWER(void, gtk_file_dialog_select_folder, void *, void *, void *, Ready, gpointer)
NEWER(void *, gtk_file_dialog_select_folder_finish, void *, void *, GError **)
NEWER(GType, gtk_uri_launcher_get_type, void)
NEWER(void, gtk_uri_launcher_launch, void *, void *, void *, Ready, gpointer)
NEWER(GType, gtk_file_launcher_get_type, void)
NEWER(void, gtk_file_launcher_launch, void *, void *, void *, Ready, gpointer)
NEWER(void, gtk_file_launcher_open_containing_folder, void *, void *, void *, Ready, gpointer)
/* GTK 4.12 */
NEWER(void, gtk_css_provider_load_from_string, void *, const char *)
/* GTK 4.14 */
NEWER(void, gtk_accessible_announce, void *, const char *, int)
NEWER(void *, gsk_path_builder_new, void)
NEWER(void, gsk_path_builder_add_rounded_rect, void *, const GskRoundedRect *)
NEWER(void *, gsk_path_builder_free_to_path, void *)
NEWER(void, gsk_path_unref, void *)
NEWER(void *, gsk_stroke_new, float)
NEWER(void, gsk_stroke_set_line_cap, void *, int)
NEWER(void, gsk_stroke_set_dash, void *, const float *, gsize)
NEWER(void, gsk_stroke_free, void *)
NEWER(void, gtk_snapshot_append_stroke, void *, void *, void *, const GdkRGBA *)

/* Enum values of the newer APIs (stable ABI numbers). */
enum {
    PGTK_SCROLL_UNIT_WHEEL = 0,
    PGTK_CONTENT_FIT_FILL = 0,
    PGTK_CONTENT_FIT_CONTAIN = 1,
    PGTK_CONTENT_FIT_COVER = 2,
    PGTK_CONTENT_FIT_SCALE_DOWN = 3,
    PGTK_MASK_MODE_ALPHA = 0,
    PGTK_LINE_CAP_ROUND = 1,
    PGTK_ANNOUNCEMENT_PRIORITY_MEDIUM = 1,
    PGTK_ANNOUNCEMENT_PRIORITY_HIGH = 2,
};

/* An instance of a GTK type known by its `get_type` function. */
static GObject *instance(GType (*get_type)(void))
{
    if (!get_type)
        return NULL;
    return g_object_new(get_type(), NULL);
}

bool pgtk_scrolls_in_wheel_steps(GtkEventControllerScroll *controller)
{
    gtk_event_controller_scroll_get_unit_fn unit = gtk_event_controller_scroll_get_unit_get();
    return !unit || unit(controller) == PGTK_SCROLL_UNIT_WHEEL;
}

void pgtk_set_content_fit(GtkPicture *picture, pam_desktop_image_fit fit)
{
    gtk_picture_set_content_fit_fn set = gtk_picture_set_content_fit_get();
    if (!set) {
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        gtk_picture_set_keep_aspect_ratio(picture, fit != PAM_DESKTOP_IMAGE_FIT_FILL);
        G_GNUC_END_IGNORE_DEPRECATIONS
        return;
    }
    int value;
    switch (fit) {
    case PAM_DESKTOP_IMAGE_FIT_CONTAIN: value = PGTK_CONTENT_FIT_CONTAIN; break;
    case PAM_DESKTOP_IMAGE_FIT_FILL: value = PGTK_CONTENT_FIT_FILL; break;
    case PAM_DESKTOP_IMAGE_FIT_CENTER:
    case PAM_DESKTOP_IMAGE_FIT_REPEAT: value = PGTK_CONTENT_FIT_SCALE_DOWN; break;
    case PAM_DESKTOP_IMAGE_FIT_COVER:
    default: value = PGTK_CONTENT_FIT_COVER; break;
    }
    set(picture, value);
}

GdkContentProvider *pgtk_file_list(const char *const *paths, size_t len)
{
    GFile **files = g_new0(GFile *, len + 1);
    for (size_t i = 0; i < len; i++)
        files[i] = g_file_new_for_path(paths[i]);
    GdkContentProvider *provider;
    gdk_file_list_new_from_array_fn create = gdk_file_list_new_from_array_get();
    if (create) {
        void *list = create(files, len);
        GValue value = G_VALUE_INIT;
        g_value_init(&value, GDK_TYPE_FILE_LIST);
        g_value_take_boxed(&value, list);
        provider = gdk_content_provider_new_for_value(&value);
        g_value_unset(&value);
    } else {
        GString *text = g_string_new(NULL);
        for (size_t i = 0; i < len; i++) {
            char *uri = g_file_get_uri(files[i]);
            g_string_append_printf(text, "%s\r\n", uri);
            g_free(uri);
        }
        gsize size = text->len;
        GBytes *bytes = g_bytes_new_take(g_string_free(text, FALSE), size);
        provider = gdk_content_provider_new_for_bytes("text/uri-list", bytes);
        g_bytes_unref(bytes);
    }
    for (size_t i = 0; i < len; i++)
        g_object_unref(files[i]);
    g_free(files);
    return provider;
}

GdkRGBA pgtk_widget_color(GtkWidget *widget)
{
    GdkRGBA color = {0, 0, 0, 1};
    gtk_widget_get_color_fn get = gtk_widget_get_color_get();
    if (!get) {
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        gtk_style_context_get_color(gtk_widget_get_style_context(widget), &color);
        G_GNUC_END_IGNORE_DEPRECATIONS
        return color;
    }
    get(widget, &color);
    return color;
}

bool pgtk_push_alpha_mask(GtkSnapshot *snapshot)
{
    gtk_snapshot_push_mask_fn push = gtk_snapshot_push_mask_get();
    if (!push)
        return false;
    push(snapshot, PGTK_MASK_MODE_ALPHA);
    return true;
}

void pgtk_append_scaled_texture(GtkSnapshot *snapshot, GdkTexture *texture, GskScalingFilter filter,
                                const graphene_rect_t *bounds)
{
    gtk_snapshot_append_scaled_texture_fn append = gtk_snapshot_append_scaled_texture_get();
    if (append)
        append(snapshot, texture, (int)filter, bounds);
    else
        gtk_snapshot_append_texture(snapshot, texture, bounds);
}

bool pgtk_stroke_rounded_rect(GtkSnapshot *snapshot, const GskRoundedRect *rect, float width,
                              const float *dash, size_t dash_len, bool round, const GdkRGBA *color)
{
    gsk_path_builder_new_fn builder_new = gsk_path_builder_new_get();
    gsk_path_builder_add_rounded_rect_fn add_rounded_rect = gsk_path_builder_add_rounded_rect_get();
    gsk_path_builder_free_to_path_fn to_path = gsk_path_builder_free_to_path_get();
    gsk_path_unref_fn path_unref = gsk_path_unref_get();
    gsk_stroke_new_fn stroke_new = gsk_stroke_new_get();
    gsk_stroke_set_line_cap_fn set_line_cap = gsk_stroke_set_line_cap_get();
    gsk_stroke_set_dash_fn set_dash = gsk_stroke_set_dash_get();
    gsk_stroke_free_fn stroke_free = gsk_stroke_free_get();
    gtk_snapshot_append_stroke_fn append_stroke = gtk_snapshot_append_stroke_get();
    if (!builder_new || !add_rounded_rect || !to_path || !path_unref || !stroke_new ||
        !set_line_cap || !set_dash || !stroke_free || !append_stroke)
        return false;
    void *builder = builder_new();
    add_rounded_rect(builder, rect);
    void *path = to_path(builder);
    void *stroke = stroke_new(width);
    if (round)
        set_line_cap(stroke, PGTK_LINE_CAP_ROUND);
    set_dash(stroke, dash, dash_len);
    append_stroke(snapshot, path, stroke, color);
    stroke_free(stroke);
    path_unref(path);
    return true;
}

void pgtk_load_css(GtkCssProvider *provider, const char *css)
{
    gtk_css_provider_load_from_string_fn load = gtk_css_provider_load_from_string_get();
    if (load) {
        load(provider, css);
        return;
    }
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_css_provider_load_from_data(provider, css, (gssize)strlen(css));
    G_GNUC_END_IGNORE_DEPRECATIONS
}

bool pgtk_announce(GtkWidget *widget, const char *message, bool assertive)
{
    gtk_accessible_announce_fn announce = gtk_accessible_announce_get();
    if (!announce)
        return false;
    announce(widget, message,
             assertive ? PGTK_ANNOUNCEMENT_PRIORITY_HIGH : PGTK_ANNOUNCEMENT_PRIORITY_MEDIUM);
    return true;
}

void pgtk_launch_uri(GtkWindow *parent, const char *uri)
{
    gtk_uri_launcher_launch_fn launch = gtk_uri_launcher_launch_get();
    GObject *launcher = launch ? instance(gtk_uri_launcher_get_type_get()) : NULL;
    if (!launcher) {
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        gtk_show_uri(parent, uri, GDK_CURRENT_TIME);
        G_GNUC_END_IGNORE_DEPRECATIONS
        return;
    }
    g_object_set(launcher, "uri", uri, NULL);
    launch(launcher, parent, NULL, NULL, NULL);
    g_object_unref(launcher);
}

static void app_chosen(GtkDialog *dialog, int response, gpointer data)
{
    GFile *file = data;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    if (response == GTK_RESPONSE_OK) {
        GAppInfo *application = gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(dialog));
        if (application) {
            GdkAppLaunchContext *context =
                gdk_display_get_app_launch_context(gtk_widget_get_display(GTK_WIDGET(dialog)));
            GList files = {file, NULL, NULL};
            g_app_info_launch(application, &files, G_APP_LAUNCH_CONTEXT(context), NULL);
            g_object_unref(context);
            g_object_unref(application);
        }
    }
    gtk_window_destroy(GTK_WINDOW(dialog));
    G_GNUC_END_IGNORE_DEPRECATIONS
}

void pgtk_open_with(GtkWindow *parent, GFile *file)
{
    GObject *launcher = instance(gtk_file_launcher_get_type_get());
    if (launcher && !g_object_class_find_property(G_OBJECT_GET_CLASS(launcher), "always-ask")) {
        g_object_unref(launcher);
        launcher = NULL;
    }
    gtk_file_launcher_launch_fn launch = gtk_file_launcher_launch_get();
    if (launcher && launch) {
        g_object_set(launcher, "file", file, "always-ask", TRUE, NULL);
        launch(launcher, parent, NULL, NULL, NULL);
        g_object_unref(launcher);
        return;
    }
    if (launcher)
        g_object_unref(launcher);
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GtkWidget *dialog =
        gtk_app_chooser_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, file);
    G_GNUC_END_IGNORE_DEPRECATIONS
    g_signal_connect_data(dialog, "response", G_CALLBACK(app_chosen), g_object_ref(file),
                          (GClosureNotify)(void (*)(void))g_object_unref, 0);
    gtk_window_present(GTK_WINDOW(dialog));
}

typedef struct {
    GWeakRef parent;
    char *folder; /* NULL when the file has no parent */
} ShowItems;

static void show_items_free(ShowItems *show)
{
    g_weak_ref_clear(&show->parent);
    g_free(show->folder);
    g_free(show);
}

static void show_items_fallback(ShowItems *show)
{
    GtkWindow *parent = g_weak_ref_get(&show->parent);
    if (parent && show->folder) {
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        gtk_show_uri(parent, show->folder, GDK_CURRENT_TIME);
        G_GNUC_END_IGNORE_DEPRECATIONS
    }
    if (parent)
        g_object_unref(parent);
}

static void show_items_replied(GObject *source, GAsyncResult *result, gpointer data)
{
    ShowItems *show = data;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply)
        g_variant_unref(reply);
    else {
        g_error_free(error);
        show_items_fallback(show);
    }
    show_items_free(show);
}

typedef struct {
    ShowItems *show;
    char *uri;
} BusRequest;

static void show_items_bus(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    BusRequest *request = data;
    GError *error = NULL;
    GDBusConnection *connection = g_bus_get_finish(result, &error);
    if (!connection) {
        g_error_free(error);
        show_items_fallback(request->show);
        show_items_free(request->show);
    } else {
        const char *uris[] = {request->uri, NULL};
        g_dbus_connection_call(connection, "org.freedesktop.FileManager1",
                               "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1",
                               "ShowItems", g_variant_new("(^ass)", uris, ""), NULL,
                               G_DBUS_CALL_FLAGS_NONE, -1, NULL, show_items_replied, request->show);
        g_object_unref(connection);
    }
    g_free(request->uri);
    g_free(request);
}

void pgtk_show_in_folder(GtkWindow *parent, GFile *file)
{
    gtk_file_launcher_open_containing_folder_fn open = gtk_file_launcher_open_containing_folder_get();
    GObject *launcher = open ? instance(gtk_file_launcher_get_type_get()) : NULL;
    if (launcher) {
        g_object_set(launcher, "file", file, NULL);
        open(launcher, parent, NULL, NULL, NULL);
        g_object_unref(launcher);
        return;
    }
    ShowItems *show = g_new0(ShowItems, 1);
    g_weak_ref_init(&show->parent, parent);
    GFile *folder = g_file_get_parent(file);
    if (folder) {
        show->folder = g_file_get_uri(folder);
        g_object_unref(folder);
    }
    BusRequest *request = g_new0(BusRequest, 1);
    request->show = show;
    request->uri = g_file_get_uri(file);
    g_bus_get(G_BUS_TYPE_SESSION, NULL, show_items_bus, request);
}

/* ---- alerts ------------------------------------------------------------- */

typedef struct {
    pam_desktop_alert_done done;
    void *data;
    bool has_cancel;
    size_t cancel;
} Choice;

static void alert_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    Choice *choice = data;
    bool has_index = false;
    size_t index = 0;
    gtk_alert_dialog_choose_finish_fn finish = gtk_alert_dialog_choose_finish_get();
    if (finish) {
        GError *error = NULL;
        int chosen = finish(source, result, &error);
        if (error)
            g_error_free(error);
        if (chosen >= 0) {
            has_index = true;
            index = (size_t)chosen;
        }
    }
    choice->done(choice->data, has_index, index);
    g_object_unref(source);
    g_free(choice);
}

static void message_answered(GtkDialog *dialog, int response, gpointer data)
{
    Choice *choice = g_object_get_data(G_OBJECT(dialog), "pam-choice");
    (void)data;
    if (choice) {
        g_object_set_data(G_OBJECT(dialog), "pam-choice", NULL);
        if (response >= 0)
            choice->done(choice->data, true, (size_t)response);
        else
            choice->done(choice->data, choice->has_cancel, choice->cancel);
        g_free(choice);
    }
    gtk_window_destroy(GTK_WINDOW(dialog));
}

void pgtk_choose(GtkWindow *parent, const PgtkAlert *alert, pam_desktop_alert_done done, void *data)
{
    Choice *choice = g_new0(Choice, 1);
    choice->done = done;
    choice->data = data;
    choice->has_cancel = alert->has_cancel;
    choice->cancel = alert->cancel;
    gtk_alert_dialog_choose_fn choose = gtk_alert_dialog_choose_get();
    GObject *dialog = choose ? instance(gtk_alert_dialog_get_type_get()) : NULL;
    if (dialog) {
        const char **buttons = g_new0(const char *, alert->buttons_len + 1);
        for (size_t i = 0; i < alert->buttons_len; i++)
            buttons[i] = alert->buttons[i];
        int cancel = alert->has_cancel ? (alert->cancel > G_MAXINT ? -1 : (int)alert->cancel) : -1;
        int fallback = alert->default_button > G_MAXINT ? -1 : (int)alert->default_button;
        g_object_set(dialog, "modal", TRUE, "message", alert->message, "detail", alert->detail,
                     "buttons", buttons, "cancel-button", cancel, "default-button", fallback, NULL);
        g_free(buttons);
        choose(dialog, parent, NULL, alert_chosen, choice);
        return;
    }
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GtkWidget *message = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_OTHER,
                                                GTK_BUTTONS_NONE, "%s", alert->message);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(message), "%s", alert->detail);
    gtk_window_set_transient_for(GTK_WINDOW(message), parent);
    for (size_t position = 0; position < alert->buttons_len; position++) {
        int id = position > G_MAXUINT16 ? G_MAXUINT16 : (int)position;
        gtk_dialog_add_button(GTK_DIALOG(message), alert->buttons[position], id);
    }
    gtk_dialog_set_default_response(GTK_DIALOG(message),
                                    alert->default_button > G_MAXUINT16 ? 0 : (int)alert->default_button);
    G_GNUC_END_IGNORE_DEPRECATIONS
    g_object_set_data(G_OBJECT(message), "pam-choice", choice);
    g_signal_connect(message, "response", G_CALLBACK(message_answered), NULL);
    gtk_window_present(GTK_WINDOW(message));
}

/* ---- file dialogs ------------------------------------------------------- */

typedef struct {
    PgtkFilesDone done;
    void *data;
    bool multiple;
    void *(*finish)(void *, void *, GError **);
} Picking;

static void files_picked(GObject *source, GAsyncResult *result, gpointer data)
{
    Picking *picking = data;
    GError *error = NULL;
    void *object = picking->finish(source, result, &error);
    if (error)
        g_error_free(error);
    GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
    if (object) {
        if (picking->multiple) {
            GListModel *list = object;
            guint count = g_list_model_get_n_items(list);
            for (guint i = 0; i < count; i++) {
                GObject *item = g_list_model_get_item(list, i);
                if (item && G_IS_FILE(item))
                    g_ptr_array_add(files, item);
                else if (item)
                    g_object_unref(item);
            }
            g_object_unref(list);
        } else {
            g_ptr_array_add(files, object);
        }
    }
    picking->done(picking->data, (GFile **)files->pdata, files->len);
    g_ptr_array_unref(files);
    g_object_unref(source);
    g_free(picking);
}

static void native_answered(GtkNativeDialog *dialog, int response, gpointer data)
{
    Picking *picking = data;
    if (!g_object_get_data(G_OBJECT(dialog), "pam-picking"))
        return;
    g_object_set_data(G_OBJECT(dialog), "pam-picking", NULL);
    GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
    if (response == GTK_RESPONSE_ACCEPT) {
        GListModel *list = gtk_file_chooser_get_files(GTK_FILE_CHOOSER(dialog));
        guint count = g_list_model_get_n_items(list);
        for (guint i = 0; i < count; i++) {
            GObject *item = g_list_model_get_item(list, i);
            if (item && G_IS_FILE(item))
                g_ptr_array_add(files, item);
            else if (item)
                g_object_unref(item);
        }
        g_object_unref(list);
    }
    picking->done(picking->data, (GFile **)files->pdata, files->len);
    g_ptr_array_unref(files);
    g_free(picking);
    /* The dialog lived until it answered. */
    g_object_unref(dialog);
}

void pgtk_pick_files(GtkWindow *parent, const PgtkFileDialog *config, PgtkFilesDone done, void *data)
{
    void (*start)(void *, void *, void *, Ready, gpointer) = NULL;
    void *(*end)(void *, void *, GError **) = NULL;
    switch (config->pick) {
    case PGTK_PICK_OPEN:
        start = gtk_file_dialog_open_get();
        end = gtk_file_dialog_open_finish_get();
        break;
    case PGTK_PICK_OPEN_MULTIPLE:
        start = gtk_file_dialog_open_multiple_get();
        end = gtk_file_dialog_open_multiple_finish_get();
        break;
    case PGTK_PICK_SAVE:
        start = gtk_file_dialog_save_get();
        end = gtk_file_dialog_save_finish_get();
        break;
    case PGTK_PICK_FOLDER:
        start = gtk_file_dialog_select_folder_get();
        end = gtk_file_dialog_select_folder_finish_get();
        break;
    }
    Picking *picking = g_new0(Picking, 1);
    picking->done = done;
    picking->data = data;
    picking->multiple = config->pick == PGTK_PICK_OPEN_MULTIPLE;
    picking->finish = end;
    GObject *dialog = start && end ? instance(gtk_file_dialog_get_type_get()) : NULL;
    if (dialog) {
        g_object_set(dialog, "modal", TRUE, NULL);
        if (config->title[0])
            g_object_set(dialog, "title", config->title, NULL);
        if (config->initial_name[0])
            g_object_set(dialog, "initial-name", config->initial_name, NULL);
        if (config->initial_folder)
            g_object_set(dialog, "initial-folder", config->initial_folder, NULL);
        if (config->filters_len) {
            GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
            for (size_t i = 0; i < config->filters_len; i++)
                g_list_store_append(filters, config->filters[i]);
            g_object_set(dialog, "filters", filters, NULL);
            g_object_unref(filters);
        }
        start(dialog, parent, NULL, files_picked, picking);
        return;
    }
    GtkFileChooserAction action = config->pick == PGTK_PICK_SAVE     ? GTK_FILE_CHOOSER_ACTION_SAVE
                                  : config->pick == PGTK_PICK_FOLDER ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER
                                                                     : GTK_FILE_CHOOSER_ACTION_OPEN;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GtkFileChooserNative *native =
        gtk_file_chooser_native_new(config->title, parent, action, NULL, NULL);
    gtk_native_dialog_set_modal(GTK_NATIVE_DIALOG(native), TRUE);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(native),
                                         config->pick == PGTK_PICK_OPEN_MULTIPLE);
    if (config->initial_name[0] && config->pick == PGTK_PICK_SAVE)
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(native), config->initial_name);
    if (config->initial_folder)
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(native), config->initial_folder, NULL);
    for (size_t i = 0; i < config->filters_len; i++)
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(native), config->filters[i]);
    G_GNUC_END_IGNORE_DEPRECATIONS
    g_object_set_data(G_OBJECT(native), "pam-picking", picking);
    g_signal_connect(native, "response", G_CALLBACK(native_answered), picking);
    gtk_native_dialog_show(GTK_NATIVE_DIALOG(native));
}

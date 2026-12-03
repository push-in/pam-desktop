/* Sharing on Linux: a menu at the pointer with what a desktop can do with
   the text and files (copy, e-mail, open with, show in the file manager).
   Port of crates/pam-desktop-gtk/src/share.rs. */
#include "gtk_backend.h"

#include <string.h>

static pam_desktop_menu_node item(const char *id, pam_desktop_text_id label)
{
    pam_desktop_menu_node node;
    memset(&node, 0, sizeof node);
    node.kind = PAM_DESKTOP_MENU_ITEM;
    node.id = pgtk_str_from(id);
    node.label = pgtk_str_from(pam_desktop_i18n_text(label));
    node.enabled = true;
    node.checked = PAM_DESKTOP_UNSET;
    node.role = PAM_DESKTOP_UNSET;
    return node;
}

/* Text that is nothing but a web address. */
bool pgtk_share_is_link(const char *text)
{
    char *trimmed = pgtk_trim_dup(text);
    bool scheme = g_str_has_prefix(trimmed, "https://") || g_str_has_prefix(trimmed, "http://");
    bool spaced = false;
    for (const char *p = trimmed; *p && !spaced; p = g_utf8_next_char(p))
        spaced = g_unichar_isspace(g_utf8_get_char(p));
    g_free(trimmed);
    return scheme && !spaced;
}

/* `xdg-email` attaches files, which a `mailto:` address cannot. */
static char *mail_tool(void)
{
    const char *path = g_getenv("PATH");
    if (!path)
        return NULL;
    char **directories = g_strsplit(path, G_SEARCHPATH_SEPARATOR_S, -1);
    char *found = NULL;
    for (char **directory = directories; *directory && !found; directory++) {
        char *tool = g_build_filename(*directory, "xdg-email", NULL);
        if (g_file_test(tool, G_FILE_TEST_IS_REGULAR))
            found = tool;
        else
            g_free(tool);
    }
    g_strfreev(directories);
    return found;
}

/* The entries that apply to `request` (g_free; labels are static). */
pam_desktop_menu_node *pgtk_share_entries(const pam_desktop_share_request *request, bool attachments, size_t *count)
{
    pam_desktop_menu_node *menu = g_new0(pam_desktop_menu_node, 8);
    size_t n = 0;
    char *trimmed = pgtk_trim_dup(request->text.ptr);
    bool text = trimmed[0] != 0;
    g_free(trimmed);
    size_t files = request->files.count;
    if (!text && files == 0) {
        *count = 0;
        return menu;
    }
    if (text && pgtk_share_is_link(request->text.ptr))
        menu[n++] = item("link", PAM_DESKTOP_TEXT_OPEN_LINK);
    if (text)
        menu[n++] = item("copy-text", files > 0 ? PAM_DESKTOP_TEXT_COPY_TEXT : PAM_DESKTOP_TEXT_COPY);
    if (files > 0)
        menu[n++] = item("copy-files", !text        ? PAM_DESKTOP_TEXT_COPY
                                       : files == 1 ? PAM_DESKTOP_TEXT_COPY_FILE
                                                    : PAM_DESKTOP_TEXT_COPY_FILES);
    if (files == 0 || attachments)
        menu[n++] = item("mail", PAM_DESKTOP_TEXT_SEND_BY_EMAIL);
    if (files > 0) {
        menu[n].kind = PAM_DESKTOP_MENU_SEPARATOR;
        menu[n].checked = PAM_DESKTOP_UNSET;
        menu[n].role = PAM_DESKTOP_UNSET;
        n++;
        if (files == 1)
            menu[n++] = item("open", PAM_DESKTOP_TEXT_OPEN_WITH);
        menu[n++] = item("folder", PAM_DESKTOP_TEXT_SHOW_IN_FOLDER);
    }
    *count = n;
    return menu;
}

/* The pointer inside `host`, or the middle of it when the pointer is elsewhere. */
static pam_desktop_point anchor(PamView *host)
{
    GtkWidget *widget = GTK_WIDGET(host);
    float width = (float)gtk_widget_get_width(widget), height = (float)gtk_widget_get_height(widget);
    pam_desktop_point middle = {width / 2.0f, height / 2.0f};
    GtkNative *native = gtk_widget_get_native(widget);
    GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(widget));
    GdkDevice *device = seat ? gdk_seat_get_pointer(seat) : NULL;
    double x, y;
    if (!surface || !device || !gdk_surface_get_device_position(surface, device, &x, &y, NULL))
        return middle;
    double left, top;
    gtk_native_get_surface_transform(native, &left, &top);
    graphene_point_t in = GRAPHENE_POINT_INIT((float)(x - left), (float)(y - top)), point;
    if (!gtk_widget_compute_point(GTK_WIDGET(native), widget, &in, &point))
        return middle;
    bool inside = point.x >= 0.0f && point.y >= 0.0f && point.x <= width && point.y <= height;
    return inside ? (pam_desktop_point){point.x, point.y} : middle;
}

/* An owned copy of the request. */
typedef struct {
    char *text;
    char *title;
    char **files;
    size_t file_count;
    GWeakRef window;
} Shared;

static void shared_free(gpointer data)
{
    Shared *shared = data;
    g_free(shared->text);
    g_free(shared->title);
    g_strfreev(shared->files);
    g_weak_ref_clear(&shared->window);
    g_free(shared);
}

static void mail(GtkWindow *window, const Shared *request)
{
    if (request->file_count == 0) {
        char *subject = g_uri_escape_string(request->title, NULL, FALSE);
        char *body = g_uri_escape_string(request->text, NULL, FALSE);
        char *uri = g_strdup_printf("mailto:?subject=%s&body=%s", subject, body);
        pgtk_launch_uri(window, uri);
        g_free(uri);
        g_free(body);
        g_free(subject);
        return;
    }
    char *tool = mail_tool();
    if (!tool)
        return;
    GPtrArray *argv = g_ptr_array_new();
    g_ptr_array_add(argv, tool);
    if (request->title[0]) {
        g_ptr_array_add(argv, "--subject");
        g_ptr_array_add(argv, request->title);
    }
    if (request->text[0]) {
        g_ptr_array_add(argv, "--body");
        g_ptr_array_add(argv, request->text);
    }
    for (size_t i = 0; i < request->file_count; i++) {
        g_ptr_array_add(argv, "--attach");
        g_ptr_array_add(argv, request->files[i]);
    }
    g_ptr_array_add(argv, NULL);
    /* Reaped by GLib: the tool waits for the mail client to start. */
    g_spawn_async(NULL, (char **)argv->pdata, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL,
                  NULL, NULL, NULL);
    g_ptr_array_unref(argv);
    g_free(tool);
}

static void run(const char *choice, GtkWindow *window, const Shared *request)
{
    if (strcmp(choice, "link") == 0) {
        char *link = pgtk_trim_dup(request->text);
        pgtk_launch_uri(window, link);
        g_free(link);
    } else if (strcmp(choice, "copy-text") == 0) {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(window)), request->text);
    } else if (strcmp(choice, "copy-files") == 0) {
        GdkContentProvider *content = pgtk_file_list((const char *const *)request->files, request->file_count);
        gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(window)), content);
        g_object_unref(content);
    } else if (strcmp(choice, "mail") == 0) {
        mail(window, request);
    } else if ((strcmp(choice, "open") == 0 || strcmp(choice, "folder") == 0) && request->file_count > 0) {
        GFile *file = g_file_new_for_path(request->files[0]);
        if (choice[0] == 'o')
            pgtk_open_with(window, file);
        else
            pgtk_show_in_folder(window, file);
        g_object_unref(file);
    }
}

static void chosen(void *data, const char *choice)
{
    Shared *shared = data;
    GtkWindow *window = g_weak_ref_get(&shared->window);
    if (choice && window)
        run(choice, window, shared);
    if (window)
        g_object_unref(window);
}

/* Opens the share menu over `host`. Answers whether it opened. */
bool pgtk_share_open(PgtkShell *shell, GtkWindow *window, PamView *host, const pam_desktop_share_request *request)
{
    char *tool = mail_tool();
    size_t count;
    pam_desktop_menu_node *menu = pgtk_share_entries(request, tool != NULL, &count);
    g_free(tool);
    if (count == 0 || !gtk_widget_get_mapped(GTK_WIDGET(window))) {
        g_free(menu);
        return false;
    }
    Shared *shared = g_new0(Shared, 1);
    shared->text = g_strndup(request->text.ptr, request->text.len);
    shared->title = g_strndup(request->title.ptr, request->title.len);
    shared->files = g_new0(char *, request->files.count + 1);
    for (size_t i = 0; i < request->files.count; i++)
        shared->files[i] = g_strndup(request->files.items[i].ptr, request->files.items[i].len);
    shared->file_count = request->files.count;
    g_weak_ref_init(&shared->window, window);
    pgtk_shell_popup_menu(shell, host, anchor(host), menu, count, chosen, shared, shared_free);
    g_free(menu);
    return true;
}

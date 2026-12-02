/* NOT PORTED (stage 9 run 1): the peripheral modules of the Rust Win32
 * backend. Each function keeps the Rust name and signature and does what
 * the Rust code does when the platform feature is missing (no control, no
 * player, no dialog): the core sees "unsupported", never a crash.
 *
 *   input.rs        RichEdit text inputs           -> no native control
 *   media.rs        Media Foundation players       -> no video, no events
 *   webview.rs      WebView2                       -> no web view
 *   shell.rs        menus, tray, toasts, dialogs,  -> appearance, metrics,
 *                   taskbar, hot keys, alerts         clipboard and title bar
 *                                                     theme ported below;
 *                                                     the rest unsupported
 *   menu_theme.rs   dark menu bar painting         -> system menus
 *   instance.rs     single instance pipe           -> always first instance
 *   share.rs        DataTransferManager            -> false
 *   printing.rs     XPS print dialog               -> FAILED "not ported"
 *   accessibility.rs UI Automation providers       -> screen_reader_active
 *                                                     ported; no provider
 *   dragdrop.rs     OLE drag and drop              -> no drop target */
#include "w32.h"

/* ---- input.rs --------------------------------------------------------------- */

struct w32_input {
    bool multiline;
};

w32_input *input_host_new(bool multiline)
{
    w32_input *input = calloc(1, sizeof *input);
    input->multiline = multiline;
    return input;
}
void input_release(w32_app *app, w32_input *input) { free(input); }
bool input_is_enabled(const w32_input *input) { return false; }
void input_cancel_focus(w32_input *input) {}
void input_configure(w32_app *app, node_id id, const pam_desktop_input_config *config) {}
void input_set_text(w32_app *app, node_id id, pam_desktop_str text, bool has_selection, uint32_t start, uint32_t end)
{
}
void input_set_selection(w32_app *app, node_id id, uint32_t start, uint32_t end) {}
bool input_focus(w32_app *app, node_id id) { return false; }
void input_place(w32_app *app, node_id id, const w32_placement *placement) {}
void input_detach(w32_app *app, node_id id, HWND parent) {}
void input_parent_destroyed(w32_input *input, HWND parent) {}
void input_notification(w32_app *app, HWND control, uint32_t code) {}
bool input_control_colors(w32_app *app, HWND control, WPARAM wparam, LRESULT *result) { return false; }

/* ---- media.rs ---------------------------------------------------------------- */

struct w32_media {
    int unused;
};

w32_media *media_player_new(void) { return calloc(1, sizeof(w32_media)); }
void media_release(w32_app *app, w32_media *media) { free(media); }
void media_apply(w32_app *app, node_id id, const pam_desktop_media_state *state) {}
bool media_position(w32_app *app, node_id id, double *position, double *duration) { return false; }
bool media_tick(w32_app *app) { return false; }
void media_device_lost(w32_app *app) {}
void media_recover(w32_app *app) {}
void media_shutdown(w32_app *app) {}
void media_on_engine_event(w32_app *app, uint64_t player, uint32_t event, uintptr_t first, uint32_t second) {}
media_press media_press_at(w32_app *app, const node_id *path, size_t count, point p, node_id *scrub)
{
    return MEDIA_MISSED;
}
void media_hover(w32_app *app, window_id window, point p) {}
void media_scrub(w32_app *app, node_id id, const point *p, bool done) {}
bool media_paint_video(w32_media *media, ID2D1DeviceContext *context, w32_device *device, size2 size)
{
    return false;
}
void media_paint_controls(w32_media *media, ID2D1DeviceContext *context, w32_device *device, w32_graphics *graphics,
                          w32_text_engine *text, size2 size)
{
}

/* ---- webview.rs ------------------------------------------------------------------ */

struct w32_web {
    node_id id;
};

w32_web *web_host_new(node_id id)
{
    w32_web *web = calloc(1, sizeof *web);
    web->id = id;
    return web;
}
void web_release(w32_app *app, w32_web *web) { free(web); }
void web_apply(w32_app *app, node_id id, const pam_desktop_web_view_state *state) {}
bool web_focus(w32_app *app, node_id id) { return false; }
void web_place(w32_app *app, node_id id, const w32_placement *placement) {}
void web_detach(w32_app *app, node_id id, HWND parent) {}
void web_parent_destroyed(w32_web *web, HWND parent) {}
void web_window_moved(w32_app *app, window_id window) {}
void web_close_retired(void) {}
void web_shutdown(void) {}

/* ---- shell.rs (partial) ------------------------------------------------------------ */

struct w32_shell {
    int unused;
};

w32_shell *shell_new(void) { return calloc(1, sizeof(w32_shell)); }
void shell_free(w32_shell *shell) { free(shell); }

static bool registry_dword(const WCHAR *path, const WCHAR *value, DWORD *out)
{
    DWORD data = 0, size = sizeof data;
    if (RegGetValueW(HKEY_CURRENT_USER, path, value, RRF_RT_REG_DWORD, NULL, &data, &size) != ERROR_SUCCESS)
        return false;
    *out = data;
    return true;
}

bool shell_system_prefers_dark(void)
{
    DWORD value;
    return registry_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                          &value) &&
           value == 0;
}

float shell_text_scale(void)
{
    DWORD percent;
    if (!registry_dword(L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", &percent))
        return 1.0f;
    return clampf((float)percent / 100.0f, 0.5f, 4.0f);
}

bool shell_reduced_motion(void)
{
    BOOL enabled = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && !enabled;
}

float shell_refresh_rate(HWND hwnd)
{
    MONITORINFOEXW info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    DEVMODEW mode;
    memset(&mode, 0, sizeof mode);
    mode.dmSize = sizeof mode;
    bool found = GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&info) &&
                 EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    return found && mode.dmDisplayFrequency > 1 ? (float)mode.dmDisplayFrequency : 60.0f;
}

void shell_apply_title_bar_theme(HWND hwnd, bool dark)
{
    BOOL value = dark;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &value, sizeof value)))
        DwmSetWindowAttribute(hwnd, 19, &value, sizeof value);
}

static void refresh_appearance(w32_app *app)
{
    if (!app_borrow(app))
        return;
    bool dark = app_dark(app);
    app->theme = theme_new(dark);
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&app->scene.views, &at, &key, &value);) {
        w32_view *view = value;
        if (view->text)
            view->text->colored_for = 0;
    }
    VEC(HWND) windows = {0};
    for (size_t i = 0; i < app->scene.windows.len; i++) {
        scene_damage_all(&app->scene, app->scene.windows.data[i]->id);
        VEC_PUSH(windows, app->scene.windows.data[i]->hwnd);
    }
    app_release(app);
    for (size_t i = 0; i < windows.len; i++)
        shell_apply_title_bar_theme(windows.data[i], dark);
    menu_theme_apply(app, dark, windows.data, windows.len);
    VEC_FREE(windows);
}

void shell_set_appearance(w32_app *app, int8_t dark)
{
    bool changed = false;
    if (app_borrow(app)) {
        changed = app->forced_dark != dark;
        app->forced_dark = dark;
        app_release(app);
    }
    if (changed)
        refresh_appearance(app);
}

void shell_system_metrics_changed(w32_app *app)
{
    bool motion = shell_reduced_motion();
    float scale = shell_text_scale();
    bool changed = false;
    if (app_borrow(app)) {
        changed = app->reduced_motion != motion || fabsf(app->text_scale - scale) > FLT_EPSILON;
        app->reduced_motion = motion;
        app->text_scale = scale;
        app_release(app);
    }
    if (changed) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_METRICS_CHANGED};
        app_emit(app, &event);
    }
}

void shell_system_appearance_changed(w32_app *app)
{
    bool dark = shell_system_prefers_dark();
    bool changed = false;
    if (app_borrow(app)) {
        app->reduced_motion = shell_reduced_motion();
        changed = app->system_dark != dark;
        app->system_dark = dark;
        app_release(app);
    }
    if (changed) {
        refresh_appearance(app);
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_APPEARANCE_CHANGED};
        event.u.appearance_changed.dark = dark;
        app_emit(app, &event);
    }
}

void shell_clipboard_set_text(w32_app *app, pam_desktop_str text)
{
    WCHAR *units = wide_n(text.ptr, text.len);
    size_t count = wcslen(units) + 1;
    if (OpenClipboard(app->message_window)) {
        EmptyClipboard();
        HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, count * 2);
        if (block) {
            WCHAR *target = GlobalLock(block);
            if (!target) {
                GlobalFree(block);
            } else {
                memcpy(target, units, count * 2);
                GlobalUnlock(block);
                if (!SetClipboardData(CF_UNICODETEXT, block))
                    GlobalFree(block);
            }
        }
        CloseClipboard();
    }
    free(units);
}

/* NULL for None, malloc'ed. */
static char *clipboard_read(w32_app *app)
{
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(app->message_window))
        return NULL;
    char *text = NULL;
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle) {
        const WCHAR *source = GlobalLock(handle);
        if (source) {
            size_t units = GlobalSize(handle) / 2;
            /* `from_wide`: up to the first NUL. */
            size_t n = 0;
            while (n < units && source[n])
                n++;
            text = from_wide(source, (ptrdiff_t)n);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return text;
}

typedef struct clipboard_request {
    pam_desktop_clipboard_done done;
    void *context;
} clipboard_request;

static void clipboard_task(w32_app *app, void *data)
{
    clipboard_request *request = data;
    char *text = clipboard_read(app);
    if (text) {
        pam_desktop_str value = str_from(text);
        request->done(request->context, &value);
        free(text);
    } else {
        request->done(request->context, NULL);
    }
    app_pump(app);
}

void shell_clipboard_text(w32_app *app, pam_desktop_clipboard_done done, void *context)
{
    clipboard_request *request = malloc(sizeof *request);
    request->done = done;
    request->context = context;
    w32_task task = {clipboard_task, request, NULL};
    app_defer(app, task);
}

/* Not ported: TaskDialogIndirect. Answered as dismissed. */
void shell_show_alert(w32_app *app, window_id window, const pam_desktop_alert_config *alert,
                      pam_desktop_alert_done done, void *context)
{
    done(context, false, 0);
}
void shell_set_menu_bar(w32_app *app, pam_desktop_menu menu) {}
/* Not ported: TrackPopupMenuEx. Answered as dismissed. */
void shell_popup_menu(w32_app *app, window_id window, point position, pam_desktop_menu menu,
                      pam_desktop_menu_done done, void *context)
{
    done(context, NULL);
}
void shell_set_tray(w32_app *app, const pam_desktop_tray_config *tray) {}
/* Not ported: IFileOpenDialog. Answered as cancelled. */
void shell_pick_files(w32_app *app, window_id window, const pam_desktop_file_dialog_config *config,
                      pam_desktop_files_done done, void *context)
{
    done(context, NULL, 0);
}
void shell_notify(w32_app *app, const pam_desktop_notification_config *notification) {}
void shell_set_shortcuts(w32_app *app, const pam_desktop_shortcut *shortcuts, size_t count) {}
void shell_menu_command(w32_app *app, window_id window, uint32_t command) {}
void shell_hot_key(w32_app *app, int32_t id) {}
bool shell_translate_accelerator(w32_app *app, const MSG *message) { return false; }
void shell_taskbar_progress(HWND hwnd, bool has_value, float progress) {}
void shell_taskbar_badge(w32_app *app, bool has_value, uint32_t count) {}
void shell_shutdown(w32_app *app) {}

/* ---- menu_theme.rs ------------------------------------------------------------ */

void menu_theme_apply(w32_app *app, bool dark, const HWND *windows, size_t count) {}
bool menu_theme_draw_bar(HWND hwnd, UINT message, LPARAM lparam) { return false; }
void menu_theme_paint_bar_edge(HWND hwnd) {}

/* ---- instance.rs, share.rs, printing.rs ----------------------------------------- */

bool instance_acquire(const char *application_id, const char *launch_url, w32_instance_lock **lock)
{
    *lock = NULL;
    return false;
}
HWND instance_listen(w32_app *app) { return NULL; }
void instance_stop(HWND window) {}
void instance_release(w32_instance_lock *lock) {}

bool share_share(w32_app *app, window_id window, const pam_desktop_share_request *request) { return false; }
void share_shutdown(void) {}

void printing_print(HWND parent, const pam_desktop_print_document *document, pam_desktop_print_done done,
                    void *context)
{
    done(context, PAM_DESKTOP_PRINT_FAILED, str_from("Printing is not available in the C Win32 backend yet"));
}

/* ---- accessibility.rs, dragdrop.rs ------------------------------------------------- */

bool accessibility_get_object(w32_app *app, HWND hwnd, window_id window, WPARAM wparam, LPARAM lparam,
                              LRESULT *result)
{
    return false;
}
void accessibility_view_destroyed(w32_app *app, node_id id) {}
void accessibility_content_changed(w32_app *app, node_id id) {}
void accessibility_state_changed(w32_app *app, node_id id, const pam_desktop_accessibility *previous) {}
void accessibility_focus_changed(w32_app *app, node_id id) {}
bool accessibility_announce(w32_app *app, pam_desktop_str message, bool assertive) { return false; }
bool accessibility_screen_reader_active(void)
{
    BOOL active = FALSE;
    return SystemParametersInfoW(SPI_GETSCREENREADER, 0, &active, 0) && active;
}
void accessibility_window_destroyed(HWND hwnd) {}

void dragdrop_register(w32_app *app, HWND hwnd, window_id window) {}
void dragdrop_revoke(HWND hwnd) {}
void dragdrop_begin_text_drag(w32_app *app, window_id window, node_id source, pam_desktop_str text) {}

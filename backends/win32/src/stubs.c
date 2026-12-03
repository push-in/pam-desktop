/* NOT PORTED (stage 9 run 1): the peripheral modules of the Rust Win32
 * backend. Each function keeps the Rust name and signature and does what
 * the Rust code does when the platform feature is missing (no control, no
 * player, no dialog): the core sees "unsupported", never a crash.
 *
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
void accessibility_control_created(w32_app *app, node_id id, HWND control) {}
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

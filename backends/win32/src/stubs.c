/* NOT PORTED (stage 9 run 1): the peripheral modules of the Rust Win32
 * backend. Each function keeps the Rust name and signature and does what
 * the Rust code does when the platform feature is missing (no control, no
 * player, no dialog): the core sees "unsupported", never a crash.
 *
 *   menu_theme.rs   dark menu bar painting         -> system menus
 *   instance.rs     single instance pipe           -> always first instance
 *   share.rs        DataTransferManager            -> false
 *   printing.rs     XPS print dialog               -> FAILED "not ported"
 *   accessibility.rs UI Automation providers       -> screen_reader_active
 *                                                     ported; no provider
 *   dragdrop.rs     OLE drag and drop              -> no drop target */
#include "w32.h"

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

/* NOT PORTED (stage 9 run 1): the peripheral modules of the Rust Win32
 * backend. Each function keeps the Rust name and signature and does what
 * the Rust code does when the platform feature is missing (no control, no
 * player, no dialog): the core sees "unsupported", never a crash.
 *
 *   instance.rs     single instance pipe           -> always first instance
 *   share.rs        DataTransferManager            -> false
 *   printing.rs     XPS print dialog               -> FAILED "not ported"
 */
#include "w32.h"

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

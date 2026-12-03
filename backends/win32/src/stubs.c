/* NOT PORTED (stage 9 run 1): the peripheral modules of the Rust Win32
 * backend. Each function keeps the Rust name and signature and does what
 * the Rust code does when the platform feature is missing (no control, no
 * player, no dialog): the core sees "unsupported", never a crash.
 *
 *   share.rs        DataTransferManager            -> false
 *   printing.rs     XPS print dialog               -> FAILED "not ported"
 */
#include "w32.h"

/* ---- share.rs, printing.rs ----------------------------------------- */

bool share_share(w32_app *app, window_id window, const pam_desktop_share_request *request) { return false; }
void share_shutdown(void) {}

void printing_print(HWND parent, const pam_desktop_print_document *document, pam_desktop_print_done done,
                    void *context)
{
    done(context, PAM_DESKTOP_PRINT_FAILED, str_from("Printing is not available in the C Win32 backend yet"));
}

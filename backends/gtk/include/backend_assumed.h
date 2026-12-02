/*
 * backend_assumed.h: core helpers the GTK backend calls that are not part of
 * pam_desktop_backend.h (docs/backend-abi.md, "Helpers that backends call on
 * core values"). They belong to the C core headers of stages 5a/5e/5f/5h
 * and to the engine header (stage 1); until those land, these are the
 * signatures assumed here, and shim/core_shim.c implements them from the
 * Rust originals. Reconcile when the real headers exist.
 */
#ifndef PAM_DESKTOP_BACKEND_ASSUMED_H
#define PAM_DESKTOP_BACKEND_ASSUMED_H

#include "pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- i18n.rs (stage 5h) ------------------------------------------------ */

/* `i18n::Text`, in its declaration order. */
typedef enum pam_desktop_text_id {
    PAM_DESKTOP_TEXT_OK, PAM_DESKTOP_TEXT_SEARCH, PAM_DESKTOP_TEXT_OPEN_LINK,
    PAM_DESKTOP_TEXT_COPY, PAM_DESKTOP_TEXT_COPY_TEXT, PAM_DESKTOP_TEXT_COPY_FILE,
    PAM_DESKTOP_TEXT_COPY_FILES, PAM_DESKTOP_TEXT_SEND_BY_EMAIL, PAM_DESKTOP_TEXT_OPEN_WITH,
    PAM_DESKTOP_TEXT_SHOW_IN_FOLDER, PAM_DESKTOP_TEXT_ERROR_TITLE, PAM_DESKTOP_TEXT_ERROR_MESSAGE,
    PAM_DESKTOP_TEXT_TRY_AGAIN, PAM_DESKTOP_TEXT_ABOUT, PAM_DESKTOP_TEXT_ABOUT_APP,
    PAM_DESKTOP_TEXT_HIDE, PAM_DESKTOP_TEXT_HIDE_APP, PAM_DESKTOP_TEXT_HIDE_OTHERS,
    PAM_DESKTOP_TEXT_SHOW_ALL, PAM_DESKTOP_TEXT_QUIT, PAM_DESKTOP_TEXT_QUIT_APP,
    PAM_DESKTOP_TEXT_UNDO, PAM_DESKTOP_TEXT_REDO, PAM_DESKTOP_TEXT_CUT, PAM_DESKTOP_TEXT_PASTE,
    PAM_DESKTOP_TEXT_SELECT_ALL, PAM_DESKTOP_TEXT_MINIMIZE, PAM_DESKTOP_TEXT_ZOOM,
    PAM_DESKTOP_TEXT_ENTER_FULL_SCREEN, PAM_DESKTOP_TEXT_CLOSE, PAM_DESKTOP_TEXT_WINDOW,
    PAM_DESKTOP_TEXT_EDIT, PAM_DESKTOP_TEXT_SERVICES, PAM_DESKTOP_TEXT_SETTINGS
} pam_desktop_text_id;

/* `i18n::text`: static UTF-8. */
const char *pam_desktop_i18n_text(pam_desktop_text_id text);
/* `i18n::menu_label(label, role, app)`: `role` is PAM_DESKTOP_UNSET or a
 * pam_desktop_menu_role, `app` NULL for None. malloc'ed (free()). */
char *pam_desktop_i18n_menu_label(const char *label, int8_t role, const char *app);

/* ---- engine font_family.rs (stage 1) ------------------------------------ */

typedef enum pam_desktop_family_kind {
    PAM_DESKTOP_FAMILY_ASSET,     /* asset://fonts/Inter.ttf */
    PAM_DESKTOP_FAMILY_SYSTEM_UI, /* system-ui, system, sans-serif */
    PAM_DESKTOP_FAMILY_MONOSPACE,
    PAM_DESKTOP_FAMILY_SERIF,
    PAM_DESKTOP_FAMILY_ROUNDED,
    PAM_DESKTOP_FAMILY_NAMED
} pam_desktop_family_kind;

/* `font_family::families(list)`: `each` for every entry of a CSS
 * font-family list, in order, empty ones skipped; `name`/`len` is the
 * trimmed, unquoted entry. */
void pam_desktop_font_families(const char *list,
                               void (*each)(void *data, pam_desktop_family_kind kind,
                                            const char *name, size_t len),
                               void *data);

#ifdef __cplusplus
}
#endif

#endif

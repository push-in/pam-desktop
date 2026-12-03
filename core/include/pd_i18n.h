/* Default copy of the host chrome that has no text from PHP (i18n.rs): share
 * menu, alert button, search placeholder fallback, release error screen and
 * the labels of standard menu roles. English is the base, with Portuguese
 * and Spanish. The language is the one the app chose (`i18n.locale`), else
 * the process locale. Every backend uses it.
 *
 * The backend-facing names (`pam_desktop_text_id`, `pam_desktop_i18n_text`,
 * `pam_desktop_i18n_menu_label`) are the ones the GTK backend assumed in
 * backends/gtk/include/backend_assumed.h; the declarations are identical. */
#ifndef PD_I18N_H
#define PD_I18N_H

#include "pam_desktop_backend.h"
#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `i18n::Text`, in its declaration order. */
#ifndef PAM_DESKTOP_BACKEND_ASSUMED_H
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

/* `i18n::text`: static UTF-8 in the chosen language. */
const char *pam_desktop_i18n_text(pam_desktop_text_id text);
/* `i18n::menu_label(label, role, app)`: `role` is PAM_DESKTOP_UNSET or a
 * pam_desktop_menu_role, `app` NULL for None. malloc'ed (free()). */
char *pam_desktop_i18n_menu_label(const char *label, int8_t role, const char *app);
#endif

#define PD_TEXT_COUNT ((int)PAM_DESKTOP_TEXT_SETTINGS + 1)

/* Private `Language` of i18n.rs (the discriminants are its values). */
typedef enum pd_language { PD_LANGUAGE_ENGLISH = 1, PD_LANGUAGE_PORTUGUESE = 2, PD_LANGUAGE_SPANISH = 3 } pd_language;

/* `language_of`: the primary subtag of a BCP 47 or POSIX tag. */
pd_language pd_i18n_language_of(pd_str tag);
/* `translate` */
const char *pd_i18n_translate(pd_language language, pam_desktop_text_id text);
/* `set_locale`: follows `tag` (`pt-BR`, `es_ES.UTF-8`); empty (after trimming)
 * goes back to the process locale. Any thread. */
void pd_i18n_set_locale(pd_str tag);
/* `text` (same as pam_desktop_i18n_text). */
const char *pd_i18n_text(pam_desktop_text_id text);
/* `text_with_app`: `{app}` replaced by `app` (malloc'd). */
char *pd_i18n_text_with_app(pam_desktop_text_id text, pd_str app);
/* `menu_role`: the default label of a standard menu role, named after
 * `app` when given and not empty (`app` NULL is None). malloc'd. */
char *pd_i18n_menu_role(pam_desktop_menu_role role, const pd_str *app);
/* `menu_label`: `label`, or the role's default label when `label` is blank
 * (Unicode whitespace) and a role is given (`role` < 0 is None). malloc'd. */
char *pd_i18n_menu_label(pd_str label, int role, const pd_str *app);

#ifdef __cplusplus
}
#endif

#endif

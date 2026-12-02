/*
 * Stand-ins for core functions other stages own (engine font_family from
 * stage 1, i18n from stage 5h), so that the backend builds and its tests run
 * on their own. Drop this file when those land; the signatures are the ones
 * of include/backend_assumed.h. Each function mirrors its Rust original;
 * i18n is English only here (the core picks the language).
 */
#include "../include/backend_assumed.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* font_family.rs Family::parse + families. */
void pam_desktop_font_families(const char *list,
                               void (*each)(void *data, pam_desktop_family_kind kind,
                                            const char *name, size_t len),
                               void *data)
{
    const char *p = list;
    for (;;) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        const char *s = p, *e = p + n;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        while (s < e && (*s == '"' || *s == '\'')) s++;
        while (e > s && (e[-1] == '"' || e[-1] == '\'')) e--;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        size_t len = (size_t)(e - s);
        if (len) {
            pam_desktop_family_kind kind = PAM_DESKTOP_FAMILY_NAMED;
            if (len >= 8 && strncmp(s, "asset://", 8) == 0)
                kind = PAM_DESKTOP_FAMILY_ASSET;
            else if ((len == 9 && strncasecmp(s, "system-ui", 9) == 0) ||
                     (len == 6 && strncasecmp(s, "system", 6) == 0) ||
                     (len == 10 && strncasecmp(s, "sans-serif", 10) == 0))
                kind = PAM_DESKTOP_FAMILY_SYSTEM_UI;
            else if (len == 9 && strncasecmp(s, "monospace", 9) == 0)
                kind = PAM_DESKTOP_FAMILY_MONOSPACE;
            else if (len == 5 && strncasecmp(s, "serif", 5) == 0)
                kind = PAM_DESKTOP_FAMILY_SERIF;
            each(data, kind, s, len);
        }
        if (!end)
            break;
        p = end + 1;
    }
}

/* i18n.rs, English. */
static const char *const ENGLISH[] = {
    "OK", "Search", "Open link", "Copy", "Copy text", "Copy file", "Copy files",
    "Send by e-mail…", "Open with…", "Show in folder", "Something went wrong",
    "The app hit an unexpected problem. Try again to continue.", "Try again", "About", "About {app}", "Hide",
    "Hide {app}", "Hide Others", "Show All", "Quit", "Quit {app}", "Undo", "Redo", "Cut", "Paste",
    "Select All", "Minimize", "Zoom", "Enter Full Screen", "Close", "Window", "Edit", "Services",
    "Settings…",
};

const char *pam_desktop_i18n_text(pam_desktop_text_id text)
{
    return (size_t)text < sizeof ENGLISH / sizeof *ENGLISH ? ENGLISH[text] : "";
}

char *pam_desktop_i18n_menu_label(const char *label, int8_t role_or_unset, const char *app)
{
    bool blank = true;
    for (const char *p = label; *p; p++)
        if (!isspace((unsigned char)*p))
            blank = false;
    if (role_or_unset < 0 || !blank)
        return strdup(label);
    pam_desktop_menu_role role = (pam_desktop_menu_role)role_or_unset;
    static const pam_desktop_text_id PLAIN[] = {
        PAM_DESKTOP_TEXT_QUIT, PAM_DESKTOP_TEXT_ABOUT, PAM_DESKTOP_TEXT_SETTINGS,
        PAM_DESKTOP_TEXT_UNDO, PAM_DESKTOP_TEXT_REDO, PAM_DESKTOP_TEXT_CUT, PAM_DESKTOP_TEXT_COPY,
        PAM_DESKTOP_TEXT_PASTE, PAM_DESKTOP_TEXT_SELECT_ALL, PAM_DESKTOP_TEXT_MINIMIZE,
        PAM_DESKTOP_TEXT_ZOOM, PAM_DESKTOP_TEXT_ENTER_FULL_SCREEN, PAM_DESKTOP_TEXT_CLOSE,
        PAM_DESKTOP_TEXT_HIDE, PAM_DESKTOP_TEXT_HIDE_OTHERS, PAM_DESKTOP_TEXT_SHOW_ALL,
    };
    pam_desktop_text_id with_app = role == PAM_DESKTOP_MENU_ROLE_QUIT    ? PAM_DESKTOP_TEXT_QUIT_APP
                                   : role == PAM_DESKTOP_MENU_ROLE_ABOUT ? PAM_DESKTOP_TEXT_ABOUT_APP
                                   : role == PAM_DESKTOP_MENU_ROLE_HIDE  ? PAM_DESKTOP_TEXT_HIDE_APP
                                                                         : (pam_desktop_text_id)-1;
    if ((int)with_app >= 0 && app && *app) {
        const char *pattern = pam_desktop_i18n_text(with_app);
        const char *at = strstr(pattern, "{app}");
        size_t total = strlen(pattern) - 5 + strlen(app) + 1;
        char *out = malloc(total);
        size_t head = (size_t)(at - pattern);
        memcpy(out, pattern, head);
        strcpy(out + head, app);
        strcat(out, at + 5);
        return out;
    }
    return strdup(pam_desktop_i18n_text(PLAIN[role]));
}

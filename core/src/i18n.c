/* Default copy of the host chrome (i18n.rs). */
#include "pd_i18n.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "pd_core_modules.h"
#include "pd_unicode.h"

/* English, Portuguese, Spanish: `translate`'s match, one row per Text. */
static const char *const CATALOG[PD_TEXT_COUNT][3] = {
    {"OK", "OK", "OK"},
    {"Search", "Buscar", "Buscar"},
    {"Open link", "Abrir link", "Abrir enlace"},
    {"Copy", "Copiar", "Copiar"},
    {"Copy text", "Copiar texto", "Copiar texto"},
    {"Copy file", "Copiar arquivo", "Copiar archivo"},
    {"Copy files", "Copiar arquivos", "Copiar archivos"},
    {"Send by e-mail\xE2\x80\xA6", "Enviar por e-mail\xE2\x80\xA6", "Enviar por correo\xE2\x80\xA6"},
    {"Open with\xE2\x80\xA6", "Abrir com\xE2\x80\xA6", "Abrir con\xE2\x80\xA6"},
    {"Show in folder", "Mostrar na pasta", "Mostrar en la carpeta"},
    {"Something went wrong", "Algo deu errado", "Algo sali\xC3\xB3 mal"},
    {"The app hit an unexpected problem. Try again to continue.",
     "O app encontrou um problema inesperado. Tente novamente para continuar.",
     "La aplicaci\xC3\xB3n encontr\xC3\xB3 un problema inesperado. Int\xC3\xA9ntelo de nuevo para continuar."},
    {"Try again", "Tentar novamente", "Intentar de nuevo"},
    {"About", "Sobre", "Acerca de"},
    {"About {app}", "Sobre o {app}", "Acerca de {app}"},
    {"Hide", "Ocultar", "Ocultar"},
    {"Hide {app}", "Ocultar {app}", "Ocultar {app}"},
    {"Hide Others", "Ocultar outros", "Ocultar otros"},
    {"Show All", "Mostrar tudo", "Mostrar todo"},
    {"Quit", "Sair", "Salir"},
    {"Quit {app}", "Encerrar {app}", "Salir de {app}"},
    {"Undo", "Desfazer", "Deshacer"},
    {"Redo", "Refazer", "Rehacer"},
    {"Cut", "Recortar", "Cortar"},
    {"Paste", "Colar", "Pegar"},
    {"Select All", "Selecionar tudo", "Seleccionar todo"},
    {"Minimize", "Minimizar", "Minimizar"},
    {"Zoom", "Zoom", "Zoom"},
    {"Enter Full Screen", "Entrar em tela cheia", "Entrar en pantalla completa"},
    {"Close", "Fechar", "Cerrar"},
    {"Window", "Janela", "Ventana"},
    {"Edit", "Editar", "Editar"},
    {"Services", "Servi\xC3\xA7os", "Servicios"},
    {"Settings\xE2\x80\xA6", "Ajustes\xE2\x80\xA6", "Ajustes\xE2\x80\xA6"},
};

/* 0: not chosen yet (the process locale is read on first use). */
static _Atomic uint8_t LANGUAGE;

/* `str::trim` (Unicode White_Space). */
static pd_str trim(pd_str text) {
    size_t start = 0, end = text.len;
    while (start < end) {
        size_t next = start;
        uint32_t c = pd_utf8_next(text.ptr, end, &next);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        start = next;
    }
    while (end > start) {
        size_t before = end;
        uint32_t c = pd_utf8_prev(text.ptr, &before);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = before;
    }
    return pd_str_make(text.ptr + start, end - start);
}

pd_language pd_i18n_language_of(pd_str tag) {
    tag = trim(tag);
    size_t end = 0;
    while (end < tag.len && tag.ptr[end] != '-' && tag.ptr[end] != '_' && tag.ptr[end] != '.' && tag.ptr[end] != '@') {
        end++;
    }
    if (end == 2) {
        char a = tag.ptr[0], b = tag.ptr[1];
        a = (char)(a >= 'A' && a <= 'Z' ? a + 32 : a);
        b = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b);
        if (a == 'p' && b == 't') {
            return PD_LANGUAGE_PORTUGUESE;
        }
        if (a == 'e' && b == 's') {
            return PD_LANGUAGE_SPANISH;
        }
    }
    return PD_LANGUAGE_ENGLISH;
}

const char *pd_i18n_translate(pd_language language, pam_desktop_text_id text) {
    if ((int)text < 0 || (int)text >= PD_TEXT_COUNT || language < PD_LANGUAGE_ENGLISH || language > PD_LANGUAGE_SPANISH) {
        return "";
    }
    return CATALOG[text][language - 1];
}

void pd_i18n_set_locale(pd_str tag) {
    pd_language language;
    if (trim(tag).len == 0) {
        char *system = pd_locale_tag();
        language = pd_i18n_language_of(pd_str_c(system));
        free(system);
    } else {
        language = pd_i18n_language_of(tag);
    }
    atomic_store_explicit(&LANGUAGE, (uint8_t)language, memory_order_relaxed);
}

static pd_language language(void) {
    for (;;) {
        uint8_t value = atomic_load_explicit(&LANGUAGE, memory_order_relaxed);
        if (value >= 1 && value <= 3) {
            return (pd_language)value;
        }
        pd_i18n_set_locale(pd_str_make("", 0));
    }
}

const char *pd_i18n_text(pam_desktop_text_id text) { return pd_i18n_translate(language(), text); }

const char *pam_desktop_i18n_text(pam_desktop_text_id text) { return pd_i18n_text(text); }

/* `str::replace("{app}", app)` */
static char *replace_app(const char *pattern, pd_str app) {
    pd_string out = {0};
    const char *rest = pattern;
    for (;;) {
        const char *at = strstr(rest, "{app}");
        if (!at) {
            pd_string_push(&out, rest, strlen(rest));
            break;
        }
        pd_string_push(&out, rest, (size_t)(at - rest));
        pd_string_push_str(&out, app);
        rest = at + 5;
    }
    return pd_string_finish(&out);
}

char *pd_i18n_text_with_app(pam_desktop_text_id text, pd_str app) { return replace_app(pd_i18n_text(text), app); }

static char *owned(const char *text) { return pd_xstrndup(text, strlen(text)); }

char *pd_i18n_menu_role(pam_desktop_menu_role role, const pd_str *app) {
    pam_desktop_text_id plain, with_app;
    switch (role) {
    case PAM_DESKTOP_MENU_ROLE_ABOUT: plain = PAM_DESKTOP_TEXT_ABOUT, with_app = PAM_DESKTOP_TEXT_ABOUT_APP; break;
    case PAM_DESKTOP_MENU_ROLE_HIDE: plain = PAM_DESKTOP_TEXT_HIDE, with_app = PAM_DESKTOP_TEXT_HIDE_APP; break;
    case PAM_DESKTOP_MENU_ROLE_QUIT: plain = PAM_DESKTOP_TEXT_QUIT, with_app = PAM_DESKTOP_TEXT_QUIT_APP; break;
    case PAM_DESKTOP_MENU_ROLE_PREFERENCES: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_SETTINGS));
    case PAM_DESKTOP_MENU_ROLE_UNDO: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_UNDO));
    case PAM_DESKTOP_MENU_ROLE_REDO: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_REDO));
    case PAM_DESKTOP_MENU_ROLE_CUT: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_CUT));
    case PAM_DESKTOP_MENU_ROLE_COPY: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_COPY));
    case PAM_DESKTOP_MENU_ROLE_PASTE: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_PASTE));
    case PAM_DESKTOP_MENU_ROLE_SELECT_ALL: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_SELECT_ALL));
    case PAM_DESKTOP_MENU_ROLE_MINIMIZE: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_MINIMIZE));
    case PAM_DESKTOP_MENU_ROLE_ZOOM: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_ZOOM));
    case PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_ENTER_FULL_SCREEN));
    case PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_CLOSE));
    case PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_HIDE_OTHERS));
    case PAM_DESKTOP_MENU_ROLE_SHOW_ALL: return owned(pd_i18n_text(PAM_DESKTOP_TEXT_SHOW_ALL));
    default: return owned("");
    }
    if (app && app->len > 0) {
        return pd_i18n_text_with_app(with_app, *app);
    }
    return owned(pd_i18n_text(plain));
}

char *pd_i18n_menu_label(pd_str label, int role, const pd_str *app) {
    if (role >= 0 && trim(label).len == 0) {
        return pd_i18n_menu_role((pam_desktop_menu_role)role, app);
    }
    return pd_xstrndup(label.ptr ? label.ptr : "", label.len);
}

char *pam_desktop_i18n_menu_label(const char *label, int8_t role, const char *app) {
    pd_str name = pd_str_c(app);
    return pd_i18n_menu_label(pd_str_c(label ? label : ""), role, app ? &name : NULL);
}

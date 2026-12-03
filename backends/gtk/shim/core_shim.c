/*
 * Stand-ins for the core functions still assumed in include/backend_assumed.h
 * (engine font_family from stage 1, system.rs locale_tag from stage 5h's
 * module set). Each mirrors its Rust original. Drop this file when those
 * land.
 */
#include "../include/backend_assumed.h"

#include <glib.h>

#include <ctype.h>
#include <float.h>
#include <math.h>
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

/* input_format.rs system_locale + modules/system.rs locale_tag. */
char *pd_locale_tag(void)
{
    static const char *const NAMES[] = {"LC_ALL", "LC_NUMERIC", "LANG"};
    const char *raw = "en-US";
    for (size_t i = 0; i < 3; i++) {
        const char *value = getenv(NAMES[i]);
        /* `std::env::var` fails on values that are not UTF-8. */
        if (value && g_utf8_validate(value, -1, NULL) && *value && strcmp(value, "C") != 0 &&
            strcmp(value, "POSIX") != 0) {
            raw = value;
            break;
        }
    }
    size_t end = strcspn(raw, ".@");
    if (end == 0)
        return strdup("en-US");
    char *tag = strndup(raw, end);
    for (char *c = tag; *c; c++)
        if (*c == '_')
            *c = '-';
    return tag;
}

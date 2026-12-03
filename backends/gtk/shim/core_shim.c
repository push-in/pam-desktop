/*
 * Stand-in for the core function still assumed in include/backend_assumed.h
 * (system.rs locale_tag from stage 5h's module set). It mirrors its Rust
 * original. Drop this file when it lands.
 */
#include "../include/backend_assumed.h"

#include <glib.h>

#include <stdlib.h>
#include <string.h>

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

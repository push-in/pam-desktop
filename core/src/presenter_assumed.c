/* ASSUMED: i18n.rs (stage 5h) as the presenters use it (see
 * pd_presenter_assumed.h). To reconcile with 5h's pd_i18n. */
#include <stdlib.h>

#include "pd_presenter_assumed.h"
#include "pd_unicode.h"

/* ---- i18n ------------------------------------------------------------------------------ */

/* 0: not chosen yet; 1 English, 2 Portuguese, 3 Spanish. */
static uint8_t LANGUAGE;

static pd_str trim(pd_str text) {
    size_t start = 0, end = text.len;
    while (start < end) {
        size_t at = start;
        uint32_t c = pd_utf8_next(text.ptr, text.len, &at);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        start = at;
    }
    while (end > start) {
        size_t at = end;
        uint32_t c = pd_utf8_prev(text.ptr, &at);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = at;
    }
    return pd_str_make(text.ptr + start, end - start);
}

static uint8_t language_of(pd_str tag) {
    tag = trim(tag);
    size_t n = 0;
    while (n < tag.len && tag.ptr[n] != '-' && tag.ptr[n] != '_' && tag.ptr[n] != '.' && tag.ptr[n] != '@') {
        n++;
    }
    if (n == 2) {
        char a = tag.ptr[0], b = tag.ptr[1];
        a = (char)(a >= 'A' && a <= 'Z' ? a + 32 : a);
        b = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b);
        if (a == 'p' && b == 't') {
            return 2;
        }
        if (a == 'e' && b == 's') {
            return 3;
        }
    }
    return 1;
}

/* modules/system.rs `locale_tag` over input_format.rs `system_locale`. */
static uint8_t process_language(void) {
    static const char *names[] = {"LC_ALL", "LC_NUMERIC", "LANG"};
    const char *raw = "en-US";
    for (size_t i = 0; i < 3; i++) {
        const char *value = getenv(names[i]);
        if (value && *value && strcmp(value, "C") != 0 && strcmp(value, "POSIX") != 0) {
            raw = value;
            break;
        }
    }
    size_t n = 0;
    while (raw[n] && raw[n] != '.' && raw[n] != '@') {
        n++;
    }
    /* `replace('_', "-")` does not change the primary subtag. */
    return n == 0 ? 1 : language_of(pd_str_make(raw, n));
}

void pd_i18n_set_locale(pd_str tag) { LANGUAGE = trim(tag).len == 0 ? process_language() : language_of(tag); }

pd_str pd_i18n_search_text(void) {
    if (LANGUAGE == 0) {
        LANGUAGE = process_language();
    }
    return pd_str_c(LANGUAGE == 1 ? "Search" : "Buscar");
}

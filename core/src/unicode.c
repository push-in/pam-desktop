/* Unicode classes and case mapping (Rust core::unicode semantics). */
#include "pd_unicode.h"

#include "unicode_tables.inc"

static bool in_ranges(const uint32_t (*table)[2], size_t count, uint32_t c) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (c < table[mid][0]) {
            high = mid;
        } else if (c > table[mid][1]) {
            low = mid + 1;
        } else {
            return true;
        }
    }
    return false;
}

#define IN(table, c) in_ranges(table, sizeof(table) / sizeof(table[0]), c)

bool pd_char_is_whitespace(uint32_t c) {
    if (c < 0x80) {
        return c == ' ' || (c >= 0x09 && c <= 0x0D);
    }
    return IN(WHITESPACE, c);
}

bool pd_char_is_alphanumeric(uint32_t c) {
    if (c < 0x80) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    }
    return IN(ALPHANUMERIC, c);
}

static bool case_ignorable(uint32_t c) { return IN(CASE_IGNORABLE, c); }

static bool cased_not_ignorable(uint32_t c) { return IN(CASED_NOT_IGNORABLE, c); }

static size_t map_char(const uint32_t (*table)[4], size_t count, uint32_t c, uint32_t out[3]) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (c < table[mid][0]) {
            high = mid;
        } else if (c > table[mid][0]) {
            low = mid + 1;
        } else {
            size_t n = 0;
            for (size_t i = 1; i < 4 && (i == 1 || table[mid][i] != 0); i++) {
                out[n++] = table[mid][i];
            }
            return n;
        }
    }
    out[0] = c;
    return 1;
}

size_t pd_char_to_uppercase(uint32_t c, uint32_t out[3]) {
    if (c < 0x80) {
        out[0] = (c >= 'a' && c <= 'z') ? c - 32 : c;
        return 1;
    }
    return map_char(UPPER_MAP, UPPER_MAP_COUNT, c, out);
}

size_t pd_char_to_lowercase(uint32_t c, uint32_t out[3]) {
    if (c < 0x80) {
        out[0] = (c >= 'A' && c <= 'Z') ? c + 32 : c;
        return 1;
    }
    return map_char(LOWER_MAP, LOWER_MAP_COUNT, c, out);
}

void pd_str_to_uppercase(pd_str text, pd_string *out) {
    size_t offset = 0;
    while (offset < text.len) {
        uint32_t mapped[3];
        size_t n = pd_char_to_uppercase(pd_utf8_next(text.ptr, text.len, &offset), mapped);
        for (size_t i = 0; i < n; i++) {
            pd_string_push_char(out, mapped[i]);
        }
    }
}

/* `case_ignorable_then_cased` over the chars before `end`, backwards. */
static bool cased_before(pd_str text, size_t end) {
    while (end > 0) {
        uint32_t c = pd_utf8_prev(text.ptr, &end);
        if (!case_ignorable(c)) {
            return cased_not_ignorable(c);
        }
    }
    return false;
}

/* The same over the chars from `start`, forwards. */
static bool cased_after(pd_str text, size_t start) {
    while (start < text.len) {
        uint32_t c = pd_utf8_next(text.ptr, text.len, &start);
        if (!case_ignorable(c)) {
            return cased_not_ignorable(c);
        }
    }
    return false;
}

void pd_str_to_lowercase(pd_str text, pd_string *out) {
    size_t offset = 0;
    while (offset < text.len) {
        size_t at = offset;
        uint32_t c = pd_utf8_next(text.ptr, text.len, &offset);
        if (c == 0x03A3) {
            /* Σ maps to ς at the end of a word (Unicode 7.0 §3.13). */
            bool word_final = cased_before(text, at) && !cased_after(text, offset);
            pd_string_push_char(out, word_final ? 0x03C2 : 0x03C3);
            continue;
        }
        uint32_t mapped[3];
        size_t n = pd_char_to_lowercase(c, mapped);
        for (size_t i = 0; i < n; i++) {
            pd_string_push_char(out, mapped[i]);
        }
    }
}

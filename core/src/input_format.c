/* Input masks (input_format.rs). */
#include "pd_input_format.h"

#include <stdlib.h>

#include "pd_unicode.h"

/* ---- helpers ---------------------------------------------------------------- */

static uint32_t *chars_of(pd_str text, size_t *count) {
    uint32_t *chars = pd_xmalloc(sizeof(uint32_t) * (text.len + 1));
    size_t n = 0, offset = 0;
    while (offset < text.len) {
        chars[n++] = pd_utf8_next(text.ptr, text.len, &offset);
    }
    *count = n;
    return chars;
}

static bool is_ascii_digit(uint32_t c) { return c >= '0' && c <= '9'; }

/* `digits()`: `is_numeric() && is_ascii_digit()`, i.e. ASCII digits. */
static size_t count_digits(pd_str text) {
    size_t n = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (is_ascii_digit((unsigned char)text.ptr[i])) {
            n++;
        }
    }
    return n;
}

static pd_string string_of(pd_str text) {
    pd_string out = {0};
    pd_string_push(&out, text.ptr, text.len);
    if (!out.ptr) {
        pd_string_push(&out, "", 0);
    }
    return out;
}

static pd_string empty_string(void) { return string_of(pd_str_make("", 0)); }

static pd_str trim_start(pd_str text) {
    size_t offset = 0;
    while (offset < text.len) {
        size_t next = offset;
        uint32_t c = pd_utf8_next(text.ptr, text.len, &next);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        offset = next;
    }
    return pd_str_make(text.ptr + offset, text.len - offset);
}

static pd_str trim_end(pd_str text) {
    size_t end = text.len;
    while (end > 0) {
        size_t previous = end;
        uint32_t c = pd_utf8_prev(text.ptr, &previous);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = previous;
    }
    return pd_str_make(text.ptr, end);
}

static bool starts_with(pd_str text, pd_str prefix) {
    return text.len >= prefix.len && memcmp(text.ptr, prefix.ptr, prefix.len) == 0;
}

static bool ends_with(pd_str text, pd_str suffix) {
    return text.len >= suffix.len && memcmp(text.ptr + text.len - suffix.len, suffix.ptr, suffix.len) == 0;
}

static bool contains_byte(pd_str text, char byte) { return text.len > 0 && memchr(text.ptr, byte, text.len) != NULL; }

/* Thousands and decimal separators of a BCP-47 locale. */
static void separators(pd_str locale, const char **thousands, const char **decimal) {
    size_t end = 0;
    while (end < locale.len && locale.ptr[end] != '-' && locale.ptr[end] != '_' && locale.ptr[end] != '.') {
        end++;
    }
    char language[8];
    if (end >= sizeof language) {
        *thousands = ",";
        *decimal = ".";
        return;
    }
    for (size_t i = 0; i < end; i++) {
        char c = locale.ptr[i];
        language[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    language[end] = 0;
    static const char *const dot_comma[] = {"pt", "de", "es", "it", "nl", "id", "tr", "da", "el", "hr", "sl", "ro", "vi"};
    static const char *const space_comma[] = {"fr", "nb", "no", "sv", "fi", "cs", "sk", "pl", "ru", "uk", "bg", "hu"};
    for (size_t i = 0; i < sizeof dot_comma / sizeof *dot_comma; i++) {
        if (strcmp(language, dot_comma[i]) == 0) {
            *thousands = ".";
            *decimal = ",";
            return;
        }
    }
    for (size_t i = 0; i < sizeof space_comma / sizeof *space_comma; i++) {
        if (strcmp(language, space_comma[i]) == 0) {
            *thousands = "\xE2\x80\xAF"; /* U+202F */
            *decimal = ",";
            return;
        }
    }
    if (strcmp(language, "ch") == 0) {
        *thousands = "'";
        *decimal = ".";
        return;
    }
    *thousands = ",";
    *decimal = ".";
}

/* `grouping.contains(ch)` for a one-character separator. */
static bool grouping_contains(const char *grouping, uint32_t c) {
    size_t offset = 0;
    size_t length = strlen(grouping);
    while (offset < length) {
        if (pd_utf8_next(grouping, length, &offset) == c) {
            return true;
        }
    }
    return false;
}

typedef struct decimal_parts {
    bool negative;
    pd_string whole;
    pd_string fraction;
    bool has_decimal;
} decimal_parts;

static void decimal_parts_free(decimal_parts *parts) {
    pd_string_free(&parts->whole);
    pd_string_free(&parts->fraction);
}

/* `decimal_parts`: false is `None`. */
static bool split_decimal(pd_str value, pd_str prefix, pd_str suffix, pd_str locale, uint8_t maximum_decimals,
                          decimal_parts *out) {
    memset(out, 0, sizeof *out);
    out->whole = empty_string();
    out->fraction = empty_string();
    value = trim_end(trim_start(value));
    if (prefix.len > 0) {
        if (starts_with(value, prefix)) {
            value = pd_str_make(value.ptr + prefix.len, value.len - prefix.len);
        }
        value = trim_start(value);
    }
    if (suffix.len > 0) {
        if (ends_with(value, suffix)) {
            value.len -= suffix.len;
        }
        value = trim_end(value);
    }
    if (value.len == 0) {
        return true;
    }
    bool negative = value.ptr[0] == '-';
    if (value.ptr[0] == '-' || value.ptr[0] == '+') {
        value = pd_str_make(value.ptr + 1, value.len - 1);
    }
    const char *grouping, *decimal;
    separators(locale, &grouping, &decimal);
    char separator = decimal[0];
    /* `value.split(decimal)`: whole, fraction, and no third piece. */
    pd_str whole = value, fraction = {0};
    bool has_fraction = false;
    const char *first = value.len ? memchr(value.ptr, separator, value.len) : NULL;
    if (first) {
        whole = pd_str_make(value.ptr, (size_t)(first - value.ptr));
        pd_str rest = pd_str_make(first + 1, value.len - whole.len - 1);
        if (contains_byte(rest, separator)) {
            decimal_parts_free(out);
            return false;
        }
        fraction = rest;
        has_fraction = true;
    }
    char alternate = 0;
    if (!has_fraction && separator != ',' && contains_byte(value, ',')) {
        alternate = ',';
    } else if (!has_fraction && separator != '.' && contains_byte(value, '.')) {
        alternate = '.';
    }
    if (alternate) {
        /* `value.split(alternate)`: the first two pieces only. */
        const char *at = memchr(value.ptr, alternate, value.len);
        whole = pd_str_make(value.ptr, (size_t)(at - value.ptr));
        pd_str rest = pd_str_make(at + 1, value.len - whole.len - 1);
        const char *next = rest.len ? memchr(rest.ptr, alternate, rest.len) : NULL;
        fraction = next ? pd_str_make(rest.ptr, (size_t)(next - rest.ptr)) : rest;
        has_fraction = true;
    }
    if (whole.len == 0 && !has_fraction) {
        decimal_parts_free(out);
        return false;
    }
    {
        size_t offset = 0;
        while (offset < whole.len) {
            uint32_t c = pd_utf8_next(whole.ptr, whole.len, &offset);
            if (!(is_ascii_digit(c) || grouping_contains(grouping, c))) {
                decimal_parts_free(out);
                return false;
            }
        }
    }
    pd_string kept = {0};
    {
        size_t offset = 0;
        while (offset < whole.len) {
            uint32_t c = pd_utf8_next(whole.ptr, whole.len, &offset);
            if (!grouping_contains(grouping, c)) {
                pd_string_push_char(&kept, c);
            }
        }
    }
    if (!has_fraction) {
        fraction = pd_str_make("", 0);
    }
    for (size_t i = 0; i < fraction.len; i++) {
        if (!is_ascii_digit((unsigned char)fraction.ptr[i])) {
            pd_string_free(&kept);
            decimal_parts_free(out);
            return false;
        }
    }
    size_t taken = fraction.len < maximum_decimals ? fraction.len : maximum_decimals;
    pd_string_push(&out->fraction, fraction.ptr, taken);
    bool had_decimal = contains_byte(value, separator) || (separator != ',' && contains_byte(value, ',')) ||
                       (separator != '.' && contains_byte(value, '.'));
    size_t zeros = 0;
    while (zeros < kept.len && kept.ptr[zeros] == '0') {
        zeros++;
    }
    if (kept.len > zeros) { /* kept.ptr is NULL when empty: no NULL + 0 */
        pd_string_push(&out->whole, kept.ptr + zeros, kept.len - zeros);
    }
    pd_string_free(&kept);
    if (out->whole.len == 0 && (out->fraction.len > 0 || had_decimal)) {
        pd_string_push(&out->whole, "0", 1);
    }
    out->negative = negative;
    out->has_decimal = had_decimal;
    return true;
}

/* ---- Format ----------------------------------------------------------------- */

void pd_format_init(pd_format *format) {
    memset(format, 0, sizeof *format);
    format->kind = PD_FORMAT_NONE;
}

void pd_format_free(pd_format *format) {
    pd_string_free(&format->pattern);
    pd_string_free(&format->prefix);
    pd_string_free(&format->suffix);
    pd_string_free(&format->locale);
    pd_format_init(format);
}

static bool string_eq(const pd_string *a, const pd_string *b) { return pd_str_eq(pd_string_view(a), pd_string_view(b)); }

bool pd_format_eq(const pd_format *a, const pd_format *b) {
    if (a->kind != b->kind) {
        return false;
    }
    switch (a->kind) {
    case PD_FORMAT_NONE:
        return true;
    case PD_FORMAT_PATTERN:
        return string_eq(&a->pattern, &b->pattern) && a->slot == b->slot;
    case PD_FORMAT_CURRENCY:
        return string_eq(&a->prefix, &b->prefix) && string_eq(&a->suffix, &b->suffix) && a->decimals == b->decimals &&
               string_eq(&a->locale, &b->locale);
    case PD_FORMAT_DECIMAL:
        return string_eq(&a->prefix, &b->prefix) && string_eq(&a->suffix, &b->suffix) &&
               a->minimum_decimals == b->minimum_decimals && a->maximum_decimals == b->maximum_decimals &&
               string_eq(&a->locale, &b->locale);
    }
    return false;
}

static pd_string format_pattern(const pd_format *format, pd_str value) {
    size_t digit_count = count_digits(value);
    if (digit_count == 0) {
        return empty_string();
    }
    if (format->pattern.len == 0) {
        return string_of(value);
    }
    char *digits = pd_xmalloc(digit_count);
    for (size_t i = 0, n = 0; i < value.len; i++) {
        if (is_ascii_digit((unsigned char)value.ptr[i])) {
            digits[n++] = value.ptr[i];
        }
    }
    pd_string output = empty_string();
    size_t used = 0;
    pd_str pattern = pd_string_view(&format->pattern);
    size_t offset = 0;
    while (offset < pattern.len) {
        uint32_t c = pd_utf8_next(pattern.ptr, pattern.len, &offset);
        if (c == format->slot) {
            if (used == digit_count) {
                break;
            }
            pd_string_push(&output, &digits[used], 1);
            used++;
        } else if (used == 0 || used < digit_count) {
            /* Leading literals always show; trailing ones only while more digits follow. */
            pd_string_push_char(&output, c);
        }
    }
    free(digits);
    return output;
}

static pd_string format_currency(const pd_format *format, pd_str value) {
    size_t digit_count = count_digits(value);
    if (digit_count == 0) {
        return empty_string();
    }
    if (digit_count > 36) {
        digit_count = 36;
    }
    size_t decimals = format->decimals;
    /* ASCII digits, then zeros in front until there is a whole part. */
    pd_string ascii = {0};
    size_t pad = digit_count <= decimals ? decimals + 1 - digit_count : 0;
    for (size_t i = 0; i < pad; i++) {
        pd_string_push(&ascii, "0", 1);
    }
    for (size_t i = 0, n = 0; i < value.len && n < digit_count; i++) {
        if (is_ascii_digit((unsigned char)value.ptr[i])) {
            pd_string_push(&ascii, &value.ptr[i], 1);
            n++;
        }
    }
    size_t split = ascii.len - decimals;
    pd_str whole = pd_str_make(ascii.ptr, split);
    pd_str fraction = pd_str_make(ascii.ptr + split, decimals);
    while (whole.len > 0 && whole.ptr[0] == '0') {
        whole.ptr++;
        whole.len--;
    }
    if (whole.len == 0) {
        whole = pd_str_make("0", 1);
    }
    const char *thousands, *decimal;
    separators(format->locale.len == 0 ? pd_str_c("en-US") : pd_string_view(&format->locale), &thousands, &decimal);
    pd_string output = empty_string();
    pd_string_push_str(&output, pd_string_view(&format->prefix));
    for (size_t index = 0; index < whole.len; index++) {
        if (index > 0 && (whole.len - index) % 3 == 0) {
            pd_string_push(&output, thousands, strlen(thousands));
        }
        pd_string_push(&output, &whole.ptr[index], 1);
    }
    if (decimals > 0) {
        pd_string_push(&output, decimal, strlen(decimal));
        pd_string_push_str(&output, fraction);
    }
    pd_string_push_str(&output, pd_string_view(&format->suffix));
    pd_string_free(&ascii);
    return output;
}

static pd_string format_decimal(const pd_format *format, pd_str value) {
    decimal_parts parts;
    if (!split_decimal(value, pd_string_view(&format->prefix), pd_string_view(&format->suffix),
                       pd_string_view(&format->locale), format->maximum_decimals, &parts)) {
        return empty_string();
    }
    if (parts.whole.len == 0 && parts.fraction.len == 0 && !parts.has_decimal) {
        decimal_parts_free(&parts);
        return empty_string();
    }
    pd_string *fraction = &parts.fraction;
    while (fraction->len > format->minimum_decimals && fraction->ptr[fraction->len - 1] == '0') {
        fraction->len--;
        fraction->ptr[fraction->len] = 0;
    }
    while (fraction->len < format->minimum_decimals) {
        pd_string_push(fraction, "0", 1);
    }
    const char *thousands, *decimal;
    separators(pd_string_view(&format->locale), &thousands, &decimal);
    (void)thousands;
    pd_string output = empty_string();
    pd_string_push_str(&output, pd_string_view(&format->prefix));
    bool nonzero_fraction = false;
    for (size_t i = 0; i < fraction->len; i++) {
        if (fraction->ptr[i] != '0') {
            nonzero_fraction = true;
        }
    }
    if (parts.negative && (!pd_str_eq_c(pd_string_view(&parts.whole), "0") || nonzero_fraction)) {
        pd_string_push(&output, "-", 1);
    }
    pd_string_push_str(&output, pd_string_view(&parts.whole));
    if (fraction->len > 0) {
        pd_string_push(&output, decimal, strlen(decimal));
        pd_string_push_str(&output, pd_string_view(fraction));
    }
    pd_string_push_str(&output, pd_string_view(&format->suffix));
    decimal_parts_free(&parts);
    return output;
}

pd_string pd_format_format(const pd_format *format, pd_str value) {
    switch (format->kind) {
    case PD_FORMAT_PATTERN:
        return format_pattern(format, value);
    case PD_FORMAT_CURRENCY:
        return format_currency(format, value);
    case PD_FORMAT_DECIMAL:
        return format_decimal(format, value);
    case PD_FORMAT_NONE:
    default:
        return string_of(value);
    }
}

pd_string pd_format_edit(const pd_format *format, pd_str previous, pd_str proposed_text, size_t caret,
                         size_t *caret_out) {
    if (format->kind == PD_FORMAT_NONE) {
        *caret_out = caret;
        return string_of(proposed_text);
    }
    if (format->kind == PD_FORMAT_DECIMAL) {
        decimal_parts parts;
        if (!split_decimal(proposed_text, pd_string_view(&format->prefix), pd_string_view(&format->suffix),
                           pd_string_view(&format->locale), format->maximum_decimals, &parts)) {
            *caret_out = 0;
            return empty_string();
        }
        if (parts.whole.len == 0 && parts.fraction.len == 0 && !parts.has_decimal) {
            decimal_parts_free(&parts);
            *caret_out = 0;
            return empty_string();
        }
        const char *thousands, *decimal;
        separators(pd_string_view(&format->locale), &thousands, &decimal);
        (void)thousands;
        pd_string number = empty_string();
        if (parts.negative) {
            pd_string_push(&number, "-", 1);
        }
        if (parts.whole.len == 0) {
            pd_string_push(&number, "0", 1);
        } else {
            pd_string_push_str(&number, pd_string_view(&parts.whole));
        }
        if (parts.has_decimal) {
            pd_string_push(&number, decimal, strlen(decimal));
            pd_string_push_str(&number, pd_string_view(&parts.fraction));
        }
        pd_string output = empty_string();
        pd_string_push_str(&output, pd_string_view(&format->prefix));
        pd_string_push_str(&output, pd_string_view(&number));
        pd_string_push_str(&output, pd_string_view(&format->suffix));
        *caret_out = pd_utf8_char_count(pd_string_view(&format->prefix)) + pd_utf8_char_count(pd_string_view(&number));
        pd_string_free(&number);
        decimal_parts_free(&parts);
        return output;
    }
    size_t length;
    uint32_t *proposed = chars_of(proposed_text, &length);
    if (caret > length) {
        caret = length;
    }
    bool deletion = length < pd_utf8_char_count(previous);
    /* Deleting a literal removes the digit before it: otherwise the mask would
     * put the literal straight back and the caret would be stuck. */
    if (deletion && count_digits(proposed_text) == count_digits(previous)) {
        size_t last = SIZE_MAX;
        for (size_t i = 0; i < caret; i++) {
            if (is_ascii_digit(proposed[i])) {
                last = i;
            }
        }
        if (last != SIZE_MAX) {
            memmove(&proposed[last], &proposed[last + 1], sizeof(uint32_t) * (length - last - 1));
            length--;
            caret--;
        }
    }
    size_t digits_before = 0;
    for (size_t i = 0; i < caret && i < length; i++) {
        if (is_ascii_digit(proposed[i])) {
            digits_before++;
        }
    }
    pd_string rebuilt = empty_string();
    for (size_t i = 0; i < length; i++) {
        pd_string_push_char(&rebuilt, proposed[i]);
    }
    free(proposed);
    pd_string formatted = pd_format_format(format, pd_string_view(&rebuilt));
    pd_string_free(&rebuilt);
    size_t formatted_length = pd_utf8_char_count(pd_string_view(&formatted));
    size_t position;
    if (format->kind == PD_FORMAT_CURRENCY) {
        position = formatted_length;
    } else if (digits_before == 0) {
        position = 0;
    } else {
        /* Just after the n-th digit of the formatted text. */
        size_t seen = 0, index = 0, offset = 0;
        position = formatted_length;
        while (offset < formatted.len) {
            uint32_t c = pd_utf8_next(formatted.ptr, formatted.len, &offset);
            if (is_ascii_digit(c)) {
                seen++;
                if (seen == digits_before) {
                    position = index + 1;
                    break;
                }
            }
            index++;
        }
    }
    *caret_out = position;
    return formatted;
}

pd_string pd_format_value_for_php(const pd_format *format, pd_str text) {
    if (format->kind != PD_FORMAT_DECIMAL) {
        return string_of(text);
    }
    decimal_parts parts;
    if (!split_decimal(text, pd_string_view(&format->prefix), pd_string_view(&format->suffix),
                       pd_string_view(&format->locale), format->maximum_decimals, &parts)) {
        return empty_string();
    }
    if (parts.whole.len == 0 && parts.fraction.len == 0 && !parts.has_decimal) {
        decimal_parts_free(&parts);
        return empty_string();
    }
    size_t fraction_length = parts.fraction.len;
    while (fraction_length > 0 && parts.fraction.ptr[fraction_length - 1] == '0') {
        fraction_length--;
    }
    pd_string value = empty_string();
    if (parts.negative) {
        pd_string_push(&value, "-", 1);
    }
    if (parts.whole.len == 0) {
        pd_string_push(&value, "0", 1);
    } else {
        pd_string_push_str(&value, pd_string_view(&parts.whole));
    }
    if (parts.has_decimal && fraction_length > 0) {
        pd_string_push(&value, ".", 1);
        pd_string_push(&value, parts.fraction.ptr, fraction_length);
    }
    decimal_parts_free(&parts);
    return value;
}

pd_string pd_system_locale(void) {
    static const char *const names[] = {"LC_ALL", "LC_NUMERIC", "LANG"};
    for (size_t i = 0; i < 3; i++) {
        const char *value = getenv(names[i]);
        /* `std::env::var` fails on values that are not UTF-8. */
        if (!value || !pd_utf8_valid(value, strlen(value))) {
            continue;
        }
        if (value[0] != 0 && strcmp(value, "C") != 0 && strcmp(value, "POSIX") != 0) {
            return string_of(pd_str_c(value));
        }
    }
    return string_of(pd_str_c("en-US"));
}

/* C ports of the unit tests of input_format.rs, inputs.rs and selection.rs
 * (textlayout.rs has none). Exit status 1 on any failure. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"

static int failures;

#define CHECK(condition)                                                                    \
    do {                                                                                    \
        if (!(condition)) {                                                                 \
            fprintf(stderr, "  %s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                                     \
        }                                                                                   \
    } while (0)

static void set(pd_string *s, const char *text) {
    pd_string_free(s);
    pd_string_push(s, text, strlen(text));
}

static bool check_format(const pd_format *f, const char *value, const char *expected) {
    pd_string got = pd_format_format(f, pd_str_c(value));
    bool ok = pd_str_eq_c(pd_string_view(&got), expected);
    if (!ok) {
        fprintf(stderr, "  format(\"%s\") = \"%s\", want \"%s\"\n", value, got.ptr, expected);
    }
    pd_string_free(&got);
    return ok;
}

static bool check_edit(const pd_format *f, const char *previous, const char *proposed, size_t caret,
                       const char *expected, size_t expected_caret) {
    size_t got_caret = 0;
    pd_string got = pd_format_edit(f, pd_str_c(previous), pd_str_c(proposed), caret, &got_caret);
    bool ok = pd_str_eq_c(pd_string_view(&got), expected) && got_caret == expected_caret;
    if (!ok) {
        fprintf(stderr, "  edit(\"%s\", \"%s\", %zu) = (\"%s\", %zu), want (\"%s\", %zu)\n", previous, proposed, caret,
                got.ptr, got_caret, expected, expected_caret);
    }
    pd_string_free(&got);
    return ok;
}

static bool check_php(const pd_format *f, const char *value, const char *expected) {
    pd_string got = pd_format_value_for_php(f, pd_str_c(value));
    bool ok = pd_str_eq_c(pd_string_view(&got), expected);
    if (!ok) {
        fprintf(stderr, "  value_for_php(\"%s\") = \"%s\", want \"%s\"\n", value, got.ptr, expected);
    }
    pd_string_free(&got);
    return ok;
}

static pd_format phone(void) {
    pd_format f;
    pd_format_init(&f);
    f.kind = PD_FORMAT_PATTERN;
    set(&f.pattern, "(##) #####-####");
    f.slot = '#';
    return f;
}

static pd_format currency(const char *prefix, const char *suffix, uint8_t decimals, const char *locale) {
    pd_format f;
    pd_format_init(&f);
    f.kind = PD_FORMAT_CURRENCY;
    set(&f.prefix, prefix);
    set(&f.suffix, suffix);
    f.decimals = decimals;
    set(&f.locale, locale);
    return f;
}

static pd_format decimal(const char *suffix, uint8_t minimum, uint8_t maximum, const char *locale) {
    pd_format f;
    pd_format_init(&f);
    f.kind = PD_FORMAT_DECIMAL;
    set(&f.prefix, "");
    set(&f.suffix, suffix);
    f.minimum_decimals = minimum;
    f.maximum_decimals = maximum;
    set(&f.locale, locale);
    return f;
}

/* input_format.rs */

static void pattern_fills_slots_and_hides_trailing_literals(void) {
    pd_format format = phone();
    CHECK(check_format(&format, "", ""));
    CHECK(check_format(&format, "1", "(1"));
    CHECK(check_format(&format, "11", "(11"));
    CHECK(check_format(&format, "119", "(11) 9"));
    CHECK(check_format(&format, "11987654321", "(11) 98765-4321"));
    CHECK(check_format(&format, "11987654321999", "(11) 98765-4321"));
    CHECK(check_format(&format, "abc", ""));
    pd_format_free(&format);
}

static void currency_shifts_digits_in_from_the_right(void) {
    pd_format brl = currency("R$ ", "", 2, "pt-BR");
    CHECK(check_format(&brl, "1", "R$ 0,01"));
    CHECK(check_format(&brl, "12", "R$ 0,12"));
    CHECK(check_format(&brl, "123456", "R$ 1.234,56"));
    CHECK(check_format(&brl, "R$ 1.234,567", "R$ 12.345,67"));
    pd_format usd = currency("$", " USD", 0, "en-US");
    CHECK(check_format(&usd, "1234567", "$1,234,567 USD"));
    CHECK(check_format(&usd, "", ""));
    pd_format_free(&brl);
    pd_format_free(&usd);
}

static void typing_keeps_the_caret_after_the_typed_digit(void) {
    pd_format format = phone();
    /* "(11" + typing "9" at the end. */
    CHECK(check_edit(&format, "(11", "(119", 4, "(11) 9", 6));
    /* Inserting a digit in the middle keeps the caret after it. */
    CHECK(check_edit(&format, "(11) 9", "(121) 9", 3, "(12) 19", 3));
    pd_format_free(&format);
}

static void deleting_a_literal_deletes_the_digit_before_it(void) {
    pd_format format = phone();
    /* Backspace over the space in "(11) 9|" positioned after ") ". */
    CHECK(check_edit(&format, "(11) 9", "(11)9", 4, "(19", 2));
    /* Deleting a digit behaves normally. */
    CHECK(check_edit(&format, "(11) 9", "(11) ", 5, "(11", 3));
    pd_format_free(&format);
}

static void currency_caret_goes_to_the_end(void) {
    pd_format format = currency("", "", 2, "en-US");
    CHECK(check_edit(&format, "0.12", "0.123", 5, "1.23", 4));
    pd_format_free(&format);
}

static void decimal_affix_is_inline_and_php_receives_a_plain_number(void) {
    pd_format weight = decimal(" kg", 2, 3, "en-US");
    CHECK(check_format(&weight, "0.500", "0.50 kg"));
    CHECK(check_format(&weight, "", ""));
    CHECK(check_php(&weight, "0.50 kg", "0.5"));
    CHECK(check_edit(&weight, "", "0,5 kg", 6, "0.5 kg", 3));

    pd_format dimension = decimal(" cm", 1, 2, "en-US");
    CHECK(check_format(&dimension, "10", "10.0 cm"));
    CHECK(check_edit(&dimension, "", ".", 1, "0. cm", 2));
    CHECK(check_php(&dimension, "10.0 cm", "10"));
    pd_format_free(&weight);
    pd_format_free(&dimension);
}

/* inputs.rs */

static void caret_uses_the_authored_text_color_when_no_caret_or_selection_color_exists(void) {
    pd_propmap properties = {0};
    int64_t text_color = (int64_t)0xFFE7EFF5u;
    pd_propmap_insert_owned(&properties, PD_KEY_TEXT_COLOR, pd_value_integer(text_color));
    pd_input_config config = pd_inputs_resolve_config(pd_props_new(&properties), false, 1.0f);
    CHECK(config.caret_color.some && pd_color_eq(config.caret_color.value, pd_color_from_wire(text_color)));
    pd_input_config_free(&config);
    pd_propmap_free(&properties);
}

static void text_starts_inside_padding_and_border_like_a_css_content_box(void) {
    pd_propmap properties = {0};
    pd_propmap_insert_owned(&properties, PD_KEY_BORDER_WIDTH, pd_value_float(1.0));
    pd_propmap_insert_owned(&properties, PD_KEY_PADDING_LEFT, pd_value_float(16.0));
    pd_propmap_insert_owned(&properties, PD_KEY_PADDING_TOP, pd_value_float(12.0));
    pd_input_config config = pd_inputs_resolve_config(pd_props_new(&properties), false, 1.0f);
    CHECK(config.insets.left == 17.0f);
    CHECK(config.insets.top == 13.0f);
    pd_input_config_free(&config);
    pd_propmap_free(&properties);
}

/* selection.rs */

static bool word(const char *text, uint32_t offset, uint32_t start, uint32_t end) {
    uint32_t s, e;
    pd_word_at(pd_str_c(text), offset, &s, &e);
    if (s != start || e != end) {
        fprintf(stderr, "  word_at(%u) = (%u, %u), want (%u, %u)\n", offset, s, e, start, end);
        return false;
    }
    return true;
}

static void words_are_runs_of_letters_and_digits(void) {
    const char *text = "Ol\xC3\xA1, mundo_1 \xF0\x9F\x98\x80 fim";
    CHECK(word(text, 1, 0, 3));
    CHECK(word(text, 3, 3, 4));
    CHECK(word(text, 6, 5, 12));
    /* The emoji is two UTF-16 units and a word of its own. */
    CHECK(word(text, 13, 13, 15));
    CHECK(word(text, 99, 16, 19));
    CHECK(word("", 0, 0, 0));
}

typedef struct test {
    const char *name;
    void (*run)(void);
} test;

static const test tests[] = {
    {"input_format::pattern_fills_slots_and_hides_trailing_literals", pattern_fills_slots_and_hides_trailing_literals},
    {"input_format::currency_shifts_digits_in_from_the_right", currency_shifts_digits_in_from_the_right},
    {"input_format::typing_keeps_the_caret_after_the_typed_digit", typing_keeps_the_caret_after_the_typed_digit},
    {"input_format::deleting_a_literal_deletes_the_digit_before_it", deleting_a_literal_deletes_the_digit_before_it},
    {"input_format::currency_caret_goes_to_the_end", currency_caret_goes_to_the_end},
    {"input_format::decimal_affix_is_inline_and_php_receives_a_plain_number",
     decimal_affix_is_inline_and_php_receives_a_plain_number},
    {"inputs::caret_uses_the_authored_text_color_when_no_caret_or_selection_color_exists",
     caret_uses_the_authored_text_color_when_no_caret_or_selection_color_exists},
    {"inputs::text_starts_inside_padding_and_border_like_a_css_content_box",
     text_starts_inside_padding_and_border_like_a_css_content_box},
    {"selection::words_are_runs_of_letters_and_digits", words_are_runs_of_letters_and_digits},
};

int main(void) {
    size_t count = sizeof tests / sizeof *tests, passed = 0;
    for (size_t i = 0; i < count; i++) {
        int before = failures;
        tests[i].run();
        if (failures == before) {
            passed++;
        } else {
            fprintf(stderr, "FAIL %s\n", tests[i].name);
        }
    }
    printf("stage 5e unit tests: %zu/%zu passed\n", passed, count);
    return passed == count ? 0 : 1;
}

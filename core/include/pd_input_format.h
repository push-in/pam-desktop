/* Input masks (input_format.rs): `InputFormat` patterns (phone numbers,
 * dates, document ids), currency and locale-aware decimals, applied by the
 * host while the user types.
 *
 * Strings returned by value are owned by the caller (pd_string_free). */
#ifndef PD_INPUT_FORMAT_H
#define PD_INPUT_FORMAT_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pd_format_kind {
    PD_FORMAT_NONE = 0,
    /* Digits fill the `slot` characters of `pattern`; everything else is literal. */
    PD_FORMAT_PATTERN,
    /* Digits shift in from the right: `1234` with two decimals is `12.34`. */
    PD_FORMAT_CURRENCY,
    /* Locale-aware decimal value with an optional affix; PHP receives a plain number. */
    PD_FORMAT_DECIMAL
} pd_format_kind;

typedef struct pd_format {
    pd_format_kind kind;
    pd_string pattern;         /* PATTERN */
    uint32_t slot;             /* PATTERN */
    pd_string prefix;          /* CURRENCY, DECIMAL */
    pd_string suffix;          /* CURRENCY, DECIMAL */
    uint8_t decimals;          /* CURRENCY */
    uint8_t minimum_decimals;  /* DECIMAL */
    uint8_t maximum_decimals;  /* DECIMAL */
    pd_string locale;          /* CURRENCY, DECIMAL */
} pd_format;

/* `Format::default()` (None). */
void pd_format_init(pd_format *format);
void pd_format_free(pd_format *format);
bool pd_format_eq(const pd_format *a, const pd_format *b);

/* `Format::format`: formats a complete value (also applied to values from PHP). */
pd_string pd_format_format(const pd_format *format, pd_str value);
/* `Format::edit`: reformats after a user edit. `caret` is in characters within
 * `proposed`; the new caret (characters) is written to `*caret_out`. */
pd_string pd_format_edit(const pd_format *format, pd_str previous, pd_str proposed, size_t caret,
                         size_t *caret_out);
/* `Format::value_for_php`: canonical value sent to PHP. */
pd_string pd_format_value_for_php(const pd_format *format, pd_str text);

/* `system_locale()`: `LC_ALL`, `LC_NUMERIC`, `LANG` (not empty, `C` or
 * `POSIX`), else `en-US`. */
pd_string pd_system_locale(void);

#ifdef __cplusplus
}
#endif

#endif

/* Rust float formatting (core::fmt) for f32, and media.rs `format_clock`. */
#include "pd_rust_fmt.h"

#include <stdio.h>
#include <stdlib.h>

/* Whether "d.ddd" x 10^exp10 parses back to `value` (as f32). */
static bool round_trips(const char *digits, size_t n, int exp10, float value) {
    char rebuilt[64];
    size_t r = 0;
    rebuilt[r++] = digits[0];
    if (n > 1) {
        rebuilt[r++] = '.';
        memcpy(rebuilt + r, digits + 1, n - 1);
        r += n - 1;
    }
    r += (size_t)snprintf(rebuilt + r, sizeof rebuilt - r, "e%d", exp10);
    float back;
    return pd_parse_f32(pd_str_make(rebuilt, r), &back) && back == value;
}

/* The n-digit neighbour one unit in the last place up or down. */
static void neighbour(const char *digits, size_t n, int exp10, int step, char *out, int *out_exp) {
    memcpy(out, digits, n);
    *out_exp = exp10;
    size_t i = n;
    if (step > 0) {
        while (i > 0 && out[i - 1] == '9') {
            out[--i] = '0';
        }
        if (i == 0) {
            out[0] = '1';
            *out_exp = exp10 + 1;
        } else {
            out[i - 1]++;
        }
    } else {
        while (i > 0 && out[i - 1] == '0') {
            out[--i] = '9';
        }
        if (i == 0) {
            return;
        }
        out[i - 1]--;
        if (out[0] == '0') {
            memmove(out, out + 1, n - 1);
            out[n - 1] = '9';
            *out_exp = exp10 - 1;
        }
    }
}

/* Shortest digits (no trailing zeros) that round-trip a positive finite
 * f32, and the decimal exponent of the first digit, like core::fmt's
 * shortest mode (Grisu with the Dragon fallback): at the first length where
 * the truncated digits or the truncation plus one unit round-trip, the one
 * closer to the exact value, ties rounding up. */
static size_t shortest_digits(float value, char digits[24], int *exponent) {
    /* The exact decimal expansion (an f32 has at most 112 significant digits). */
    char exact[200];
    snprintf(exact, sizeof exact, "%.150e", (double)value);
    char all[160];
    size_t total = 0;
    const char *p = exact;
    while (*p && *p != 'e' && *p != 'E') {
        if (*p >= '0' && *p <= '9') {
            all[total++] = *p;
        }
        p++;
    }
    int exp10 = *p ? atoi(p + 1) : 0;
    for (size_t n = 1; n <= 9 && n < total; n++) {
        char up[24];
        int up_exp;
        neighbour(all, n, exp10, 1, up, &up_exp);
        bool down_ok = round_trips(all, n, exp10, value);
        bool up_ok = round_trips(up, n, up_exp, value);
        if (!down_ok && !up_ok) {
            continue;
        }
        bool choose_up = up_ok;
        if (down_ok && up_ok) {
            /* Compare the remainder with one half: below rounds down. */
            choose_up = all[n] >= '5';
        }
        if (choose_up) {
            memcpy(digits, up, n);
            exp10 = up_exp;
        } else {
            memcpy(digits, all, n);
        }
        while (n > 1 && digits[n - 1] == '0') {
            n--;
        }
        digits[n] = '\0';
        *exponent = exp10;
        return n;
    }
    digits[0] = '0';
    digits[1] = '\0';
    *exponent = 0;
    return 1;
}

static bool special(pd_string *out, float value) {
    if (isnan(value)) {
        pd_string_push(out, "NaN", 3);
        return true;
    }
    if (isinf(value)) {
        if (value < 0.0f) {
            pd_string_push(out, "-inf", 4);
        } else {
            pd_string_push(out, "inf", 3);
        }
        return true;
    }
    return false;
}

void pd_rust_fmt_f32(pd_string *out, float value) {
    if (special(out, value)) {
        return;
    }
    if (signbit(value)) {
        pd_string_push(out, "-", 1);
        value = -value;
    }
    if (value == 0.0f) {
        pd_string_push(out, "0", 1);
        return;
    }
    char digits[24];
    int first;
    size_t n = shortest_digits(value, digits, &first);
    if (first < 0) {
        pd_string_push(out, "0.", 2);
        for (int i = 0; i < -first - 1; i++) {
            pd_string_push(out, "0", 1);
        }
        pd_string_push(out, digits, n);
    } else if ((size_t)first + 1 >= n) {
        pd_string_push(out, digits, n);
        for (size_t i = n; i < (size_t)first + 1; i++) {
            pd_string_push(out, "0", 1);
        }
    } else {
        pd_string_push(out, digits, (size_t)first + 1);
        pd_string_push(out, ".", 1);
        pd_string_push(out, digits + first + 1, n - (size_t)first - 1);
    }
}

void pd_rust_fmt_f32_precision(pd_string *out, float value, unsigned precision) {
    if (special(out, value)) {
        return;
    }
    char small[128];
    int n = snprintf(small, sizeof small, "%.*f", (int)precision, (double)value);
    char *text = small;
    if (n >= (int)sizeof small) {
        text = pd_xmalloc((size_t)n + 1);
        snprintf(text, (size_t)n + 1, "%.*f", (int)precision, (double)value);
    }
    for (int i = 0; i < n; i++) {
        char c = text[i];
        /* The locale's decimal point is always '.' in Rust. */
        pd_string_push(out, (c == '-' || (c >= '0' && c <= '9')) ? &text[i] : ".", 1);
    }
    if (text != small) {
        free(text);
    }
}

void pd_media_format_clock(pd_string *out, double seconds) {
    uint64_t total = 0;
    if (isfinite(seconds)) {
        double clamped = pd_max(seconds, 0.0);
        total = clamped >= 18446744073709551616.0 ? UINT64_MAX : (uint64_t)clamped;
    }
    uint64_t hours = total / 3600, minutes = total / 60 % 60, rest = total % 60;
    char buffer[64];
    int n;
    if (hours > 0) {
        n = snprintf(buffer, sizeof buffer, "%llu:%02llu:%02llu", (unsigned long long)hours,
                     (unsigned long long)minutes, (unsigned long long)rest);
    } else {
        n = snprintf(buffer, sizeof buffer, "%llu:%02llu", (unsigned long long)minutes, (unsigned long long)rest);
    }
    pd_string_push(out, buffer, (size_t)n);
}

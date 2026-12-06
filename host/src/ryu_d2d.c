/* Ryu's shortest decimal digits (the reference C code, Apache-2.0/Boost),
 * exposed for json.c. The Rust `ryu` and `zmij` crates produce the same
 * digits; only the layout differs, which json.c writes. */
#include "ryu/d2s.c"

void pam_ryu_d2d(uint64_t bits, uint64_t *mantissa, int32_t *exponent) {
    const uint64_t ieee_mantissa = bits & ((1ull << DOUBLE_MANTISSA_BITS) - 1);
    const uint32_t ieee_exponent = (uint32_t)((bits >> DOUBLE_MANTISSA_BITS) & ((1u << DOUBLE_EXPONENT_BITS) - 1));
    const floating_decimal_64 v = d2d(ieee_mantissa, ieee_exponent);
    *mantissa = v.mantissa;
    *exponent = v.exponent;
}

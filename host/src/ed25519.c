/* Monocypher is included whole so that its point decoding and doubling,
 * which are static, can check keys and small orders. */
#include "monocypher.c"
#include "monocypher-ed25519.h"

#include <string.h>

#include "ed25519.h"

bool pam_ed25519_key_valid(const uint8_t public_key[32]) {
    ge point;
    return ge_frombytes_neg_vartime(&point, public_key) == 0;
}

/* [8]P is the neutral element (x = 0, y = 1). */
static int small_order(const uint8_t encoded[32]) {
    ge point, doubled, scratch;
    if (ge_frombytes_neg_vartime(&point, encoded)) return -1;
    ge_double(&doubled, &point, &scratch);
    ge_double(&point, &doubled, &scratch);
    ge_double(&doubled, &point, &scratch);
    uint8_t bytes[32];
    ge_tobytes(bytes, &doubled);
    static const uint8_t neutral[32] = {1};
    return crypto_verify32(bytes, neutral) == 0;
}

bool pam_ed25519_verify_strict(const uint8_t public_key[32], const uint8_t signature[64], const uint8_t *message,
                               size_t length) {
    if (small_order(signature) != 0 || small_order(public_key) != 0) return false;
    return crypto_ed25519_check(signature, public_key, message, length) == 0;
}

void pam_ed25519_key_pair(const uint8_t seed[32], uint8_t secret_key[64], uint8_t public_key[32]) {
    uint8_t copy[32];
    memcpy(copy, seed, 32);
    crypto_ed25519_key_pair(secret_key, public_key, copy);
}

void pam_ed25519_sign(uint8_t signature[64], const uint8_t secret_key[64], const uint8_t *message, size_t length) {
    crypto_ed25519_sign(signature, secret_key, message, length);
}

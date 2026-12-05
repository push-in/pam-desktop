/* Ed25519 over Monocypher (CC0/BSD-2), with ed25519-dalek's
 * `VerifyingKey::from_bytes` + `verify_strict` acceptance rules. */
#ifndef PAM_HOST_ED25519_H
#define PAM_HOST_ED25519_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Whether the key decompresses to a curve point (`VerifyingKey::from_bytes`). */
bool pam_ed25519_key_valid(const uint8_t public_key[32]);
/* `verify_strict`: canonical S, R on the curve, neither R nor the key of
 * small order, and [S]B - [k]A encodes to R. */
bool pam_ed25519_verify_strict(const uint8_t public_key[32], const uint8_t signature[64], const uint8_t *message,
                               size_t length);
/* RFC 8032 key pair from a 32-byte seed, and signatures (tests). */
void pam_ed25519_key_pair(const uint8_t seed[32], uint8_t secret_key[64], uint8_t public_key[32]);
void pam_ed25519_sign(uint8_t signature[64], const uint8_t secret_key[64], const uint8_t *message, size_t length);

#endif

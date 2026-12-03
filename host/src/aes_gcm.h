/* AES-256-GCM (96-bit nonce, 128-bit tag) over BearSSL's constant-time
 * aes_ct64 and ghash_ctmul64, as the `aes-gcm` crate computes it. */
#ifndef PAM_HOST_AES_GCM_H
#define PAM_HOST_AES_GCM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* `output` receives length + 16 bytes (ciphertext then tag). */
void pam_aes256_gcm_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_length,
                         const uint8_t *plaintext, size_t length, uint8_t *output);
/* `sealed` is ciphertext then tag; `output` receives sealed_length - 16
 * bytes. False when authentication fails. */
bool pam_aes256_gcm_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_length,
                         const uint8_t *sealed, size_t sealed_length, uint8_t *output);

#endif

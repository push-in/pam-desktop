#include "aes_gcm.h"

#include <string.h>

#include "bearssl_aead.h"
#include "bearssl_block.h"
#include "bearssl_hash.h"

void pam_aes256_gcm_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_length,
                         const uint8_t *plaintext, size_t length, uint8_t *output) {
    br_aes_ct64_ctr_keys keys;
    br_gcm_context gcm;
    br_aes_ct64_ctr_init(&keys, key, 32);
    br_gcm_init(&gcm, &keys.vtable, br_ghash_ctmul64);
    br_gcm_reset(&gcm, nonce, 12);
    br_gcm_aad_inject(&gcm, aad, aad_length);
    br_gcm_flip(&gcm);
    if (length) memmove(output, plaintext, length);
    br_gcm_run(&gcm, 1, output, length);
    br_gcm_get_tag(&gcm, output + length);
    memset(&keys, 0, sizeof keys);
}

bool pam_aes256_gcm_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_length,
                         const uint8_t *sealed, size_t sealed_length, uint8_t *output) {
    if (sealed_length < 16) return false;
    size_t length = sealed_length - 16;
    br_aes_ct64_ctr_keys keys;
    br_gcm_context gcm;
    br_aes_ct64_ctr_init(&keys, key, 32);
    br_gcm_init(&gcm, &keys.vtable, br_ghash_ctmul64);
    br_gcm_reset(&gcm, nonce, 12);
    br_gcm_aad_inject(&gcm, aad, aad_length);
    br_gcm_flip(&gcm);
    if (length) memmove(output, sealed, length);
    br_gcm_run(&gcm, 0, output, length);
    bool valid = br_gcm_check_tag(&gcm, sealed + length) == 1;
    if (!valid && length) memset(output, 0, length);
    memset(&keys, 0, sizeof keys);
    return valid;
}

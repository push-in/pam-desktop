/* Test helper for make_test_keys.py: Argon2 (Monocypher) for PuTTY v3 keys.
 *   argon2_helper <i|d|id> <memory KiB> <passes> <lanes> <salt hex> <passphrase>
 * prints the 80 derived bytes in hex. (The Rust module, on the argon2 crate,
 * reads the keys made with it, which checks this independently.) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "monocypher.h"

int main(int argc, char **argv)
{
    if (argc != 7)
        return 2;
    uint32_t algorithm = strcmp(argv[1], "i") == 0   ? CRYPTO_ARGON2_I
                         : strcmp(argv[1], "d") == 0 ? CRYPTO_ARGON2_D
                                                     : CRYPTO_ARGON2_ID;
    uint32_t memory = (uint32_t)atoi(argv[2]), passes = (uint32_t)atoi(argv[3]),
             lanes = (uint32_t)atoi(argv[4]);
    size_t salt_length = strlen(argv[5]) / 2;
    uint8_t salt[64];
    if (salt_length > sizeof(salt))
        return 2;
    for (size_t i = 0; i < salt_length; i++) {
        unsigned value;
        sscanf(argv[5] + 2 * i, "%2x", &value);
        salt[i] = (uint8_t)value;
    }
    void *work = malloc((size_t)memory * 1024);
    if (!work)
        return 1;
    uint8_t out[80];
    crypto_argon2_config config = {algorithm, memory, passes, lanes};
    crypto_argon2_inputs inputs = {(const uint8_t *)argv[6], salt, (uint32_t)strlen(argv[6]),
                                   (uint32_t)salt_length};
    crypto_argon2(out, sizeof(out), work, config, inputs, crypto_argon2_no_extras);
    free(work);
    for (size_t i = 0; i < sizeof(out); i++)
        printf("%02x", out[i]);
    printf("\n");
    return 0;
}

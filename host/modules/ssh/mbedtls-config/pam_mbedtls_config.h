/*
 * The ssh module's settings on top of Mbed TLS's default mbedtls_config.h,
 * read through MBEDTLS_USER_CONFIG_FILE (the vendored copy stays as
 * released).
 *
 * Every SSH session runs on a thread of its own, and libssh2's mbedTLS
 * backend draws every random number (ECDSA nonces, Diffie-Hellman exponents,
 * padding) from one global CTR_DRBG. Without MBEDTLS_THREADING_C,
 * mbedtls_ctr_drbg_random() does not lock it, and two sessions could read
 * the same output.
 *
 * The option changes the layout of the DRBG, entropy and RSA contexts, so
 * every unit that includes an Mbed TLS header is compiled with this file:
 * Mbed TLS, libssh2 and the module (host/modules/ssh/Makefile, and
 * SSH_CFLAGS in host/Makefile).
 */
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD

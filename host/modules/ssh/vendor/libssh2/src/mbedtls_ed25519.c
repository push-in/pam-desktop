/* PAM local addition to the mbedTLS backend of libssh2: ssh-ed25519 host keys
 * and signatures, and curve25519-sha256 key exchange, on Monocypher (mbedTLS
 * has neither Ed25519 nor X25519 in its classic API).
 *
 * Private Ed25519 keys are never loaded by libssh2 here: the ssh module of
 * pam-desktop parses user keys itself and signs through
 * libssh2_userauth_publickey(); the file loaders below refuse.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "libssh2_priv.h"

#if defined(LIBSSH2_MBEDTLS) && LIBSSH2_ED25519

#include <stdlib.h>
#include <string.h>

#include "monocypher.h"
#include "monocypher-ed25519.h"

struct _libssh2_mbedtls_ed25519_ctx {
    uint8_t public_key[LIBSSH2_ED25519_KEY_LEN];
    /* seed || public key, as Monocypher's crypto_ed25519_sign wants it */
    uint8_t secret_key[LIBSSH2_ED25519_PRIVATE_KEY_LEN];
    int has_secret;
};

void
_libssh2_mbedtls_ed25519_free(libssh2_ed25519_ctx *ctx)
{
    if(!ctx)
        return;
    crypto_wipe(ctx, sizeof(*ctx));
    free(ctx);
}

int
_libssh2_curve25519_new(LIBSSH2_SESSION *session, uint8_t **out_public_key,
                        uint8_t **out_private_key)
{
    uint8_t *public_key = NULL;
    uint8_t *private_key = NULL;

    if(!out_public_key && !out_private_key)
        return -1;
    private_key = LIBSSH2_ALLOC(session, LIBSSH2_ED25519_KEY_LEN);
    public_key = LIBSSH2_ALLOC(session, LIBSSH2_ED25519_KEY_LEN);
    if(!private_key || !public_key)
        goto fail;
    if(_libssh2_random(private_key, LIBSSH2_ED25519_KEY_LEN))
        goto fail;
    crypto_x25519_public_key(public_key, private_key);
    if(out_private_key)
        *out_private_key = private_key;
    else {
        crypto_wipe(private_key, LIBSSH2_ED25519_KEY_LEN);
        LIBSSH2_FREE(session, private_key);
    }
    if(out_public_key)
        *out_public_key = public_key;
    else
        LIBSSH2_FREE(session, public_key);
    return 0;

fail:
    if(private_key) {
        crypto_wipe(private_key, LIBSSH2_ED25519_KEY_LEN);
        LIBSSH2_FREE(session, private_key);
    }
    if(public_key)
        LIBSSH2_FREE(session, public_key);
    return -1;
}

int
_libssh2_curve25519_gen_k(_libssh2_bn **k,
                          uint8_t private_key[LIBSSH2_ED25519_KEY_LEN],
                          uint8_t server_public_key[LIBSSH2_ED25519_KEY_LEN])
{
    uint8_t shared[LIBSSH2_ED25519_KEY_LEN];
    uint8_t zero[LIBSSH2_ED25519_KEY_LEN] = {0};
    int rc;

    if(!k || !*k)
        return -1;
    crypto_x25519(shared, private_key, server_public_key);
    /* RFC 8731 section 3: an all-zero shared secret must be refused. */
    if(crypto_verify32(shared, zero) == 0) {
        crypto_wipe(shared, sizeof(shared));
        return -1;
    }
    rc = _libssh2_bn_from_bin(*k, LIBSSH2_ED25519_KEY_LEN, shared);
    crypto_wipe(shared, sizeof(shared));
    return rc ? -1 : 0;
}

int
_libssh2_ed25519_verify(libssh2_ed25519_ctx *ctx, const uint8_t *s,
                        size_t s_len, const uint8_t *m, size_t m_len)
{
    if(!ctx || s_len != LIBSSH2_ED25519_SIG_LEN)
        return -1;
    return crypto_ed25519_check(s, ctx->public_key, m, m_len) == 0 ? 0 : -1;
}

int
_libssh2_ed25519_new_public(libssh2_ed25519_ctx **ed_ctx,
                            LIBSSH2_SESSION *session,
                            const unsigned char *raw_pub_key,
                            const size_t key_len)
{
    libssh2_ed25519_ctx *ctx;

    if(!ed_ctx || key_len != LIBSSH2_ED25519_KEY_LEN)
        return _libssh2_error(session, LIBSSH2_ERROR_PROTO,
                              "Invalid Ed25519 public key");
    ctx = calloc(1, sizeof(*ctx));
    if(!ctx)
        return _libssh2_error(session, LIBSSH2_ERROR_ALLOC,
                              "Unable to allocate an Ed25519 key");
    memcpy(ctx->public_key, raw_pub_key, LIBSSH2_ED25519_KEY_LEN);
    *ed_ctx = ctx;
    return 0;
}

int
_libssh2_ed25519_sign(libssh2_ed25519_ctx *ctx, LIBSSH2_SESSION *session,
                      uint8_t **out_sig, size_t *out_sig_len,
                      const uint8_t *message, size_t message_len)
{
    uint8_t *sig;

    *out_sig = NULL;
    *out_sig_len = 0;
    if(!ctx || !ctx->has_secret)
        return -1;
    sig = LIBSSH2_CALLOC(session, LIBSSH2_ED25519_SIG_LEN);
    if(!sig)
        return -1;
    crypto_ed25519_sign(sig, ctx->secret_key, message, message_len);
    *out_sig = sig;
    *out_sig_len = LIBSSH2_ED25519_SIG_LEN;
    return 0;
}

static int
unsupported(LIBSSH2_SESSION *session)
{
    return _libssh2_error(session, LIBSSH2_ERROR_FILE,
                          "Ed25519 private keys are not loaded by libssh2 "
                          "in this build");
}

int
_libssh2_ed25519_new_private(libssh2_ed25519_ctx **ed_ctx,
                             LIBSSH2_SESSION *session,
                             const char *filename, const uint8_t *passphrase)
{
    (void)ed_ctx;
    (void)filename;
    (void)passphrase;
    return unsupported(session);
}

int
_libssh2_ed25519_new_private_sk(libssh2_ed25519_ctx **ed_ctx,
                                unsigned char *flags,
                                const char **application,
                                const unsigned char **key_handle,
                                size_t *handle_len,
                                LIBSSH2_SESSION *session,
                                const char *filename,
                                const uint8_t *passphrase)
{
    (void)ed_ctx;
    (void)flags;
    (void)application;
    (void)key_handle;
    (void)handle_len;
    (void)filename;
    (void)passphrase;
    return unsupported(session);
}

int
_libssh2_ed25519_new_private_frommemory(libssh2_ed25519_ctx **ed_ctx,
                                        LIBSSH2_SESSION *session,
                                        const char *filedata,
                                        size_t filedata_len,
                                        unsigned const char *passphrase)
{
    (void)ed_ctx;
    (void)filedata;
    (void)filedata_len;
    (void)passphrase;
    return unsupported(session);
}

int
_libssh2_ed25519_new_private_frommemory_sk(libssh2_ed25519_ctx **ed_ctx,
                                           unsigned char *flags,
                                           const char **application,
                                           const unsigned char **key_handle,
                                           size_t *handle_len,
                                           LIBSSH2_SESSION *session,
                                           const char *filedata,
                                           size_t filedata_len,
                                           unsigned const char *passphrase)
{
    (void)ed_ctx;
    (void)flags;
    (void)application;
    (void)key_handle;
    (void)handle_len;
    (void)filedata;
    (void)filedata_len;
    (void)passphrase;
    return unsupported(session);
}

#endif /* LIBSSH2_MBEDTLS && LIBSSH2_ED25519 */

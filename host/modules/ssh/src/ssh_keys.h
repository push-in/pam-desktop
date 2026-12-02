/* Private keys for user authentication, as russh's decode_secret_key reads
 * them (russh 0.65 src/keys/format/mod.rs): OpenSSH (plain or encrypted with
 * bcrypt-pbkdf), PKCS#1 RSA, PKCS#5 AES-128-CBC RSA, PKCS#8 (plain or
 * encrypted), SEC1 EC, and PuTTY PPK v2/v3. Ed25519, ECDSA P-256/384/521 and
 * RSA keys. Signatures for libssh2_userauth_publickey(). */
#ifndef PAM_SSH_KEYS_H
#define PAM_SSH_KEYS_H

#include <stddef.h>
#include <stdint.h>

typedef struct ssh_key ssh_key;

#define SSH_KEY_ENCRYPTED "invalid-key: passphrase required"
#define SSH_KEY_UNREADABLE "invalid-key: wrong passphrase or unsupported format"

/* NULL with *error set to one of the two messages above. */
ssh_key *ssh_key_decode(const char *text, size_t length, const char *passphrase,
                        size_t passphrase_length, const char **error);
void ssh_key_free(ssh_key *key);
/* The public key blob (string type, ...). */
const uint8_t *ssh_key_public_blob(const ssh_key *key, size_t *length);
/* "ssh-ed25519", "ecdsa-sha2-nistp256", ..., "ssh-rsa" */
const char *ssh_key_type(const ssh_key *key);
/* The signature blob for `algorithm` (the name the client offers, e.g.
 * rsa-sha2-512) over data: malloc'd. 0 or -1. */
int ssh_key_sign(const ssh_key *key, const char *algorithm, size_t algorithm_length,
                 const uint8_t *data, size_t length, uint8_t **signature,
                 size_t *signature_length);

#endif

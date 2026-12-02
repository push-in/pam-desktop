/* `secure-storage`: small secrets in the keychain of the system (port of
 * crates/pam-desktop-host/src/modules/secure_storage.rs).
 *
 * Each secret is one keychain entry of the application (service = the
 * application id, account = the SHA-256 hex of the key). A value over
 * PAM_SECURE_INLINE_BYTES is kept in <data>/secure/<account>.bin, sealed
 * with AES-256-GCM (version 1 · nonce · ciphertext+tag, aad = account) under
 * a random key that is itself the keychain entry ("k:<base64>"); smaller
 * values are the entry ("v:<value>"). */
#ifndef PAM_HOST_SECURE_STORAGE_H
#define PAM_HOST_SECURE_STORAGE_H

#include "module_assumed.h"

#define PAM_SECURE_DIRECTORY "secure"
#define PAM_SECURE_INLINE_BYTES 1024

typedef enum pam_secret_result {
    PAM_SECRET_OK = 0,
    PAM_SECRET_NOT_FOUND = 1, /* get: no entry */
    PAM_SECRET_UNAVAILABLE = 2,
} pam_secret_result;

/* Where the keychain entries of one application live. Calls come from the
 * module's worker thread, one at a time. */
typedef struct pam_secret_store pam_secret_store;
struct pam_secret_store {
    /* On PAM_SECRET_OK `*secret` is malloc'd, `*length` bytes plus a NUL
     * terminator; secrets are UTF-8 text that may contain NUL. */
    pam_secret_result (*get)(pam_secret_store *self, const char *account, char **secret, size_t *length);
    pam_secret_result (*set)(pam_secret_store *self, const char *account, const char *secret, size_t length);
    /* An entry that does not exist is not an error. */
    pam_secret_result (*remove)(pam_secret_store *self, const char *account);
    void (*destroy)(pam_secret_store *self);
};

/* The keychain of the system for `service` (Secret Service on Linux). */
pam_secret_store *pam_keychain_new(const char *service);
/* Secrets held by this process only (PAM_DESKTOP_SECURE_STORAGE=memory). */
pam_secret_store *pam_memory_store_new(void);

/* The module; `PAM_DESKTOP_SECURE_STORAGE=memory` selects the memory store. */
pam_module *pam_secure_storage_new(const char *data_directory, const char *application_id);
/* The module over another store (takes ownership). */
pam_module *pam_secure_storage_with_store(const char *data_directory, pam_secret_store *store);

/* The file layout, exposed for tests and interop checks. */
char *pam_secure_account(const char *key, size_t length);
/* `nonce` NULL draws a random one. Returns 1 + 12 + length + 16 bytes. */
bool pam_secure_seal(const uint8_t key[32], const char *account, const char *value, size_t length,
                     const uint8_t *nonce, pam_buf *sealed);
/* NULL unless authentic and UTF-8; the text (NUL-terminated, may hold NUL)
 * and its length in *length. */
char *pam_secure_open(const uint8_t *key, size_t key_length, const char *account, const uint8_t *sealed,
                      size_t sealed_length, size_t *length);

#endif

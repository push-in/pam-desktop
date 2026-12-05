/* The Windows Credential Manager, with the generic credentials `keyring`
 * 3.6.3 (windows-native) writes, so secrets of the Rust host are read here
 * and the other way round:
 *
 *   type         CRED_TYPE_GENERIC, persist CRED_PERSIST_ENTERPRISE
 *   target name  "<account>.<service>" (the only key Windows looks up)
 *   user name    <account>
 *   comment      "keyring v3.6.3", target alias ""
 *   blob         the secret as UTF-16LE, no terminator
 *
 * A blob of odd length or that is not valid UTF-16 is keyring's
 * BadEncoding: the store is then unavailable, as in Rust. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>

#include <stdlib.h>
#include <string.h>

#include "secure_storage.h"
#include "util.h"

#define KEYRING_COMMENT L"keyring v3.6.3"
/* keyring's validate_attributes limits (byte lengths of the UTF-8 text). */
#define MAX_USERNAME 513
#define MAX_TARGET 32767
#define MAX_BLOB (5 * 512)

typedef struct keychain {
    pam_secret_store base;
    char *service;
} keychain;

/* UTF-8 (`length` bytes, may hold NUL) to UTF-16 code units; NULL when it
 * is not UTF-8. The count in *units, without a terminator (one is added). */
static wchar_t *widen(const char *text, size_t length, size_t *units) {
    *units = 0;
    if (length == 0) return pam_xcalloc(1, sizeof(wchar_t));
    if (length > INT32_MAX) return NULL;
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, NULL, 0);
    if (size <= 0) return NULL;
    wchar_t *wide = pam_xcalloc((size_t)size + 1, sizeof *wide);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, wide, size);
    *units = (size_t)size;
    return wide;
}

/* The target name "<account>.<service>"; NULL when keyring would refuse it. */
static wchar_t *target_of(const keychain *store, const char *account) {
    char *target = pam_format("%s.%s", account, store->service);
    size_t units;
    wchar_t *wide = strlen(account) <= MAX_USERNAME && strlen(target) <= MAX_TARGET
                        ? widen(target, strlen(target), &units)
                        : NULL;
    free(target);
    return wide;
}

static pam_secret_result keychain_get(pam_secret_store *self, const char *account, char **secret, size_t *length) {
    keychain *store = (keychain *)self;
    wchar_t *target = target_of(store, account);
    if (!target) return PAM_SECRET_UNAVAILABLE;
    PCREDENTIALW credential = NULL;
    BOOL found = CredReadW(target, CRED_TYPE_GENERIC, 0, &credential);
    DWORD code = GetLastError();
    free(target);
    if (!found) return code == ERROR_NOT_FOUND ? PAM_SECRET_NOT_FOUND : PAM_SECRET_UNAVAILABLE;
    pam_secret_result result = PAM_SECRET_UNAVAILABLE;
    DWORD size = credential->CredentialBlobSize;
    if (size % 2 == 0) {
        size_t units = size / 2;
        wchar_t *wide = pam_xcalloc(units + 1, sizeof *wide);
        if (units) memcpy(wide, credential->CredentialBlob, size);
        int bytes = units ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)units, NULL, 0, NULL, NULL)
                          : 0;
        if (units == 0 || bytes > 0) {
            char *text = pam_xmalloc((size_t)bytes + 1);
            if (bytes) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, (int)units, text, bytes, NULL, NULL);
            text[bytes] = 0;
            *secret = text;
            *length = (size_t)bytes;
            result = PAM_SECRET_OK;
        }
        SecureZeroMemory(wide, units * sizeof *wide);
        free(wide);
    }
    SecureZeroMemory(credential->CredentialBlob, size);
    CredFree(credential);
    return result;
}

static pam_secret_result keychain_set(pam_secret_store *self, const char *account, const char *secret,
                                      size_t length) {
    keychain *store = (keychain *)self;
    size_t units = 0, user_units = 0;
    wchar_t *target = target_of(store, account);
    wchar_t *user = widen(account, strlen(account), &user_units);
    wchar_t *blob = widen(secret, length, &units);
    pam_secret_result result = PAM_SECRET_UNAVAILABLE;
    if (target && user && blob && units * 2 <= MAX_BLOB) {
        wchar_t comment[] = KEYRING_COMMENT, alias[] = L"";
        CREDENTIALW credential = {0};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = target;
        credential.Comment = comment;
        credential.CredentialBlobSize = (DWORD)(units * 2);
        credential.CredentialBlob = (LPBYTE)blob;
        credential.Persist = CRED_PERSIST_ENTERPRISE;
        credential.TargetAlias = alias;
        credential.UserName = user;
        if (CredWriteW(&credential, 0)) result = PAM_SECRET_OK;
    }
    if (blob) SecureZeroMemory(blob, units * sizeof *blob);
    free(blob);
    free(user);
    free(target);
    return result;
}

static pam_secret_result keychain_remove(pam_secret_store *self, const char *account) {
    wchar_t *target = target_of((keychain *)self, account);
    if (!target) return PAM_SECRET_UNAVAILABLE;
    BOOL deleted = CredDeleteW(target, CRED_TYPE_GENERIC, 0);
    DWORD code = GetLastError();
    free(target);
    return deleted || code == ERROR_NOT_FOUND ? PAM_SECRET_OK : PAM_SECRET_UNAVAILABLE;
}

static void keychain_destroy(pam_secret_store *self) {
    keychain *store = (keychain *)self;
    free(store->service);
    free(store);
}

pam_secret_store *pam_keychain_new(const char *service) {
    keychain *store = pam_xcalloc(1, sizeof *store);
    store->base.get = keychain_get;
    store->base.set = keychain_set;
    store->base.remove = keychain_remove;
    store->base.destroy = keychain_destroy;
    store->service = pam_strdup(service);
    return &store->base;
}
#endif

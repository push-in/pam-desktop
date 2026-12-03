/* The macOS Keychain, with the generic passwords `keyring` 3.6.3
 * (apple-native, through security-framework) writes, so secrets of the Rust
 * host are read here and the other way round:
 *
 *   keychain  the user domain's default (SecKeychainCopyDomainDefault)
 *   item      generic password, service = <application id>,
 *             account = <account>, data = the UTF-8 secret
 *
 * `set` modifies the item it finds or adds one (security-framework's
 * set_generic_password); `get` of data that is not UTF-8 is keyring's
 * BadEncoding, so unavailable; errSecItemNotFound is "no entry". These are
 * the file-based keychain APIs security-framework uses (deprecated, still
 * the ones that reach the same items). */
#ifdef __APPLE__
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Security/Security.h>

#include <stdlib.h>
#include <string.h>

#include "secure_storage.h"
#include "util.h"

typedef struct keychain {
    pam_secret_store base;
    char *service;
} keychain;

/* keyring refuses an empty service or account before reaching the store. */
static bool usable(const keychain *store, const char *account) {
    return store->service[0] && account[0] && strlen(store->service) <= UINT32_MAX && strlen(account) <= UINT32_MAX;
}

static OSStatus find(const keychain *store, const char *account, UInt32 *length, void **data,
                     SecKeychainItemRef *item) {
    SecKeychainRef user = NULL;
    OSStatus status = SecKeychainCopyDomainDefault(kSecPreferencesDomainUser, &user);
    if (status != errSecSuccess) return status;
    status = SecKeychainFindGenericPassword(user, (UInt32)strlen(store->service), store->service,
                                            (UInt32)strlen(account), account, length, data, item);
    CFRelease(user);
    return status;
}

static pam_secret_result failure(OSStatus status) {
    return status == errSecItemNotFound ? PAM_SECRET_NOT_FOUND : PAM_SECRET_UNAVAILABLE;
}

static pam_secret_result keychain_get(pam_secret_store *self, const char *account, char **secret, size_t *length) {
    keychain *store = (keychain *)self;
    if (!usable(store, account)) return PAM_SECRET_UNAVAILABLE;
    UInt32 size = 0;
    void *data = NULL;
    OSStatus status = find(store, account, &size, &data, NULL);
    if (status != errSecSuccess) return failure(status);
    pam_secret_result result = PAM_SECRET_UNAVAILABLE;
    if (pam_utf8_valid(data, size)) {
        char *text = pam_xmalloc((size_t)size + 1);
        if (size) memcpy(text, data, size);
        text[size] = 0;
        *secret = text;
        *length = size;
        result = PAM_SECRET_OK;
    }
    SecKeychainItemFreeContent(NULL, data);
    return result;
}

static pam_secret_result keychain_set(pam_secret_store *self, const char *account, const char *secret,
                                      size_t length) {
    keychain *store = (keychain *)self;
    if (!usable(store, account) || length > UINT32_MAX) return PAM_SECRET_UNAVAILABLE;
    SecKeychainItemRef item = NULL;
    OSStatus status = find(store, account, NULL, NULL, &item);
    if (status == errSecSuccess) {
        status = SecKeychainItemModifyAttributesAndData(item, NULL, (UInt32)length, secret);
        CFRelease(item);
    } else {
        SecKeychainRef user = NULL;
        status = SecKeychainCopyDomainDefault(kSecPreferencesDomainUser, &user);
        if (status == errSecSuccess) {
            status = SecKeychainAddGenericPassword(user, (UInt32)strlen(store->service), store->service,
                                                   (UInt32)strlen(account), account, (UInt32)length, secret, NULL);
            CFRelease(user);
        }
    }
    return status == errSecSuccess ? PAM_SECRET_OK : PAM_SECRET_UNAVAILABLE;
}

static pam_secret_result keychain_remove(pam_secret_store *self, const char *account) {
    keychain *store = (keychain *)self;
    if (!usable(store, account)) return PAM_SECRET_UNAVAILABLE;
    SecKeychainItemRef item = NULL;
    OSStatus status = find(store, account, NULL, NULL, &item);
    if (status == errSecItemNotFound) return PAM_SECRET_OK;
    if (status != errSecSuccess) return PAM_SECRET_UNAVAILABLE;
    /* keyring ignores the result of the delete itself. */
    SecKeychainItemDelete(item);
    CFRelease(item);
    return PAM_SECRET_OK;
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

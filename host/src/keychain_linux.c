/* The Secret Service through libsecret, loaded at run time (no build-time
 * dependency, no GLib headers), with the items `keyring` 3.6.3 creates:
 *
 *   attributes  service = <application id>, username = <account>,
 *               target = "default", application = "rust-keyring"
 *   label       "<account>@<service>:default (keyring v3.6.3)"
 *   collection  the "default" alias; content type "text/plain"
 *
 * Lookups follow keyring's `map_matching_items`: a search for {target,
 * service, username} over all collections, then (when nothing matched) for
 * {service, username} in the default collection; more than one match is an
 * error; locked items are unlocked first. Secrets written by the Rust host
 * are therefore read here, and the other way round. */
#if defined(__linux__) || defined(__FreeBSD__)
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "secure_storage.h"

#define KEYRING_VERSION "3.6.3"

typedef int gboolean;
typedef struct GError {
    uint32_t domain;
    int code;
    char *message;
} GError;
typedef struct GList {
    void *data;
    struct GList *next, *prev;
} GList;
typedef void GHashTable;
typedef void SecretService;
typedef void SecretCollection;
typedef void SecretItem;
typedef void SecretValue;

enum { SECRET_SERVICE_OPEN_SESSION = 1 << 1 };
enum { SECRET_SEARCH_ALL = 1 << 1 };
enum { SECRET_ITEM_CREATE_REPLACE = 1 << 1 };

static struct {
    bool loaded;
    SecretService *(*service_get_sync)(int, void *, GError **);
    GList *(*service_search_sync)(SecretService *, const void *, GHashTable *, int, void *, GError **);
    int (*service_unlock_sync)(SecretService *, GList *, void *, GList **, GError **);
    SecretCollection *(*collection_for_alias_sync)(SecretService *, const char *, int, void *, GError **);
    GList *(*collection_search_sync)(SecretCollection *, const void *, GHashTable *, int, void *, GError **);
    gboolean (*collection_get_locked)(SecretCollection *);
    SecretItem *(*item_create_sync)(SecretCollection *, const void *, GHashTable *, const char *, SecretValue *, int,
                                    void *, GError **);
    gboolean (*item_get_locked)(SecretItem *);
    gboolean (*item_load_secret_sync)(SecretItem *, void *, GError **);
    SecretValue *(*item_get_secret)(SecretItem *);
    gboolean (*item_set_secret_sync)(SecretItem *, SecretValue *, void *, GError **);
    gboolean (*item_delete_sync)(SecretItem *, void *, GError **);
    SecretValue *(*value_new)(const char *, long, const char *);
    const char *(*value_get)(SecretValue *, size_t *);
    void (*value_unref)(void *);
    GHashTable *(*hash_table_new)(unsigned (*)(const void *), gboolean (*)(const void *, const void *));
    gboolean (*hash_table_insert)(GHashTable *, void *, void *);
    void (*hash_table_unref)(GHashTable *);
    unsigned (*str_hash)(const void *);
    gboolean (*str_equal)(const void *, const void *);
    void (*list_free)(GList *);
    void (*object_unref)(void *);
    void (*error_free)(GError *);
} lib;

static pthread_once_t load_once = PTHREAD_ONCE_INIT;

static void load(void) {
    void *handle = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!handle) return;
#define BIND(field, name)                                         \
    do {                                                          \
        *(void **)&lib.field = dlsym(handle, name);               \
        if (!lib.field) return;                                   \
    } while (0)
    BIND(service_get_sync, "secret_service_get_sync");
    BIND(service_search_sync, "secret_service_search_sync");
    BIND(service_unlock_sync, "secret_service_unlock_sync");
    BIND(collection_for_alias_sync, "secret_collection_for_alias_sync");
    BIND(collection_search_sync, "secret_collection_search_sync");
    BIND(collection_get_locked, "secret_collection_get_locked");
    BIND(item_create_sync, "secret_item_create_sync");
    BIND(item_get_locked, "secret_item_get_locked");
    BIND(item_load_secret_sync, "secret_item_load_secret_sync");
    BIND(item_get_secret, "secret_item_get_secret");
    BIND(item_set_secret_sync, "secret_item_set_secret_sync");
    BIND(item_delete_sync, "secret_item_delete_sync");
    BIND(value_new, "secret_value_new");
    BIND(value_get, "secret_value_get");
    BIND(value_unref, "secret_value_unref");
    BIND(hash_table_new, "g_hash_table_new");
    BIND(hash_table_insert, "g_hash_table_insert");
    BIND(hash_table_unref, "g_hash_table_unref");
    BIND(str_hash, "g_str_hash");
    BIND(str_equal, "g_str_equal");
    BIND(list_free, "g_list_free");
    BIND(object_unref, "g_object_unref");
    BIND(error_free, "g_error_free");
#undef BIND
    lib.loaded = true;
}

typedef struct keychain {
    pam_secret_store base;
    char *service;
} keychain;

static void clear_error(GError **error) {
    if (*error) lib.error_free(*error);
    *error = NULL;
}

static void free_items(GList *items) {
    for (GList *node = items; node; node = node->next) lib.object_unref(node->data);
    lib.list_free(items);
}

static size_t list_length(GList *items) {
    size_t count = 0;
    for (; items; items = items->next) count++;
    return count;
}

/* The unique matching item (a new reference): OK, NOT_FOUND or UNAVAILABLE. */
static pam_secret_result find_item(keychain *store, SecretService *service, const char *account, SecretItem **found) {
    GError *error = NULL;
    GHashTable *attributes = lib.hash_table_new(lib.str_hash, lib.str_equal);
    lib.hash_table_insert(attributes, "target", "default");
    lib.hash_table_insert(attributes, "service", store->service);
    lib.hash_table_insert(attributes, "username", (void *)account);
    GList *items = lib.service_search_sync(service, NULL, attributes, SECRET_SEARCH_ALL, NULL, &error);
    lib.hash_table_unref(attributes);
    if (error) {
        clear_error(&error);
        free_items(items);
        return PAM_SECRET_UNAVAILABLE;
    }
    if (!items) {
        /* keyring v1 items carry no target: the default collection. */
        SecretCollection *collection = lib.collection_for_alias_sync(service, "default", 0, NULL, &error);
        if (error || !collection) {
            clear_error(&error);
            if (collection) lib.object_unref(collection);
            return PAM_SECRET_UNAVAILABLE;
        }
        attributes = lib.hash_table_new(lib.str_hash, lib.str_equal);
        lib.hash_table_insert(attributes, "service", store->service);
        lib.hash_table_insert(attributes, "username", (void *)account);
        items = lib.collection_search_sync(collection, NULL, attributes, SECRET_SEARCH_ALL, NULL, &error);
        lib.hash_table_unref(attributes);
        lib.object_unref(collection);
        if (error) {
            clear_error(&error);
            free_items(items);
            return PAM_SECRET_UNAVAILABLE;
        }
    }
    size_t count = list_length(items);
    if (count != 1) {
        free_items(items);
        return count == 0 ? PAM_SECRET_NOT_FOUND : PAM_SECRET_UNAVAILABLE;
    }
    SecretItem *item = items->data;
    if (lib.item_get_locked(item)) {
        GList one = {item, NULL, NULL};
        lib.service_unlock_sync(service, &one, NULL, NULL, &error);
        if (error || lib.item_get_locked(item)) {
            clear_error(&error);
            free_items(items);
            return PAM_SECRET_UNAVAILABLE;
        }
    }
    lib.list_free(items); /* the reference moves to the caller */
    *found = item;
    return PAM_SECRET_OK;
}

static SecretService *connect_service(void) {
    pthread_once(&load_once, load);
    if (!lib.loaded) return NULL;
    GError *error = NULL;
    SecretService *service = lib.service_get_sync(SECRET_SERVICE_OPEN_SESSION, NULL, &error);
    if (error) {
        clear_error(&error);
        if (service) lib.object_unref(service);
        return NULL;
    }
    return service;
}

static pam_secret_result keychain_get(pam_secret_store *self, const char *account, char **secret, size_t *secret_length) {
    keychain *store = (keychain *)self;
    SecretService *service = connect_service();
    if (!service) return PAM_SECRET_UNAVAILABLE;
    SecretItem *item = NULL;
    pam_secret_result result = find_item(store, service, account, &item);
    if (result == PAM_SECRET_OK) {
        GError *error = NULL;
        result = PAM_SECRET_UNAVAILABLE;
        if (lib.item_load_secret_sync(item, NULL, &error) && !error) {
            SecretValue *value = lib.item_get_secret(item);
            if (value) {
                size_t length = 0;
                const char *bytes = lib.value_get(value, &length);
                /* keyring's decode_password: UTF-8 or a BadEncoding error. */
                if (bytes && pam_utf8_valid((const uint8_t *)bytes, length)) {
                    *secret = pam_strndup(bytes, length);
                    *secret_length = length;
                    result = PAM_SECRET_OK;
                }
                lib.value_unref(value);
            }
        }
        clear_error(&error);
        lib.object_unref(item);
    }
    lib.object_unref(service);
    return result;
}

static pam_secret_result keychain_set(pam_secret_store *self, const char *account, const char *secret, size_t length) {
    keychain *store = (keychain *)self;
    SecretService *service = connect_service();
    if (!service) return PAM_SECRET_UNAVAILABLE;
    GError *error = NULL;
    SecretValue *value = lib.value_new(secret, (long)length, "text/plain");
    SecretItem *item = NULL;
    pam_secret_result result = find_item(store, service, account, &item);
    if (result == PAM_SECRET_OK) {
        if (!lib.item_set_secret_sync(item, value, NULL, &error) || error) result = PAM_SECRET_UNAVAILABLE;
        lib.object_unref(item);
    } else if (result == PAM_SECRET_NOT_FOUND) {
        result = PAM_SECRET_UNAVAILABLE;
        SecretCollection *collection = lib.collection_for_alias_sync(service, "default", 0, NULL, &error);
        if (collection && !error && lib.collection_get_locked(collection)) {
            GList one = {collection, NULL, NULL};
            lib.service_unlock_sync(service, &one, NULL, NULL, &error);
        }
        if (collection && !error && !lib.collection_get_locked(collection)) {
            GHashTable *attributes = lib.hash_table_new(lib.str_hash, lib.str_equal);
            lib.hash_table_insert(attributes, "service", store->service);
            lib.hash_table_insert(attributes, "username", (void *)account);
            lib.hash_table_insert(attributes, "target", "default");
            lib.hash_table_insert(attributes, "application", "rust-keyring");
            char *label = pam_format("%s@%s:default (keyring v" KEYRING_VERSION ")", account, store->service);
            SecretItem *created = lib.item_create_sync(collection, NULL, attributes, label, value,
                                                       SECRET_ITEM_CREATE_REPLACE, NULL, &error);
            free(label);
            lib.hash_table_unref(attributes);
            if (created && !error) result = PAM_SECRET_OK;
            if (created) lib.object_unref(created);
        }
        if (collection) lib.object_unref(collection);
    }
    clear_error(&error);
    lib.value_unref(value);
    lib.object_unref(service);
    return result;
}

static pam_secret_result keychain_remove(pam_secret_store *self, const char *account) {
    keychain *store = (keychain *)self;
    SecretService *service = connect_service();
    if (!service) return PAM_SECRET_UNAVAILABLE;
    SecretItem *item = NULL;
    pam_secret_result result = find_item(store, service, account, &item);
    if (result == PAM_SECRET_OK) {
        GError *error = NULL;
        if (!lib.item_delete_sync(item, NULL, &error) || error) result = PAM_SECRET_UNAVAILABLE;
        clear_error(&error);
        lib.object_unref(item);
    } else if (result == PAM_SECRET_NOT_FOUND) {
        result = PAM_SECRET_OK;
    }
    lib.object_unref(service);
    return result;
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

#define _GNU_SOURCE
#include "secure_storage.h"

#include <stdatomic.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "aes_gcm.h"

#define MAX_KEY_CHARACTERS 256
#define MAX_VALUE_CHARACTERS 65536
#define KEY_BYTES 32
#define NONCE_BYTES 12
#define FILE_VERSION 1
#define INLINE_PREFIX "v:"
#define FILE_PREFIX "k:"
#define FAILED "Secure storage failed"
#define NOT_STORED "Secure value could not be stored"

char *pam_secure_account(const char *key, size_t length) { return pam_sha256_hex(key, length); }

bool pam_secure_seal(const uint8_t key[32], const char *account, const char *value, size_t length,
                     const uint8_t *nonce, pam_buf *sealed) {
    uint8_t drawn[NONCE_BYTES];
    if (!nonce) {
        if (!pam_random(drawn, sizeof drawn)) return false;
        nonce = drawn;
    }
    sealed->length = 0;
    pam_buf_reserve(sealed, 1 + NONCE_BYTES + length + 16);
    pam_buf_push(sealed, FILE_VERSION);
    pam_buf_append(sealed, nonce, NONCE_BYTES);
    pam_aes256_gcm_seal(key, nonce, (const uint8_t *)account, strlen(account), (const uint8_t *)value, length,
                        sealed->data + sealed->length);
    sealed->length += length + 16;
    return true;
}

char *pam_secure_open(const uint8_t *key, size_t key_length, const char *account, const uint8_t *sealed,
                      size_t sealed_length, size_t *opened_length) {
    if (sealed_length < 1 || sealed[0] != FILE_VERSION || sealed_length - 1 < NONCE_BYTES) return NULL;
    if (key_length != KEY_BYTES) return NULL;
    const uint8_t *nonce = sealed + 1;
    const uint8_t *ciphertext = sealed + 1 + NONCE_BYTES;
    size_t ciphertext_length = sealed_length - 1 - NONCE_BYTES;
    if (ciphertext_length < 16) return NULL;
    char *plaintext = pam_xmalloc(ciphertext_length - 16 + 1);
    if (!pam_aes256_gcm_open(key, nonce, (const uint8_t *)account, strlen(account), ciphertext, ciphertext_length,
                             (uint8_t *)plaintext)) {
        free(plaintext);
        return NULL;
    }
    size_t length = ciphertext_length - 16;
    plaintext[length] = 0;
    /* String::from_utf8 (NUL is valid UTF-8). */
    if (!pam_utf8_valid((const uint8_t *)plaintext, length)) {
        free(plaintext);
        return NULL;
    }
    if (opened_length) *opened_length = length;
    return plaintext;
}

/* ---- the vault ---------------------------------------------------------------- */

typedef struct vault {
    pam_secret_store *store;
    char *directory;
    /* The module and every queued job: pam_serial_worker_free does not wait
       for the worker, which still runs what was queued. */
    atomic_int references;
} vault;

static void vault_release(vault *v) {
    if (atomic_fetch_sub(&v->references, 1) != 1) return;
    v->store->destroy(v->store);
    free(v->directory);
    free(v);
}

static char *vault_file(const vault *v, const char *account) {
    char *name = pam_format("%s.bin", account);
    char *path = pam_path_join(v->directory, name);
    free(name);
    return path;
}

/* PAM_SECRET_OK with *value set, PAM_SECRET_NOT_FOUND, or unavailable. */
static pam_secret_result vault_get(vault *v, const char *key, size_t key_length, char **value, size_t *value_length) {
    char *account = pam_secure_account(key, key_length);
    char *entry = NULL;
    size_t entry_length = 0;
    pam_secret_result result = v->store->get(v->store, account, &entry, &entry_length);
    if (result != PAM_SECRET_OK) {
        free(account);
        return result;
    }
    *value = NULL;
    if (entry_length >= 2 && !memcmp(entry, INLINE_PREFIX, 2)) {
        *value = pam_strndup(entry + 2, entry_length - 2);
        *value_length = entry_length - 2;
    } else if (entry_length >= 2 && !memcmp(entry, FILE_PREFIX, 2)) {
        const char *encoded = entry + 2;
        pam_buf secret = {0}, sealed = {0};
        if (pam_base64_decode(encoded, entry_length - 2, &secret)) {
            char *path = vault_file(v, account);
            if (pam_read_file(path, SIZE_MAX, &sealed) == 0) {
                *value = pam_secure_open(secret.data, secret.length, account, sealed.data, sealed.length, value_length);
            }
            free(path);
        }
        if (secret.data) memset(secret.data, 0, secret.length);
        pam_buf_free(&secret);
        pam_buf_free(&sealed);
    }
    free(entry);
    free(account);
    return *value ? PAM_SECRET_OK : PAM_SECRET_NOT_FOUND;
}

static int create_private_directory(const char *path) { return pam_mkdir_all(path, 0700); }

static bool write_private(const char *path, const uint8_t *bytes, size_t length) {
    int fd = pam_open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t written = 0;
    while (written < length) {
        ssize_t count = write(fd, bytes + written, length - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            close(fd);
            return false;
        }
        written += (size_t)count;
    }
    bool synced = fsync(fd) == 0;
    return close(fd) == 0 && synced;
}

static pam_secret_result vault_set(vault *v, const char *key, size_t key_length, const char *value, size_t length) {
    char *account = pam_secure_account(key, key_length);
    pam_secret_result result = PAM_SECRET_UNAVAILABLE;
    if (length <= PAM_SECURE_INLINE_BYTES) {
        pam_buf entry = {0};
        pam_buf_append_str(&entry, INLINE_PREFIX);
        pam_buf_append(&entry, value, length);
        pam_buf_push(&entry, 0);
        result = v->store->set(v->store, account, (const char *)entry.data, entry.length - 1);
        memset(entry.data, 0, entry.length);
        pam_buf_free(&entry);
        if (result == PAM_SECRET_OK) {
            char *path = vault_file(v, account);
            pam_remove_file(path); /* a previous, larger value is of no use any more */
            free(path);
        }
        free(account);
        return result;
    }
    uint8_t secret[KEY_BYTES];
    pam_buf sealed = {0};
    if (!pam_random(secret, sizeof secret) || !pam_secure_seal(secret, account, value, length, NULL, &sealed)) {
        free(account);
        pam_buf_free(&sealed);
        return PAM_SECRET_UNAVAILABLE;
    }
    if (create_private_directory(v->directory) != 0) {
        memset(secret, 0, sizeof secret);
        free(account);
        pam_buf_free(&sealed);
        return PAM_SECRET_UNAVAILABLE;
    }
    char uuid[37];
    pam_uuid(uuid);
    char *staged_name = pam_format("%s.tmp-%s", account, uuid);
    char *staged = pam_path_join(v->directory, staged_name);
    free(staged_name);
    /* The new file replaces the old one only once its key is in the
     * keychain, so a failure leaves the previous value readable. */
    if (write_private(staged, sealed.data, sealed.length)) {
        char *encoded = pam_base64_encode(secret, sizeof secret);
        char *entry = pam_format("%s%s", FILE_PREFIX, encoded);
        result = v->store->set(v->store, account, entry, strlen(entry));
        memset(entry, 0, strlen(entry));
        free(entry);
        free(encoded);
        if (result == PAM_SECRET_OK) {
            char *path = vault_file(v, account);
            if (pam_rename(staged, path) != 0) result = PAM_SECRET_UNAVAILABLE;
            free(path);
        }
    }
    if (result != PAM_SECRET_OK) pam_remove_file(staged);
    memset(secret, 0, sizeof secret);
    free(staged);
    free(account);
    pam_buf_free(&sealed);
    return result;
}

static pam_secret_result vault_delete(vault *v, const char *key, size_t key_length) {
    char *account = pam_secure_account(key, key_length);
    pam_secret_result result = v->store->remove(v->store, account);
    if (result == PAM_SECRET_OK) {
        char *path = vault_file(v, account);
        pam_remove_file(path);
        free(path);
    }
    free(account);
    return result;
}

/* ---- the memory store ---------------------------------------------------------- */

typedef struct memory_entry {
    char *account, *secret;
    size_t length;
    struct memory_entry *next;
} memory_entry;

typedef struct memory_store {
    pam_secret_store base;
    pthread_mutex_t lock;
    memory_entry *entries;
} memory_store;

static memory_entry **memory_find(memory_store *store, const char *account) {
    memory_entry **slot = &store->entries;
    while (*slot && strcmp((*slot)->account, account) != 0) slot = &(*slot)->next;
    return slot;
}

static pam_secret_result memory_get(pam_secret_store *self, const char *account, char **secret, size_t *length) {
    memory_store *store = (memory_store *)self;
    pthread_mutex_lock(&store->lock);
    memory_entry *entry = *memory_find(store, account);
    if (entry) *secret = pam_strndup(entry->secret, entry->length), *length = entry->length;
    pthread_mutex_unlock(&store->lock);
    return entry ? PAM_SECRET_OK : PAM_SECRET_NOT_FOUND;
}

static pam_secret_result memory_set(pam_secret_store *self, const char *account, const char *secret, size_t length) {
    memory_store *store = (memory_store *)self;
    pthread_mutex_lock(&store->lock);
    memory_entry **slot = memory_find(store, account);
    if (*slot) {
        free((*slot)->secret);
    } else {
        *slot = pam_xcalloc(1, sizeof **slot);
        (*slot)->account = pam_strdup(account);
    }
    (*slot)->secret = pam_strndup(secret, length);
    (*slot)->length = length;
    pthread_mutex_unlock(&store->lock);
    return PAM_SECRET_OK;
}

static pam_secret_result memory_remove(pam_secret_store *self, const char *account) {
    memory_store *store = (memory_store *)self;
    pthread_mutex_lock(&store->lock);
    memory_entry **slot = memory_find(store, account);
    if (*slot) {
        memory_entry *entry = *slot;
        *slot = entry->next;
        free(entry->account);
        free(entry->secret);
        free(entry);
    }
    pthread_mutex_unlock(&store->lock);
    return PAM_SECRET_OK;
}

static void memory_destroy(pam_secret_store *self) {
    memory_store *store = (memory_store *)self;
    while (store->entries) memory_remove(self, store->entries->account);
    pthread_mutex_destroy(&store->lock);
    free(store);
}

pam_secret_store *pam_memory_store_new(void) {
    memory_store *store = pam_xcalloc(1, sizeof *store);
    store->base.get = memory_get;
    store->base.set = memory_set;
    store->base.remove = memory_remove;
    store->base.destroy = memory_destroy;
    pthread_mutex_init(&store->lock, NULL);
    return &store->base;
}

/* ---- the module ------------------------------------------------------------------- */

typedef struct secure_storage {
    pam_module base;
    vault *vault;
    pam_serial_worker *worker;
} secure_storage;

typedef enum operation { GET, SET, DELETE } operation;

typedef struct job {
    vault *vault;
    operation operation;
    char *key, *value;
    size_t key_length, value_length;
    pam_reply *reply;
} job;

static void run_job(void *data) {
    job *work = data;
    pam_reply *reply = work->reply;
    work->reply = NULL;
    switch (work->operation) {
    case GET: {
        char *value = NULL;
        size_t value_length = 0;
        pam_secret_result result = vault_get(work->vault, work->key, work->key_length, &value, &value_length);
        if (result == PAM_SECRET_UNAVAILABLE) {
            pam_reply_failure(reply, FAILED);
            break;
        }
        pam_wiremap map = {0};
        pam_wiremap_set_boolean(&map, "found", value != NULL);
        pam_wiremap_set_text(&map, "value", value ? value : "", value ? value_length : 0);
        pam_reply_map(reply, &map);
        pam_wiremap_free(&map);
        free(value);
        break;
    }
    case SET:
        if (vault_set(work->vault, work->key, work->key_length, work->value, work->value_length) == PAM_SECRET_OK) pam_reply_done(reply);
        else pam_reply_failure(reply, NOT_STORED);
        break;
    case DELETE:
        if (vault_delete(work->vault, work->key, work->key_length) == PAM_SECRET_OK) pam_reply_done(reply);
        else pam_reply_failure(reply, FAILED);
        break;
    }
}

static void release_job(void *data) {
    job *work = data;
    if (work->reply) pam_reply_drop(work->reply);
    free(work->key);
    if (work->value) {
        memset(work->value, 0, work->value_length);
        free(work->value);
    }
    vault_release(work->vault);
    free(work);
}

static void secure_call(pam_module *self, const char *method, const uint8_t *payload, size_t length,
                        pam_reply *reply) {
    secure_storage *module = (secure_storage *)self;
    pam_wiremap request;
    pam_wiremap_error error = pam_wiremap_request(payload, length, &request);
    if (error) return pam_reply_failure(reply, pam_wiremap_error_text(error));
    size_t key_length = 0;
    const char *key = pam_wiremap_text(&request, "key", &key_length);
    /* Keys and values are counted, not NUL-terminated: NUL is text too. */
    if (!key || key_length == 0 || pam_utf8_chars(key, key_length) > MAX_KEY_CHARACTERS) {
        pam_wiremap_free(&request);
        return pam_reply_failure(reply, "Secure storage key is required");
    }
    job *work = pam_xcalloc(1, sizeof *work);
    work->vault = module->vault;
    atomic_fetch_add(&module->vault->references, 1);
    work->key = pam_strndup(key, key_length);
    work->key_length = key_length;
    work->reply = reply;
    if (strcmp(method, "get") == 0) {
        work->operation = GET;
    } else if (strcmp(method, "set") == 0) {
        size_t value_length = 0;
        const char *value = pam_wiremap_text(&request, "value", &value_length);
        if (!value) {
            work->reply = NULL;
            release_job(work);
            pam_wiremap_free(&request);
            return pam_reply_failure(reply, "Secure storage value is required");
        }
        if (pam_utf8_chars(value, value_length) > MAX_VALUE_CHARACTERS) {
            work->reply = NULL;
            release_job(work);
            pam_wiremap_free(&request);
            return pam_reply_failure(reply, "Secure values are limited to 65536 characters");
        }
        work->operation = SET;
        work->value = pam_strndup(value, value_length);
        work->value_length = value_length;
    } else if (strcmp(method, "delete") == 0) {
        work->operation = DELETE;
    } else {
        work->reply = NULL;
        release_job(work);
        pam_wiremap_free(&request);
        return pam_reply_failure_owned(reply, pam_format("Unknown secure storage method %s", method));
    }
    pam_wiremap_free(&request);
    pam_serial_worker_run(module->worker, run_job, work, release_job);
}

static void secure_destroy(pam_module *self) {
    secure_storage *module = (secure_storage *)self;
    pam_serial_worker_free(module->worker); /* still runs what was queued */
    vault_release(module->vault);
    free(module);
}

pam_module *pam_secure_storage_with_store(const char *data_directory, pam_secret_store *store) {
    secure_storage *module = pam_xcalloc(1, sizeof *module);
    module->base.call = secure_call;
    module->base.reset = NULL;
    module->base.destroy = secure_destroy;
    module->vault = pam_xcalloc(1, sizeof *module->vault);
    module->vault->store = store;
    module->vault->directory = pam_path_join(data_directory, PAM_SECURE_DIRECTORY);
    atomic_init(&module->vault->references, 1);
    module->worker = pam_serial_worker_new("pam-secure-storage");
    return &module->base;
}

pam_module *pam_secure_storage_new(const char *data_directory, const char *application_id) {
    const char *mode = pam_env("PAM_DESKTOP_SECURE_STORAGE");
    if (mode && strcmp(mode, "memory") == 0) {
        fprintf(stderr, "pam-desktop: PAM_DESKTOP_SECURE_STORAGE=memory: secrets are kept in memory only\n");
        return pam_secure_storage_with_store(data_directory, pam_memory_store_new());
    }
    return pam_secure_storage_with_store(data_directory, pam_keychain_new(application_id));
}

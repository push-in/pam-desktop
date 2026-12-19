/* Ports of the Rust host unit tests that the Rust/C fixture comparison does
 * not already pin down: modules/secure_storage.rs (with a fake keychain that
 * can be made unreachable or read-only), dev_links.rs, updater.rs version
 * and option checks, paths.rs and bundle.rs path rules. */
#define _GNU_SOURCE
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bundle.h"
#ifdef __linux__
#include "dev_links.h"
#endif
#include "module_assumed.h"
#include "paths.h"
#include "secure_storage.h"
#include "sqlite_module.h"
#include "test.h"
#include "updater.h"
#include "util.h"

/* ---- a fake keychain ----------------------------------------------------------------------------- */

typedef struct fake_store {
    pam_secret_store base;
    char *accounts[64], *secrets[64];
    size_t count;
    volatile bool unreachable, read_only;
} fake_store;

static long fake_find(fake_store *store, const char *account) {
    for (size_t index = 0; index < store->count; index++)
        if (!strcmp(store->accounts[index], account)) return (long)index;
    return -1;
}

static pam_secret_result fake_get(pam_secret_store *self, const char *account, char **secret, size_t *length) {
    fake_store *store = (fake_store *)self;
    if (store->unreachable) return PAM_SECRET_UNAVAILABLE;
    long at = fake_find(store, account);
    if (at < 0) return PAM_SECRET_NOT_FOUND;
    *secret = pam_strdup(store->secrets[at]);
    *length = strlen(*secret);
    return PAM_SECRET_OK;
}

static pam_secret_result fake_set(pam_secret_store *self, const char *account, const char *secret, size_t length) {
    (void)length; /* the tests store no NUL */
    fake_store *store = (fake_store *)self;
    if (store->unreachable || store->read_only) return PAM_SECRET_UNAVAILABLE;
    long at = fake_find(store, account);
    if (at < 0) {
        at = (long)store->count++;
        store->accounts[at] = pam_strdup(account);
    } else {
        free(store->secrets[at]);
    }
    store->secrets[at] = pam_strdup(secret);
    return PAM_SECRET_OK;
}

static pam_secret_result fake_remove(pam_secret_store *self, const char *account) {
    fake_store *store = (fake_store *)self;
    if (store->unreachable || store->read_only) return PAM_SECRET_UNAVAILABLE;
    long at = fake_find(store, account);
    if (at >= 0) {
        free(store->accounts[at]);
        free(store->secrets[at]);
        store->accounts[at] = store->accounts[store->count - 1];
        store->secrets[at] = store->secrets[store->count - 1];
        store->count--;
    }
    return PAM_SECRET_OK;
}

static void fake_destroy(pam_secret_store *self) {
    fake_store *store = (fake_store *)self;
    for (size_t index = 0; index < store->count; index++) free(store->accounts[index]), free(store->secrets[index]);
    free(store);
}

typedef struct fixture {
    char *directory;
    fake_store *store;
    pam_module *module;
} fixture;

static fixture fixture_new(const char *name) {
    fixture f;
    char *base = test_directory(name);
    f.directory = base;
    f.store = pam_xcalloc(1, sizeof *f.store);
    f.store->base = (pam_secret_store){fake_get, fake_set, fake_remove, fake_destroy};
    f.module = pam_secure_storage_with_store(base, &f.store->base);
    return f;
}

static void fixture_free(fixture *f) {
    f->module->destroy(f->module);
    pam_remove_dir_all(f->directory);
    free(f->directory);
}

/* The module's answer: NULL on success with the payload in *payload, else the message. */
static char *call(fixture *f, const char *method, const char *key, const char *value, pam_buf *payload) {
    pam_wiremap map = {0};
    if (key) pam_wiremap_set_str(&map, "key", key);
    if (value) pam_wiremap_set_str(&map, "value", value);
    pam_buf request = {0};
    pam_wiremap_encode(&map, &request);
    pam_wiremap_free(&map);
    pam_reply_box *box = pam_reply_box_new();
    f->module->call(f->module, method, request.data, request.length, pam_reply_box_reply(box));
    pam_buf_free(&request);
    uint8_t status = 0;
    pam_buf answer = {0};
    bool answered = pam_reply_box_wait(box, 10000, &status, &answer);
    pam_reply_box_free(box);
    char *error = NULL;
    if (!answered) error = pam_strdup("(no answer)");
    else if (status != PAM_MODULE_SUCCESS) error = pam_strndup((const char *)answer.data, answer.length);
    else if (payload) pam_buf_append(payload, answer.data, answer.length);
    pam_buf_free(&answer);
    return error;
}

static bool set_ok(fixture *f, const char *key, const char *value) {
    char *error = call(f, "set", key, value, NULL);
    if (error) fprintf(stderr, "  set: %s\n", error);
    free(error);
    return !error;
}

static char *set_error(fixture *f, const char *key, const char *value) { return call(f, "set", key, value, NULL); }

/* The stored value, or NULL when not found or on failure. */
static char *get(fixture *f, const char *key) {
    pam_buf payload = {0};
    char *error = call(f, "get", key, NULL, &payload);
    char *value = NULL;
    if (!error) {
        pam_wiremap map;
        bool found = false;
        if (!pam_wiremap_decode(payload.data, payload.length, &map)) {
            size_t length;
            const char *text = pam_wiremap_text(&map, "value", &length);
            if (pam_wiremap_boolean(&map, "found", &found) && found && text) value = pam_strndup(text, length);
            pam_wiremap_free(&map);
        }
    }
    free(error);
    pam_buf_free(&payload);
    return value;
}

static size_t files(fixture *f) {
    char *directory = pam_format("%s/%s", f->directory, PAM_SECURE_DIRECTORY);
    DIR *listing = opendir(directory);
    free(directory);
    size_t count = 0;
    if (!listing) return 0;
    struct dirent *entry;
    while ((entry = readdir(listing)))
        if (entry->d_name[0] != '.') count++;
    closedir(listing);
    return count;
}

static char *repeat(const char *text, size_t times) {
    pam_buf out = {0};
    for (size_t index = 0; index < times; index++) pam_buf_append_str(&out, text);
    return pam_buf_take_string(&out);
}

static bool get_is(fixture *f, const char *key, const char *expected) {
    char *value = get(f, key);
    bool same = expected ? value && !strcmp(value, expected) : value == NULL;
    free(value);
    return same;
}

static void small_values_live_in_the_keychain(void) {
    fixture f = fixture_new("inline");
    CHECK(get_is(&f, "session.token", NULL));
    CHECK(set_ok(&f, "session.token", "s3cr€t"));
    CHECK(get_is(&f, "session.token", "s3cr€t"));
    CHECK(set_ok(&f, "session.token", ""));
    CHECK(get_is(&f, "session.token", ""));
    CHECK(set_ok(&f, "chave com espaço/é", "v"));
    CHECK(get_is(&f, "chave com espaço/é", "v"));
    CHECK(f.store->count == 2);
    for (size_t index = 0; index < f.store->count; index++) {
        CHECK(strlen(f.store->accounts[index]) == 64);
        CHECK(strspn(f.store->accounts[index], "0123456789abcdef") == 64);
    }
    char *account = pam_secure_account("chave com espaço/é", strlen("chave com espaço/é"));
    long at = fake_find(f.store, account);
    CHECK(at >= 0 && !strcmp(f.store->secrets[at], "v:v"));
    free(account);
    CHECK(files(&f) == 0);
    CHECK(call(&f, "delete", "session.token", NULL, NULL) == NULL);
    CHECK(get_is(&f, "session.token", NULL));
    CHECK(call(&f, "delete", "session.token", NULL, NULL) == NULL);
    CHECK(call(&f, "delete", "never-set", NULL, NULL) == NULL);
    fixture_free(&f);
}

static void large_values_are_encrypted_on_disk_under_a_keychain_key(void) {
    fixture f = fixture_new("file");
    char *large = repeat("segredo-", 2000);
    CHECK(set_ok(&f, "blob", large));
    CHECK(get_is(&f, "blob", large));
    CHECK(files(&f) == 1);
    char *account = pam_secure_account("blob", strlen("blob"));
    char *file = pam_format("%s/%s/%s.bin", f.directory, PAM_SECURE_DIRECTORY, account);
    pam_buf sealed = {0};
    CHECK(pam_read_file(file, 1 << 20, &sealed) == 0);
    CHECK(sealed.length == 1 + 12 + strlen(large) + 16);
    CHECK(!test_memmem(sealed.data, sealed.length, "segredo-", 8));
    long at = fake_find(f.store, account);
    CHECK(at >= 0 && pam_starts_with(f.store->secrets[at], "k:"));
    char *entry = at >= 0 ? pam_strdup(f.store->secrets[at]) : pam_strdup("");
#ifndef _WIN32 /* owner-only, as Rust's #[cfg(unix)] check */
    struct stat status;
    CHECK(stat(file, &status) == 0 && (status.st_mode & 0777) == 0600);
#endif
    CHECK(set_ok(&f, "blob", large));
    at = fake_find(f.store, account);
    CHECK(at >= 0 && strcmp(f.store->secrets[at], entry));
    pam_buf again = {0};
    CHECK(pam_read_file(file, 1 << 20, &again) == 0);
    CHECK(again.length != sealed.length || memcmp(again.data, sealed.data, sealed.length));
    CHECK(get_is(&f, "blob", large));
    CHECK(set_ok(&f, "blob", "small"));
    CHECK(files(&f) == 0);
    CHECK(get_is(&f, "blob", "small"));
    CHECK(set_ok(&f, "blob", large));
    CHECK(call(&f, "delete", "blob", NULL, NULL) == NULL);
    CHECK(files(&f) == 0);
    CHECK(get_is(&f, "blob", NULL));
    pam_buf_free(&sealed);
    pam_buf_free(&again);
    free(entry);
    free(file);
    free(account);
    free(large);
    fixture_free(&f);
}

static void the_inline_threshold_is_in_bytes(void) {
    fixture f = fixture_new("threshold");
    char *exact = repeat("x", PAM_SECURE_INLINE_BYTES), *over = repeat("x", PAM_SECURE_INLINE_BYTES + 1);
    char *euros = repeat("€", 400);
    CHECK(set_ok(&f, "a", exact));
    CHECK(files(&f) == 0);
    CHECK(set_ok(&f, "b", over));
    CHECK(files(&f) == 1);
    CHECK(set_ok(&f, "c", euros));
    CHECK(files(&f) == 2);
    CHECK(get_is(&f, "c", euros));
    free(exact), free(over), free(euros);
    fixture_free(&f);
}

static void values_that_cannot_be_decrypted_are_not_found(void) {
    fixture f = fixture_new("tamper");
    char *large = repeat("x", 5000);
    CHECK(set_ok(&f, "a", large));
    CHECK(set_ok(&f, "b", large));
    char *account_a = pam_secure_account("a", strlen("a")), *account_b = pam_secure_account("b", strlen("b"));
    char *file_a = pam_format("%s/%s/%s.bin", f.directory, PAM_SECURE_DIRECTORY, account_a);
    char *file_b = pam_format("%s/%s/%s.bin", f.directory, PAM_SECURE_DIRECTORY, account_b);
    pam_buf sealed = {0};
    CHECK(pam_read_file(file_a, 1 << 20, &sealed) == 0);
    sealed.data[sealed.length - 1] ^= 1;
    CHECK(pam_write_file(file_a, sealed.data, sealed.length) == 0);
    CHECK(get_is(&f, "a", NULL));
    pam_buf copy = {0};
    CHECK(pam_read_file(file_b, 1 << 20, &copy) == 0);
    CHECK(pam_write_file(file_a, copy.data, copy.length) == 0);
    CHECK(get_is(&f, "a", NULL));
    CHECK(get_is(&f, "b", large));
    unlink(file_b);
    CHECK(get_is(&f, "b", NULL));
    char *account_c = pam_secure_account("c", strlen("c"));
    f.store->accounts[f.store->count] = account_c;
    f.store->secrets[f.store->count++] = pam_strdup("plain");
    CHECK(get_is(&f, "c", NULL));
    pam_buf_free(&sealed), pam_buf_free(&copy);
    free(account_a), free(account_b), free(file_a), free(file_b), free(large);
    fixture_free(&f);
}

static void sealing_is_bound_to_the_key_and_the_account(void) {
    uint8_t key[32], other[32], nonce[12] = {1, 2, 3};
    memset(key, 7, 32);
    memset(other, 8, 32);
    pam_buf sealed = {0}, second = {0};
    CHECK(pam_secure_seal(key, "account", "valor", 5, NULL, &sealed));
    char *opened = pam_secure_open(key, 32, "account", sealed.data, sealed.length, NULL);
    CHECK_STR(opened, "valor");
    free(opened);
    CHECK(pam_secure_seal(key, "account", "valor", 5, NULL, &second));
    CHECK(second.length != sealed.length || memcmp(second.data, sealed.data, sealed.length));
    CHECK(pam_secure_open(other, 32, "account", sealed.data, sealed.length, NULL) == NULL);
    CHECK(pam_secure_open(key, 32, "other", sealed.data, sealed.length, NULL) == NULL);
    CHECK(pam_secure_open(key, 16, "account", sealed.data, sealed.length, NULL) == NULL);
    CHECK(pam_secure_open(key, 32, "account", sealed.data, sealed.length - 1, NULL) == NULL);
    CHECK(pam_secure_open(key, 32, "account", (const uint8_t *)"", 0, NULL) == NULL);
    uint8_t short_file[] = {1, 1, 2};
    CHECK(pam_secure_open(key, 32, "account", short_file, 3, NULL) == NULL);
    sealed.data[0] = 2;
    CHECK(pam_secure_open(key, 32, "account", sealed.data, sealed.length, NULL) == NULL);
    pam_buf fixed = {0};
    CHECK(pam_secure_seal(key, "account", "valor", 5, nonce, &fixed));
    CHECK(fixed.length == 1 + 12 + 5 + 16 && fixed.data[0] == 1 && !memcmp(fixed.data + 1, nonce, 12));
    pam_buf_free(&sealed), pam_buf_free(&second), pam_buf_free(&fixed);
}

static void an_unreachable_keychain_fails_with_the_sdk_messages(void) {
    fixture f = fixture_new("unreachable");
    CHECK(set_ok(&f, "token", "kept"));
    f.store->unreachable = true;
    char *error = call(&f, "get", "token", NULL, NULL);
    CHECK_STR(error, "Secure storage failed");
    free(error);
    error = set_error(&f, "token", "new");
    CHECK_STR(error, "Secure value could not be stored");
    free(error);
    char *large = repeat("x", 4000);
    error = set_error(&f, "token", large);
    CHECK_STR(error, "Secure value could not be stored");
    free(error);
    free(large);
    error = call(&f, "delete", "token", NULL, NULL);
    CHECK_STR(error, "Secure storage failed");
    free(error);
    CHECK(files(&f) == 0);
    f.store->unreachable = false;
    CHECK(get_is(&f, "token", "kept"));
    fixture_free(&f);
}

static void a_failed_write_keeps_the_previous_value(void) {
    fixture f = fixture_new("keep");
    char *first = repeat("a", 3000), *second = repeat("b", 3000);
    CHECK(set_ok(&f, "doc", first));
    f.store->read_only = true;
    char *error = set_error(&f, "doc", second);
    CHECK_STR(error, "Secure value could not be stored");
    free(error);
    CHECK(get_is(&f, "doc", first));
    CHECK(files(&f) == 1);
    free(first), free(second);
    fixture_free(&f);
}

static void requests_are_validated(void) {
    fixture f = fixture_new("validation");
    const char *key = "Secure storage key is required";
    char *error = call(&f, "get", NULL, NULL, NULL);
    CHECK_STR(error, key);
    free(error);
    error = call(&f, "get", "", NULL, NULL);
    CHECK_STR(error, key);
    free(error);
    char *long_key = repeat("k", 257);
    error = call(&f, "get", long_key, NULL, NULL);
    CHECK_STR(error, key);
    free(error);
    free(long_key);
    char *wide = repeat("é", 256);
    CHECK(set_ok(&f, wide, "v"));
    free(wide);
    error = call(&f, "set", "k", NULL, NULL);
    CHECK(error != NULL);
    free(error);
    error = call(&f, "frobnicate", "k", NULL, NULL);
    CHECK(error != NULL);
    free(error);
    fixture_free(&f);
}

#ifdef __linux__ /* dev_links is Linux only, as in Rust */
/* ---- dev_links.rs ------------------------------------------------------------------------------------------- */

static void updates_and_restores_only_the_requested_default_handler(void) {
    const char *original = "[Added Associations]\ntext/plain=editor.desktop;\n\n[Default Applications]\n"
                           "x-scheme-handler/demo=browser.desktop;other.desktop;\n";
    char *changed = pam_dev_set_default(original, "x-scheme-handler/demo", "pam.desktop");
    CHECK(strstr(changed, "x-scheme-handler/demo=pam.desktop;\n"));
    CHECK(!strstr(changed, "browser.desktop"));
    char *restored = pam_dev_set_default(changed, "x-scheme-handler/demo", "browser.desktop;other.desktop;");
    CHECK_STR(restored, original);
    free(changed), free(restored);
}

static void removes_a_temporary_default_without_creating_an_empty_section(void) {
    char *removed = pam_dev_set_default("[Default Applications]\nx-scheme-handler/demo=pam.desktop;\n",
                                        "x-scheme-handler/demo", NULL);
    CHECK_STR(removed, "[Default Applications]\n");
    free(removed);
}

static void quotes_exec_arguments_for_desktop_files(void) {
    char *quoted = pam_dev_desktop_exec_arg("/a path/app\"$x");
    CHECK_STR(quoted, "\"/a path/app\\\"\\$x\"");
    free(quoted);
}
#endif

/* ---- updater.rs ------------------------------------------------------------------------------------------------ */

static void compares_release_versions_without_build_metadata(void) {
    CHECK(pam_compare_versions("1.2.10", "1.2.9") > 0);
    CHECK(pam_compare_versions("1.0.0+7", "1.0.0+8") == 0);
    CHECK(pam_compare_versions("1.0.0-beta", "1.0.0") < 0);
    CHECK(pam_compare_versions("2.0.0", "10.0.0") < 0);
}

static void apply_options_are_strict(void) {
    char *good[] = {"--app", "/a/App", "--archive", "/a/x.tar.gz", "--sha256", "aa", "--application-id", "a.b",
                    "--version", "1.0.0", "--parent", "12"};
    pam_apply_options options;
    char *error = pam_apply_options_parse(good, 0, &options);
    CHECK(error != NULL);
    free(error);
    char *unknown[] = {"--surprise", "x"};
    error = pam_apply_options_parse(unknown, 2, &options);
    CHECK(error != NULL);
    free(error);
    char *dangling[] = {"--app"};
    error = pam_apply_options_parse(dangling, 1, &options);
    CHECK(error != NULL);
    free(error);
}

/* ---- paths.rs / bundle.rs --------------------------------------------------------------------------------------- */

static void application_ids_are_reverse_dns(void) {
    CHECK(pam_valid_application_id("dev.pam.app"));
    CHECK(pam_valid_application_id("com.pushin.zechat"));
    CHECK(!pam_valid_application_id("app"));
    CHECK(!pam_valid_application_id("../evil.app"));
    CHECK(!pam_valid_application_id(".a.b"));
    CHECK(!pam_valid_application_id("a..b"));
    CHECK(!pam_valid_application_id("a/b.c"));
}

static void development_paths_stay_inside_the_project(void) {
    pam_app_paths paths = pam_app_paths_for_development("/tmp/project");
    char *prefix = pam_format("/tmp/project%c", PAM_PATH_SEPARATOR);
    CHECK(pam_starts_with(paths.data, prefix));
    CHECK(pam_starts_with(paths.cache, prefix));
    CHECK(pam_starts_with(paths.state, prefix));
    free(prefix);
    pam_app_paths_free(&paths);
}

#ifndef _WIN32
static unsigned mode_of(const char *path) {
    struct stat status;
    return stat(path, &status) == 0 ? (unsigned)(status.st_mode & 07777) : 0xffffu;
}

/* Board #193: data, cache and state are 0700 whatever the umask; a missing
 * parent is created 0700 (XDG base directory rule), an existing parent keeps
 * its mode, and a directory an older release left 0755 is tightened. */
static void app_directories_are_private_to_the_user(void) {
    mode_t previous = umask(022);
    char *root = test_directory("private-paths");
    char *share = pam_path_join(root, "share");
    char *state_base = pam_path_join(root, "state");
    CHECK(mkdir(share, 0755) == 0 && mkdir(state_base, 0755) == 0);
    pam_app_paths paths = {pam_path_join(share, "dev.pam.app"), pam_path_join(root, "cache/dev.pam.app"),
                           pam_path_join(state_base, "dev.pam.app")};
    CHECK(mkdir(paths.state, 0755) == 0);
    CHECK(pam_app_paths_create(&paths) == 0);
    CHECK(mode_of(paths.data) == 0700);
    CHECK(mode_of(paths.cache) == 0700);
    CHECK(mode_of(paths.state) == 0700);
    char *cache_base = pam_path_join(root, "cache");
    CHECK(mode_of(cache_base) == 0700);
    CHECK(mode_of(share) == 0755);
    CHECK(mode_of(state_base) == 0755);
    /* Created again over the same tree: nothing changes, nothing fails. */
    CHECK(pam_app_paths_create(&paths) == 0 && mode_of(paths.data) == 0700 && mode_of(share) == 0755);
    pam_app_paths_free(&paths);
    pam_remove_dir_all(root);
    free(cache_base);
    free(state_base);
    free(share);
    free(root);
    umask(previous);
}

/* Only the user's own directory is tightened; a directory of someone else
 * (here the system's /usr) is not touched and is not an error. */
static void only_the_users_own_directories_are_tightened(void) {
    CHECK(pam_private_dir_is_loose(S_IFDIR | 0755, 1000, 1000));
    CHECK(pam_private_dir_is_loose(S_IFDIR | 0701, 1000, 1000));
    CHECK(!pam_private_dir_is_loose(S_IFDIR | 0700, 1000, 1000));
    CHECK(!pam_private_dir_is_loose(S_IFDIR | 0755, 0, 1000));
    CHECK(!pam_private_dir_is_loose(S_IFREG | 0644, 1000, 1000));
    struct stat before, after;
    CHECK(stat("/usr", &before) == 0 && before.st_uid != geteuid());
    CHECK(pam_mkdir_private("/usr") == 0);
    CHECK(stat("/usr", &after) == 0 && after.st_mode == before.st_mode);
}

static bool sqlite_execute(pam_module *module, const char *sql) {
    pam_wiremap request = {0};
    pam_wiremap_set_str(&request, "database", "app.sqlite");
    pam_wiremap_set_str(&request, "arguments", "[]");
    pam_wiremap_set_str(&request, "sql", sql);
    pam_buf bytes = {0};
    pam_wiremap_encode(&request, &bytes);
    pam_wiremap_free(&request);
    pam_reply_box *box = pam_reply_box_new();
    module->call(module, "execute", bytes.data, bytes.length, pam_reply_box_reply(box));
    pam_buf_free(&bytes);
    uint8_t status = 0;
    pam_buf payload = {0};
    bool ok = pam_reply_box_wait(box, 10000, &status, &payload) && status == PAM_MODULE_SUCCESS;
    pam_buf_free(&payload);
    pam_reply_box_free(box);
    return ok;
}

/* The databases directory is 0700 (tightened when an older release left it
 * 0755), and the database and its WAL are 0600, with umask 022. */
static void databases_are_private_to_the_user(void) {
    mode_t previous = umask(022);
    char *data = test_directory("private-sqlite");
    char *directory = pam_path_join(data, PAM_DATABASES_DIRECTORY);
    CHECK(pam_mkdir_all(directory, 0755) == 0 && mode_of(directory) == 0755);
    pam_module *module = pam_sqlite_new(data);
    CHECK(sqlite_execute(module, "PRAGMA journal_mode=WAL"));
    CHECK(sqlite_execute(module, "CREATE TABLE t (a INTEGER)"));
    CHECK(sqlite_execute(module, "INSERT INTO t VALUES (1)"));
    char *database = pam_path_join(directory, "app.sqlite");
    char *wal = pam_format("%s-wal", database);
    CHECK(mode_of(directory) == 0700);
    CHECK(mode_of(database) == 0600);
    CHECK(mode_of(wal) == 0600);
    module->destroy(module);
    pam_remove_dir_all(data);
    free(wal);
    free(database);
    free(directory);
    free(data);
    umask(previous);
}
#endif

static void rejects_unsafe_relative_paths(void) {
    /* Rust's Path folds "a//b", "a/" and "a/./b" into normal components,
     * so like it these are accepted; only what escapes is refused. */
    const char *bad[] = {"", "/outside", "../outside", "a/../b"};
    for (size_t index = 0; index < sizeof bad / sizeof *bad; index++) {
        char *error = pam_validate_relative_path(bad[index], "path");
        CHECK(error != NULL);
        if (!error) fprintf(stderr, "  accepted %s\n", bad[index]);
        free(error);
    }
    const char *good[] = {"bin/application", "a//b", "a/", "a/./b"};
    for (size_t index = 0; index < 4; index++) {
        char *error = pam_validate_relative_path(good[index], "launcher");
        CHECK(error == NULL);
        free(error);
    }
}

#ifdef __APPLE__
/* keyring 3.6.3 (apple-native) items: generic passwords of the user's
 * default keychain, service = application id, account, UTF-8 data; what
 * `security` (and so the Rust host) writes is read back, and what the host
 * writes is found under the same service and account. Opt-in
 * (PAM_TEST_KEYCHAIN=1): it writes to the default keychain. The secret of
 * an item the host made is not read with `security`: the item trusts its
 * maker only, and another tool reading it waits for a password dialog. */
static bool security_finds(const char *account) {
    char *command = pam_format("/usr/bin/security find-generic-password -s pam-s7-test.example -a %s >/dev/null 2>&1",
                               account);
    int status = system(command);
    free(command);
    return status == 0;
}

static void macos_keychain_items_are_keyrings(void) {
    if (!getenv("PAM_TEST_KEYCHAIN")) {
        fprintf(stderr, "  (skipped: set PAM_TEST_KEYCHAIN=1 to use the default keychain)\n");
        return;
    }
    pam_secret_store *store = pam_keychain_new("pam-s7-test.example");
    char *secret = NULL;
    size_t length = 0;
    store->remove(store, "account");
    store->remove(store, "other");
    CHECK(store->get(store, "account", &secret, &length) == PAM_SECRET_NOT_FOUND);
    CHECK(store->set(store, "account", "first", 5) == PAM_SECRET_OK);
    CHECK(store->set(store, "account", "second value", 12) == PAM_SECRET_OK); /* modified in place */
    CHECK(security_finds("account"));
    CHECK(store->get(store, "account", &secret, &length) == PAM_SECRET_OK);
    CHECK(length == 12 && memcmp(secret, "second value", 12) == 0);
    free(secret);
    /* -A: any application reads it without a dialog (the host here is a
       test binary, not the tool that made the item). */
    CHECK(system("/usr/bin/security add-generic-password -A -U -s pam-s7-test.example -a other -w 'from rust'") == 0);
    CHECK(store->get(store, "other", &secret, &length) == PAM_SECRET_OK);
    CHECK_STR(secret, "from rust");
    free(secret);
    CHECK(store->remove(store, "other") == PAM_SECRET_OK);
    CHECK(store->remove(store, "account") == PAM_SECRET_OK);
    CHECK(store->remove(store, "account") == PAM_SECRET_OK);
    CHECK(store->get(store, "account", &secret, &length) == PAM_SECRET_NOT_FOUND);
    CHECK(!security_finds("account"));
    store->destroy(store);
}
#endif

int main(void) {
    RUN(small_values_live_in_the_keychain);
    RUN(large_values_are_encrypted_on_disk_under_a_keychain_key);
    RUN(the_inline_threshold_is_in_bytes);
    RUN(values_that_cannot_be_decrypted_are_not_found);
    RUN(sealing_is_bound_to_the_key_and_the_account);
    RUN(an_unreachable_keychain_fails_with_the_sdk_messages);
    RUN(a_failed_write_keeps_the_previous_value);
    RUN(requests_are_validated);
#ifdef __linux__
    RUN(updates_and_restores_only_the_requested_default_handler);
    RUN(removes_a_temporary_default_without_creating_an_empty_section);
    RUN(quotes_exec_arguments_for_desktop_files);
#endif
    RUN(compares_release_versions_without_build_metadata);
    RUN(apply_options_are_strict);
    RUN(application_ids_are_reverse_dns);
    RUN(development_paths_stay_inside_the_project);
    RUN(rejects_unsafe_relative_paths);
#ifndef _WIN32
    RUN(app_directories_are_private_to_the_user);
    RUN(only_the_users_own_directories_are_tightened);
    RUN(databases_are_private_to_the_user);
#endif
#ifdef __APPLE__
    RUN(macos_keychain_items_are_keyrings);
#endif
    TEST_END();
}

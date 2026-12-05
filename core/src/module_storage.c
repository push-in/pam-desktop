/* `storage`: the small durable key/value store behind `Storage::get/set`
 * (modules/storage.rs). Values live in one JSON file in the application's
 * data directory; writes are serialized on a worker thread and committed
 * atomically. */
#include <stdlib.h>

#include "pd_core_modules.h"
#include "pd_frame_dump.h"
#include "pd_json.h"
#include "pd_thread.h"

#define MAX_VALUE_BYTES 262144

bool pd_storage_valid_key(pd_str key) {
    if (key.len == 0 || key.len > 128) {
        return false;
    }
    for (size_t i = 0; i < key.len; i++) {
        char c = key.ptr[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                  c == '.' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

typedef struct entry {
    char *key;
    size_t key_len;
    char *value;
    size_t value_len;
} entry;

/* `BTreeMap<String, String>`: sorted by key bytes. */
typedef struct store {
    pd_mutex lock;
    size_t references;
    char *path;
    bool loaded;
    entry *items;
    size_t len, cap;
} store;

static int compare_keys(const char *a, size_t a_len, const char *b, size_t b_len) {
    size_t n = a_len < b_len ? a_len : b_len;
    int c = memcmp(a, b, n);
    if (c != 0) {
        return c;
    }
    return a_len < b_len ? -1 : a_len > b_len ? 1 : 0;
}

static size_t find(const store *s, pd_str key, bool *found) {
    size_t low = 0, high = s->len;
    while (low < high) {
        size_t mid = (low + high) / 2;
        int c = compare_keys(s->items[mid].key, s->items[mid].key_len, key.ptr, key.len);
        if (c == 0) {
            *found = true;
            return mid;
        }
        if (c < 0) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    *found = false;
    return low;
}

static void insert(store *s, pd_str key, pd_str value) {
    bool found;
    size_t at = find(s, key, &found);
    if (found) {
        free(s->items[at].value);
        s->items[at].value = pd_xstrndup(value.ptr, value.len);
        s->items[at].value_len = value.len;
        return;
    }
    entry item = {pd_xstrndup(key.ptr, key.len), key.len, pd_xstrndup(value.ptr, value.len), value.len};
    PD_VEC_PUSH(s->items, s->len, s->cap, item);
    memmove(&s->items[at + 1], &s->items[at], sizeof(entry) * (s->len - 1 - at));
    s->items[at] = item;
}

static void clear(store *s) {
    for (size_t i = 0; i < s->len; i++) {
        free(s->items[i].key);
        free(s->items[i].value);
    }
    s->len = 0;
}

/* `Store::values`: loaded on first use; a missing or invalid file is empty. */
static void load(store *s) {
    if (s->loaded) {
        return;
    }
    s->loaded = true;
    uint8_t *bytes = NULL;
    size_t len = 0;
    if (!pd_read_file(s->path, &bytes, &len)) {
        return;
    }
    pd_json json;
    if (pd_utf8_valid((const char *)bytes, len) && pd_json_parse(pd_str_make((const char *)bytes, len), &json)) {
        if (json.kind == PD_JSON_OBJECT) {
            bool strings = true;
            for (size_t i = 0; i < json.u.object.len; i++) {
                strings = strings && json.u.object.items[i].value.kind == PD_JSON_STRING;
            }
            if (strings) {
                for (size_t i = 0; i < json.u.object.len; i++) {
                    const pd_json_member *m = &json.u.object.items[i];
                    insert(s, pd_str_make(m->key, m->key_len),
                           pd_str_make(m->value.u.string.ptr, m->value.u.string.len));
                }
            }
        }
        pd_json_free(&json);
    }
    free(bytes);
}

/* `Store::commit`: `serde_json::to_vec(values)`, written atomically. */
static bool commit(store *s) {
    load(s);
    pd_string json = {0};
    pd_string_push(&json, "{", 1);
    for (size_t i = 0; i < s->len; i++) {
        if (i > 0) {
            pd_string_push(&json, ",", 1);
        }
        pd_json_write_str(&json, pd_str_make(s->items[i].key, s->items[i].key_len));
        pd_string_push(&json, ":", 1);
        pd_json_write_str(&json, pd_str_make(s->items[i].value, s->items[i].value_len));
    }
    pd_string_push(&json, "}", 1);
    bool ok = pd_write_atomically(s->path, (const uint8_t *)json.ptr, json.len);
    pd_string_free(&json);
    return ok;
}

static store *store_retain(store *s) {
    pd_mutex_lock(&s->lock);
    s->references++;
    pd_mutex_unlock(&s->lock);
    return s;
}

static void store_release(store *s) {
    pd_mutex_lock(&s->lock);
    bool last = --s->references == 0;
    pd_mutex_unlock(&s->lock);
    if (!last) {
        return;
    }
    clear(s);
    free(s->items);
    free(s->path);
    pd_mutex_destroy(&s->lock);
    free(s);
}

typedef struct storage_job {
    store *store;
    pd_reply reply;
    bool set;
    pd_string key;
    pd_string value;
} storage_job;

static void run_job(void *data, bool cancelled) {
    storage_job *job = data;
    if (cancelled) {
        pd_reply_drop(job->reply);
    } else if (!job->set) {
        pd_mutex_lock(&job->store->lock);
        load(job->store);
        pd_wiremap result = {0};
        bool found;
        size_t at = find(job->store, pd_string_view(&job->key), &found);
        if (found) {
            const entry *item = &job->store->items[at];
            pd_wiremap_insert_text(&result, "value", pd_str_make(item->value, item->value_len));
        }
        pd_mutex_unlock(&job->store->lock);
        pd_reply_map(job->reply, &result);
        pd_wiremap_free(&result);
    } else {
        pd_mutex_lock(&job->store->lock);
        load(job->store);
        insert(job->store, pd_string_view(&job->key), pd_string_view(&job->value));
        bool ok = commit(job->store);
        pd_mutex_unlock(&job->store->lock);
        if (ok) {
            pd_reply_done(job->reply);
        } else {
            pd_reply_failure(job->reply, "Storage write failed");
        }
    }
    store_release(job->store);
    pd_string_free(&job->key);
    pd_string_free(&job->value);
    free(job);
}

typedef struct storage_module {
    pd_host_module base;
    store *store;
    pd_serial_worker *worker;
} storage_module;

static void storage_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    storage_module *module = (storage_module *)self;
    pd_wiremap request;
    const char *error = NULL;
    if (!pd_request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    pd_str key, value = {"", 0};
    if (!pd_wiremap_text(&request, "key", &key)) {
        pd_reply_failure(reply, "Storage key is required");
    } else if (!pd_storage_valid_key(key)) {
        pd_reply_failure(reply, "Invalid storage key");
    } else if (pd_str_eq_c(method, "get") || pd_str_eq_c(method, "set")) {
        bool set = pd_str_eq_c(method, "set");
        if (set && !pd_wiremap_text(&request, "value", &value)) {
            pd_reply_failure(reply, "Storage value is required");
        } else if (set && value.len > MAX_VALUE_BYTES) {
            pd_reply_failure(reply, "Storage value exceeds 256 KiB");
        } else {
            storage_job *job = pd_xcalloc(1, sizeof *job);
            job->store = store_retain(module->store);
            job->reply = reply;
            job->set = set;
            pd_string_push_str(&job->key, key);
            pd_string_push_str(&job->value, value);
            pd_serial_worker_run(module->worker, run_job, job);
        }
    } else {
        pd_reply_failure(reply, "Unknown storage method");
    }
    pd_wiremap_free(&request);
}

static void storage_free(pd_host_module *self) {
    storage_module *module = (storage_module *)self;
    pd_serial_worker_free(module->worker);
    store_release(module->store);
    free(module);
}

pd_host_module *pd_storage_module_new(const char *data_directory) {
    storage_module *module = pd_xcalloc(1, sizeof *module);
    module->base.call = storage_call;
    module->base.free = storage_free;
    module->store = pd_xcalloc(1, sizeof *module->store);
    pd_mutex_init(&module->store->lock);
    module->store->references = 1;
    module->store->path = pd_path_join(data_directory, "storage.json");
    module->worker = pd_serial_worker_new("pam-storage");
    return &module->base;
}

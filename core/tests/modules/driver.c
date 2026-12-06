/* C side of the stage 5h parity check: replays core/tests/modules cases
 * (gen_cases.py) against the C core and prints what recorder/ prints for
 * the Rust core. Usage: parity_driver <work directory> < cases */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pd_core_modules.h"
#include "pd_i18n.h"
#include "pd_module_support.h"
#include "pd_thread.h"

static pd_string OUT;

static void line_start(const char *text) { pd_string_push(&OUT, text, strlen(text)); }
static void line_end(void) { pd_string_push(&OUT, "\n", 1); }
static void put_hex(const uint8_t *bytes, size_t len) {
    pd_string_push(&OUT, "x", 1);
    pd_hex(&OUT, bytes, len);
}
static void put_text_hex(const char *text) { put_hex((const uint8_t *)text, strlen(text)); }

static uint8_t *unhex(const char *token, size_t *len) {
    if (*token == 'x') {
        token++;
    }
    size_t n = strlen(token) / 2;
    uint8_t *bytes = pd_xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        unsigned value;
        sscanf(token + i * 2, "%2x", &value);
        bytes[i] = (uint8_t)value;
    }
    bytes[n] = 0;
    *len = n;
    return bytes;
}

static char *text_of(const char *token) {
    size_t len;
    return (char *)unhex(token, &len);
}

/* ---- state ------------------------------------------------------------------------- */

static const char *const MODULE_NAMES[] = {"timers", "storage",    "device", "permissions", "linking", "cache",
                                           "background", "toast", "files", "http", "image"};
#define MODULE_COUNT 11

static char *WORK;
static char *CASE_DIR;
static pd_host_module *MODULES[MODULE_COUNT];
static pd_inbox *INBOX;
static pd_watch_channel *WATCH;

#include "net_commands.inc"

typedef struct outstanding {
    uint64_t id;
    bool answered;
    uint8_t status;
    uint8_t *payload;
    size_t len;
} outstanding;

static outstanding *PENDING;
static size_t PENDING_LEN, PENDING_CAP;

static int module_index(const char *name) {
    for (int i = 0; i < MODULE_COUNT; i++) {
        if (strcmp(MODULE_NAMES[i], name) == 0) {
            return i;
        }
    }
    fprintf(stderr, "unknown module %s\n", name);
    exit(2);
}

static pd_reply new_reply(uint64_t id) {
    outstanding item = {id, false, 0, NULL, 0};
    PD_VEC_PUSH(PENDING, PENDING_LEN, PENDING_CAP, item);
    return pd_reply_new(INBOX, 1, id);
}

static void collect(void) {
    pd_inbound *items = pd_inbox_take(INBOX);
    for (pd_inbound *item = items; item; item = item->next) {
        for (size_t i = 0; i < PENDING_LEN; i++) {
            if (PENDING[i].id == item->request && !PENDING[i].answered) {
                PENDING[i].answered = true;
                PENDING[i].status = item->status;
                PENDING[i].payload = item->payload;
                PENDING[i].len = item->payload_len;
                item->payload = NULL;
                break;
            }
        }
    }
    pd_inbound_list_free(items);
}

static bool answered(uint64_t id) {
    for (size_t i = 0; i < PENDING_LEN; i++) {
        if (PENDING[i].id == id) {
            return PENDING[i].answered;
        }
    }
    return true;
}

static int compare_pending(const void *a, const void *b) {
    const outstanding *x = a, *y = b;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}

/* Prints every answer available now, by request id. */
static void drain(bool wait, uint64_t id, uint64_t ms) {
    collect();
    if (wait && ms > 0) {
        uint64_t start = pd_monotonic_ms();
        while (!answered(id) && pd_monotonic_ms() - start < ms) {
            pd_sleep_ms(1);
            collect();
        }
    }
    if (PENDING_LEN > 1) {
        qsort(PENDING, PENDING_LEN, sizeof *PENDING, compare_pending);
    }
    size_t kept = 0;
    for (size_t i = 0; i < PENDING_LEN; i++) {
        if (PENDING[i].answered) {
            char head[64];
            snprintf(head, sizeof head, "a %llu %u ", (unsigned long long)PENDING[i].id, PENDING[i].status);
            line_start(head);
            put_norm_hex(PENDING[i].payload, PENDING[i].len);
            line_end();
            free(PENDING[i].payload);
        } else {
            PENDING[kept++] = PENDING[i];
        }
    }
    PENDING_LEN = kept;
}

static void drop_module(int index) {
    if (MODULES[index]) {
        MODULES[index]->free(MODULES[index]);
        MODULES[index] = NULL;
    }
}

static void remove_tree(const char *path) {
    struct stat info;
    if (lstat(path, &info) != 0) {
        return;
    }
    if (S_ISDIR(info.st_mode)) {
        DIR *entries = opendir(path);
        struct dirent *entry;
        while (entries && (entry = readdir(entries)) != NULL) {
            if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
                char *child = pd_path_join(path, entry->d_name);
                remove_tree(child);
                free(child);
            }
        }
        if (entries) {
            closedir(entries);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static void clear_pending(void) {
    collect();
    for (size_t i = 0; i < PENDING_LEN; i++) {
        free(PENDING[i].payload);
    }
    PENDING_LEN = 0;
}

static void drop_all(void) {
    for (int i = 0; i < MODULE_COUNT; i++) {
        drop_module(i);
    }
    if (WATCH) {
        pd_watch_release(WATCH);
        WATCH = NULL;
    }
}

static void reset_case(void) {
    drop_all();
    clear_pending();
    fake_clear();
    remove_tree(CASE_DIR);
    pd_create_dir_all(CASE_DIR);
}

static void create(const char *name, const char *argument) {
    int index = module_index(name);
    drop_module(index);
    char *data = pd_path_join(CASE_DIR, "data");
    char *cache = pd_path_join(CASE_DIR, "cache");
    pd_host_module *module = NULL;
    switch (index) {
    case 0: module = pd_timers_module_new(); break;
    case 1: module = pd_storage_module_new(data); break;
    case 2: module = pd_device_module_new(); break;
    case 3: module = pd_permissions_module_new(); break;
    case 4: {
        char *initial = argument && strcmp(argument, "-") != 0 ? text_of(argument) : NULL;
        module = pd_linking_new(initial);
        free(initial);
        break;
    }
    case 5: module = pd_cache_module_new(cache); break;
    case 6: module = pd_background_module_new(); break;
    case 7: module = pd_toast_module_new(); break;
    default: module = net_create(name, argument); break;
    }
    MODULES[index] = module;
    free(data);
    free(cache);
}

/* ---- i18n ------------------------------------------------------------------------- */

static void put_owned(char *text) {
    pd_string_push(&OUT, " ", 1);
    put_text_hex(text);
    free(text);
}

static void i18n(const char *tag) {
    pd_i18n_set_locale(pd_str_c(tag));
    line_start("i");
    for (int text = 0; text < PD_TEXT_COUNT; text++) {
        pd_string_push(&OUT, " ", 1);
        put_text_hex(pd_i18n_text((pam_desktop_text_id)text));
    }
    pd_str empty = pd_str_c(""), caixa = pd_str_c("Caixa \xC3\x87"), braces = pd_str_c("{app}");
    const pd_str *apps[4] = {NULL, &empty, &caixa, &braces};
    for (int role = 0; role <= PAM_DESKTOP_MENU_ROLE_SHOW_ALL; role++) {
        for (int app = 0; app < 4; app++) {
            put_owned(pd_i18n_menu_role((pam_desktop_menu_role)role, apps[app]));
        }
    }
    static const char *const labels[] = {"", " ", "\xE2\x80\x83\t", "Mine", " x "};
    const int roles[] = {-1, PAM_DESKTOP_MENU_ROLE_PASTE, PAM_DESKTOP_MENU_ROLE_QUIT};
    pd_str caja = pd_str_c("Caja");
    for (int label = 0; label < 5; label++) {
        for (int role = 0; role < 3; role++) {
            put_owned(pd_i18n_menu_label(pd_str_c(labels[label]), roles[role], &caja));
        }
    }
    const pam_desktop_text_id with_app[] = {PAM_DESKTOP_TEXT_ABOUT_APP, PAM_DESKTOP_TEXT_QUIT_APP,
                                            PAM_DESKTOP_TEXT_HIDE_APP, PAM_DESKTOP_TEXT_OK};
    for (int i = 0; i < 4; i++) {
        put_owned(pd_i18n_text_with_app(with_app[i], pd_str_c("A{app}B")));
    }
    line_end();
}

/* ---- tree ------------------------------------------------------------------------- */

typedef struct file_entry {
    char *path;
    uint64_t size;
} file_entry;

static int compare_files(const void *a, const void *b) {
    const file_entry *x = a, *y = b;
    int c = strcmp(x->path, y->path);
    return c ? c : (x->size < y->size ? -1 : x->size > y->size);
}

static void walk(const char *directory, size_t prefix, file_entry **files, size_t *len, size_t *cap) {
    DIR *entries = opendir(directory);
    if (!entries) {
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(entries)) != NULL) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        char *path = pd_path_join(directory, entry->d_name);
        struct stat info;
        if (lstat(path, &info) == 0) {
            if (S_ISDIR(info.st_mode)) {
                walk(path, prefix, files, len, cap);
            } else {
                file_entry item = {pd_xstrndup(path + prefix, strlen(path + prefix)), (uint64_t)info.st_size};
                norm_uuids((uint8_t *)item.path, strlen(item.path)); /* sorted as printed */
                PD_VEC_PUSH(*files, *len, *cap, item);
            }
        }
        free(path);
    }
    closedir(entries);
}

static void tree(void) {
    file_entry *files = NULL;
    size_t len = 0, cap = 0;
    walk(CASE_DIR, strlen(CASE_DIR) + 1, &files, &len, &cap);
    if (len > 1) {
        qsort(files, len, sizeof *files, compare_files);
    }
    for (size_t i = 0; i < len; i++) {
        line_start("t ");
        put_norm_hex((const uint8_t *)files[i].path, strlen(files[i].path));
        char size[32];
        snprintf(size, sizeof size, " %llu", (unsigned long long)files[i].size);
        line_start(size);
        line_end();
        free(files[i].path);
    }
    free(files);
}

/* ---- commands ------------------------------------------------------------------------ */

static void write_file(const char *relative, const uint8_t *bytes, size_t len) {
    char *path = pd_path_join(CASE_DIR, relative);
    char *slash = strrchr(path, '/');
    *slash = 0;
    pd_create_dir_all(path);
    *slash = '/';
    FILE *file = fopen(path, "wb");
    if (file) {
        fwrite(bytes, 1, len, file);
        fclose(file);
    }
    free(path);
}

static void command(char **words, size_t count) {
    const char *name = words[0];
    if (!strcmp(name, "case")) {
        reset_case();
        line_start("case ");
        line_start(words[1]);
        line_end();
    } else if (!strcmp(name, "end")) {
        drain(false, 0, 0);
        drop_all();
        clear_pending();
        line_start("end");
        line_end();
    } else if (!strcmp(name, "new")) {
        create(words[1], count > 2 ? words[2] : NULL);
    } else if (!strcmp(name, "call")) {
        uint64_t id = strtoull(words[1], NULL, 10);
        char *method = text_of(words[3]);
        size_t len;
        uint8_t *payload = unhex(words[4], &len);
        uint64_t wait = strtoull(words[5], NULL, 10);
        pd_host_module *module = MODULES[module_index(words[2])];
        module->call(module, pd_str_c(method), payload, len, new_reply(id));
        free(method);
        free(payload);
        drain(true, id, wait);
    } else if (!strcmp(name, "reset")) {
        pd_host_module *module = MODULES[module_index(words[1])];
        if (module && module->reset) {
            module->reset(module);
        }
        drain(false, 0, 0);
    } else if (!strcmp(name, "drop")) {
        drop_module(module_index(words[1]));
        drain(false, 0, 0);
    } else if (!strcmp(name, "deliver")) {
        if (MODULES[4]) {
            char *url = text_of(words[1]);
            pd_linking_deliver(MODULES[4], pd_str_c(url));
            free(url);
        }
        drain(false, 0, 0);
    } else if (!strcmp(name, "sleep")) {
        pd_sleep_ms(strtoull(words[1], NULL, 10));
        drain(false, 0, 0);
    } else if (!strcmp(name, "write")) {
        char *relative = text_of(words[1]);
        size_t size = strtoull(words[2], NULL, 10);
        uint8_t *zeros = pd_xcalloc(size + 1, 1);
        write_file(relative, zeros, size);
        free(zeros);
        free(relative);
    } else if (!strcmp(name, "writefile")) {
        char *relative = text_of(words[1]);
        size_t len;
        uint8_t *bytes = unhex(words[2], &len);
        write_file(relative, bytes, len);
        free(bytes);
        free(relative);
    } else if (!strcmp(name, "file")) {
        char *relative = text_of(words[1]);
        char *path = pd_path_join(CASE_DIR, relative);
        uint8_t *bytes;
        size_t len;
        if (pd_read_file(path, &bytes, &len)) {
            line_start("f ");
            put_hex(bytes, len);
            free(bytes);
        } else {
            line_start("f -");
        }
        line_end();
        free(path);
        free(relative);
    } else if (!strcmp(name, "tree")) {
        tree();
    } else if (!strcmp(name, "i18n")) {
        char *tag = text_of(words[1]);
        i18n(tag);
        free(tag);
    } else if (!strcmp(name, "setenv")) {
        if (!strcmp(words[2], "-")) {
            unsetenv(words[1]);
        } else {
            char *value = text_of(words[2]);
            setenv(words[1], value, 1);
            free(value);
        }
    } else if (!strcmp(name, "locale")) {
        line_start("l ");
        char *tag = pd_locale_tag();
        put_text_hex(tag);
        free(tag);
        line_end();
    } else if (!strcmp(name, "tz")) {
        line_start("z ");
        char *zone = pd_time_zone();
        put_text_hex(zone);
        free(zone);
        line_end();
    } else if (!strcmp(name, "canopen")) {
        size_t len;
        uint8_t *url = unhex(words[1], &len);
        line_start(pd_can_open_url(pd_str_make((const char *)url, len)) ? "o 1" : "o 0");
        line_end();
        free(url);
    } else if (!strcmp(name, "sha")) {
        size_t len;
        uint8_t *bytes = unhex(words[1], &len);
        char digest[65];
        pd_sha256_hex(bytes, len, digest);
        line_start("h ");
        line_start(digest);
        line_end();
        free(bytes);
    } else if (!strcmp(name, "reqmap") || !strcmp(name, "required")) {
        size_t len;
        uint8_t *payload = unhex(words[1], &len);
        pd_wiremap map;
        const char *error = NULL;
        bool ok = pd_request_map(payload, len, &map, &error);
        if (!strcmp(name, "reqmap")) {
            if (ok) {
                size_t encoded_len;
                uint8_t *encoded = pd_wiremap_encode(&map, &encoded_len);
                line_start("q ok ");
                put_hex(encoded, encoded_len);
                free(encoded);
            } else {
                line_start("q err ");
                put_text_hex(error);
            }
        } else if (!ok) {
            line_start("r bad");
        } else {
            char *key = text_of(words[2]);
            pd_str text;
            char *message = NULL;
            if (pd_required_text(&map, key, &text, &message)) {
                line_start("r ok ");
                put_hex((const uint8_t *)text.ptr, text.len);
            } else {
                line_start("r err ");
                put_text_hex(message);
                free(message);
            }
            free(key);
        }
        line_end();
        if (ok) {
            pd_wiremap_free(&map);
        }
        free(payload);
    } else if (!strcmp(name, "wnew")) {
        if (WATCH) {
            pd_watch_release(WATCH);
        }
        WATCH = pd_watch_new();
    } else if (!strcmp(name, "woffer") || !strcmp(name, "wfinish")) {
        size_t len;
        uint8_t *value = unhex(words[1], &len);
        pd_wiremap map;
        if (pd_wiremap_decode(value, len, &map) != PD_WIREMAP_OK) {
            fprintf(stderr, "watch values must decode\n");
            exit(2);
        }
        size_t encoded_len;
        uint8_t *encoded = pd_wiremap_encode(&map, &encoded_len);
        if (WATCH) {
            if (!strcmp(name, "woffer")) {
                pd_watch_offer(WATCH, encoded, encoded_len);
            } else {
                pd_watch_finish(WATCH, encoded, encoded_len);
            }
        }
        free(encoded);
        pd_wiremap_free(&map);
        free(value);
        drain(false, 0, 0);
    } else if (!strcmp(name, "wnext")) {
        pd_reply reply = new_reply(strtoull(words[1], NULL, 10));
        if (WATCH) {
            pd_watch_next_reply(WATCH, reply);
        } else {
            pd_reply_drop(reply);
        }
        drain(false, 0, 0);
    } else if (!strcmp(name, "wclose")) {
        if (WATCH) {
            pd_watch_close(WATCH);
        }
        drain(false, 0, 0);
    } else if (!strcmp(name, "wclosed")) {
        line_start(!WATCH || pd_watch_is_closed(WATCH) ? "w 1" : "w 0");
        line_end();
    } else if (!strcmp(name, "wdrop")) {
        if (WATCH) {
            pd_watch_release(WATCH);
            WATCH = NULL;
        }
        drain(false, 0, 0);
    } else if (net_command(words, count)) {
    } else {
        fprintf(stderr, "unknown command %s\n", name);
        exit(2);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: parity_driver <work directory>\n");
        return 2;
    }
    WORK = argv[1];
    pd_create_dir_all(WORK);
    CASE_DIR = pd_path_join(WORK, "c");
    INBOX = pd_inbox_new(NULL, NULL);
    pd_mutex_init(&FAKE_LOCK);
    char *line = NULL;
    size_t capacity = 0;
    ssize_t read;
    while ((read = getline(&line, &capacity, stdin)) > 0) {
        char *words[16];
        size_t count = 0;
        for (char *token = strtok(line, " \t\r\n"); token && count < 16; token = strtok(NULL, " \t\r\n")) {
            words[count++] = token;
        }
        if (count == 0) {
            continue;
        }
        command(words, count);
        if (OUT.len > (1u << 16)) {
            fwrite(OUT.ptr, 1, OUT.len, stdout);
            OUT.len = 0;
        }
    }
    if (OUT.len) {
        fwrite(OUT.ptr, 1, OUT.len, stdout);
    }
    drop_all();
    clear_pending();
    free(PENDING);
    pd_inbox_release(INBOX);
    pd_string_free(&OUT);
    free(line);
    free(CASE_DIR);
    return 0;
}

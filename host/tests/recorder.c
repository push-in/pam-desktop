/* The C side of the fixture recorder: the same commands, input and output
 * as rust-recorder (src/record.rs and hooks/updater.rs), so the two can be
 * compared byte for byte (tests/compare.py). */
#define _GNU_SOURCE
#include <signal.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bundle.h"
#include "core_adapter.h"
#ifdef __linux__
#include "dev_links.h"
#endif
#include "ed25519.h"
#include "json.h"
#include "manifest.h"
#include "module_assumed.h"
#include "pam_http.h"
#include "paths.h"
#include "runtime_install.h"
#include "secure_storage.h"
#include "sqlite_module.h"
#include "tar_gz.h"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "updater.h"
#include "util.h"
#include "websocket_module.h"

static char *read_line(void) {
    char *line = NULL;
    size_t capacity = 0;
    (void)capacity;
    pam_buf text = {0};
    int c;
    while ((c = getchar()) != EOF) {
        pam_buf_push(&text, (uint8_t)c);
        if (c == '\n') break;
    }
    if (text.length == 0 && c == EOF) {
        pam_buf_free(&text);
        return NULL;
    }
    size_t length = text.length;
    line = pam_buf_take_string(&text);
    while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = 0;
    return line;
}

static void unhex(const char *text, pam_buf *out) {
    out->length = 0;
    size_t length = strlen(text) / 2;
    for (size_t index = 0; index < length; index++) {
        unsigned value;
        sscanf(text + 2 * index, "%2x", &value);
        pam_buf_push(out, (uint8_t)value);
    }
}

static void print_hex(const uint8_t *bytes, size_t length) {
    for (size_t index = 0; index < length; index++) printf("%02x", bytes[index]);
}

/* ---- FileStore: secrets as files <directory>/<account> ---------------------------------- */

typedef struct file_store {
    pam_secret_store base;
    char *directory;
} file_store;

static pam_secret_result file_get(pam_secret_store *self, const char *account, char **secret, size_t *length) {
    char *path = pam_path_join(((file_store *)self)->directory, account);
    pam_buf bytes = {0};
    int code = pam_read_file(path, SIZE_MAX, &bytes);
    free(path);
    if (code == ENOENT) {
        pam_buf_free(&bytes);
        return PAM_SECRET_NOT_FOUND;
    }
    if (code || !pam_utf8_valid(bytes.data, bytes.length)) {
        pam_buf_free(&bytes);
        return PAM_SECRET_UNAVAILABLE;
    }
    *secret = pam_strndup((const char *)bytes.data, bytes.length);
    *length = bytes.length;
    pam_buf_free(&bytes);
    return PAM_SECRET_OK;
}

static pam_secret_result file_set(pam_secret_store *self, const char *account, const char *secret, size_t length) {
    file_store *store = (file_store *)self;
    if (pam_mkdir_all(store->directory, 0777)) return PAM_SECRET_UNAVAILABLE;
    char *path = pam_path_join(store->directory, account);
    int code = pam_write_file(path, secret, length);
    free(path);
    return code ? PAM_SECRET_UNAVAILABLE : PAM_SECRET_OK;
}

static pam_secret_result file_remove(pam_secret_store *self, const char *account) {
    char *path = pam_path_join(((file_store *)self)->directory, account);
    int code = unlink(path) == 0 || errno == ENOENT ? 0 : errno;
    free(path);
    return code ? PAM_SECRET_UNAVAILABLE : PAM_SECRET_OK;
}

static void file_destroy(pam_secret_store *self) {
    free(((file_store *)self)->directory);
    free(self);
}

/* PAM_RECORDER_CORE=1: `trace` calls the module through the render core's
 * interface (core_adapter.c), so the fixtures prove the adapter too. The
 * core's pd_reply is stood in for by the box's pam_reply: its `inbox`
 * carries the pam_reply * the answer goes to. */
void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len) {
    pam_reply *box = (pam_reply *)reply.inbox;
    box->send(box, status, payload, len);
}

void pd_reply_drop(pd_reply reply) {
    pam_reply *box = (pam_reply *)reply.inbox;
    box->drop(box);
}

static int trace(int argc, char **argv) {
    const char *data = argv[1];
    const char *application = argc > 2 ? argv[2] : "dev.pam.recorder";
    pam_module *module;
    if (!strcmp(argv[0], "sqlite")) {
        module = pam_sqlite_new(data);
    } else if (!strcmp(argv[0], "secure-file")) {
        file_store *store = pam_xcalloc(1, sizeof *store);
        store->base = (pam_secret_store){file_get, file_set, file_remove, file_destroy};
        store->directory = pam_path_join(data, "keychain");
        module = pam_secure_storage_with_store(data, &store->base);
    } else if (!strcmp(argv[0], "secure-keychain")) {
        module = pam_secure_storage_new(data, application);
    } else {
        fprintf(stderr, "unknown module %s\n", argv[0]);
        return 1;
    }
    const char *through_core = getenv("PAM_RECORDER_CORE");
    pd_host_module *core = through_core && *through_core ? pam_core_module(module) : NULL;
    pam_buf payload = {0}, answer = {0};
    for (char *line; (line = read_line()); free(line)) {
        char *space = strchr(line, ' ');
        const char *hex = "";
        if (space) {
            *space = 0;
            hex = space + 1;
        }
        unhex(hex, &payload);
        pam_reply_box *box = pam_reply_box_new();
        if (core) {
            pd_reply reply = {(pd_inbox *)pam_reply_box_reply(box), 1, 1};
            core->call(core, pd_str_make(line, strlen(line)), payload.data, payload.length, reply);
        } else {
            module->call(module, line, payload.data, payload.length, pam_reply_box_reply(box));
        }
        uint8_t status;
        answer.length = 0;
        if (pam_reply_box_wait(box, 30000, &status, &answer)) {
            printf("%u ", status);
            print_hex(answer.data, answer.length);
            printf("\n");
        } else {
            printf("none\n");
        }
        pam_reply_box_free(box);
        fflush(stdout);
    }
    if (core) core->free(core);
    else module->destroy(module);
    pam_buf_free(&payload);
    pam_buf_free(&answer);
    return 0;
}

static bool ws_call(pam_module *module, const char *method, const pam_wiremap *map, uint8_t *status, pam_buf *answer) {
    pam_buf payload = {0};
    pam_wiremap_encode(map, &payload);
    pam_reply_box *box = pam_reply_box_new();
    module->call(module, method, payload.data, payload.length, pam_reply_box_reply(box));
    answer->length = 0;
    bool ok = pam_reply_box_wait(box, 20000, status, answer);
    pam_reply_box_free(box);
    pam_buf_free(&payload);
    return ok;
}

/* ws: see rust-recorder/src/record.rs. */
static int ws(void) {
    pam_buf answer = {0}, bytes = {0};
    for (char *line; (line = read_line()); free(line)) {
        char *text = strchr(line, ' ');
        if (text) *text++ = 0;
        pam_module *module = pam_websocket_module_new(true);
        pam_wiremap map = {0};
        pam_wiremap_set_str(&map, "url", line);
        uint8_t status;
        bool answered = ws_call(module, "open", &map, &status, &answer);
        pam_wiremap_free(&map);
        if (!answered) {
            printf("none\n");
        } else if (status != 1) {
            printf("open %u ", status);
            pam_buf lossy = {0};
            pam_buf_utf8_lossy(&lossy, answer.data, answer.length);
            printf("%.*s\n", (int)lossy.length, (const char *)lossy.data);
            pam_buf_free(&lossy);
        } else {
            pam_wiremap opened;
            pam_wiremap_decode(answer.data, answer.length, &opened);
            size_t id_length;
            const char *id_text = pam_wiremap_text(&opened, "id", &id_length);
            char *id = pam_strndup(id_text, id_length);
            pam_wiremap_free(&opened);
            pam_buf row = {0};
            for (int round = 0; round < 3; round++) {
                pam_wiremap request = {0};
                pam_wiremap_set_str(&request, "id", id);
                answered = ws_call(module, "next", &request, &status, &answer);
                pam_wiremap_free(&request);
                if (row.length) pam_buf_append_str(&row, " | ");
                if (!answered) {
                    pam_buf_append_str(&row, "timeout");
                    break;
                }
                if (status != 1) {
                    pam_buf_printf(&row, "next %u ", status);
                    pam_buf_utf8_lossy(&row, answer.data, answer.length);
                    break;
                }
                pam_wiremap event;
                pam_wiremap_decode(answer.data, answer.length, &event);
                int64_t kind = 0;
                pam_wiremap_integer(&event, "kind", &kind);
                size_t length = 0;
                const char *message = pam_wiremap_text(&event, "text", &length);
                pam_buf_printf(&row, "%lld:", (long long)kind);
                if (message) pam_buf_append(&row, message, length);
                pam_wiremap_free(&event);
                if (kind == 1 && text) {
                    unhex(text, &bytes);
                    pam_wiremap send = {0};
                    pam_wiremap_set_str(&send, "id", id);
                    pam_wiremap_set_text(&send, "text", (const char *)bytes.data, bytes.length);
                    bool sent = ws_call(module, "send", &send, &status, &answer);
                    pam_wiremap_free(&send);
                    pam_buf_printf(&row, " | send:%u", sent ? status : 0);
                }
                if (kind >= 3) break;
            }
            pam_wiremap request = {0};
            pam_wiremap_set_str(&request, "id", id);
            ws_call(module, "close", &request, &status, &answer);
            pam_wiremap_free(&request);
            printf("ok %.*s\n", (int)row.length, (const char *)row.data);
            pam_buf_free(&row);
            free(id);
        }
        module->destroy(module);
        fflush(stdout);
    }
    pam_buf_free(&answer);
    pam_buf_free(&bytes);
    return 0;
}

static int json(const char *kind) {
    pam_buf bytes = {0};
    for (char *line; (line = read_line()); free(line)) {
        unhex(line, &bytes);
        pam_buf text = {0};
        char *error = NULL;
        if (!strcmp(kind, "value")) {
            pj_document document;
            pj_parse(bytes.data, bytes.length, &document);
            if (document.code == PJ_OK) pj_write(&text, document.root, true);
            else error = pj_error_message(&document);
            pj_document_free(&document);
        } else if (!strcmp(kind, "release")) {
            pam_release release;
            error = pam_release_parse(bytes.data, bytes.length, &release);
            if (!error) {
                pam_release_serialize(&release, &text);
                pam_release_free(&release);
            }
        } else if (!strcmp(kind, "signed")) {
            pam_signed_release feed = {0};
            error = pam_signed_release_parse(bytes.data, bytes.length, &feed);
            if (!error) {
                pam_signed_release_serialize(&feed, &text);
                pam_signed_release_free(&feed);
            }
        } else if (!strcmp(kind, "transaction")) {
            pj_document document;
            error = pjs_parse(bytes.data, bytes.length, &pam_transaction_shape, &document);
            if (!error) {
                const pj_value *root = document.root;
                const pj_value *version = root->kind == PJ_ARRAY ? root->array.items[0] : pj_get(root, "schemaVersion");
                const pj_value *digest = root->kind == PJ_ARRAY ? root->array.items[1] : pj_get(root, "archiveSha256");
                pam_buf_append_str(&text, "{\"schemaVersion\":");
                pj_write_u64(&text, version->u);
                pam_buf_append_str(&text, ",\"archiveSha256\":");
                pj_write_string(&text, digest->string.text, digest->string.length);
                pam_buf_push(&text, '}');
            }
            pj_document_free(&document);
        } else {
            error = pam_format("unknown json kind %s", kind);
        }
        if (error) {
            printf("err %s\n", error);
            free(error);
        } else {
            printf("ok ");
            print_hex(text.data, text.length);
            printf("\n");
        }
        pam_buf_free(&text);
    }
    pam_buf_free(&bytes);
    return 0;
}

static int floats(void) {
    for (char *line; (line = read_line()); free(line)) {
        uint64_t bits = strtoull(line, NULL, 16);
        double value;
        memcpy(&value, &bits, sizeof value);
        pam_buf text = {0};
        if (value != value || value - value != 0) pam_buf_append_str(&text, "null");
        else pj_write_f64(&text, value);
        printf("%.*s\n", (int)text.length, (const char *)text.data);
        pam_buf_free(&text);
    }
    return 0;
}

static int wiremap(void) {
    pam_buf bytes = {0};
    for (char *line; (line = read_line()); free(line)) {
        unhex(line, &bytes);
        pam_wiremap map;
        pam_wiremap_error error = pam_wiremap_decode(bytes.data, bytes.length, &map);
        if (error) {
            printf("err %s\n", pam_wiremap_error_text(error));
            continue;
        }
        pam_buf encoded = {0};
        pam_wiremap_encode(&map, &encoded);
        printf("ok ");
        print_hex(encoded.data, encoded.length);
        const char *keys[] = {"a", "b", "flag", "n", "x"};
        for (int index = 0; index < 5; index++) {
            pam_buf view = {0};
            size_t length;
            const char *text = pam_wiremap_text(&map, keys[index], &length);
            if (text) {
                pam_buf_append_str(&view, "Some(");
                pam_buf_debug_str(&view, text, length);
                pam_buf_push(&view, ')');
            } else {
                pam_buf_append_str(&view, "None");
            }
            int64_t integer;
            if (pam_wiremap_integer(&map, keys[index], &integer)) pam_buf_printf(&view, "/Some(%lld)", (long long)integer);
            else pam_buf_append_str(&view, "/None");
            bool boolean;
            if (pam_wiremap_boolean(&map, keys[index], &boolean))
                pam_buf_printf(&view, "/Some(%s)", boolean ? "true" : "false");
            else pam_buf_append_str(&view, "/None");
            printf(" %s=%.*s", keys[index], (int)view.length, (const char *)view.data);
            pam_buf_free(&view);
        }
        printf("\n");
        pam_buf_free(&encoded);
        pam_wiremap_free(&map);
    }
    pam_buf_free(&bytes);
    return 0;
}

static void outcome(char *error, const char *text) {
    if (error) {
        printf("err %s\n", error);
        free(error);
    } else {
        printf("ok %s\n", text ? text : "");
    }
}

static char **hex_arguments(const char *line, size_t *count) {
    char **list = NULL;
    *count = 0;
    char *copy = pam_strdup(line);
    for (char *part = strtok(copy, " "); part; part = strtok(NULL, " ")) {
        pam_buf bytes = {0};
        unhex(part, &bytes);
        list = pam_xrealloc(list, (*count + 2) * sizeof *list);
        list[(*count)++] = pam_strndup((const char *)bytes.data, bytes.length);
        list[*count] = NULL;
        pam_buf_free(&bytes);
    }
    free(copy);
    if (!list) list = pam_xcalloc(1, sizeof *list);
    return list;
}

static int command(const char *name, int argc, char **argv) {
    pam_buf bytes = {0};
    pam_http_client *http_client = strcmp(name, "http") && strcmp(name, "download") ? NULL : pam_http_client_new();
    for (char *line; (line = read_line()); free(line), fflush(stdout)) {
        if (!strcmp(name, "versions")) {
            char *space = strchr(line, ' ');
            *space = 0;
            printf("%d\n", pam_compare_versions(line, space + 1));
        } else if (!strcmp(name, "feed")) {
            unhex(line, &bytes);
            pam_signed_release feed = {0};
            char *error = pam_signed_release_parse(bytes.data, bytes.length, &feed);
            if (error) {
                char *message = pam_format("parse %s", error);
                free(error);
                outcome(message, NULL);
                continue;
            }
            outcome(pam_verify_signed_feed(&feed, argv[0]), NULL);
            pam_signed_release_free(&feed);
        } else if (!strcmp(name, "freshness")) {
            char *space = strchr(line, ' ');
            *space = 0;
            const char *watermark = strcmp(space + 1, "-") ? space + 1 : NULL;
            unhex(line, &bytes);
            pam_release release;
            char *error = pam_release_parse(bytes.data, bytes.length, &release);
            if (error) {
                fprintf(stderr, "freshness: %s\n", error);
                return 1;
            }
            error = pam_check_feed_freshness(&release, strtoull(argv[0], NULL, 10), watermark);
            pam_release_free(&release);
            if (error) printf("err %s | ", error);
            else printf("ok  | ");
            free(error);
            pam_buf seen = {0};
            if (watermark && pam_read_file(watermark, SIZE_MAX, &seen) == 0) print_hex(seen.data, seen.length);
            else printf("-");
            printf("\n");
            pam_buf_free(&seen);
        } else if (!strcmp(name, "extract")) {
            char *space = strchr(line, ' ');
            *space = 0;
            pam_mkdir_all(space + 1, 0777);
            outcome(pam_extract_tar_gz(line, space + 1), NULL);
        } else if (!strcmp(name, "pam-extract")) {
            char *destination = strchr(line, ' ');
            *destination++ = 0;
            char *root = strchr(destination, ' ');
            *root++ = 0;
            pam_mkdir_all(destination, 0777);
            outcome(pam_extract_pam_archive(line, destination, root), NULL);
        } else if (!strcmp(name, "bundle")) {
            pam_bundle_manifest manifest;
            char *error = pam_bundle_verify(line, &manifest);
            if (error) {
                outcome(error, NULL);
                continue;
            }
            char *text = pam_format("%s %s %s %s %s %s %zu", manifest.identifier, manifest.version, manifest.project,
                                    manifest.entry, manifest.launcher, manifest.php_binary, manifest.file_count);
            outcome(NULL, text);
            free(text);
            pam_bundle_manifest_free(&manifest);
        } else if (!strcmp(name, "apply-options") || !strcmp(name, "apply")) {
            size_t count;
            char **arguments = hex_arguments(line, &count);
            pam_apply_options options;
            char *error = pam_apply_options_parse(arguments, count, &options);
            if (!strcmp(name, "apply")) {
                if (!error) error = pam_apply(&options);
                outcome(error, NULL);
            } else if (error) {
                outcome(error, NULL);
            } else {
                pam_buf text = {0};
                pam_buf_printf(&text, "%u %s %s %s ", options.parent_pid, options.bundle, options.archive,
                               options.sha256);
                if (options.launcher) {
                    pam_buf_append_str(&text, "Some(");
                    pam_buf_debug_str(&text, options.launcher, strlen(options.launcher));
                    pam_buf_push(&text, ')');
                } else {
                    pam_buf_append_str(&text, "None");
                }
                char *shown = pam_buf_take_string(&text);
                outcome(NULL, shown);
                free(shown);
            }
            pam_apply_options_free(&options);
            pam_string_list_free(arguments);
        } else if (!strcmp(name, "authorize")) {
            char *parts[4];
            char *at = line;
            for (int index = 0; index < 4; index++) {
                parts[index] = at;
                at = strchr(at, ' ');
                if (at) *at++ = 0;
            }
            const char *pins[1] = {parts[0]};
            unhex(parts[3], &bytes);
            pam_target target;
            /* No runtime target on Windows: replay the Linux one, so the
             * answers can be compared with the Linux/Rust recordings. */
            if (!pam_target_current(&target)) target = (pam_target){"linux-x86_64", 1, 1};
            pam_authorization authorization;
            char *error = strcmp(parts[0], "-")
                              ? pam_authorize_manifest(bytes.data, bytes.length, pins, 1, parts[1], target,
                                                       strcmp(parts[2], "-") ? strtoll(parts[2], NULL, 10) : -1,
                                                       &authorization)
                              : pam_authorize_manifest(bytes.data, bytes.length, pam_signing_identities,
                                                       pam_signing_identity_count, parts[1], target,
                                                       strcmp(parts[2], "-") ? strtoll(parts[2], NULL, 10) : -1,
                                                       &authorization);
            if (error) {
                outcome(error, NULL);
            } else {
                char *text = pam_format("%s %llu", authorization.sha256, (unsigned long long)authorization.bytes);
                outcome(NULL, text);
                free(text);
            }
        } else if (!strcmp(name, "sign")) {
            /* test tooling: "<seed hex> <payload hex>" -> "<public key> <signature>" */
            char *space = strchr(line, ' ');
            *space = 0;
            pam_buf seed = {0};
            unhex(line, &seed);
            unhex(space + 1, &bytes);
            uint8_t secret[64], public_key[32], signature[64];
            pam_ed25519_key_pair(seed.data, secret, public_key);
            pam_ed25519_sign(signature, secret, bytes.data, bytes.length);
            print_hex(public_key, 32);
            printf(" ");
            print_hex(signature, 64);
            printf("\n");
            pam_buf_free(&seed);
        } else if (!strcmp(name, "manifest")) {
            pam_manifest manifest;
            char *error = pam_manifest_read(&manifest, line);
            if (error) printf("err %s | ", error);
            else printf("ok | ");
            pam_manifest_free(&manifest); /* freed either way */
            free(error);
            pam_manifest_load(&manifest, line);
            pam_buf out = {0};
            char *id = pam_manifest_application_id(&manifest), *entry = pam_manifest_entry(&manifest);
            pam_buf_printf(&out, "id=%s entry=%s version=", id, entry);
            free(id);
            free(entry);
            const char *keys[2] = {"version", "build"};
            for (int index = 0; index < 2; index++) {
                char *text = pam_manifest_text(&manifest, keys[index]);
                if (index) pam_buf_append_str(&out, " build=");
                if (text) {
                    pam_buf_append_str(&out, "Some(");
                    pam_buf_debug_str(&out, text, strlen(text));
                    pam_buf_push(&out, ')');
                } else {
                    pam_buf_append_str(&out, "None");
                }
                free(text);
            }
            char **schemes = NULL;
            error = pam_manifest_url_schemes(&manifest, &schemes);
            pam_buf_append_str(&out, " schemes=");
            if (error) {
                pam_buf_append_str(&out, "Err(");
                pam_buf_debug_str(&out, error, strlen(error));
                pam_buf_push(&out, ')');
                free(error);
            } else {
                pam_buf_append_str(&out, "Ok([");
                for (size_t index = 0; schemes[index]; index++) {
                    if (index) pam_buf_append_str(&out, ", ");
                    pam_buf_debug_str(&out, schemes[index], strlen(schemes[index]));
                }
                pam_buf_append_str(&out, "])");
                pam_string_list_free(schemes);
            }
            pam_window_config window = pam_manifest_window(&manifest);
            uint32_t bits[4];
            memcpy(&bits[0], &window.width, 4);
            memcpy(&bits[1], &window.height, 4);
            memcpy(&bits[2], &window.min_width, 4);
            memcpy(&bits[3], &window.min_height, 4);
            pam_buf_printf(&out, " single=%s/%s window=", pam_manifest_single_instance(&manifest, false) ? "true" : "false",
                           pam_manifest_single_instance(&manifest, true) ? "true" : "false");
            pam_buf_debug_str(&out, window.title, strlen(window.title));
            pam_buf_printf(&out, "/%08xx%08x/", bits[0], bits[1]);
            if (window.has_min_size) pam_buf_printf(&out, "%08xx%08x", bits[2], bits[3]);
            else pam_buf_append_str(&out, "none");
            pam_buf_printf(&out, "/%s/%s/%s updates=", window.resizable ? "true" : "false",
                           window.decorated ? "true" : "false", window.remember ? "true" : "false");
            free(window.title);
            pam_update_config *config = NULL;
            error = pam_manifest_updates(&manifest, &config);
            if (error) {
                pam_buf_printf(&out, "err %s", error);
                free(error);
            } else if (config) {
                const char *policies[] = {"manual", "notify", "automatic"};
                pam_buf_printf(&out, "%s %s %s %s", config->endpoint, config->public_key, config->channel,
                               policies[config->policy]);
                pam_update_config_free(config);
            } else {
                pam_buf_append_str(&out, "none");
            }
            pam_manifest_free(&manifest);
            printf("%.*s\n", (int)out.length, (const char *)out.data);
            pam_buf_free(&out);
        } else if (!strcmp(name, "paths")) {
            char *project = strchr(line, ' ');
            *project++ = 0;
            pam_app_paths sets[3] = {pam_app_paths_for_application(line), pam_app_paths_for_application(line),
                                     pam_app_paths_for_development(project)};
            pam_app_paths_with_overrides(&sets[1]);
            for (int index = 0; index < 3; index++) {
                printf("%s|%s|%s ", sets[index].data, sets[index].cache, sets[index].state);
                pam_app_paths_free(&sets[index]);
            }
            printf("%s\n", pam_valid_application_id(line) ? "true" : "false");
        } else if (!strcmp(name, "release-tag")) {
            printf("%s\n", pam_valid_release(line) ? "true" : "false");
        } else if (!strcmp(name, "set-default")) {
            char *mime = strchr(line, ' ');
            *mime++ = 0;
            char *handler = strchr(mime, ' ');
            *handler++ = 0;
            unhex(line, &bytes);
            char *contents = pam_strndup((const char *)bytes.data, bytes.length);
            char *value = NULL;
            if (strcmp(handler, "-")) {
                unhex(handler, &bytes);
                value = pam_strndup((const char *)bytes.data, bytes.length);
            }
#ifdef __linux__
            char *result = pam_dev_set_default(contents, mime, value);
#else
            char *result = pam_strdup(""); /* dev_links is Linux only */
#endif
            print_hex((const uint8_t *)result, strlen(result));
            printf("\n");
            free(result);
            free(value);
            free(contents);
        } else if (!strcmp(name, "http")) {
            /* see rust-recorder/hooks/http_client.rs */
            char *parts[8];
            char *at = line;
            for (int index = 0; index < 8; index++) {
                parts[index] = at;
                at = strchr(at, ' ');
                if (at) *at++ = 0;
            }
            pam_buf url = {0}, headers_text = {0}, body = {0};
            unhex(parts[1], &url);
            pam_buf_push(&url, 0);
            pam_http_request request = pam_http_get((const char *)url.data);
            request.method = parts[0];
            request.connect_timeout_ms = strtoull(parts[2], NULL, 10);
            request.read_timeout_ms = strtoull(parts[3], NULL, 10);
            request.total_timeout_ms = strcmp(parts[4], "-") ? strtoull(parts[4], NULL, 10) : 0;
            request.follow_redirects = !strcmp(parts[5], "1");
            pam_http_header headers[32];
            size_t header_count = 0;
            if (strcmp(parts[6], "-")) {
                unhex(parts[6], &headers_text);
                pam_buf_push(&headers_text, 0);
                for (char *row = (char *)headers_text.data; row && *row && header_count < 32;) {
                    char *end = strchr(row, '\n');
                    if (end) {
                        *end = 0;
                        if (end > row && end[-1] == '\r') end[-1] = 0; /* str::lines */
                    }
                    char *colon = strchr(row, ':');
                    *colon = 0;
                    headers[header_count++] = (pam_http_header){row, colon + 1};
                    row = end ? end + 1 : NULL;
                }
            }
            request.headers = headers;
            request.header_count = header_count;
            if (strcmp(parts[7], "-")) {
                unhex(parts[7], &body);
                request.body_kind = PAM_HTTP_BODY_BYTES;
                request.bytes = body.data;
                request.length = body.length;
            }
            pam_http_response response;
            char *error = NULL;
            if (http_client->send(http_client, &request, NULL, NULL, NULL, &response, &error)) {
                printf("err %s\n", error);
                free(error);
            } else {
                pam_buf received = {0};
                uint8_t buffer[16384];
                long count;
                char *reason = NULL;
                while ((count = pam_http_body_read(response.body, buffer, sizeof buffer, &reason)) > 0)
                    pam_buf_append(&received, buffer, (size_t)count);
                printf("ok %u ", response.status);
                if (response.has_content_length) printf("Some(%llu) [", (unsigned long long)response.content_length);
                else printf("None [");
                for (size_t index = 0; index < response.header_count; index++)
                    printf("%s%s=%s", index ? "," : "", response.headers[index].name, response.headers[index].value);
                printf("] ");
                print_hex(received.data, received.length);
                if (count < 0) printf(" read-error %s\n", reason);
                else printf(" end\n");
                free(reason);
                pam_buf_free(&received);
                pam_http_response_free(&response);
            }
            pam_buf_free(&url);
            pam_buf_free(&headers_text);
            pam_buf_free(&body);
        } else if (!strcmp(name, "download")) {
            char *parts[5];
            char *at = line;
            for (int index = 0; index < 5; index++) {
                parts[index] = at;
                at = strchr(at, ' ');
                if (at) *at++ = 0;
            }
            pam_buf url = {0}, memory = {0};
            unhex(parts[4], &url);
            pam_buf_push(&url, 0);
            pam_download_options options = {!strcmp(parts[0], "1"), strtoull(parts[1], NULL, 10),
                                             strtoull(parts[2], NULL, 10)};
            char *error = pam_download_with(http_client, (const char *)url.data, strtoull(parts[3], NULL, 10), NULL,
                                            &memory, &options);
            if (error) {
                printf("err %s\n", error);
                free(error);
            } else {
                char *digest = pam_sha256_hex(memory.data, memory.length);
                printf("ok %zu %s\n", memory.length, digest);
                free(digest);
            }
            pam_buf_free(&url);
            pam_buf_free(&memory);
        } else if (!strcmp(name, "affirmative")) {
            unhex(line, &bytes);
            printf("%s\n", pam_affirmative((const char *)bytes.data, bytes.length) ? "true" : "false");
        } else if (!strcmp(name, "identity")) {
            char *release = strchr(line, ' ');
            *release++ = 0;
            char *error = pam_check_identity(line, release);
            if (error) printf("err %s\n", error);
            else printf("ok\n");
            free(error);
        } else if (!strcmp(name, "exec-arg")) {
            unhex(line, &bytes);
            char *value = pam_strndup((const char *)bytes.data, bytes.length);
#ifdef __linux__
            char *result = pam_dev_desktop_exec_arg(value);
#else
            char *result = pam_strdup("");
#endif
            print_hex((const uint8_t *)result, strlen(result));
            printf("\n");
            free(result);
            free(value);
        } else {
            fprintf(stderr, "unknown command %s\n", name);
            return 64;
        }
    }
    (void)argc;
    pam_buf_free(&bytes);
    if (http_client) http_client->destroy(http_client);
    return 0;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN); /* like the host, like every Rust program */
#endif
    if (argc < 2) {
        fprintf(stderr, "usage: recorder <command> ...\n");
        return 64;
    }
    if (!strcmp(argv[1], "trace")) return trace(argc - 2, argv + 2);
    if (!strcmp(argv[1], "json")) return json(argv[2]);
    if (!strcmp(argv[1], "floats")) return floats();
    if (!strcmp(argv[1], "wiremap")) return wiremap();
    if (!strcmp(argv[1], "ws")) return ws();
    return command(argv[1], argc - 2, argv + 2);
}

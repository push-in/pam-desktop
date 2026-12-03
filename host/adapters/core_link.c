/* End to end against the real render core (`make core-test CORE_DIR=...`):
 * the host modules and the ssh module, adapted to pd_host_module, answer
 * through the core's own pd_reply into its inbox, which wakes the UI thread
 * and hands the results over as PD_INBOUND_MODULE_RESULT items. The ssh
 * module runs on the core's terminal hub (pam_terminal_hub.h). */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "pd_runtime.h"

#include "core_adapter.h"
#include "host.h"
#include "secure_storage.h"
#include "sqlite_module.h"
#include "util.h"
#include "websocket_module.h"
#ifdef WITH_SSH
#include "ssh_core_adapter.h"
#endif

int pam_backend_run(const char *application_id, pam_runtime_config *config) { return 70; }
bool pam_driver_failed(void) { return false; }

static int failures, checks;
#define CHECK(condition)                                                              \
    do {                                                                              \
        checks++;                                                                     \
        if (!(condition)) {                                                           \
            failures++;                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
        }                                                                             \
    } while (0)

static atomic_int wakes;
static void waker(void *context) { atomic_fetch_add(&wakes, 1); }

/* Waits up to 15 s for one module result. */
static pd_inbound *result(pd_inbox *inbox) {
    for (int i = 0; i < 1500; i++) {
        pd_inbound *items = pd_inbox_take(inbox);
        if (items) return items;
        usleep(10000);
    }
    return NULL;
}

static void expect(pd_inbox *inbox, pd_host_module *module, const char *method, const pam_wiremap *request,
                   uint64_t request_id, uint8_t status, const char *text) {
    pam_buf payload = {0};
    if (request) pam_wiremap_encode(request, &payload);
    module->call(module, pd_str_make(method, strlen(method)), payload.data, payload.length,
                 pd_reply_new(inbox, 3, request_id));
    pd_inbound *item = result(inbox);
    CHECK(item && item->kind == PD_INBOUND_MODULE_RESULT && !item->next);
    if (item) {
        CHECK(item->generation == 3 && item->request == request_id && item->status == status);
        if (text) {
            CHECK(item->payload_len == strlen(text) && !memcmp(item->payload, text, item->payload_len));
            if (item->payload_len != strlen(text) || memcmp(item->payload, text, item->payload_len))
                fprintf(stderr, "  %s: got \"%.*s\"\n", method, (int)item->payload_len, (char *)item->payload);
        }
        printf("%s %llu -> %u %zu bytes\n", method, (unsigned long long)request_id, item->status, item->payload_len);
    }
    pd_inbound_list_free(item);
    pam_buf_free(&payload);
}

int main(void) {
    char directory[] = "/tmp/pam-core-link-XXXXXX";
    if (!mkdtemp(directory)) return 1;
    setenv("PAM_DESKTOP_SECURE_STORAGE", "memory", 1);
    pd_inbox *inbox = pd_inbox_new(waker, NULL);

    pam_manifest manifest = {0};
    size_t count = 0;
    pam_named_module *named = pam_host_modules(directory, directory, "dev.pam.core.link", NULL, true, &manifest, &count);
    char **names = NULL;
    pd_host_module **modules = NULL;
    pam_core_modules(named, count, &names, &modules);
    CHECK(count == 4);

    pam_wiremap request = {0};
    pam_wiremap_set_str(&request, "id", "x");
    pam_wiremap_set_str(&request, "key", "k");
    expect(inbox, modules[0], "nope", &request, 10, PD_MODULE_FAILURE, "Unknown WebSocket");
    expect(inbox, modules[1], "nope", &request, 11, PD_MODULE_FAILURE, "Unknown secure storage method nope");
    expect(inbox, modules[3], "nope", &request, 13, PD_MODULE_FAILURE, "Unknown updates method");
    pam_wiremap_set_str(&request, "value", "secret");
    expect(inbox, modules[1], "set", &request, 14, PD_MODULE_SUCCESS, "");
    pam_wiremap_free(&request);

    pam_wiremap sql = {0};
    pam_wiremap_set_str(&sql, "database", "app");
    pam_wiremap_set_str(&sql, "arguments", "[]");
    pam_wiremap_set_str(&sql, "sql", "CREATE TABLE t (a INTEGER)");
    expect(inbox, modules[2], "execute", &sql, 20, PD_MODULE_SUCCESS, NULL);
    pam_wiremap_set_str(&sql, "sql", "SELECT nope");
    expect(inbox, modules[2], "query", &sql, 21, PD_MODULE_FAILURE, NULL);
    pam_wiremap_free(&sql);

#ifdef WITH_SSH
    pd_host_module *ssh = pam_ssh_core_module(NULL); /* the core's process hub */
    CHECK(ssh != NULL);
    expect(inbox, ssh, "bogus", NULL, 30, PD_MODULE_FAILURE, "ssh: unknown method");
    pam_wiremap connect = {0};
    pam_wiremap_set_str(&connect, "host", "127.0.0.1");
    pam_wiremap_set_integer(&connect, "port", 1);
    pam_wiremap_set_str(&connect, "username", "u");
    pam_wiremap_set_str(&connect, "password", "p");
    pam_wiremap_set_integer(&connect, "timeoutMs", 2000);
    expect(inbox, ssh, "connect", &connect, 31, PD_MODULE_FAILURE, "connect-failed: refused");
    pam_wiremap_free(&connect);
    ssh->reset(ssh);
    ssh->free(ssh);
#endif

    CHECK(atomic_load(&wakes) > 0);
    for (size_t i = 0; i < count; i++) {
        if (modules[i]->reset) modules[i]->reset(modules[i]);
        modules[i]->free(modules[i]);
        free(names[i]);
    }
    free(names);
    free(modules);
    pd_inbox_release(inbox);
    pam_remove_dir_all(directory);
    fprintf(stderr, "core link: %d checks, %d failures (wakes %d)\n", checks, failures, atomic_load(&wakes));
    return failures ? 1 : 0;
}

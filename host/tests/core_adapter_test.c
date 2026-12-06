/* The host modules behind the render core's pd_host_module (core_adapter.c):
 * every answer and every drop reaches the core's reply once, with the
 * generation and request it was asked with; reset and free reach the module. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "core_adapter.h"
#include "host.h"
#include "secure_storage.h"
#include "sqlite_module.h"
#include "test.h"
#include "util.h"
#include "websocket_module.h"

/* host.o (pam_host_modules) links against the backend entry points. */
int pam_backend_run(const char *application_id, pam_runtime_config *config) { return 70; }
bool pam_driver_failed(void) { return false; }

/* ---- the core's side: a pd_reply whose inbox is one of these ------------- */

struct pd_inbox {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    int answers, drops;
    uint64_t generation, request;
    uint8_t status;
    pam_buf payload;
};

static void inbox_init(pd_inbox *inbox) {
    memset(inbox, 0, sizeof *inbox);
    pthread_mutex_init(&inbox->lock, NULL);
    pthread_cond_init(&inbox->changed, NULL);
}

static void inbox_destroy(pd_inbox *inbox) {
    pthread_mutex_destroy(&inbox->lock);
    pthread_cond_destroy(&inbox->changed);
    pam_buf_free(&inbox->payload);
}

void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len) {
    pd_inbox *inbox = reply.inbox;
    pthread_mutex_lock(&inbox->lock);
    inbox->answers++;
    inbox->generation = reply.generation;
    inbox->request = reply.request;
    inbox->status = status;
    inbox->payload.length = 0;
    pam_buf_append(&inbox->payload, payload, len);
    pthread_cond_broadcast(&inbox->changed);
    pthread_mutex_unlock(&inbox->lock);
}

void pd_reply_drop(pd_reply reply) {
    pd_inbox *inbox = reply.inbox;
    pthread_mutex_lock(&inbox->lock);
    inbox->drops++;
    inbox->generation = reply.generation;
    inbox->request = reply.request;
    pthread_cond_broadcast(&inbox->changed);
    pthread_mutex_unlock(&inbox->lock);
}

/* Waits up to 10 s for an answer or a drop. */
static bool inbox_wait(pd_inbox *inbox) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 10;
    pthread_mutex_lock(&inbox->lock);
    while (!inbox->answers && !inbox->drops) {
        if (pthread_cond_timedwait(&inbox->changed, &inbox->lock, &deadline)) break;
    }
    bool done = inbox->answers || inbox->drops;
    pthread_mutex_unlock(&inbox->lock);
    return done;
}

static void call(pd_host_module *module, const char *method, const pam_wiremap *request, pd_inbox *inbox,
                 uint64_t generation, uint64_t id) {
    pam_buf payload = {0};
    if (request) pam_wiremap_encode(request, &payload);
    /* The method is not NUL terminated on the core's side. */
    size_t length = strlen(method);
    char *unterminated = pam_xmalloc(length + 8);
    memcpy(unterminated, method, length);
    memcpy(unterminated + length, "garbage", 8);
    pd_reply reply = {inbox, generation, id};
    module->call(module, pd_str_make(unterminated, length), payload.data, payload.length, reply);
    free(unterminated);
    pam_buf_free(&payload);
}

/* The same request straight to the host module (the reference answer). */
static bool direct(pam_module *module, const char *method, const pam_wiremap *request, uint8_t *status,
                   pam_buf *answer) {
    pam_buf payload = {0};
    if (request) pam_wiremap_encode(request, &payload);
    pam_reply_box *box = pam_reply_box_new();
    module->call(module, method, payload.data, payload.length, pam_reply_box_reply(box));
    answer->length = 0;
    bool ok = pam_reply_box_wait(box, 10000, status, answer);
    pam_reply_box_free(box);
    pam_buf_free(&payload);
    return ok;
}

static char *temporary(const char *name) {
    return test_directory(name);
}

/* ---- a module that records what reaches it ------------------------------- */

typedef struct probe {
    pam_module base;
    int calls, resets, destroys;
    char method[64];
    size_t length;
    bool drop;
} probe;

static int probe_destroyed;

static void probe_call(pam_module *self, const char *method, const uint8_t *payload, size_t length,
                       pam_reply *reply) {
    probe *p = (probe *)self;
    p->calls++;
    snprintf(p->method, sizeof p->method, "%s", method);
    p->length = length;
    if (p->drop) pam_reply_drop(reply);
    else pam_reply_success(reply, payload, length);
}

static void probe_reset(pam_module *self) { ((probe *)self)->resets++; }

static void probe_destroy(pam_module *self) {
    probe_destroyed++;
    free(self);
}

static probe *probe_new(void) {
    probe *p = pam_xcalloc(1, sizeof *p);
    p->base = (pam_module){probe_call, probe_reset, probe_destroy};
    return p;
}

static void forwards_calls_answers_drops_resets_and_frees(void) {
    probe *p = probe_new();
    pd_host_module *module = pam_core_module(&p->base);
    CHECK(module && module->call && module->reset && module->free);

    pam_wiremap request = {0};
    pam_wiremap_set_str(&request, "key", "value");
    pd_inbox inbox;
    inbox_init(&inbox);
    call(module, "echo", &request, &inbox, 7, 42);
    CHECK(p->calls == 1);
    CHECK_STR(p->method, "echo");
    CHECK(inbox.answers == 1 && inbox.drops == 0);
    CHECK(inbox.generation == 7 && inbox.request == 42);
    CHECK(inbox.status == PD_MODULE_SUCCESS);
    pam_buf encoded = {0};
    pam_wiremap_encode(&request, &encoded);
    CHECK(inbox.payload.length == encoded.length && !memcmp(inbox.payload.data, encoded.data, encoded.length));
    pam_buf_free(&encoded);
    inbox_destroy(&inbox);

    /* An empty method and an empty payload. */
    inbox_init(&inbox);
    call(module, "", NULL, &inbox, 1, 2);
    CHECK_STR(p->method, "");
    CHECK(p->length == 0 && inbox.answers == 1 && inbox.payload.length == 0);
    inbox_destroy(&inbox);

    p->drop = true;
    inbox_init(&inbox);
    call(module, "parked", NULL, &inbox, 3, 9);
    CHECK(inbox.answers == 0 && inbox.drops == 1);
    CHECK(inbox.generation == 3 && inbox.request == 9);
    inbox_destroy(&inbox);

    module->reset(module);
    module->reset(module);
    CHECK(p->resets == 2);
    probe_destroyed = 0;
    module->free(module);
    CHECK(probe_destroyed == 1);
    CHECK(pam_core_module(NULL) == NULL);
    pam_wiremap_free(&request);
}

static void registers_the_host_modules_by_name(void) {
    char *data = temporary("modules");
    char *cache = pam_path_join(data, "cache");
    pam_manifest manifest = {0};
    test_setenv("PAM_DESKTOP_SECURE_STORAGE", "memory");
    size_t count = 0;
    pam_named_module *modules = pam_host_modules(data, cache, "dev.pam.desktop.tests", NULL, true, &manifest, &count);
    char **names = NULL;
    pd_host_module **core = NULL;
    pam_core_modules(modules, count, &names, &core);
    CHECK(count == 4);
    const char *expected[] = {"websocket", "secure-storage", "sqlite", "updates"};
    for (size_t i = 0; i < count && i < 4; i++) {
        CHECK_STR(names[i], expected[i]);
        CHECK(core[i] && core[i]->call && core[i]->free);
    }
    /* Every module answers an unknown method through the core's reply. */
    const char *unknown[] = {"Unknown WebSocket", "Unknown secure storage method nope",
                             "Unknown SQLite method nope", "Unknown updates method"};
    for (size_t i = 0; i < count && i < 4; i++) {
        pd_inbox inbox;
        inbox_init(&inbox);
        pam_wiremap request = {0};
        pam_wiremap_set_str(&request, "id", "x");
        pam_wiremap_set_str(&request, "key", "k");
        call(core[i], "nope", &request, &inbox, 5, 100 + i);
        CHECK(inbox_wait(&inbox));
        CHECK(inbox.answers == 1 && inbox.status == PD_MODULE_FAILURE && inbox.request == 100 + i);
        char *text = pam_strndup((const char *)inbox.payload.data, inbox.payload.length);
        CHECK_STR(text, unknown[i]);
        free(text);
        pam_wiremap_free(&request);
        inbox_destroy(&inbox);
    }
    for (size_t i = 0; i < count; i++) {
        if (core[i]->reset) core[i]->reset(core[i]);
        core[i]->free(core[i]);
        free(names[i]);
    }
    free(names);
    free(core);
    pam_remove_dir_all(data);
    free(cache);
    free(data);
}

/* sqlite answers from its worker thread: the same bytes as the direct call. */
static void answers_from_other_threads_as_the_module_does(void) {
    char *data = temporary("sqlite");
    pam_module *reference = pam_sqlite_new(data);
    char *other = pam_path_join(data, "other");
    pam_mkdir_all(other, 0700);
    pd_host_module *module = pam_core_module(pam_sqlite_new(other));
    const char *statements[] = {
        "CREATE TABLE t (a INTEGER, b TEXT)", "INSERT INTO t VALUES (1, 'one')", "INSERT INTO t VALUES (2, NULL)",
        "SELECT * FROM t ORDER BY a",         "SELECT nope FROM t",             "",
    };
    const char *methods[] = {"execute", "execute", "execute", "query", "query", "execute"};
    for (size_t i = 0; i < sizeof statements / sizeof *statements; i++) {
        pam_wiremap request = {0};
        pam_wiremap_set_str(&request, "database", "app");
        pam_wiremap_set_str(&request, "arguments", "[]");
        pam_wiremap_set_str(&request, "sql", statements[i]);
        uint8_t status = 0;
        pam_buf expected = {0};
        CHECK(direct(reference, methods[i], &request, &status, &expected));
        CHECK(status == (i < 4 ? PAM_MODULE_SUCCESS : PAM_MODULE_FAILURE));
        pd_inbox inbox;
        inbox_init(&inbox);
        call(module, methods[i], &request, &inbox, 2, i);
        CHECK(inbox_wait(&inbox));
        CHECK(inbox.answers == 1 && inbox.status == status && inbox.request == i);
        CHECK(inbox.payload.length == expected.length &&
              (!expected.length || !memcmp(inbox.payload.data, expected.data, expected.length)));
        inbox_destroy(&inbox);
        pam_buf_free(&expected);
        pam_wiremap_free(&request);
    }
    module->free(module);
    reference->destroy(reference);
    pam_remove_dir_all(data);
    free(other);
    free(data);
}

/* Destroyed with calls still queued: the worker still answers them, and the
 * connections it uses live until the last one (ASan caught a use after free
 * when destroy closed them under a running job). */
static void sqlite_finishes_queued_calls_after_destroy(void) {
    char *data = temporary("sqlite-queued");
    pam_module *module = pam_sqlite_new(data);
    enum { CALLS = 40 };
    pam_reply_box *boxes[CALLS];
    for (int i = 0; i < CALLS; i++) {
        pam_wiremap request = {0};
        pam_wiremap_set_str(&request, "database", "app");
        pam_wiremap_set_str(&request, "arguments", "[]");
        pam_wiremap_set_str(&request, "sql", i == 0 ? "CREATE TABLE t (a INTEGER)" : "INSERT INTO t VALUES (1)");
        pam_buf bytes = {0};
        pam_wiremap_encode(&request, &bytes);
        pam_wiremap_free(&request);
        boxes[i] = pam_reply_box_new();
        module->call(module, "execute", bytes.data, bytes.length, pam_reply_box_reply(boxes[i]));
        pam_buf_free(&bytes);
    }
    module->destroy(module);
    int answered = 0;
    for (int i = 0; i < CALLS; i++) {
        uint8_t status = 0;
        pam_buf payload = {0};
        if (pam_reply_box_wait(boxes[i], 10000, &status, &payload) && status == PAM_MODULE_SUCCESS) answered++;
        pam_buf_free(&payload);
        pam_reply_box_free(boxes[i]);
    }
    CHECK(answered == CALLS);
    pam_remove_dir_all(data);
    free(data);
}

/* `next` of a connection that does not exist fails at once; reset reaches
 * the module. */
static void answers_unknown_connections_and_resets(void) {
    pd_host_module *module = pam_core_module(pam_websocket_module_new(true));
    pam_wiremap request = {0};
    pam_wiremap_set_str(&request, "id", "missing");
    pd_inbox inbox;
    inbox_init(&inbox);
    call(module, "next", &request, &inbox, 4, 4);
    CHECK(inbox_wait(&inbox));
    CHECK(inbox.answers == 1 && inbox.status == PD_MODULE_FAILURE);
    CHECK(inbox.payload.length == 17 && !memcmp(inbox.payload.data, "Unknown WebSocket", 17));
    inbox_destroy(&inbox);
    module->reset(module);
    module->free(module);
    pam_wiremap_free(&request);
}

int main(void) {
    RUN(forwards_calls_answers_drops_resets_and_frees);
    RUN(registers_the_host_modules_by_name);
    RUN(answers_from_other_threads_as_the_module_does);
    RUN(sqlite_finishes_queued_calls_after_destroy);
    RUN(answers_unknown_connections_and_resets);
    TEST_END();
}

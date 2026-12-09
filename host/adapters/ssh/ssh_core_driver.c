/* One transcript, two builds: the ssh module through the host adapter
 * (-DVIA_CORE: ssh_core_adapter.c, the host's WireMap, a pd_reply) and the
 * same module through stage 7b's own stand-ins (its standin directory). The source
 * speaks the ssh module's API only; `make ssh-test` diffs the two outputs.
 *
 * Offline: every request is answered without a server (a connection to a
 * closed local port included). */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pam_ssh.h"

#ifdef VIA_CORE
#include "ssh_core_adapter.h"
bool pam_wiremap_insert_float(pam_wiremap *map, const char *key, double value);
#else
#include "pam_standin.h"
#endif

static void hex(const uint8_t *bytes, size_t length) {
    for (size_t i = 0; i < length; i++) printf("%02x", bytes[i]);
}

/* ---- one request, one answer ------------------------------------------------ */

typedef struct answer {
    bool answered, dropped;
    uint8_t status;
    uint8_t *payload;
    size_t length;
} answer;

#ifdef VIA_CORE
struct pd_inbox {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    bool done, dropped;
    uint8_t status;
    uint8_t *payload;
    size_t length;
};

void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len) {
    pd_inbox *inbox = reply.inbox;
    pthread_mutex_lock(&inbox->lock);
    inbox->payload = malloc(len + 1);
    if (len) memcpy(inbox->payload, payload, len);
    inbox->length = len;
    inbox->status = status;
    inbox->done = true;
    pthread_cond_broadcast(&inbox->ready);
    pthread_mutex_unlock(&inbox->lock);
}

void pd_reply_drop(pd_reply reply) {
    pd_inbox *inbox = reply.inbox;
    pthread_mutex_lock(&inbox->lock);
    inbox->done = inbox->dropped = true;
    pthread_cond_broadcast(&inbox->ready);
    pthread_mutex_unlock(&inbox->lock);
}

static pd_host_module *module;

static answer call(const char *method, const uint8_t *payload, size_t length) {
    pd_inbox inbox = {0};
    pthread_mutex_init(&inbox.lock, NULL);
    pthread_cond_init(&inbox.ready, NULL);
    pd_reply reply = {&inbox, 1, 1};
    module->call(module, pd_str_make(method, strlen(method)), payload, length, reply);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 30;
    pthread_mutex_lock(&inbox.lock);
    while (!inbox.done && pthread_cond_timedwait(&inbox.ready, &inbox.lock, &deadline) == 0) {
    }
    answer out = {inbox.done && !inbox.dropped, inbox.dropped, inbox.status, inbox.payload, inbox.length};
    pthread_mutex_unlock(&inbox.lock);
    pthread_mutex_destroy(&inbox.lock);
    pthread_cond_destroy(&inbox.ready);
    return out;
}
#else
static pam_module module;

static answer call(const char *method, const uint8_t *payload, size_t length) {
    pam_reply_receiver *receiver = NULL;
    pam_reply *reply = pam_reply_channel(&receiver);
    module.call(module.self, method, payload, length, reply);
    answer out = {0};
    bool dropped = false;
    out.answered = pam_reply_receiver_wait(receiver, 30000, &out.status, &out.payload, &out.length, &dropped);
    out.dropped = dropped && !out.answered;
    pam_reply_receiver_free(receiver);
    return out;
}
#endif

static void request(const char *method, const pam_wiremap *map) {
    size_t length = 0;
    uint8_t *payload = map ? pam_wiremap_encode(map, &length) : NULL;
    answer a = call(method, payload, length);
    printf("%s ", method);
    hex(payload, length);
    if (a.answered) {
        printf(" -> %u ", a.status);
        hex(a.payload, a.length);
        if (a.status == 2) printf(" \"%.*s\"", (int)a.length, (const char *)a.payload);
    } else {
        printf(" -> %s", a.dropped ? "dropped" : "none");
    }
    printf("\n");
    free(a.payload);
    free(payload);
}

static void raw(const char *method, const char *bytes, size_t length) {
    answer a = call(method, (const uint8_t *)bytes, length);
    printf("%s raw ", method);
    hex((const uint8_t *)bytes, length);
    printf(" -> %u \"%.*s\"\n", a.status, (int)a.length, (const char *)a.payload);
    free(a.payload);
}

/* ---- the WireMap API the module uses --------------------------------------- */

static void map_api(void) {
    pam_wiremap *map = pam_wiremap_new();
    printf("insert zeta %d\n", pam_wiremap_insert_text(map, "zeta", "z\0z", 3));
    printf("insert alpha %d\n", pam_wiremap_insert_integer(map, "alpha", -5));
    printf("insert flag %d\n", pam_wiremap_insert_boolean(map, "flag", true));
    printf("insert blob %d\n", pam_wiremap_insert_bytes(map, "blob", (const uint8_t *)"\x00\xff", 2));
    printf("insert big %d\n", pam_wiremap_insert_float(map, "big", 1e300));
    printf("insert nan %d\n", pam_wiremap_insert_float(map, "nan", 0.0 / 0.0));
    printf("insert half %d\n", pam_wiremap_insert_float(map, "half", -2.75));
    printf("insert bad key %d\n", pam_wiremap_insert_integer(map, "bad key", 1));
    printf("insert empty key %d\n", pam_wiremap_insert_integer(map, "", 1));
    printf("replace alpha %d\n", pam_wiremap_insert_integer(map, "alpha", 7));
    size_t length = 0;
    uint8_t *encoded = pam_wiremap_encode(map, &length);
    printf("encoded ");
    hex(encoded, length);
    printf("\n");
    const char *error = NULL;
    pam_wiremap *back = pam_wiremap_decode(encoded, length, &error);
    printf("decoded %s\n", back ? "yes" : error);
    const char *keys[] = {"zeta", "alpha", "flag", "blob", "big", "nan", "half", "missing", "bad key"};
    for (size_t i = 0; back && i < sizeof keys / sizeof *keys; i++) {
        const char *text = NULL;
        size_t text_length = 0;
        const uint8_t *bytes = NULL;
        size_t bytes_length = 0;
        int64_t integer = 0;
        bool boolean = false;
        bool has = pam_wiremap_has(back, keys[i]);
        bool t = pam_wiremap_text(back, keys[i], &text, &text_length);
        bool n = pam_wiremap_integer(back, keys[i], &integer);
        bool b = pam_wiremap_boolean(back, keys[i], &boolean);
        bool y = pam_wiremap_bytes(back, keys[i], &bytes, &bytes_length);
        printf("%s has=%d text=%d", keys[i], has, t);
        if (t) {
            printf(":");
            hex((const uint8_t *)text, text_length);
        }
        printf(" integer=%d", n);
        if (n) printf(":%lld", (long long)integer);
        printf(" boolean=%d", b);
        if (b) printf(":%d", boolean);
        printf(" bytes=%d", y);
        if (y) {
            printf(":");
            hex(bytes, bytes_length);
        }
        printf("\n");
    }
    pam_wiremap_free(back);
    free(encoded);
    pam_wiremap_free(map);
    pam_wiremap *empty = pam_request_map(NULL, 0, &error);
    encoded = pam_wiremap_encode(empty, &length);
    printf("empty request ");
    hex(encoded, length);
    printf("\n");
    free(encoded);
    pam_wiremap_free(empty);
}

/* ---- requests ----------------------------------------------------------------- */

static pam_wiremap *with_id(const char *id) {
    pam_wiremap *map = pam_wiremap_new();
    if (id) pam_wiremap_insert_text(map, "id", id, strlen(id));
    return map;
}

static void requests(void) {
    request("bogus", NULL);
    request("connect", NULL);
    static const char *methods[] = {"next",        "disconnect", "exec",       "shellOpen",  "shellWrite",
                                    "shellResize", "shellClose", "sftpList",   "sftpCancel", "forwardLocal",
                                    "forwardStop", "sftpRead",   "sftpUpload", "features",  "nope"};
    const char *ids[] = {NULL, "", "unknown", "an-id-that-is-longer-than-sixty-four-bytes-and-so-matches-nothing-at-all"};
    for (size_t m = 0; m < sizeof methods / sizeof *methods; m++) {
        for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) {
            pam_wiremap *map = with_id(ids[i]);
            request(methods[m], map);
            pam_wiremap_free(map);
        }
    }
    raw("next", "\x01", 1);
    raw("connect", "\x01\x00\x01\x00", 4);
    raw("exec", "\x01\x00\x01\x00x\x09", 6);

    /* connect: the argument checks, then a refused connection. */
    struct {
        const char *host, *username, *password;
        int64_t port, timeout;
    } connects[] = {
        {"", "u", "p", 22, 15000},
        {"127.0.0.1", "", "p", 22, 15000},
        {"127.0.0.1", "u\x01", "p", 22, 15000},
        {"127.0.0.1", "u", NULL, 22, 15000},
        {"127.0.0.1", "u", "p", 0, 15000},
        {"127.0.0.1", "u", "p", 70000, 15000},
        {"127.0.0.1", "u", "p", 22, 10},
        {"bad host name", "u", "p", 22, 15000},
        {"127.0.0.1", "u", "p", 1, 2000},
    };
    for (size_t i = 0; i < sizeof connects / sizeof *connects; i++) {
        pam_wiremap *map = pam_wiremap_new();
        pam_wiremap_insert_text(map, "host", connects[i].host, strlen(connects[i].host));
        pam_wiremap_insert_text(map, "username", connects[i].username, strlen(connects[i].username));
        if (connects[i].password)
            pam_wiremap_insert_text(map, "password", connects[i].password, strlen(connects[i].password));
        pam_wiremap_insert_integer(map, "port", connects[i].port);
        pam_wiremap_insert_integer(map, "timeoutMs", connects[i].timeout);
        request("connect", map);
        pam_wiremap_free(map);
    }
}

int main(void) {
    map_api();
#ifdef VIA_CORE
    module = pam_ssh_core_module(NULL);
    if (!module) return 1;
#else
    module = pam_ssh_module_new(NULL);
    if (!module.self) return 1;
#endif
    requests();
#ifdef VIA_CORE
    module->reset(module);
    module->free(module);
#else
    module.reset(module.self);
    module.destroy(module.self);
#endif
    return 0;
}

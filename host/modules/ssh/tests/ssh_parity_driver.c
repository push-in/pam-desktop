/* Drives the C module from stdin for tests/parity.py, which runs the same
 * scenario through the Rust module's driver and compares the answers.
 *
 * In (one per line):  <seq> call <method> <hex payload>
 *                     <seq> hubsub <channel> | hubunsub <channel>
 *                     <seq> hubwrite <channel> <hex>
 *                     <seq> stats
 * Out (any order):    @@ <seq> reply <status> <hex payload>   (or: dropped)
 *                     @@ <seq> hubsub <result> <hex backlog>
 *                     @@ <seq> hubwrite <0|1> | hubunsub 1
 *                     @@ <seq> stats <running> <sessions> <shells> <transfers> <forwards>
 *                     @@ - hubout <channel> <hex>
 * End of input: the module is dropped. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pam_ssh.h"
#include "pam_standin.h"

static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;

static void print_hex(const uint8_t *bytes, size_t length)
{
    for (size_t i = 0; i < length; i++)
        printf("%02x", bytes[i]);
}

static uint8_t *from_hex(const char *text, size_t *length)
{
    size_t n = strlen(text) / 2;
    uint8_t *out = malloc(n ? n : 1);
    for (size_t i = 0; i < n; i++) {
        unsigned value;
        sscanf(text + 2 * i, "%2x", &value);
        out[i] = (uint8_t)value;
    }
    *length = n;
    return out;
}

typedef struct waiter {
    char seq[32];
    pam_reply_receiver *receiver;
} waiter;

static void *wait_reply(void *argument)
{
    waiter *w = argument;
    uint8_t status = 0, *payload = NULL;
    size_t length = 0;
    bool dropped = false;
    bool answered = pam_reply_receiver_wait(w->receiver, -1, &status, &payload, &length, &dropped);
    pthread_mutex_lock(&out_lock);
    if (answered) {
        printf("@@ %s reply %u ", w->seq, status);
        print_hex(payload, length);
        printf("\n");
    } else {
        printf("@@ %s dropped\n", w->seq);
    }
    fflush(stdout);
    pthread_mutex_unlock(&out_lock);
    free(payload);
    pam_reply_receiver_free(w->receiver);
    free(w);
    return NULL;
}

typedef struct subscription {
    struct subscription *next;
    char channel[64];
    pam_terminal_subscription *handle;
} subscription;

static void hub_output(void *context, const pam_terminal_event *event)
{
    const char *channel = context;
    if (event->kind != PAM_TERMINAL_OUTPUT)
        return;
    pthread_mutex_lock(&out_lock);
    printf("@@ - hubout %s ", channel);
    print_hex(event->bytes, event->length);
    printf("\n");
    fflush(stdout);
    pthread_mutex_unlock(&out_lock);
}

int main(void)
{
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module module = pam_ssh_module_new(hub);
    subscription *subscriptions = NULL;
    pthread_t *threads = NULL;
    size_t thread_count = 0;
    static char line[4 * 1024 * 1024];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\n")] = 0;
        char *save = NULL;
        char *seq = strtok_r(line, " ", &save);
        char *verb = strtok_r(NULL, " ", &save);
        if (!seq || !verb)
            continue;
        if (strcmp(verb, "call") == 0) {
            char *method = strtok_r(NULL, " ", &save);
            char *hex = strtok_r(NULL, " ", &save);
            size_t length = 0;
            uint8_t *payload = from_hex(hex ? hex : "", &length);
            waiter *w = calloc(1, sizeof(*w));
            snprintf(w->seq, sizeof(w->seq), "%s", seq);
            pam_reply *reply = pam_reply_channel(&w->receiver);
            module.call(module.self, method, payload, length, reply);
            free(payload);
            threads = realloc(threads, (thread_count + 1) * sizeof(*threads));
            pthread_create(&threads[thread_count++], NULL, wait_reply, w);
        } else if (strcmp(verb, "hubsub") == 0) {
            char *channel = strtok_r(NULL, " ", &save);
            subscription *s = calloc(1, sizeof(*s));
            snprintf(s->channel, sizeof(s->channel), "%s", channel ? channel : "");
            pam_terminal_subscribe_result result =
                pam_terminal_hub_subscribe(hub, s->channel, hub_output, s->channel, &s->handle);
            size_t length = 0;
            const uint8_t *backlog =
                result == PAM_TERMINAL_SUBSCRIBED ? pam_terminal_subscription_backlog(s->handle, &length)
                                                  : NULL;
            pthread_mutex_lock(&out_lock);
            printf("@@ %s hubsub %d ", seq, (int)result);
            print_hex(backlog, length);
            printf("\n");
            fflush(stdout);
            pthread_mutex_unlock(&out_lock);
            if (result == PAM_TERMINAL_SUBSCRIBED) {
                s->next = subscriptions;
                subscriptions = s;
            } else {
                free(s);
            }
        } else if (strcmp(verb, "hubunsub") == 0) {
            char *channel = strtok_r(NULL, " ", &save);
            for (subscription **link = &subscriptions; *link; link = &(*link)->next)
                if (channel && strcmp((*link)->channel, channel) == 0) {
                    subscription *s = *link;
                    *link = s->next;
                    pam_terminal_subscription_free(s->handle);
                    free(s);
                    break;
                }
            pthread_mutex_lock(&out_lock);
            printf("@@ %s hubunsub 1\n", seq);
            fflush(stdout);
            pthread_mutex_unlock(&out_lock);
        } else if (strcmp(verb, "hubwrite") == 0) {
            char *channel = strtok_r(NULL, " ", &save);
            char *hex = strtok_r(NULL, " ", &save);
            size_t length = 0;
            uint8_t *bytes = from_hex(hex ? hex : "", &length);
            bool ok = pam_terminal_hub_write(hub, channel ? channel : "", bytes, length);
            free(bytes);
            pthread_mutex_lock(&out_lock);
            printf("@@ %s hubwrite %d\n", seq, ok ? 1 : 0);
            fflush(stdout);
            pthread_mutex_unlock(&out_lock);
        } else if (strcmp(verb, "stats") == 0) {
            pam_ssh_stats st;
            pam_ssh_module_stats(module.self, &st);
            pthread_mutex_lock(&out_lock);
            printf("@@ %s stats %d %zu %zu %zu %zu\n", seq, st.threads ? 1 : 0, st.sessions,
                   st.shells, st.transfers, st.forwards);
            fflush(stdout);
            pthread_mutex_unlock(&out_lock);
        }
    }
    while (subscriptions) {
        subscription *s = subscriptions;
        subscriptions = s->next;
        pam_terminal_subscription_free(s->handle);
        free(s);
    }
    module.destroy(module.self);
    for (size_t i = 0; i < thread_count; i++)
        pthread_join(threads[i], NULL);
    free(threads);
    pam_terminal_hub_free(hub);
    return 0;
}

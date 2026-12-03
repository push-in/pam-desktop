/* Ports of crates/pam-desktop-ui/src/modules/terminal.rs tests, plus the
 * reference counting the C API adds. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "pam_terminal_hub.h"

typedef struct recorder {
    char log[256];
    int released;
} recorder;

static bool rec_write(void *context, const uint8_t *bytes, size_t length) {
    recorder *r = context;
    strncat(r->log, (const char *)bytes, length);
    strcat(r->log, "|");
    return true;
}

static bool rec_resize(void *context, uint16_t cols, uint16_t rows) {
    recorder *r = context;
    char text[32];
    snprintf(text, sizeof text, "%ux%u|", (unsigned)cols, (unsigned)rows);
    strcat(r->log, text);
    return true;
}

static void rec_release(void *context) { ((recorder *)context)->released++; }

static pam_terminal_input input_of(recorder *r) {
    pam_terminal_input input = {r, rec_write, rec_resize, rec_release};
    return input;
}

typedef struct sink {
    uint8_t bytes[64];
    size_t len;
    int exits;
    bool has_status;
    int64_t status;
} sink;

static void on_event(void *context, const pam_terminal_event *event) {
    sink *s = context;
    if (event->kind == PAM_TERMINAL_OUTPUT) {
        memcpy(s->bytes + s->len, event->bytes, event->length);
        s->len += event->length;
    } else {
        s->exits++;
        s->has_status = event->has_status;
        s->status = event->status;
    }
}

static void ignore(void *context, const pam_terminal_event *event) {
    (void)context;
    (void)event;
}

static void output_without_subscriber_is_kept_and_reported_undelivered(void) {
    pam_terminal_hub *hub = pam_terminal_hub_new();
    recorder r = {0};
    pam_terminal_input input = input_of(&r);
    pam_terminal_channel *channel = pam_terminal_hub_register(hub, "a", &input);
    CHECK(channel);
    CHECK(!pam_terminal_channel_output(channel, (const uint8_t *)"hello ", 6));
    CHECK(!pam_terminal_channel_output(channel, (const uint8_t *)"world", 5));
    sink s = {0};
    pam_terminal_subscription *subscription = NULL;
    CHECK(pam_terminal_hub_subscribe(hub, "a", on_event, &s, &subscription) == PAM_TERMINAL_SUBSCRIBED);
    size_t len;
    const uint8_t *backlog = pam_terminal_subscription_backlog(subscription, &len);
    CHECK(len == 11 && memcmp(backlog, "hello world", 11) == 0);
    pam_terminal_subscription_drop_backlog(subscription);
    CHECK(pam_terminal_subscription_backlog(subscription, &len) == NULL && len == 0);
    CHECK(pam_terminal_channel_output(channel, (const uint8_t *)"!", 1));
    CHECK(s.len == 1 && s.bytes[0] == '!');
    pam_terminal_subscription *other = NULL;
    CHECK(pam_terminal_hub_subscribe(hub, "a", ignore, NULL, &other) == PAM_TERMINAL_BUSY && other == NULL);
    pam_terminal_subscription_free(subscription);
    CHECK(!pam_terminal_channel_has_subscriber(channel));
    CHECK(!pam_terminal_channel_output(channel, (const uint8_t *)"?", 1));
    pam_terminal_channel_release(channel);
    CHECK(r.released == 0); /* the hub still holds it */
    pam_terminal_hub_free(hub);
    CHECK(r.released == 1);
}

static void the_ring_is_bounded(void) {
    pam_terminal_hub *hub = pam_terminal_hub_new();
    recorder r = {0};
    pam_terminal_input input = input_of(&r);
    pam_terminal_channel *channel = pam_terminal_hub_register(hub, "a", &input);
    uint8_t *big = malloc(PAM_TERMINAL_RING_BYTES * 2);
    memset(big, 'x', PAM_TERMINAL_RING_BYTES - 1);
    pam_terminal_channel_output(channel, big, PAM_TERMINAL_RING_BYTES - 1);
    pam_terminal_channel_output(channel, (const uint8_t *)"abc", 3);
    pam_terminal_subscription *subscription = NULL;
    pam_terminal_hub_subscribe(hub, "a", ignore, NULL, &subscription);
    size_t len;
    const uint8_t *backlog = pam_terminal_subscription_backlog(subscription, &len);
    CHECK(len == PAM_TERMINAL_RING_BYTES);
    CHECK(memcmp(backlog + len - 4, "xabc", 4) == 0);
    pam_terminal_subscription_free(subscription);
    memset(big, 'y', PAM_TERMINAL_RING_BYTES * 2);
    big[PAM_TERMINAL_RING_BYTES * 2 - 1] = 'z';
    pam_terminal_channel_output(channel, big, PAM_TERMINAL_RING_BYTES * 2);
    pam_terminal_hub_subscribe(hub, "a", ignore, NULL, &subscription);
    backlog = pam_terminal_subscription_backlog(subscription, &len);
    CHECK(len == PAM_TERMINAL_RING_BYTES && backlog[0] == 'y' && backlog[len - 1] == 'z');
    pam_terminal_subscription_free(subscription);
    free(big);
    pam_terminal_channel_release(channel);
    pam_terminal_hub_free(hub);
}

static void writes_and_resizes_reach_the_producer_and_exit_reaches_the_consumer(void) {
    pam_terminal_hub *hub = pam_terminal_hub_new();
    recorder r = {0}, r2 = {0};
    pam_terminal_input input = input_of(&r), input2 = input_of(&r2);
    pam_terminal_channel *channel = pam_terminal_hub_register(hub, "a", &input);
    CHECK(pam_terminal_hub_register(hub, "a", &input2) == NULL);
    CHECK(r2.released == 0);
    CHECK(pam_terminal_hub_write(hub, "a", (const uint8_t *)"ls\n", 3));
    CHECK(pam_terminal_hub_resize(hub, "a", 120, 40));
    CHECK(!pam_terminal_hub_write(hub, "missing", (const uint8_t *)"x", 1));
    CHECK(strcmp(r.log, "ls\n|120x40|") == 0);
    sink s = {0};
    pam_terminal_subscription *subscription = NULL;
    CHECK(pam_terminal_hub_subscribe(hub, "a", on_event, &s, &subscription) == PAM_TERMINAL_SUBSCRIBED);
    pam_terminal_hub_unregister(hub, "a", true, 3);
    CHECK(s.exits == 1 && s.has_status && s.status == 3);
    CHECK(!pam_terminal_hub_contains(hub, "a"));
    pam_terminal_subscription *other = NULL;
    CHECK(pam_terminal_hub_subscribe(hub, "a", ignore, NULL, &other) == PAM_TERMINAL_UNKNOWN);
    CHECK(r.released == 0); /* the producer still holds its handle */
    pam_terminal_channel_release(channel);
    CHECK(r.released == 1);
    pam_terminal_subscription_free(subscription); /* after the channel: weak */
    pam_terminal_hub_free(hub);
}

static void the_hub_is_full_at_max_channels(void) {
    pam_terminal_hub *hub = pam_terminal_hub_new();
    recorder r = {0};
    pam_terminal_input input = input_of(&r);
    pam_terminal_channel *channels[PAM_TERMINAL_MAX_CHANNELS];
    char id[16];
    for (unsigned i = 0; i < PAM_TERMINAL_MAX_CHANNELS; i++) {
        snprintf(id, sizeof id, "c%u", i);
        channels[i] = pam_terminal_hub_register(hub, id, &input);
        CHECK(channels[i] != NULL);
    }
    CHECK(pam_terminal_hub_register(hub, "one more", &input) == NULL);
    for (unsigned i = 0; i < PAM_TERMINAL_MAX_CHANNELS; i++) {
        snprintf(id, sizeof id, "c%u", i);
        pam_terminal_hub_unregister(hub, id, false, 0);
        pam_terminal_channel_release(channels[i]);
    }
    CHECK(r.released == (int)PAM_TERMINAL_MAX_CHANNELS);
    pam_terminal_hub_free(hub);
}

typedef struct threaded {
    pam_terminal_channel *channel;
    volatile int stop;
} threaded;

static void *producer(void *argument) {
    threaded *t = argument;
    while (!t->stop)
        pam_terminal_channel_output(t->channel, (const uint8_t *)"data", 4);
    return NULL;
}

static void slow_event(void *context, const pam_terminal_event *event) {
    sink *s = context;
    (void)event;
    s->len++; /* touches the context: must stay valid until free returns */
}

static void subscriptions_free_while_the_producer_delivers(void) {
    pam_terminal_hub *hub = pam_terminal_hub_new();
    recorder r = {0};
    pam_terminal_input input = input_of(&r);
    threaded t = {pam_terminal_hub_register(hub, "a", &input), 0};
    pthread_t thread;
    pthread_create(&thread, NULL, producer, &t);
    for (int i = 0; i < 2000; i++) {
        sink *s = calloc(1, sizeof *s);
        pam_terminal_subscription *subscription = NULL;
        if (pam_terminal_hub_subscribe(hub, "a", slow_event, s, &subscription) == PAM_TERMINAL_SUBSCRIBED)
            pam_terminal_subscription_free(subscription);
        free(s);
    }
    t.stop = 1;
    pthread_join(thread, NULL);
    pam_terminal_channel_release(t.channel);
    pam_terminal_hub_free(hub);
    CHECK(r.released == 1);
    CHECK(pam_terminal_hub_shared() == pam_terminal_hub_shared() && pam_terminal_hub_shared() != NULL);
}

void hub_tests(void) {
    output_without_subscriber_is_kept_and_reported_undelivered();
    the_ring_is_bounded();
    writes_and_resizes_reach_the_producer_and_exit_reaches_the_consumer();
    the_hub_is_full_at_max_channels();
    subscriptions_free_while_the_producer_delivers();
}

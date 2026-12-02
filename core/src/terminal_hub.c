/* The terminal hub (pam_terminal_hub.h): the C port of
 * crates/pam-desktop-ui/src/modules/terminal.rs. A channel carries two
 * counts, as an Arc does: strong references (the hub's entry, the
 * producer's handle, a call in progress) keep the input alive; weak ones
 * (subscriptions) only keep the memory. */
#include "pam_terminal_hub.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct pam_terminal_channel {
    pthread_mutex_t lock;
    pthread_cond_t idle; /* signalled when a delivery ends */
    size_t strong, weak;
    pam_terminal_input input;

    /* State */
    uint8_t *ring; /* RING_BYTES, allocated on first output */
    size_t ring_start, ring_len;
    bool has_subscriber;
    uint64_t token;
    pam_terminal_subscriber subscriber;
    void *subscriber_context;
    uint64_t next_token;
    bool exited;

    /* deliveries in progress (callbacks running outside the lock) */
    size_t delivering;
    uint64_t delivering_token;
    pthread_t delivering_thread;
};

struct pam_terminal_subscription {
    pam_terminal_channel *channel; /* weak */
    uint64_t token;
    uint8_t *backlog;
    size_t backlog_len;
};

typedef struct entry {
    char *id;
    pam_terminal_channel *channel;
} entry;

struct pam_terminal_hub {
    pthread_mutex_t lock;
    entry entries[PAM_TERMINAL_MAX_CHANNELS];
    size_t count;
};

/* ---- channels ---------------------------------------------------------------------------- */

static void channel_destroy(pam_terminal_channel *channel) {
    pthread_mutex_destroy(&channel->lock);
    pthread_cond_destroy(&channel->idle);
    free(channel->ring);
    free(channel);
}

static void channel_retain(pam_terminal_channel *channel) {
    pthread_mutex_lock(&channel->lock);
    channel->strong++;
    pthread_mutex_unlock(&channel->lock);
}

/* Drops a strong reference: the last one releases the input (outside the
 * lock), the last reference of any kind frees the channel. */
static void channel_unref(pam_terminal_channel *channel) {
    pthread_mutex_lock(&channel->lock);
    bool release = --channel->strong == 0;
    bool destroy = release && channel->weak == 0;
    pam_terminal_input input = channel->input;
    pthread_mutex_unlock(&channel->lock);
    if (release && input.release)
        input.release(input.context);
    if (destroy)
        channel_destroy(channel);
}

static void ring_push(pam_terminal_channel *channel, const uint8_t *bytes, size_t length) {
    const size_t cap = PAM_TERMINAL_RING_BYTES;
    if (!channel->ring) {
        channel->ring = malloc(cap);
        if (!channel->ring)
            return; /* out of memory: no backlog */
    }
    if (length >= cap) {
        memcpy(channel->ring, bytes + (length - cap), cap);
        channel->ring_start = 0;
        channel->ring_len = cap;
        return;
    }
    size_t total = channel->ring_len + length;
    size_t overflow = total > cap ? total - cap : 0;
    channel->ring_start = (channel->ring_start + overflow) % cap;
    channel->ring_len -= overflow;
    size_t at = (channel->ring_start + channel->ring_len) % cap;
    size_t first = cap - at < length ? cap - at : length;
    memcpy(channel->ring + at, bytes, first);
    memcpy(channel->ring, bytes + first, length - first);
    channel->ring_len += length;
}

/* Runs the subscriber outside the lock; called with the lock held, returns
 * with it held. */
static void deliver(pam_terminal_channel *channel, pam_terminal_subscriber subscriber, void *context, uint64_t token,
                    const pam_terminal_event *event) {
    channel->delivering++;
    channel->delivering_token = token;
    channel->delivering_thread = pthread_self();
    pthread_mutex_unlock(&channel->lock);
    subscriber(context, event);
    pthread_mutex_lock(&channel->lock);
    if (--channel->delivering == 0)
        pthread_cond_broadcast(&channel->idle);
}

bool pam_terminal_channel_output(pam_terminal_channel *channel, const uint8_t *bytes, size_t length) {
    if (!channel)
        return false;
    if (length == 0)
        return pam_terminal_channel_has_subscriber(channel);
    pthread_mutex_lock(&channel->lock);
    ring_push(channel, bytes, length);
    bool has = channel->has_subscriber;
    if (has) {
        pam_terminal_event event = {PAM_TERMINAL_OUTPUT, bytes, length, false, 0};
        deliver(channel, channel->subscriber, channel->subscriber_context, channel->token, &event);
    }
    pthread_mutex_unlock(&channel->lock);
    return has;
}

bool pam_terminal_channel_has_subscriber(pam_terminal_channel *channel) {
    if (!channel)
        return false;
    pthread_mutex_lock(&channel->lock);
    bool has = channel->has_subscriber;
    pthread_mutex_unlock(&channel->lock);
    return has;
}

void pam_terminal_channel_release(pam_terminal_channel *channel) {
    if (channel)
        channel_unref(channel);
}

static void channel_exit(pam_terminal_channel *channel, bool has_status, int64_t status) {
    pthread_mutex_lock(&channel->lock);
    channel->exited = true;
    if (channel->has_subscriber) {
        channel->has_subscriber = false;
        pam_terminal_event event = {PAM_TERMINAL_EXITED, NULL, 0, has_status, status};
        deliver(channel, channel->subscriber, channel->subscriber_context, channel->token, &event);
    }
    pthread_mutex_unlock(&channel->lock);
}

/* ---- the hub ------------------------------------------------------------------------------ */

pam_terminal_hub *pam_terminal_hub_new(void) {
    pam_terminal_hub *hub = calloc(1, sizeof *hub);
    if (!hub)
        return NULL;
    pthread_mutex_init(&hub->lock, NULL);
    return hub;
}

void pam_terminal_hub_free(pam_terminal_hub *hub) {
    if (!hub)
        return;
    for (size_t i = 0; i < hub->count; i++) {
        free(hub->entries[i].id);
        channel_unref(hub->entries[i].channel);
    }
    pthread_mutex_destroy(&hub->lock);
    free(hub);
}

static pam_terminal_hub *shared_hub;
static pthread_once_t shared_once = PTHREAD_ONCE_INIT;
static void shared_init(void) { shared_hub = pam_terminal_hub_new(); }

pam_terminal_hub *pam_terminal_hub_shared(void) {
    pthread_once(&shared_once, shared_init);
    return shared_hub;
}

static size_t find(const pam_terminal_hub *hub, const char *id) {
    for (size_t i = 0; i < hub->count; i++)
        if (strcmp(hub->entries[i].id, id) == 0)
            return i;
    return (size_t)-1;
}

pam_terminal_channel *pam_terminal_hub_register(pam_terminal_hub *hub, const char *id,
                                                const pam_terminal_input *input) {
    if (!hub || !id || !input)
        return NULL;
    pthread_mutex_lock(&hub->lock);
    if (hub->count >= PAM_TERMINAL_MAX_CHANNELS || find(hub, id) != (size_t)-1) {
        pthread_mutex_unlock(&hub->lock);
        return NULL;
    }
    pam_terminal_channel *channel = calloc(1, sizeof *channel);
    char *copy = strdup(id);
    if (!channel || !copy) {
        pthread_mutex_unlock(&hub->lock);
        free(channel);
        free(copy);
        return NULL;
    }
    pthread_mutex_init(&channel->lock, NULL);
    pthread_cond_init(&channel->idle, NULL);
    channel->strong = 2; /* the hub's entry and the producer's handle */
    channel->input = *input;
    hub->entries[hub->count].id = copy;
    hub->entries[hub->count].channel = channel;
    hub->count++;
    pthread_mutex_unlock(&hub->lock);
    return channel;
}

/* A strong reference to the channel of `id`, or NULL. */
static pam_terminal_channel *channel_of(pam_terminal_hub *hub, const char *id) {
    if (!hub || !id)
        return NULL;
    pthread_mutex_lock(&hub->lock);
    size_t index = find(hub, id);
    pam_terminal_channel *channel = index == (size_t)-1 ? NULL : hub->entries[index].channel;
    if (channel)
        channel_retain(channel);
    pthread_mutex_unlock(&hub->lock);
    return channel;
}

void pam_terminal_hub_unregister(pam_terminal_hub *hub, const char *id, bool has_status, int64_t status) {
    if (!hub || !id)
        return;
    pthread_mutex_lock(&hub->lock);
    size_t index = find(hub, id);
    pam_terminal_channel *channel = NULL;
    if (index != (size_t)-1) {
        channel = hub->entries[index].channel;
        free(hub->entries[index].id);
        hub->entries[index] = hub->entries[--hub->count];
    }
    pthread_mutex_unlock(&hub->lock);
    if (channel) {
        channel_exit(channel, has_status, status);
        channel_unref(channel);
    }
}

bool pam_terminal_hub_contains(pam_terminal_hub *hub, const char *id) {
    if (!hub || !id)
        return false;
    pthread_mutex_lock(&hub->lock);
    bool found = find(hub, id) != (size_t)-1;
    pthread_mutex_unlock(&hub->lock);
    return found;
}

bool pam_terminal_hub_write(pam_terminal_hub *hub, const char *id, const uint8_t *bytes, size_t length) {
    pam_terminal_channel *channel = channel_of(hub, id);
    if (!channel)
        return false;
    bool ok = channel->input.write && channel->input.write(channel->input.context, bytes, length);
    channel_unref(channel);
    return ok;
}

bool pam_terminal_hub_resize(pam_terminal_hub *hub, const char *id, uint16_t cols, uint16_t rows) {
    pam_terminal_channel *channel = channel_of(hub, id);
    if (!channel)
        return false;
    bool ok = channel->input.resize && channel->input.resize(channel->input.context, cols, rows);
    channel_unref(channel);
    return ok;
}

pam_terminal_subscribe_result pam_terminal_hub_subscribe(pam_terminal_hub *hub, const char *id,
                                                         pam_terminal_subscriber subscriber, void *context,
                                                         pam_terminal_subscription **out) {
    if (out)
        *out = NULL;
    if (!subscriber || !out)
        return PAM_TERMINAL_UNKNOWN;
    pam_terminal_channel *channel = channel_of(hub, id);
    if (!channel)
        return PAM_TERMINAL_UNKNOWN;
    pam_terminal_subscription *subscription = calloc(1, sizeof *subscription);
    pthread_mutex_lock(&channel->lock);
    pam_terminal_subscribe_result result = PAM_TERMINAL_SUBSCRIBED;
    if (!subscription || channel->exited)
        result = PAM_TERMINAL_UNKNOWN;
    else if (channel->has_subscriber)
        result = PAM_TERMINAL_BUSY;
    if (result == PAM_TERMINAL_SUBSCRIBED && channel->ring_len) {
        subscription->backlog = malloc(channel->ring_len);
        if (!subscription->backlog) {
            result = PAM_TERMINAL_UNKNOWN;
        } else {
            const size_t cap = PAM_TERMINAL_RING_BYTES;
            size_t first = cap - channel->ring_start < channel->ring_len ? cap - channel->ring_start : channel->ring_len;
            memcpy(subscription->backlog, channel->ring + channel->ring_start, first);
            memcpy(subscription->backlog + first, channel->ring, channel->ring_len - first);
            subscription->backlog_len = channel->ring_len;
        }
    }
    if (result == PAM_TERMINAL_SUBSCRIBED) {
        channel->next_token++;
        channel->token = channel->next_token;
        channel->has_subscriber = true;
        channel->subscriber = subscriber;
        channel->subscriber_context = context;
        channel->weak++;
        subscription->channel = channel;
        subscription->token = channel->token;
    }
    pthread_mutex_unlock(&channel->lock);
    channel_unref(channel);
    if (result != PAM_TERMINAL_SUBSCRIBED) {
        if (subscription)
            free(subscription->backlog);
        free(subscription);
        return result;
    }
    *out = subscription;
    return result;
}

const uint8_t *pam_terminal_subscription_backlog(const pam_terminal_subscription *s, size_t *length) {
    if (length)
        *length = s ? s->backlog_len : 0;
    return s ? s->backlog : NULL;
}

void pam_terminal_subscription_drop_backlog(pam_terminal_subscription *s) {
    if (!s)
        return;
    free(s->backlog);
    s->backlog = NULL;
    s->backlog_len = 0;
}

void pam_terminal_subscription_free(pam_terminal_subscription *s) {
    if (!s)
        return;
    pam_terminal_channel *channel = s->channel;
    pthread_mutex_lock(&channel->lock);
    if (channel->strong > 0 && channel->has_subscriber && channel->token == s->token)
        channel->has_subscriber = false;
    /* A callback of this subscription may still run on another thread. */
    while (channel->delivering > 0 && channel->delivering_token == s->token &&
           !pthread_equal(channel->delivering_thread, pthread_self()))
        pthread_cond_wait(&channel->idle, &channel->lock);
    bool destroy = --channel->weak == 0 && channel->strong == 0;
    pthread_mutex_unlock(&channel->lock);
    if (destroy)
        channel_destroy(channel);
    free(s->backlog);
    free(s);
}

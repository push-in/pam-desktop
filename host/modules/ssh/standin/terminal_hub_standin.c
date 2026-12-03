/* Stand-in for the render core's terminal hub (assumed/
 * pam_terminal_hub_assumed.h): a port of crates/pam-desktop-ui/src/modules/
 * terminal.rs, used to build and test the ssh module before stage 5 lands. */
#include "pam_terminal_hub_assumed.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct pam_terminal_channel {
    int references; /* guarded by lock */
    pthread_mutex_t lock;
    pam_terminal_input input;
    uint8_t *ring; /* RING_BYTES circular */
    size_t ring_start, ring_length;
    pam_terminal_subscriber subscriber;
    void *subscriber_context;
    uint64_t subscriber_token, next_token;
    bool exited;
};

typedef struct {
    char *id;
    pam_terminal_channel *channel;
} slot;

struct pam_terminal_hub {
    pthread_mutex_t lock;
    slot *slots;
    size_t count;
};

struct pam_terminal_subscription {
    pam_terminal_channel *channel;
    uint64_t token;
    uint8_t *backlog;
    size_t backlog_length;
};

static void retain(pam_terminal_channel *c)
{
    pthread_mutex_lock(&c->lock);
    c->references++;
    pthread_mutex_unlock(&c->lock);
}

void pam_terminal_channel_release(pam_terminal_channel *c)
{
    if (!c)
        return;
    pthread_mutex_lock(&c->lock);
    int left = --c->references;
    pthread_mutex_unlock(&c->lock);
    if (left == 0) {
        if (c->input.release)
            c->input.release(c->input.context);
        pthread_mutex_destroy(&c->lock);
        free(c->ring);
        free(c);
    }
}

pam_terminal_hub *pam_terminal_hub_new(void)
{
    pam_terminal_hub *hub = calloc(1, sizeof(*hub));
    if (!hub)
        return NULL;
    hub->slots = calloc(PAM_TERMINAL_MAX_CHANNELS, sizeof(slot));
    if (!hub->slots) {
        free(hub);
        return NULL;
    }
    pthread_mutex_init(&hub->lock, NULL);
    return hub;
}

void pam_terminal_hub_free(pam_terminal_hub *hub)
{
    if (!hub)
        return;
    for (size_t i = 0; i < hub->count; i++) {
        free(hub->slots[i].id);
        pam_terminal_channel_release(hub->slots[i].channel);
    }
    free(hub->slots);
    pthread_mutex_destroy(&hub->lock);
    free(hub);
}

static pthread_once_t shared_once = PTHREAD_ONCE_INIT;
static pam_terminal_hub *shared_hub;
static void make_shared(void) { shared_hub = pam_terminal_hub_new(); }

pam_terminal_hub *pam_terminal_hub_shared(void)
{
    pthread_once(&shared_once, make_shared);
    return shared_hub;
}

static long find(pam_terminal_hub *hub, const char *id)
{
    for (size_t i = 0; i < hub->count; i++)
        if (strcmp(hub->slots[i].id, id) == 0)
            return (long)i;
    return -1;
}

static pam_terminal_channel *channel_of(pam_terminal_hub *hub, const char *id)
{
    pthread_mutex_lock(&hub->lock);
    long at = find(hub, id);
    pam_terminal_channel *c = at >= 0 ? hub->slots[at].channel : NULL;
    if (c)
        retain(c);
    pthread_mutex_unlock(&hub->lock);
    return c;
}

pam_terminal_channel *pam_terminal_hub_register(pam_terminal_hub *hub, const char *id,
                                                const pam_terminal_input *input)
{
    pthread_mutex_lock(&hub->lock);
    if (hub->count >= PAM_TERMINAL_MAX_CHANNELS || find(hub, id) >= 0) {
        pthread_mutex_unlock(&hub->lock);
        return NULL;
    }
    pam_terminal_channel *c = calloc(1, sizeof(*c));
    char *copy = strdup(id);
    uint8_t *ring = malloc(PAM_TERMINAL_RING_BYTES);
    if (!c || !copy || !ring) {
        pthread_mutex_unlock(&hub->lock);
        free(c);
        free(copy);
        free(ring);
        return NULL;
    }
    pthread_mutex_init(&c->lock, NULL);
    c->references = 2; /* hub + producer */
    c->input = *input;
    c->ring = ring;
    hub->slots[hub->count].id = copy;
    hub->slots[hub->count].channel = c;
    hub->count++;
    pthread_mutex_unlock(&hub->lock);
    return c;
}

void pam_terminal_hub_unregister(pam_terminal_hub *hub, const char *id, bool has_status, int64_t status)
{
    pthread_mutex_lock(&hub->lock);
    long at = find(hub, id);
    pam_terminal_channel *c = NULL;
    if (at >= 0) {
        c = hub->slots[at].channel;
        free(hub->slots[at].id);
        hub->slots[at] = hub->slots[hub->count - 1];
        hub->count--;
    }
    pthread_mutex_unlock(&hub->lock);
    if (!c)
        return;
    pthread_mutex_lock(&c->lock);
    c->exited = true;
    pam_terminal_subscriber subscriber = c->subscriber;
    void *context = c->subscriber_context;
    c->subscriber = NULL;
    pthread_mutex_unlock(&c->lock);
    if (subscriber) {
        pam_terminal_event event = {PAM_TERMINAL_EXITED, NULL, 0, has_status, status};
        subscriber(context, &event);
    }
    pam_terminal_channel_release(c);
}

bool pam_terminal_hub_contains(pam_terminal_hub *hub, const char *id)
{
    pthread_mutex_lock(&hub->lock);
    bool found = find(hub, id) >= 0;
    pthread_mutex_unlock(&hub->lock);
    return found;
}

bool pam_terminal_hub_write(pam_terminal_hub *hub, const char *id, const uint8_t *bytes, size_t length)
{
    pam_terminal_channel *c = channel_of(hub, id);
    if (!c)
        return false;
    bool ok = c->input.write(c->input.context, bytes, length);
    pam_terminal_channel_release(c);
    return ok;
}

bool pam_terminal_hub_resize(pam_terminal_hub *hub, const char *id, uint16_t cols, uint16_t rows)
{
    pam_terminal_channel *c = channel_of(hub, id);
    if (!c)
        return false;
    bool ok = c->input.resize(c->input.context, cols, rows);
    pam_terminal_channel_release(c);
    return ok;
}

static void ring_push(pam_terminal_channel *c, const uint8_t *bytes, size_t length)
{
    const size_t size = PAM_TERMINAL_RING_BYTES;
    if (length >= size) {
        memcpy(c->ring, bytes + length - size, size);
        c->ring_start = 0;
        c->ring_length = size;
        return;
    }
    for (size_t i = 0; i < length; i++) {
        if (c->ring_length == size) {
            c->ring_start = (c->ring_start + 1) % size;
            c->ring_length--;
        }
        c->ring[(c->ring_start + c->ring_length) % size] = bytes[i];
        c->ring_length++;
    }
}

bool pam_terminal_channel_has_subscriber(pam_terminal_channel *c)
{
    pthread_mutex_lock(&c->lock);
    bool has = c->subscriber != NULL;
    pthread_mutex_unlock(&c->lock);
    return has;
}

bool pam_terminal_channel_output(pam_terminal_channel *c, const uint8_t *bytes, size_t length)
{
    if (length == 0)
        return pam_terminal_channel_has_subscriber(c);
    pthread_mutex_lock(&c->lock);
    ring_push(c, bytes, length);
    pam_terminal_subscriber subscriber = c->subscriber;
    void *context = c->subscriber_context;
    pthread_mutex_unlock(&c->lock);
    if (!subscriber)
        return false;
    pam_terminal_event event = {PAM_TERMINAL_OUTPUT, bytes, length, false, 0};
    subscriber(context, &event);
    return true;
}

pam_terminal_subscribe_result pam_terminal_hub_subscribe(pam_terminal_hub *hub, const char *id,
                                                         pam_terminal_subscriber subscriber,
                                                         void *context,
                                                         pam_terminal_subscription **out)
{
    pam_terminal_channel *c = channel_of(hub, id);
    if (!c)
        return PAM_TERMINAL_UNKNOWN;
    pthread_mutex_lock(&c->lock);
    if (c->exited) {
        pthread_mutex_unlock(&c->lock);
        pam_terminal_channel_release(c);
        return PAM_TERMINAL_UNKNOWN;
    }
    if (c->subscriber) {
        pthread_mutex_unlock(&c->lock);
        pam_terminal_channel_release(c);
        return PAM_TERMINAL_BUSY;
    }
    pam_terminal_subscription *s = calloc(1, sizeof(*s));
    uint8_t *backlog = malloc(c->ring_length ? c->ring_length : 1);
    if (!s || !backlog) {
        pthread_mutex_unlock(&c->lock);
        pam_terminal_channel_release(c);
        free(s);
        free(backlog);
        return PAM_TERMINAL_UNKNOWN;
    }
    for (size_t i = 0; i < c->ring_length; i++)
        backlog[i] = c->ring[(c->ring_start + i) % PAM_TERMINAL_RING_BYTES];
    c->subscriber = subscriber;
    c->subscriber_context = context;
    c->subscriber_token = ++c->next_token;
    s->channel = c; /* keeps the reference taken by channel_of */
    s->token = c->subscriber_token;
    s->backlog = backlog;
    s->backlog_length = c->ring_length;
    pthread_mutex_unlock(&c->lock);
    *out = s;
    return PAM_TERMINAL_SUBSCRIBED;
}

const uint8_t *pam_terminal_subscription_backlog(const pam_terminal_subscription *s, size_t *length)
{
    *length = s->backlog_length;
    return s->backlog;
}

void pam_terminal_subscription_free(pam_terminal_subscription *s)
{
    if (!s)
        return;
    pam_terminal_channel *c = s->channel;
    pthread_mutex_lock(&c->lock);
    if (c->subscriber && c->subscriber_token == s->token)
        c->subscriber = NULL;
    pthread_mutex_unlock(&c->lock);
    pam_terminal_channel_release(c);
    free(s->backlog);
    free(s);
}

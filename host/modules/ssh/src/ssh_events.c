/* events.rs: the bounded event queue of one SSH session, read by PHP with
 * `next`.
 *
 * One `next` may wait at a time; it is answered with the first queued event
 * or parked until one arrives. Shell output is coalesced per channel and
 * applies back-pressure (the shell stops reading its channel until there is
 * room) instead of growing; progress and connection counts replace their
 * previous queued value. Anything else that does not fit fails the session
 * visibly. */
#include "ssh_internal.h"

#include <stdlib.h>
#include <string.h>

struct ssh_events {
    atomic_int references;
    pthread_mutex_t lock;
    ssh_event *head, *tail;
    size_t count;
    size_t data_bytes;
    pam_reply *waiter;
    bool terminal;
    bool overflowed;
    void (*wake)(void *);
    void *wake_context;
};

ssh_event *ssh_event_new(int kind, const char *id)
{
    ssh_event *event = calloc(1, sizeof(*event));
    if (!event)
        return NULL;
    event->kind = kind;
    if (id) {
        strncpy(event->id, id, SSH_ID_SIZE - 1);
        event->id[SSH_ID_SIZE - 1] = 0;
    }
    return event;
}

ssh_event *ssh_event_message(int kind, const char *id, const char *message)
{
    ssh_event *event = ssh_event_new(kind, id);
    if (event) {
        event->message = strdup(message ? message : "");
        if (!event->message) {
            free(event);
            return NULL;
        }
    }
    return event;
}

void ssh_event_free(ssh_event *event)
{
    if (!event)
        return;
    free(event->data);
    free(event->message);
    free(event);
}

static bool is_terminal(const ssh_event *event)
{
    return event->kind == SSH_SESSION_CLOSED || event->kind == SSH_SESSION_FAILED;
}

static size_t data_length(const ssh_event *event)
{
    return event->kind == SSH_SHELL_DATA ? event->length : 0;
}

pam_wiremap *ssh_event_map(const ssh_event *e)
{
    pam_wiremap *map = pam_wiremap_new();
    if (!map)
        return NULL;
    bool ok = pam_wiremap_insert_integer(map, "kind", e->kind);
    size_t id_length = strlen(e->id);
    switch (e->kind) {
    case SSH_SHELL_DATA:
        ok = ok && pam_wiremap_insert_text(map, "channel", e->id, id_length) &&
             pam_wiremap_insert_bytes(map, "bytes", e->data, e->length);
        break;
    case SSH_SHELL_EXIT:
        ok = ok && pam_wiremap_insert_text(map, "channel", e->id, id_length) &&
             pam_wiremap_insert_integer(map, "exitCode", e->has_code ? e->a : -1);
        break;
    case SSH_TRANSFER_PROGRESS:
        ok = ok && pam_wiremap_insert_text(map, "transfer", e->id, id_length) &&
             pam_wiremap_insert_integer(map, "bytes", e->a) &&
             pam_wiremap_insert_integer(map, "total", e->b);
        break;
    case SSH_TRANSFER_DONE:
        ok = ok && pam_wiremap_insert_text(map, "transfer", e->id, id_length) &&
             pam_wiremap_insert_integer(map, "bytes", e->a);
        break;
    case SSH_TRANSFER_FAILED:
        ok = ok && pam_wiremap_insert_text(map, "transfer", e->id, id_length) &&
             pam_wiremap_insert_text(map, "message", e->message, strlen(e->message));
        break;
    case SSH_FORWARD_OPENED:
        ok = ok && pam_wiremap_insert_text(map, "forward", e->id, id_length) &&
             pam_wiremap_insert_integer(map, "port", e->a);
        break;
    case SSH_FORWARD_FAILED:
        ok = ok && pam_wiremap_insert_text(map, "forward", e->id, id_length) &&
             pam_wiremap_insert_text(map, "message", e->message, strlen(e->message));
        break;
    case SSH_FORWARD_CONNECTIONS:
        ok = ok && pam_wiremap_insert_text(map, "forward", e->id, id_length) &&
             pam_wiremap_insert_integer(map, "connections", e->a) &&
             pam_wiremap_insert_integer(map, "failures", e->b);
        break;
    case SSH_SESSION_FAILED:
        ok = ok && pam_wiremap_insert_text(map, "message", e->message, strlen(e->message));
        break;
    default:
        break;
    }
    if (!ok) {
        pam_wiremap_free(map);
        return NULL;
    }
    return map;
}

static void answer(pam_reply *reply, ssh_event *event)
{
    pam_wiremap *map = ssh_event_map(event);
    if (map) {
        pam_reply_map(reply, map);
        pam_wiremap_free(map);
    } else {
        pam_reply_failure(reply, "ssh: out of memory");
    }
    ssh_event_free(event);
}

ssh_events *ssh_events_new(void)
{
    ssh_events *events = calloc(1, sizeof(*events));
    if (!events)
        return NULL;
    atomic_init(&events->references, 1);
    pthread_mutex_init(&events->lock, NULL);
    return events;
}

void ssh_events_retain(ssh_events *events) { atomic_fetch_add(&events->references, 1); }

static void clear(ssh_events *events)
{
    ssh_event *event = events->head;
    while (event) {
        ssh_event *next = event->next;
        ssh_event_free(event);
        event = next;
    }
    events->head = events->tail = NULL;
    events->count = 0;
    events->data_bytes = 0;
}

void ssh_events_release(ssh_events *events)
{
    if (!events || atomic_fetch_sub(&events->references, 1) != 1)
        return;
    clear(events);
    if (events->waiter)
        pam_reply_drop(events->waiter);
    pthread_mutex_destroy(&events->lock);
    free(events);
}

void ssh_events_set_waker(ssh_events *events, void (*wake)(void *), void *context)
{
    pthread_mutex_lock(&events->lock);
    events->wake = wake;
    events->wake_context = context;
    pthread_mutex_unlock(&events->lock);
}

/* Notify::notify_waiters for `space` and `overflow`: the only waiter is the
 * session thread. Called with the lock held. */
static void notify(ssh_events *events)
{
    if (events->wake)
        events->wake(events->wake_context);
}

static void push_back(ssh_events *events, ssh_event *event)
{
    event->next = NULL;
    if (events->tail)
        events->tail->next = event;
    else
        events->head = event;
    events->tail = event;
    events->count++;
}

static bool replaced_by(const ssh_event *queued, const ssh_event *next)
{
    if (queued->kind != next->kind || strcmp(queued->id, next->id) != 0)
        return false;
    return queued->kind == SSH_TRANSFER_PROGRESS || queued->kind == SSH_FORWARD_CONNECTIONS;
}

bool ssh_events_offer(ssh_events *events, ssh_event *event)
{
    if (!event)
        return false;
    pthread_mutex_lock(&events->lock);
    if (events->terminal) {
        pthread_mutex_unlock(&events->lock);
        ssh_event_free(event);
        return false;
    }
    bool terminal = is_terminal(event);
    if (terminal)
        events->terminal = true;
    pam_reply *waiter = events->waiter;
    if (waiter) {
        events->waiter = NULL;
        if (terminal)
            notify(events);
        pthread_mutex_unlock(&events->lock);
        answer(waiter, event);
        return true;
    }
    /* the last queued value of the same transfer or forward is replaced */
    ssh_event *last = NULL;
    for (ssh_event *queued = events->head; queued; queued = queued->next)
        if (replaced_by(queued, event))
            last = queued;
    if (last) {
        last->a = event->a;
        last->b = event->b;
        pthread_mutex_unlock(&events->lock);
        ssh_event_free(event);
        return true;
    }
    if (events->count >= SSH_MAX_EVENTS && !terminal) {
        clear(events);
        events->terminal = true;
        events->overflowed = true;
        ssh_event *failed = ssh_event_message(SSH_SESSION_FAILED, NULL,
                                              "ssh event queue exceeded its limit");
        if (failed)
            push_back(events, failed);
        notify(events);
        pthread_mutex_unlock(&events->lock);
        ssh_event_free(event);
        return false;
    }
    push_back(events, event);
    pthread_mutex_unlock(&events->lock);
    return true;
}

ssh_push ssh_events_push_data(ssh_events *events, const char *channel, const uint8_t *bytes,
                              size_t length)
{
    pthread_mutex_lock(&events->lock);
    if (events->terminal) {
        pthread_mutex_unlock(&events->lock);
        return SSH_PUSH_CLOSED;
    }
    pam_reply *waiter = events->waiter;
    if (waiter) {
        events->waiter = NULL;
        pthread_mutex_unlock(&events->lock);
        ssh_event *event = ssh_event_new(SSH_SHELL_DATA, channel);
        if (event && length) {
            event->data = malloc(length);
            if (event->data) {
                memcpy(event->data, bytes, length);
                event->length = event->capacity = length;
            }
        }
        if (!event || (length && !event->data)) {
            ssh_event_free(event);
            pam_reply_failure(waiter, "ssh: out of memory");
            return SSH_PUSH_DONE;
        }
        answer(waiter, event);
        return SSH_PUSH_DONE;
    }
    if (events->data_bytes + length > SSH_MAX_DATA_BYTES) {
        pthread_mutex_unlock(&events->lock);
        return SSH_PUSH_FULL;
    }
    ssh_event *last = events->tail;
    if (last && last->kind == SSH_SHELL_DATA && strcmp(last->id, channel) == 0 &&
        last->length + length <= SSH_MAX_CHUNK) {
        if (last->length + length > last->capacity) {
            size_t capacity = last->capacity ? last->capacity : 4096;
            while (capacity < last->length + length)
                capacity *= 2;
            if (capacity > SSH_MAX_CHUNK)
                capacity = SSH_MAX_CHUNK;
            uint8_t *grown = realloc(last->data, capacity);
            if (!grown) {
                pthread_mutex_unlock(&events->lock);
                return SSH_PUSH_FULL;
            }
            last->data = grown;
            last->capacity = capacity;
        }
        memcpy(last->data + last->length, bytes, length);
        last->length += length;
        events->data_bytes += length;
        pthread_mutex_unlock(&events->lock);
        return SSH_PUSH_DONE;
    }
    if (events->count >= SSH_MAX_EVENTS) {
        pthread_mutex_unlock(&events->lock);
        return SSH_PUSH_FULL;
    }
    ssh_event *event = ssh_event_new(SSH_SHELL_DATA, channel);
    if (event) {
        event->data = malloc(length ? length : 1);
        if (!event->data) {
            free(event);
            event = NULL;
        }
    }
    if (!event) {
        pthread_mutex_unlock(&events->lock);
        return SSH_PUSH_FULL;
    }
    if (length)
        memcpy(event->data, bytes, length);
    event->length = event->capacity = length;
    push_back(events, event);
    events->data_bytes += length;
    pthread_mutex_unlock(&events->lock);
    return SSH_PUSH_DONE;
}

void ssh_events_next(ssh_events *events, pam_reply *reply)
{
    pthread_mutex_lock(&events->lock);
    ssh_event *event = events->head;
    if (event) {
        events->head = event->next;
        if (!events->head)
            events->tail = NULL;
        events->count--;
        size_t length = data_length(event);
        events->data_bytes -= length;
        if (length > 0)
            notify(events);
        pthread_mutex_unlock(&events->lock);
        answer(reply, event);
        return;
    }
    if (events->terminal) {
        pthread_mutex_unlock(&events->lock);
        pam_reply_failure(reply, "ssh: session is closed");
        return;
    }
    if (events->waiter) {
        pthread_mutex_unlock(&events->lock);
        pam_reply_failure(reply, "ssh: session already has a pending next");
        return;
    }
    events->waiter = reply;
    pthread_mutex_unlock(&events->lock);
}

bool ssh_events_finished(ssh_events *events)
{
    pthread_mutex_lock(&events->lock);
    bool finished = events->terminal && events->count == 0;
    pthread_mutex_unlock(&events->lock);
    return finished;
}

bool ssh_events_overflowed(ssh_events *events)
{
    pthread_mutex_lock(&events->lock);
    bool overflowed = events->overflowed;
    pthread_mutex_unlock(&events->lock);
    return overflowed;
}

void ssh_events_stop(ssh_events *events)
{
    pthread_mutex_lock(&events->lock);
    clear(events);
    events->terminal = true;
    pam_reply *waiter = events->waiter;
    events->waiter = NULL;
    notify(events);
    pthread_mutex_unlock(&events->lock);
    if (waiter)
        pam_reply_failure(waiter, "ssh: session stopped");
}

size_t ssh_events_data_bytes(ssh_events *events)
{
    pthread_mutex_lock(&events->lock);
    size_t bytes = events->data_bytes;
    pthread_mutex_unlock(&events->lock);
    return bytes;
}

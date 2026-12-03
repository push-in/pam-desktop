/* ASSUMED implementations (see pd_modules_assumed.h): copies of stage 5b's
 * inbox and replies (runtime.c, runtime_modules.c) and stage 5e's
 * `pd_system_locale` (input_format.c), so that the stage 5h modules build
 * and their tests run before those stages merge. Delete at merge time. */
#include "pd_modules_assumed.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_thread.h"
#include "pd_wiremap.h"

pd_inbound *pd_inbound_new(pd_inbound_kind kind) {
    pd_inbound *item = pd_xcalloc(1, sizeof *item);
    item->kind = kind;
    return item;
}

void pd_inbound_free(pd_inbound *item) {
    if (!item) {
        return;
    }
    free(item->payload);
    free(item);
}

void pd_inbound_list_free(pd_inbound *list) {
    while (list) {
        pd_inbound *next = list->next;
        pd_inbound_free(list);
        list = next;
    }
}

struct pd_inbox {
    pd_mutex lock;
    pd_inbound *head;
    pd_inbound **tail;
    atomic_bool wake_pending;
    atomic_size_t references;
    pam_desktop_waker waker;
    void *waker_context;
};

pd_inbox *pd_inbox_new(pam_desktop_waker waker, void *waker_context) {
    pd_inbox *inbox = pd_xcalloc(1, sizeof *inbox);
    pd_mutex_init(&inbox->lock);
    inbox->tail = &inbox->head;
    atomic_init(&inbox->wake_pending, false);
    atomic_init(&inbox->references, 1);
    inbox->waker = waker;
    inbox->waker_context = waker_context;
    return inbox;
}

pd_inbox *pd_inbox_retain(pd_inbox *inbox) {
    atomic_fetch_add_explicit(&inbox->references, 1, memory_order_relaxed);
    return inbox;
}

void pd_inbox_release(pd_inbox *inbox) {
    if (!inbox || atomic_fetch_sub_explicit(&inbox->references, 1, memory_order_acq_rel) != 1) {
        return;
    }
    pd_inbound_list_free(inbox->head);
    pd_mutex_destroy(&inbox->lock);
    free(inbox);
}

void pd_inbox_post(pd_inbox *inbox, pd_inbound *item) {
    item->next = NULL;
    pd_mutex_lock(&inbox->lock);
    *inbox->tail = item;
    inbox->tail = &item->next;
    pd_mutex_unlock(&inbox->lock);
    if (!atomic_exchange_explicit(&inbox->wake_pending, true, memory_order_acq_rel) && inbox->waker) {
        inbox->waker(inbox->waker_context);
    }
}

pd_inbound *pd_inbox_take(pd_inbox *inbox) {
    atomic_store_explicit(&inbox->wake_pending, false, memory_order_release);
    pd_mutex_lock(&inbox->lock);
    pd_inbound *items = inbox->head;
    inbox->head = NULL;
    inbox->tail = &inbox->head;
    pd_mutex_unlock(&inbox->lock);
    return items;
}

pd_reply pd_reply_new(pd_inbox *inbox, uint64_t generation, uint64_t request) {
    pd_reply reply = {pd_inbox_retain(inbox), generation, request};
    return reply;
}

void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len) {
    pd_inbound *item = pd_inbound_new(PD_INBOUND_MODULE_RESULT);
    item->generation = reply.generation;
    item->request = reply.request;
    item->status = status;
    item->payload = pd_xmalloc(len ? len : 1);
    if (len) {
        memcpy(item->payload, payload, len);
    }
    item->payload_len = len;
    pd_inbox_post(reply.inbox, item);
    pd_inbox_release(reply.inbox);
}

void pd_reply_done(pd_reply reply) { pd_reply_send(reply, PD_MODULE_SUCCESS, NULL, 0); }

void pd_reply_map(pd_reply reply, const struct pd_wiremap *map) {
    size_t len = 0;
    uint8_t *payload = pd_wiremap_encode(map, &len);
    pd_reply_send(reply, PD_MODULE_SUCCESS, payload, len);
    free(payload);
}

void pd_reply_failure(pd_reply reply, const char *message) {
    pd_reply_send(reply, PD_MODULE_FAILURE, (const uint8_t *)message, strlen(message));
}

void pd_reply_failuref(pd_reply reply, const char *format, ...) {
    va_list args;
    va_start(args, format);
    char *message = NULL;
    if (vasprintf(&message, format, args) < 0) {
        message = NULL;
    }
    va_end(args);
    pd_reply_failure(reply, message ? message : "");
    free(message);
}

void pd_reply_drop(pd_reply reply) { pd_inbox_release(reply.inbox); }

pd_string pd_system_locale(void) {
    static const char *const names[] = {"LC_ALL", "LC_NUMERIC", "LANG"};
    pd_string out = {0};
    for (size_t i = 0; i < 3; i++) {
        const char *value = getenv(names[i]);
        /* `std::env::var` fails on values that are not UTF-8. */
        if (!value || !pd_utf8_valid(value, strlen(value))) {
            continue;
        }
        if (value[0] != 0 && strcmp(value, "C") != 0 && strcmp(value, "POSIX") != 0) {
            pd_string_push(&out, value, strlen(value));
            return out;
        }
    }
    pd_string_push(&out, "en-US", 5);
    return out;
}

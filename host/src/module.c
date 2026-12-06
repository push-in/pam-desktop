#define _GNU_SOURCE
#include "module_assumed.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- replies ---------------------------------------------------------------- */

void pam_reply_success(pam_reply *reply, const void *payload, size_t length) {
    reply->send(reply, PAM_MODULE_SUCCESS, payload, length);
}

void pam_reply_done(pam_reply *reply) { reply->send(reply, PAM_MODULE_SUCCESS, NULL, 0); }

void pam_reply_map(pam_reply *reply, const pam_wiremap *map) {
    pam_buf encoded = {0};
    pam_wiremap_encode(map, &encoded);
    reply->send(reply, PAM_MODULE_SUCCESS, encoded.data, encoded.length);
    pam_buf_free(&encoded);
}

void pam_reply_failure(pam_reply *reply, const char *message) {
    reply->send(reply, PAM_MODULE_FAILURE, (const uint8_t *)message, strlen(message));
}

void pam_reply_failure_owned(pam_reply *reply, char *message) {
    pam_reply_failure(reply, message);
    free(message);
}

void pam_reply_drop(pam_reply *reply) { reply->drop(reply); }

/* Waits are timed on the monotonic clock where condition variables can use
 * it (Linux); macOS has no pthread_condattr_setclock and winpthreads honours
 * only the real-time clock, so there both sides use CLOCK_REALTIME. */
#ifdef __linux__
#define WAIT_CLOCK CLOCK_MONOTONIC
#else
#define WAIT_CLOCK CLOCK_REALTIME
#endif

static void deadline_after(struct timespec *deadline, uint64_t milliseconds) {
    clock_gettime(WAIT_CLOCK, deadline);
    deadline->tv_sec += (time_t)(milliseconds / 1000);
    deadline->tv_nsec += (long)(milliseconds % 1000) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
}

static void monotonic_condition(pthread_cond_t *condition) {
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
#ifdef __linux__
    pthread_condattr_setclock(&attributes, WAIT_CLOCK);
#endif
    pthread_cond_init(condition, &attributes);
    pthread_condattr_destroy(&attributes);
}

/* ---- serial worker ------------------------------------------------------------- */

typedef struct job {
    pam_job_fn run;
    pam_job_fn release;
    void *data;
    struct job *next;
} job;

struct pam_serial_worker {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    job *head, *tail;
    bool running; /* a thread exists */
    bool closed;  /* the owner freed the worker */
    int references;
    uint64_t idle_ms;
    char name[16];
};

static void worker_release(pam_serial_worker *worker) {
    pthread_mutex_lock(&worker->lock);
    bool last = --worker->references == 0;
    pthread_mutex_unlock(&worker->lock);
    if (!last) return;
    pthread_mutex_destroy(&worker->lock);
    pthread_cond_destroy(&worker->wake);
    free(worker);
}

static void *worker_main(void *argument) {
    pam_serial_worker *worker = argument;
#ifdef __linux__
    pthread_setname_np(pthread_self(), worker->name);
#endif
    pthread_mutex_lock(&worker->lock);
    for (;;) {
        if (worker->head) {
            job *next = worker->head;
            worker->head = next->next;
            if (!worker->head) worker->tail = NULL;
            pthread_mutex_unlock(&worker->lock);
            next->run(next->data);
            if (next->release) next->release(next->data);
            free(next);
            pthread_mutex_lock(&worker->lock);
            continue;
        }
        if (worker->closed) break;
        struct timespec deadline;
        deadline_after(&deadline, worker->idle_ms);
        int waited = 0;
        while (!worker->head && !worker->closed && waited != ETIMEDOUT) {
            waited = pthread_cond_timedwait(&worker->wake, &worker->lock, &deadline);
        }
        if (!worker->head && !worker->closed) break; /* idle: the thread goes */
    }
    worker->running = false;
    pthread_mutex_unlock(&worker->lock);
    worker_release(worker);
    return NULL;
}

pam_serial_worker *pam_serial_worker_new(const char *name) {
    pam_serial_worker *worker = pam_xcalloc(1, sizeof *worker);
    pthread_mutex_init(&worker->lock, NULL);
    monotonic_condition(&worker->wake);
    worker->references = 1;
    worker->idle_ms = 30000;
    snprintf(worker->name, sizeof worker->name, "%s", name);
    return worker;
}

void pam_serial_worker_set_idle_ms(pam_serial_worker *worker, uint64_t milliseconds) {
    pthread_mutex_lock(&worker->lock);
    worker->idle_ms = milliseconds;
    pthread_mutex_unlock(&worker->lock);
}

void pam_serial_worker_run(pam_serial_worker *worker, pam_job_fn run, void *data, pam_job_fn release) {
    job *item = pam_xcalloc(1, sizeof *item);
    item->run = run;
    item->release = release;
    item->data = data;
    pthread_mutex_lock(&worker->lock);
    if (worker->tail) worker->tail->next = item;
    else worker->head = item;
    worker->tail = item;
    if (worker->running) {
        pthread_cond_signal(&worker->wake);
        pthread_mutex_unlock(&worker->lock);
        return;
    }
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    worker->references++;
    worker->running = true;
    if (pthread_create(&thread, &attributes, worker_main, worker) != 0) {
        /* Like Rust: a job that cannot get a thread is dropped. */
        worker->running = false;
        worker->references--;
        worker->head = worker->tail = NULL;
        pthread_mutex_unlock(&worker->lock);
        if (item->release) item->release(item->data);
        free(item);
    } else {
        pthread_mutex_unlock(&worker->lock);
    }
    pthread_attr_destroy(&attributes);
}

void pam_serial_worker_free(pam_serial_worker *worker) {
    if (!worker) return;
    pthread_mutex_lock(&worker->lock);
    worker->closed = true;
    pthread_cond_signal(&worker->wake);
    bool running = worker->running;
    job *orphans = running ? NULL : worker->head;
    if (!running) worker->head = worker->tail = NULL;
    pthread_mutex_unlock(&worker->lock);
    while (orphans) {
        job *next = orphans->next;
        if (orphans->release) orphans->release(orphans->data);
        free(orphans);
        orphans = next;
    }
    worker_release(worker);
}

/* ---- watch channel ------------------------------------------------------------ */

struct pam_watch_channel {
    pthread_mutex_t lock;
    pam_buf queue[PAM_WATCH_CAPACITY];
    size_t queued;
    pam_reply *waiter;
    bool finished, closed;
    int references;
};

pam_watch_channel *pam_watch_new(void) {
    pam_watch_channel *channel = pam_xcalloc(1, sizeof *channel);
    pthread_mutex_init(&channel->lock, NULL);
    channel->references = 1;
    return channel;
}

pam_watch_channel *pam_watch_retain(pam_watch_channel *channel) {
    pthread_mutex_lock(&channel->lock);
    channel->references++;
    pthread_mutex_unlock(&channel->lock);
    return channel;
}

void pam_watch_release(pam_watch_channel *channel) {
    pthread_mutex_lock(&channel->lock);
    bool last = --channel->references == 0;
    pthread_mutex_unlock(&channel->lock);
    if (!last) return;
    for (size_t index = 0; index < channel->queued; index++) pam_buf_free(&channel->queue[index]);
    /* Dropped while parked: the reader is never answered (as in Rust). */
    if (channel->waiter) pam_reply_drop(channel->waiter);
    pthread_mutex_destroy(&channel->lock);
    free(channel);
}

static void publish(pam_watch_channel *channel, pam_buf value, bool terminal) {
    pthread_mutex_lock(&channel->lock);
    if (channel->closed || channel->finished) {
        pthread_mutex_unlock(&channel->lock);
        pam_buf_free(&value);
        return;
    }
    channel->finished = terminal;
    pam_reply *waiter = channel->waiter;
    if (waiter) {
        channel->waiter = NULL;
        channel->closed = terminal;
        pthread_mutex_unlock(&channel->lock);
        pam_reply_success(waiter, value.data, value.length);
        pam_buf_free(&value);
        return;
    }
    if (channel->queued >= PAM_WATCH_CAPACITY) {
        pam_buf_free(&channel->queue[0]);
        memmove(&channel->queue[0], &channel->queue[1], (PAM_WATCH_CAPACITY - 1) * sizeof channel->queue[0]);
        channel->queued--;
    }
    channel->queue[channel->queued++] = value;
    pthread_mutex_unlock(&channel->lock);
}

void pam_watch_offer(pam_watch_channel *channel, pam_buf value) { publish(channel, value, false); }

void pam_watch_finish(pam_watch_channel *channel, pam_buf value) { publish(channel, value, true); }

void pam_watch_next_reply(pam_watch_channel *channel, pam_reply *reply) {
    pthread_mutex_lock(&channel->lock);
    if (channel->closed) {
        pthread_mutex_unlock(&channel->lock);
        pam_reply_failure(reply, PAM_WATCH_CLOSED);
        return;
    }
    if (channel->queued) {
        pam_buf value = channel->queue[0];
        memmove(&channel->queue[0], &channel->queue[1], (PAM_WATCH_CAPACITY - 1) * sizeof channel->queue[0]);
        channel->queued--;
        if (channel->finished && channel->queued == 0) channel->closed = true;
        pthread_mutex_unlock(&channel->lock);
        pam_reply_success(reply, value.data, value.length);
        pam_buf_free(&value);
        return;
    }
    if (channel->waiter) {
        pthread_mutex_unlock(&channel->lock);
        pam_reply_failure(reply, PAM_WATCH_PENDING_READ);
        return;
    }
    channel->waiter = reply;
    pthread_mutex_unlock(&channel->lock);
}

void pam_watch_close(pam_watch_channel *channel) {
    pthread_mutex_lock(&channel->lock);
    if (channel->closed) {
        pthread_mutex_unlock(&channel->lock);
        return;
    }
    channel->closed = true;
    for (size_t index = 0; index < channel->queued; index++) pam_buf_free(&channel->queue[index]);
    channel->queued = 0;
    pam_reply *waiter = channel->waiter;
    channel->waiter = NULL;
    pthread_mutex_unlock(&channel->lock);
    if (waiter) pam_reply_failure(waiter, PAM_WATCH_STOPPED);
}

bool pam_watch_is_closed(pam_watch_channel *channel) {
    pthread_mutex_lock(&channel->lock);
    bool closed = channel->closed;
    pthread_mutex_unlock(&channel->lock);
    return closed;
}

/* ---- reply box ------------------------------------------------------------------ */

struct pam_reply_box {
    pam_reply reply; /* first: the reply is the box */
    pthread_mutex_t lock;
    pthread_cond_t answered;
    bool done, dropped;
    uint8_t status;
    pam_buf payload;
    int references;
};

static void box_release(pam_reply_box *box) {
    pthread_mutex_lock(&box->lock);
    bool last = --box->references == 0;
    pthread_mutex_unlock(&box->lock);
    if (!last) return;
    pam_buf_free(&box->payload);
    pthread_mutex_destroy(&box->lock);
    pthread_cond_destroy(&box->answered);
    free(box);
}

static void box_send(pam_reply *reply, uint8_t status, const uint8_t *payload, size_t length) {
    pam_reply_box *box = (pam_reply_box *)reply;
    pthread_mutex_lock(&box->lock);
    box->done = true;
    box->status = status;
    pam_buf_append(&box->payload, payload, length);
    pthread_cond_broadcast(&box->answered);
    pthread_mutex_unlock(&box->lock);
    box_release(box);
}

static void box_drop(pam_reply *reply) {
    pam_reply_box *box = (pam_reply_box *)reply;
    pthread_mutex_lock(&box->lock);
    box->dropped = true;
    pthread_cond_broadcast(&box->answered);
    pthread_mutex_unlock(&box->lock);
    box_release(box);
}

pam_reply_box *pam_reply_box_new(void) {
    pam_reply_box *box = pam_xcalloc(1, sizeof *box);
    box->reply.send = box_send;
    box->reply.drop = box_drop;
    pthread_mutex_init(&box->lock, NULL);
    monotonic_condition(&box->answered);
    box->references = 2; /* the caller and the reply */
    return box;
}

pam_reply *pam_reply_box_reply(pam_reply_box *box) { return &box->reply; }

bool pam_reply_box_wait(pam_reply_box *box, uint64_t timeout_ms, uint8_t *status, pam_buf *payload) {
    struct timespec deadline;
    deadline_after(&deadline, timeout_ms);
    pthread_mutex_lock(&box->lock);
    int waited = 0;
    while (!box->done && !box->dropped && waited != ETIMEDOUT) {
        waited = pthread_cond_timedwait(&box->answered, &box->lock, &deadline);
    }
    bool done = box->done;
    if (done) {
        if (status) *status = box->status;
        if (payload) pam_buf_append(payload, box->payload.data, box->payload.length);
    }
    pthread_mutex_unlock(&box->lock);
    return done;
}

bool pam_reply_box_ready(pam_reply_box *box) {
    pthread_mutex_lock(&box->lock);
    bool done = box->done;
    pthread_mutex_unlock(&box->lock);
    return done;
}

void pam_reply_box_free(pam_reply_box *box) { box_release(box); }

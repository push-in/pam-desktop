/* Stand-in for the module Reply of stage 5h/7 (see assumed/pam_module_assumed.h):
 * Reply::channel() only, as the module tests of the Rust code use it. */
#include "pam_standin.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif

struct pam_reply_receiver {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    int references; /* receiver + reply */
    bool answered, dropped;
    uint8_t status;
    uint8_t *payload;
    size_t length;
};

struct pam_reply {
    pam_reply_receiver *receiver;
};

static void release(pam_reply_receiver *r)
{
    pthread_mutex_lock(&r->lock);
    int left = --r->references;
    pthread_mutex_unlock(&r->lock);
    if (left == 0) {
        pthread_mutex_destroy(&r->lock);
        pthread_cond_destroy(&r->ready);
        free(r->payload);
        free(r);
    }
}

pam_reply *pam_reply_channel(pam_reply_receiver **receiver)
{
    pam_reply_receiver *r = calloc(1, sizeof(*r));
    pam_reply *reply = calloc(1, sizeof(*reply));
    if (!r || !reply) {
        free(r);
        free(reply);
        return NULL;
    }
    pthread_mutex_init(&r->lock, NULL);
    pthread_cond_init(&r->ready, NULL);
    r->references = 2;
    reply->receiver = r;
    *receiver = r;
    return reply;
}

static void deliver(pam_reply *reply, uint8_t status, const uint8_t *payload, size_t length, bool dropped)
{
    if (!reply)
        return;
    pam_reply_receiver *r = reply->receiver;
    free(reply);
    uint8_t *copy = malloc(length + 1);
    if (copy) {
        if (length)
            memcpy(copy, payload, length);
        copy[length] = 0;
    }
    pthread_mutex_lock(&r->lock);
    r->answered = !dropped;
    r->dropped = dropped;
    r->status = status;
    r->payload = copy;
    r->length = copy ? length : 0;
    pthread_cond_broadcast(&r->ready);
    pthread_mutex_unlock(&r->lock);
    release(r);
}

void pam_reply_success(pam_reply *reply, const uint8_t *payload, size_t length)
{
    deliver(reply, PAM_MODULE_SUCCESS, payload, length, false);
}

void pam_reply_done(pam_reply *reply) { deliver(reply, PAM_MODULE_SUCCESS, NULL, 0, false); }

void pam_reply_map(pam_reply *reply, const pam_wiremap *map)
{
    size_t length = 0;
    uint8_t *bytes = pam_wiremap_encode(map, &length);
    if (!bytes) {
        deliver(reply, PAM_MODULE_FAILURE, (const uint8_t *)"out of memory", 13, false);
        return;
    }
    deliver(reply, PAM_MODULE_SUCCESS, bytes, length, false);
    free(bytes);
}

void pam_reply_failure(pam_reply *reply, const char *message)
{
    deliver(reply, PAM_MODULE_FAILURE, (const uint8_t *)message, strlen(message), false);
}

void pam_reply_drop(pam_reply *reply) { deliver(reply, 0, NULL, 0, true); }

bool pam_reply_receiver_wait(pam_reply_receiver *r, int timeout_ms, uint8_t *status,
                             uint8_t **payload, size_t *length, bool *dropped)
{
    /* The deadline on the monotonic clock, waited for in short realtime
     * steps: macOS and winpthreads have no pthread_condattr_setclock. */
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int64_t deadline = (int64_t)start.tv_sec * 1000 + start.tv_nsec / 1000000 + timeout_ms;
    pthread_mutex_lock(&r->lock);
    while (!r->answered && !r->dropped) {
        if (timeout_ms < 0) {
            pthread_cond_wait(&r->ready, &r->lock);
            continue;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t left = deadline - ((int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
        if (left <= 0)
            break;
        int64_t step = left > 100 ? 100 : left;
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += (long)(step % 1000) * 1000000L;
        until.tv_sec += (time_t)(step / 1000) + until.tv_nsec / 1000000000L;
        until.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&r->ready, &r->lock, &until);
    }
    bool answered = r->answered;
    if (dropped)
        *dropped = r->dropped;
    if (answered) {
        *status = r->status;
        *payload = r->payload;
        *length = r->length;
        r->payload = NULL;
        r->answered = false;
        r->dropped = true; /* consumed: a second wait sees "dropped" */
    }
    pthread_mutex_unlock(&r->lock);
    return answered;
}

void pam_reply_receiver_free(pam_reply_receiver *r)
{
    if (r)
        release(r);
}

pam_wiremap *pam_request_map(const uint8_t *payload, size_t length, const char **error)
{
    if (length == 0) {
        pam_wiremap *map = pam_wiremap_new();
        if (!map)
            *error = "out of memory";
        return map;
    }
    return pam_wiremap_decode(payload, length, error);
}

static unsigned long long unique;

void pam_uuid(char out[37])
{
    uint8_t bytes[16];
    bool random = false;
#if defined(__linux__)
    random = getrandom(bytes, sizeof(bytes), 0) == (ssize_t)sizeof(bytes);
#elif defined(__APPLE__)
    arc4random_buf(bytes, sizeof(bytes));
    random = true;
#endif
    if (!random) {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        uint64_t nanos = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
        uint32_t pid = (uint32_t)getpid();
        uint32_t count = (uint32_t)__atomic_fetch_add(&unique, 1, __ATOMIC_RELAXED);
        for (int i = 0; i < 8; i++)
            bytes[i] = (uint8_t)(nanos >> (8 * i));
        for (int i = 0; i < 4; i++) {
            bytes[8 + i] = (uint8_t)(pid >> (8 * i));
            bytes[12 + i] = (uint8_t)(count >> (8 * i));
        }
    }
    bytes[6] = (uint8_t)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (uint8_t)((bytes[8] & 0x3f) | 0x80);
    static const char digits[] = "0123456789abcdef";
    size_t at = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[at++] = '-';
        out[at++] = digits[bytes[i] >> 4];
        out[at++] = digits[bytes[i] & 15];
    }
    out[at] = 0;
}

/* What the core modules share (see pd_module_support.h). */
#include "pd_module_support.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "pd_thread.h"

#if defined(_WIN32)
#include <bcrypt.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif
#endif

#define IDLE_EXIT_MS 30000u

/* ---- requests ------------------------------------------------------------------ */

bool pd_request_map(const uint8_t *payload, size_t len, pd_wiremap *out, const char **error) {
    memset(out, 0, sizeof *out);
    if (len == 0) {
        return true;
    }
    pd_wiremap_error status = pd_wiremap_decode(payload, len, out);
    if (status != PD_WIREMAP_OK) {
        *error = pd_wiremap_error_text(status);
        return false;
    }
    return true;
}

bool pd_required_text(const pd_wiremap *request, const char *key, pd_str *out, char **error) {
    if (pd_wiremap_text(request, key, out)) {
        return true;
    }
    pd_string message = {0};
    pd_string_push(&message, "Missing text field ", 19);
    pd_string_push(&message, key, strlen(key));
    *error = pd_string_finish(&message);
    return false;
}

/* ---- WorkerPool ------------------------------------------------------------------ */

typedef struct pool_job {
    uint8_t priority;
    uint64_t sequence;
    pd_job_fn run;
    void *data;
} pool_job;

typedef struct pool_shared {
    pd_mutex lock;
    pd_cond wake;
    pool_job *heap; /* binary max-heap: higher priority, then lower sequence */
    size_t len, cap;
    size_t idle, threads;
    uint64_t sequence;
    bool closed;
    size_t references;
    size_t limit;
    uint64_t idle_ms;
    char name[32];
} pool_shared;

struct pd_worker_pool {
    pool_shared *shared;
};

static bool job_before(const pool_job *a, const pool_job *b) {
    return a->priority != b->priority ? a->priority > b->priority : a->sequence < b->sequence;
}

static void heap_push(pool_shared *s, pool_job job) {
    PD_VEC_PUSH(s->heap, s->len, s->cap, job);
    size_t at = s->len - 1;
    while (at > 0) {
        size_t parent = (at - 1) / 2;
        if (!job_before(&s->heap[at], &s->heap[parent])) {
            break;
        }
        pool_job swap = s->heap[at];
        s->heap[at] = s->heap[parent];
        s->heap[parent] = swap;
        at = parent;
    }
}

static pool_job heap_pop(pool_shared *s) {
    pool_job top = s->heap[0];
    s->heap[0] = s->heap[--s->len];
    size_t at = 0;
    for (;;) {
        size_t left = at * 2 + 1, right = left + 1, best = at;
        if (left < s->len && job_before(&s->heap[left], &s->heap[best])) {
            best = left;
        }
        if (right < s->len && job_before(&s->heap[right], &s->heap[best])) {
            best = right;
        }
        if (best == at) {
            break;
        }
        pool_job swap = s->heap[at];
        s->heap[at] = s->heap[best];
        s->heap[best] = swap;
        at = best;
    }
    return top;
}

/* Called with the lock held; true when the shared state must be freed. */
static bool pool_unref(pool_shared *s) { return --s->references == 0; }

static void pool_destroy(pool_shared *s) {
    pd_mutex_destroy(&s->lock);
    pd_cond_destroy(&s->wake);
    free(s->heap);
    free(s);
}

/* The loop of one pool thread: run jobs until the pool closes or no work
 * arrives for a while. The thread leaves the count of live threads under the
 * lock it used to decide to stop. */
static void pool_work(void *argument) {
    pool_shared *s = argument;
    for (;;) {
        pd_mutex_lock(&s->lock);
        pool_job job;
        for (;;) {
            if (s->closed) {
                s->threads = s->threads ? s->threads - 1 : 0;
                bool last = pool_unref(s);
                pd_mutex_unlock(&s->lock);
                if (last) {
                    pool_destroy(s);
                }
                return;
            }
            if (s->len > 0) {
                job = heap_pop(s);
                break;
            }
            s->idle++;
            bool woken = pd_cond_wait_ms(&s->wake, &s->lock, s->idle_ms);
            s->idle = s->idle ? s->idle - 1 : 0;
            if (!woken && s->len == 0) {
                s->threads = s->threads ? s->threads - 1 : 0;
                bool last = pool_unref(s);
                pd_mutex_unlock(&s->lock);
                if (last) {
                    pool_destroy(s);
                }
                return;
            }
        }
        pd_mutex_unlock(&s->lock);
        job.run(job.data, false);
    }
}

pd_worker_pool *pd_worker_pool_new(const char *name, size_t limit) {
    pool_shared *s = pd_xcalloc(1, sizeof *s);
    pd_mutex_init(&s->lock);
    pd_cond_init(&s->wake);
    s->references = 1;
    s->limit = limit ? limit : 1;
    s->idle_ms = IDLE_EXIT_MS;
    snprintf(s->name, sizeof s->name, "%s", name);
    pd_worker_pool *pool = pd_xcalloc(1, sizeof *pool);
    pool->shared = s;
    return pool;
}

void pd_worker_pool_set_idle_ms(pd_worker_pool *pool, uint64_t milliseconds) {
    pd_mutex_lock(&pool->shared->lock);
    pool->shared->idle_ms = milliseconds;
    pd_mutex_unlock(&pool->shared->lock);
}

size_t pd_worker_pool_threads(pd_worker_pool *pool) {
    pd_mutex_lock(&pool->shared->lock);
    size_t threads = pool->shared->threads;
    pd_mutex_unlock(&pool->shared->lock);
    return threads;
}

void pd_worker_pool_run(pd_worker_pool *pool, pd_job_fn job, void *data) {
    pd_worker_pool_run_with_priority(pool, 0, job, data);
}

void pd_worker_pool_run_with_priority(pd_worker_pool *pool, uint8_t priority, pd_job_fn job, void *data) {
    pool_shared *s = pool->shared;
    pd_mutex_lock(&s->lock);
    if (s->closed) {
        pd_mutex_unlock(&s->lock);
        job(data, true);
        return;
    }
    s->sequence++;
    pool_job item = {priority, s->sequence, job, data};
    heap_push(s, item);
    if (s->len > s->idle && s->threads < s->limit) {
        s->references++;
        if (pd_thread_spawn(s->name, pool_work, s)) {
            s->threads++;
            pd_mutex_unlock(&s->lock);
            return;
        }
        s->references--;
    }
    pd_mutex_unlock(&s->lock);
    pd_cond_signal(&s->wake);
}

void pd_worker_pool_free(pd_worker_pool *pool) {
    if (!pool) {
        return;
    }
    pool_shared *s = pool->shared;
    free(pool);
    pd_mutex_lock(&s->lock);
    s->closed = true;
    pool_job *queued = s->heap;
    size_t count = s->len;
    s->heap = NULL;
    s->len = s->cap = 0;
    bool last = pool_unref(s);
    pd_mutex_unlock(&s->lock);
    pd_cond_broadcast(&s->wake);
    for (size_t i = 0; i < count; i++) {
        queued[i].run(queued[i].data, true);
    }
    free(queued);
    if (last) {
        pool_destroy(s);
    }
}

/* ---- SerialWorker ---------------------------------------------------------------- */

typedef struct serial_job {
    pd_job_fn run;
    void *data;
    struct serial_job *next;
} serial_job;

struct pd_serial_worker {
    pd_mutex lock;
    pd_cond wake;
    serial_job *head, *tail;
    bool running; /* a thread exists */
    bool owned;   /* the module still holds the worker */
    size_t references;
    uint64_t idle_ms;
    char name[32];
};

static void serial_destroy(pd_serial_worker *w) {
    pd_mutex_destroy(&w->lock);
    pd_cond_destroy(&w->wake);
    free(w);
}

static void serial_work(void *argument) {
    pd_serial_worker *w = argument;
    pd_mutex_lock(&w->lock);
    for (;;) {
        if (w->head) {
            serial_job *job = w->head;
            w->head = job->next;
            if (!w->head) {
                w->tail = NULL;
            }
            pd_mutex_unlock(&w->lock);
            job->run(job->data, false);
            free(job);
            pd_mutex_lock(&w->lock);
            continue;
        }
        if (!w->owned) {
            break;
        }
        uint64_t start = pd_monotonic_ms();
        while (!w->head && w->owned) {
            uint64_t waited = pd_monotonic_ms() - start;
            if (waited >= w->idle_ms) {
                break;
            }
            pd_cond_wait_ms(&w->wake, &w->lock, w->idle_ms - waited);
        }
        if (!w->head) {
            break;
        }
    }
    w->running = false;
    bool last = --w->references == 0;
    pd_mutex_unlock(&w->lock);
    if (last) {
        serial_destroy(w);
    }
}

pd_serial_worker *pd_serial_worker_new(const char *name) {
    pd_serial_worker *w = pd_xcalloc(1, sizeof *w);
    pd_mutex_init(&w->lock);
    pd_cond_init(&w->wake);
    w->owned = true;
    w->references = 1;
    w->idle_ms = IDLE_EXIT_MS;
    snprintf(w->name, sizeof w->name, "%s", name);
    return w;
}

void pd_serial_worker_set_idle_ms(pd_serial_worker *worker, uint64_t milliseconds) {
    pd_mutex_lock(&worker->lock);
    worker->idle_ms = milliseconds;
    pd_mutex_unlock(&worker->lock);
}

bool pd_serial_worker_running(pd_serial_worker *worker) {
    pd_mutex_lock(&worker->lock);
    bool running = worker->running;
    pd_mutex_unlock(&worker->lock);
    return running;
}

void pd_serial_worker_run(pd_serial_worker *w, pd_job_fn run, void *data) {
    serial_job *job = pd_xcalloc(1, sizeof *job);
    job->run = run;
    job->data = data;
    pd_mutex_lock(&w->lock);
    if (w->tail) {
        w->tail->next = job;
    } else {
        w->head = job;
    }
    w->tail = job;
    if (w->running) {
        pd_mutex_unlock(&w->lock);
        pd_cond_signal(&w->wake);
        return;
    }
    w->references++;
    if (pd_thread_spawn(w->name, serial_work, w)) {
        w->running = true;
        pd_mutex_unlock(&w->lock);
        return;
    }
    /* No thread: the queued jobs are dropped with the channel that failed. */
    w->references--;
    serial_job *dropped = w->head;
    w->head = w->tail = NULL;
    pd_mutex_unlock(&w->lock);
    while (dropped) {
        serial_job *next = dropped->next;
        dropped->run(dropped->data, true);
        free(dropped);
        dropped = next;
    }
}

void pd_serial_worker_free(pd_serial_worker *w) {
    if (!w) {
        return;
    }
    pd_mutex_lock(&w->lock);
    w->owned = false;
    bool last = --w->references == 0;
    serial_job *orphans = NULL;
    if (last) {
        orphans = w->head; /* no thread: nothing will run them */
        w->head = w->tail = NULL;
    }
    pd_mutex_unlock(&w->lock);
    pd_cond_signal(&w->wake);
    while (orphans) {
        serial_job *next = orphans->next;
        orphans->run(orphans->data, true);
        free(orphans);
        orphans = next;
    }
    if (last) {
        serial_destroy(w);
    }
}

/* ---- WatchChannel ------------------------------------------------------------------ */

typedef struct watch_value {
    uint8_t *data;
    size_t len;
} watch_value;

struct pd_watch_channel {
    pd_mutex lock;
    watch_value queue[PD_WATCH_CAPACITY];
    size_t head, count;
    bool has_waiter;
    pd_watch_reader waiter;
    bool finished;
    bool closed;
    size_t references;
};

pd_watch_channel *pd_watch_new(void) {
    pd_watch_channel *c = pd_xcalloc(1, sizeof *c);
    pd_mutex_init(&c->lock);
    c->references = 1;
    return c;
}

pd_watch_channel *pd_watch_retain(pd_watch_channel *channel) {
    pd_mutex_lock(&channel->lock);
    channel->references++;
    pd_mutex_unlock(&channel->lock);
    return channel;
}

static void watch_clear(pd_watch_channel *c) {
    while (c->count > 0) {
        free(c->queue[c->head].data);
        c->head = (c->head + 1) % PD_WATCH_CAPACITY;
        c->count--;
    }
    c->head = 0;
}

void pd_watch_release(pd_watch_channel *channel) {
    if (!channel) {
        return;
    }
    pd_mutex_lock(&channel->lock);
    bool last = --channel->references == 0;
    pd_mutex_unlock(&channel->lock);
    if (!last) {
        return;
    }
    watch_clear(channel);
    if (channel->has_waiter && channel->waiter.discard) {
        channel->waiter.discard(channel->waiter.context);
    }
    pd_mutex_destroy(&channel->lock);
    free(channel);
}

static void watch_publish(pd_watch_channel *c, const uint8_t *value, size_t len, bool terminal) {
    pd_mutex_lock(&c->lock);
    if (c->closed || c->finished) {
        pd_mutex_unlock(&c->lock);
        return;
    }
    c->finished = terminal;
    if (c->has_waiter) {
        /* Delivered now: a terminal value leaves nothing to read. */
        c->closed = terminal;
        pd_watch_reader waiter = c->waiter;
        c->has_waiter = false;
        pd_mutex_unlock(&c->lock);
        waiter.answer(waiter.context, value ? value : (const uint8_t *)"", len, NULL);
        return;
    }
    if (c->count >= PD_WATCH_CAPACITY) {
        free(c->queue[c->head].data);
        c->head = (c->head + 1) % PD_WATCH_CAPACITY;
        c->count--;
    }
    watch_value copy = {pd_xmalloc(len ? len : 1), len};
    if (len) {
        memcpy(copy.data, value, len);
    }
    c->queue[(c->head + c->count) % PD_WATCH_CAPACITY] = copy;
    c->count++;
    pd_mutex_unlock(&c->lock);
}

void pd_watch_offer(pd_watch_channel *channel, const uint8_t *value, size_t len) {
    watch_publish(channel, value, len, false);
}

void pd_watch_finish(pd_watch_channel *channel, const uint8_t *value, size_t len) {
    watch_publish(channel, value, len, true);
}

void pd_watch_next(pd_watch_channel *c, pd_watch_reader reader) {
    pd_mutex_lock(&c->lock);
    if (c->closed) {
        pd_mutex_unlock(&c->lock);
        reader.answer(reader.context, NULL, 0, PD_WATCH_CLOSED);
        return;
    }
    if (c->count > 0) {
        watch_value value = c->queue[c->head];
        c->head = (c->head + 1) % PD_WATCH_CAPACITY;
        c->count--;
        if (c->finished && c->count == 0) {
            c->closed = true;
        }
        pd_mutex_unlock(&c->lock);
        reader.answer(reader.context, value.data, value.len, NULL);
        free(value.data);
        return;
    }
    if (c->has_waiter) {
        pd_mutex_unlock(&c->lock);
        reader.answer(reader.context, NULL, 0, PD_WATCH_PENDING_READ);
        return;
    }
    c->has_waiter = true;
    c->waiter = reader;
    pd_mutex_unlock(&c->lock);
}

void pd_watch_close(pd_watch_channel *c) {
    pd_mutex_lock(&c->lock);
    if (c->closed) {
        pd_mutex_unlock(&c->lock);
        return;
    }
    c->closed = true;
    watch_clear(c);
    bool had = c->has_waiter;
    pd_watch_reader waiter = c->waiter;
    c->has_waiter = false;
    pd_mutex_unlock(&c->lock);
    if (had) {
        waiter.answer(waiter.context, NULL, 0, PD_WATCH_STOPPED);
    }
}

bool pd_watch_is_closed(pd_watch_channel *c) {
    pd_mutex_lock(&c->lock);
    bool closed = c->closed;
    pd_mutex_unlock(&c->lock);
    return closed;
}

static void reply_answer(void *context, const uint8_t *value, size_t len, const char *error) {
    pd_reply *reply = context;
    if (error) {
        pd_reply_failure(*reply, error);
    } else {
        pd_reply_send(*reply, PD_MODULE_SUCCESS, value, len);
    }
    free(reply);
}

static void reply_discard(void *context) {
    pd_reply *reply = context;
    pd_reply_drop(*reply);
    free(reply);
}

void pd_watch_next_reply(pd_watch_channel *channel, pd_reply reply) {
    pd_reply *boxed = pd_xmalloc(sizeof *boxed);
    *boxed = reply;
    pd_watch_reader reader = {reply_answer, reply_discard, boxed};
    pd_watch_next(channel, reader);
}

/* ---- SHA-256 (FIPS 180-4) -------------------------------------------------------------- */

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 | (uint32_t)block[i * 4 + 2] << 8 |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROTR(w[i - 15], 7) ^ ROTR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROTR(w[i - 2], 17) ^ ROTR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void pd_sha256_init(pd_sha256 *hash) {
    static const uint32_t initial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(hash->state, initial, sizeof initial);
    hash->length = 0;
    hash->used = 0;
}

void pd_sha256_update(pd_sha256 *hash, const void *bytes, size_t len) {
    const uint8_t *p = bytes;
    hash->length += len;
    while (len > 0) {
        size_t take = 64 - hash->used < len ? 64 - hash->used : len;
        memcpy(hash->block + hash->used, p, take);
        hash->used += take;
        p += take;
        len -= take;
        if (hash->used == 64) {
            sha256_block(hash->state, hash->block);
            hash->used = 0;
        }
    }
}

void pd_sha256_final(pd_sha256 *hash, uint8_t digest[32]) {
    uint64_t bits = hash->length * 8;
    uint8_t pad = 0x80;
    pd_sha256_update(hash, &pad, 1);
    uint8_t zero = 0;
    while (hash->used != 56) {
        pd_sha256_update(hash, &zero, 1);
    }
    uint8_t length[8];
    for (int i = 0; i < 8; i++) {
        length[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    pd_sha256_update(hash, length, 8);
    for (int i = 0; i < 8; i++) {
        digest[i * 4] = (uint8_t)(hash->state[i] >> 24);
        digest[i * 4 + 1] = (uint8_t)(hash->state[i] >> 16);
        digest[i * 4 + 2] = (uint8_t)(hash->state[i] >> 8);
        digest[i * 4 + 3] = (uint8_t)hash->state[i];
    }
}

void pd_hex(pd_string *out, const uint8_t *bytes, size_t len) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        char pair[2] = {digits[bytes[i] >> 4], digits[bytes[i] & 15]};
        pd_string_push(out, pair, 2);
    }
}

void pd_sha256_hex(const uint8_t *bytes, size_t len, char out[65]) {
    static const char digits[] = "0123456789abcdef";
    pd_sha256 hash;
    uint8_t digest[32];
    pd_sha256_init(&hash);
    pd_sha256_update(&hash, bytes, len);
    pd_sha256_final(&hash, digest);
    for (int i = 0; i < 32; i++) {
        out[i * 2] = digits[digest[i] >> 4];
        out[i * 2 + 1] = digits[digest[i] & 15];
    }
    out[64] = 0;
}

bool pd_random_bytes(uint8_t *out, size_t len) {
#if defined(_WIN32)
    return BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__)
    arc4random_buf(out, len);
    return true;
#elif defined(__linux__)
    size_t filled = 0;
    while (filled < len) {
        ssize_t n = getrandom(out + filled, len - filled, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        filled += (size_t)n;
    }
    return true;
#else
    FILE *source = fopen("/dev/urandom", "rb");
    if (!source) {
        return false;
    }
    bool ok = fread(out, 1, len, source) == len;
    fclose(source);
    return ok;
#endif
}

static _Atomic uint64_t UNIQUE;

void pd_uuid(char out[37]) {
    uint8_t bytes[16] = {0};
    if (!pd_random_bytes(bytes, sizeof bytes)) {
#if defined(_WIN32)
        /* MSYS2's msvcrt headers have no timespec_get. */
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        uint64_t nanos = ((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) * 100u;
#else
        struct timespec now;
        timespec_get(&now, TIME_UTC);
        uint64_t nanos = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
#endif
        uint64_t count = atomic_fetch_add_explicit(&UNIQUE, 1, memory_order_relaxed);
#if defined(_WIN32)
        uint32_t pid = (uint32_t)GetCurrentProcessId();
#else
        uint32_t pid = (uint32_t)getpid();
#endif
        for (int i = 0; i < 8; i++) {
            bytes[i] = (uint8_t)(nanos >> (8 * i));
        }
        for (int i = 0; i < 4; i++) {
            bytes[8 + i] = (uint8_t)(pid >> (8 * i));
            bytes[12 + i] = (uint8_t)((uint32_t)count >> (8 * i));
        }
    }
    bytes[6] = (uint8_t)((bytes[6] & 0x0f) | 0x40);
    bytes[8] = (uint8_t)((bytes[8] & 0x3f) | 0x80);
    static const char digits[] = "0123456789abcdef";
    size_t at = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            out[at++] = '-';
        }
        out[at++] = digits[bytes[i] >> 4];
        out[at++] = digits[bytes[i] & 15];
    }
    out[at] = 0;
}

/* ---- I/O ------------------------------------------------------------------------------ */

char *pd_io_error_text(int error) {
    char detail[256];
#if defined(_WIN32)
    wchar_t wide[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)error, 0, wide,
                             256, NULL);
    while (n > 0 && (wide[n - 1] == L'\n' || wide[n - 1] == L'\r')) {
        n--;
    }
    int bytes = n ? WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, detail, sizeof detail - 1, NULL, NULL) : 0;
    if (bytes <= 0) {
        snprintf(detail, sizeof detail, "OS Error %d (FormatMessageW() returned error %lu)", error,
                 (unsigned long)GetLastError());
    } else {
        detail[bytes] = 0;
    }
    const char *text = detail;
#elif defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char *text = strerror_r(error, detail, sizeof detail);
#else
    const char *text = strerror_r(error, detail, sizeof detail) == 0 ? detail : "Unknown error";
#endif
    char buffer[320];
    snprintf(buffer, sizeof buffer, "%s (os error %d)", text, error);
    return pd_xstrndup(buffer, strlen(buffer));
}

pd_copy_status pd_copy_bounded(pd_read_fn read, void *reader, pd_write_fn write, void *writer, uint64_t limit,
                               const atomic_bool *cancel, void (*progress)(void *context, uint64_t total),
                               void *progress_context, uint64_t *copied, char **error) {
    enum { CHUNK = 64 * 1024 };
    uint8_t *buffer = pd_xmalloc(CHUNK);
    uint64_t total = 0;
    pd_copy_status status = PD_COPY_OK;
    for (;;) {
        if (cancel && atomic_load_explicit(cancel, memory_order_relaxed)) {
            status = PD_COPY_CANCELLED;
            break;
        }
        long count = read(reader, buffer, CHUNK, error);
        if (count == 0) {
            break;
        }
        if (count < 0) {
            status = PD_COPY_IO;
            break;
        }
        total += (uint64_t)count;
        if (total > limit) {
            status = PD_COPY_TOO_LARGE;
            break;
        }
        if (!write(writer, buffer, (size_t)count, error)) {
            status = PD_COPY_IO;
            break;
        }
        if (progress) {
            progress(progress_context, total);
        }
    }
    free(buffer);
    *copied = total;
    return status;
}

#if defined(_WIN32)
static wchar_t *wide_path(const char *path) {
    int count = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t *wide = pd_xmalloc(sizeof(wchar_t) * (size_t)(count > 0 ? count : 1));
    if (count <= 0 || MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, count) <= 0) {
        wide[0] = 0;
    }
    return wide;
}
#endif

static bool make_directory(const char *path) {
#if defined(_WIN32)
    wchar_t *wide = wide_path(path);
    bool ok = CreateDirectoryW(wide, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    free(wide);
    return ok;
#else
    /* Everything the core creates lives under the app's data or cache
     * directory: private to the user, whatever the umask (board #193). */
    if (mkdir(path, 0700) == 0) {
        return true;
    }
    int saved = errno;
    struct stat info;
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode)) {
        return true;
    }
    errno = saved;
    return false;
#endif
}

static bool is_separator(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

bool pd_create_dir_all(const char *path) {
    if (!*path) {
        return true;
    }
    if (make_directory(path)) {
        return true;
    }
    if (errno != ENOENT) {
        return false;
    }
    size_t len = strlen(path);
    while (len > 0 && is_separator(path[len - 1])) {
        len--;
    }
    while (len > 0 && !is_separator(path[len - 1])) {
        len--;
    }
    while (len > 1 && is_separator(path[len - 1])) {
        len--;
    }
    if (len == 0) {
        return false;
    }
    char *parent = pd_xstrndup(path, len);
    bool ok = pd_create_dir_all(parent);
    free(parent);
    return ok && make_directory(path);
}

bool pd_create_private_dir(const char *path) {
    if (!pd_create_dir_all(path)) {
        return false;
    }
#if !defined(_WIN32)
    /* A directory an older release left 0755: tighten it, but only when it
     * is the user's own (never a shared or foreign parent). Best effort: a
     * read-only file system keeps working with the old mode. */
    struct stat info;
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == geteuid() && (info.st_mode & 077) != 0) {
        (void)chmod(path, info.st_mode & 07700);
    }
#endif
    return true;
}

bool pd_read_file(const char *path, uint8_t **bytes, size_t *len) {
#if defined(_WIN32)
    wchar_t *wide = wide_path(path);
    FILE *file = _wfopen(wide, L"rb");
    free(wide);
#else
    FILE *file = fopen(path, "rb");
#endif
    if (!file) {
        return false;
    }
    pd_string data = {0};
    char chunk[16384];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, file)) > 0) {
        pd_string_push(&data, chunk, n);
    }
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        pd_string_free(&data);
        errno = EIO;
        return false;
    }
    *len = data.len;
    *bytes = (uint8_t *)pd_string_finish(&data);
    return true;
}

char *pd_path_join(const char *directory, const char *name) {
    if (is_separator(name[0])) {
        return pd_xstrndup(name, strlen(name));
    }
    size_t a = strlen(directory), b = strlen(name);
    char *path = pd_xmalloc(a + b + 2);
    memcpy(path, directory, a);
    size_t at = a;
    if (a > 0 && !is_separator(directory[a - 1])) {
        path[at++] = '/';
    }
    memcpy(path + at, name, b + 1);
    return path;
}

bool pd_write_atomically(const char *path, const uint8_t *bytes, size_t len) {
    /* `path.parent()` */
    size_t name_at = strlen(path);
    while (name_at > 0 && !is_separator(path[name_at - 1])) {
        name_at--;
    }
    if (name_at > 0) {
        size_t parent_len = name_at;
        while (parent_len > 1 && is_separator(path[parent_len - 1])) {
            parent_len--;
        }
        char *parent = pd_xstrndup(path, parent_len);
        bool ok = pd_create_dir_all(parent);
        free(parent);
        if (!ok) {
            return false;
        }
    }
    /* `path.with_extension(format!("tmp-{pid}"))` */
    const char *base = path + name_at;
    const char *dot = strrchr(base, '.');
    size_t stem = dot && dot != base ? (size_t)(dot - path) : strlen(path);
    char suffix[48];
#if defined(_WIN32)
    snprintf(suffix, sizeof suffix, ".tmp-%lu", (unsigned long)GetCurrentProcessId());
#else
    snprintf(suffix, sizeof suffix, ".tmp-%ld", (long)getpid());
#endif
    char *temporary = pd_xmalloc(stem + strlen(suffix) + 1);
    memcpy(temporary, path, stem);
    memcpy(temporary + stem, suffix, strlen(suffix) + 1);
#if defined(_WIN32)
    wchar_t *wide_temporary = wide_path(temporary);
    wchar_t *wide_target = wide_path(path);
    FILE *file = _wfopen(wide_temporary, L"wb");
    bool ok = file != NULL;
    if (ok) {
        ok = fwrite(bytes, 1, len, file) == len && fflush(file) == 0 && _commit(_fileno(file)) == 0;
        ok = fclose(file) == 0 && ok;
    }
    if (ok && !MoveFileExW(wide_temporary, wide_target, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(wide_temporary);
        errno = EACCES;
        ok = false;
    }
    free(wide_temporary);
    free(wide_target);
    free(temporary);
    return ok;
#else
    /* 0600 whatever the umask, and never through a link planted where the
     * temporary goes (board #193). */
    int flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC;
    int fd = open(temporary, flags, 0600);
    struct stat stale;
    if (fd < 0 && errno == EEXIST && lstat(temporary, &stale) == 0 && S_ISREG(stale.st_mode) &&
        stale.st_uid == geteuid()) {
        /* Left by a process that died mid-write with this pid. */
        if (unlink(temporary) == 0) {
            fd = open(temporary, flags, 0600);
        }
    }
    if (fd < 0) {
        int saved = errno;
        free(temporary);
        errno = saved;
        return false;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, bytes + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved = errno;
            close(fd);
            free(temporary);
            errno = saved;
            return false;
        }
        written += (size_t)n;
    }
    if (fsync(fd) != 0) {
        int saved = errno;
        close(fd);
        free(temporary);
        errno = saved;
        return false;
    }
    close(fd);
    if (rename(temporary, path) != 0) {
        int saved = errno;
        unlink(temporary);
        free(temporary);
        errno = saved;
        return false;
    }
    free(temporary);
    return true;
#endif
}

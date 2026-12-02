/* The module contract between the render core and the host's modules.
 *
 * ASSUMED INTERFACE. The render core (stage 5b/5h) owns `Reply`, `Module`,
 * `SerialWorker` and `WatchChannel` (`crates/pam-desktop-ui/src/modules/
 * mod.rs` and `channel.rs`). The host modules are written against the
 * shapes below, which follow the Rust ones one to one; the lead maps them
 * onto the core's C types at merge time.
 *
 * Statuses are the core's MODULE_SUCCESS (1) and MODULE_FAILURE (2). */
#ifndef PAM_HOST_MODULE_ASSUMED_H
#define PAM_HOST_MODULE_ASSUMED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"
#include "wiremap_assumed.h"

#define PAM_MODULE_SUCCESS 1
#define PAM_MODULE_FAILURE 2

/* The pending answer of one request. Exactly one of `send`/`drop` is
 * called, once, from any thread; both release the reply. */
typedef struct pam_reply pam_reply;
struct pam_reply {
    void (*send)(pam_reply *self, uint8_t status, const uint8_t *payload, size_t length);
    /* Never answered (the module went away while it was parked). */
    void (*drop)(pam_reply *self);
};

void pam_reply_success(pam_reply *reply, const void *payload, size_t length);
void pam_reply_done(pam_reply *reply);
void pam_reply_map(pam_reply *reply, const pam_wiremap *map);
void pam_reply_failure(pam_reply *reply, const char *message);
/* Takes ownership of `message`. */
void pam_reply_failure_owned(pam_reply *reply, char *message);
void pam_reply_drop(pam_reply *reply);

/* A native module, by the name PHP calls it. */
typedef struct pam_module pam_module;
struct pam_module {
    /* Handles `method`; must eventually consume `reply`. */
    void (*call)(pam_module *self, const char *method, const uint8_t *payload, size_t length, pam_reply *reply);
    /* The PHP worker restarted: forget subscriptions and parked waiters. */
    void (*reset)(pam_module *self);
    void (*destroy)(pam_module *self);
};

/* ---- SerialWorker: jobs one at a time, in order, off the UI thread; the
 * thread starts with the first job and exits after 30 s without work. --- */

typedef struct pam_serial_worker pam_serial_worker;
typedef void (*pam_job_fn)(void *data);

pam_serial_worker *pam_serial_worker_new(const char *name);
/* `release` (may be NULL) frees `data` after the job ran, or when the job
 * can never run. */
void pam_serial_worker_run(pam_serial_worker *worker, pam_job_fn job, void *data, pam_job_fn release);
/* Waits for queued jobs, then stops the thread. */
void pam_serial_worker_free(pam_serial_worker *worker);
/* For tests: the idle timeout in milliseconds (default 30000). */
void pam_serial_worker_set_idle_ms(pam_serial_worker *worker, uint64_t milliseconds);

/* ---- WatchChannel<WireMap>: a long-polled stream of values. ------------- */

#define PAM_WATCH_CAPACITY 4
#define PAM_WATCH_PENDING_READ "Observation already has a pending read"
#define PAM_WATCH_STOPPED "Observation stopped"
#define PAM_WATCH_CLOSED "Observation is closed"

typedef struct pam_watch_channel pam_watch_channel;

pam_watch_channel *pam_watch_new(void);
/* Takes ownership of `value` (an encoded WireMap). */
void pam_watch_offer(pam_watch_channel *channel, pam_buf value);
void pam_watch_finish(pam_watch_channel *channel, pam_buf value);
/* `next_reply`: answers with the next value or fails with the reason. */
void pam_watch_next_reply(pam_watch_channel *channel, pam_reply *reply);
void pam_watch_close(pam_watch_channel *channel);
bool pam_watch_is_closed(pam_watch_channel *channel);
/* Reference counted: the channel is shared by producer and module. */
pam_watch_channel *pam_watch_retain(pam_watch_channel *channel);
void pam_watch_release(pam_watch_channel *channel);

/* ---- A reply whose answer is read back (tests, the trace driver). -------- */

typedef struct pam_reply_box pam_reply_box;
pam_reply_box *pam_reply_box_new(void);
pam_reply *pam_reply_box_reply(pam_reply_box *box); /* one reply per box */
/* Waits up to `timeout_ms` for the answer; false on timeout or a drop. */
bool pam_reply_box_wait(pam_reply_box *box, uint64_t timeout_ms, uint8_t *status, pam_buf *payload);
/* Whether the reply was answered (without waiting). */
bool pam_reply_box_ready(pam_reply_box *box);
void pam_reply_box_free(pam_reply_box *box);

#endif

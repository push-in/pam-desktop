/* What the core modules share (modules/mod.rs `request_map`, `SerialWorker`;
 * modules/support.rs; modules/channel.rs; storage.rs `write_atomically`):
 * request decoding, a bounded worker pool, a serial worker, the long-poll
 * channel, digests, UUIDs, bounded copies and atomic file writes.
 *
 * Jobs are a function and its data. A job is called exactly once: with
 * `cancelled` false when it runs, or true when it never will (the pool was
 * dropped with the job still queued); a cancelled job only releases its
 * data (dropping a `pd_reply` it holds, as Rust drops the closure). */
#ifndef PD_MODULE_SUPPORT_H
#define PD_MODULE_SUPPORT_H

#include <stdatomic.h>

#include "pd_base.h"
#include "pd_input_format.h"
#include "pd_runtime.h"
#include "pd_wiremap.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*pd_job_fn)(void *data, bool cancelled);

/* ---- requests ------------------------------------------------------------------ */

/* `request_map`: an empty payload is an empty map; otherwise the decoded
 * map, or false with the WireMapError text in `*error` (static). */
bool pd_request_map(const uint8_t *payload, size_t len, pd_wiremap *out, const char **error);
/* `required_text`: the text value of `key`, or false with
 * "Missing text field {key}" in `*error` (malloc'd). */
bool pd_required_text(const pd_wiremap *request, const char *key, pd_str *out, char **error);

/* ---- WorkerPool ------------------------------------------------------------------ */

/* Background threads that run jobs concurrently, at most `limit` at a time.
 * Threads start on demand and exit after 30 s without work, so an idle pool
 * holds no thread. Jobs still queued when the pool is freed never run. */
typedef struct pd_worker_pool pd_worker_pool;

pd_worker_pool *pd_worker_pool_new(const char *name, size_t limit);
/* Queues behind the jobs already waiting (priority 0). */
void pd_worker_pool_run(pd_worker_pool *pool, pd_job_fn job, void *data);
/* Queues ahead of every waiting job of a lower priority. */
void pd_worker_pool_run_with_priority(pd_worker_pool *pool, uint8_t priority, pd_job_fn job, void *data);
/* Drop: queued jobs are cancelled; running jobs finish on their threads. */
void pd_worker_pool_free(pd_worker_pool *pool);
/* Tests: how long a thread waits for work before it exits (default 30 000). */
void pd_worker_pool_set_idle_ms(pd_worker_pool *pool, uint64_t milliseconds);
/* Tests: threads alive. */
size_t pd_worker_pool_threads(pd_worker_pool *pool);

/* ---- SerialWorker ---------------------------------------------------------------- */

/* Runs jobs one at a time, in order, off the UI thread. The thread starts
 * with the first job and exits after 30 s without work. Freeing the worker
 * does not cancel queued jobs: they still run, in order (as in Rust, where
 * the thread keeps its queue). */
typedef struct pd_serial_worker pd_serial_worker;

pd_serial_worker *pd_serial_worker_new(const char *name);
void pd_serial_worker_run(pd_serial_worker *worker, pd_job_fn job, void *data);
void pd_serial_worker_free(pd_serial_worker *worker);
void pd_serial_worker_set_idle_ms(pd_serial_worker *worker, uint64_t milliseconds);
/* Tests: whether a thread is alive. */
bool pd_serial_worker_running(pd_serial_worker *worker);

/* ---- WatchChannel ------------------------------------------------------------------ */

/* Values kept while no reader is parked; the oldest is dropped beyond it. */
#define PD_WATCH_CAPACITY 4
#define PD_WATCH_PENDING_READ "Observation already has a pending read"
#define PD_WATCH_STOPPED "Observation stopped"
#define PD_WATCH_CLOSED "Observation is closed"

/* A single-reader channel of byte values (in the modules, encoded WireMaps),
 * shared between a producer thread and the module (reference counted). */
typedef struct pd_watch_channel pd_watch_channel;

/* A parked read: `answer` gets the value (`error` NULL) or the failure
 * (`value` NULL); `discard` runs instead when the channel goes away with
 * the read still parked. Exactly one of them is called, once, outside the
 * channel's lock. `discard` may be NULL. */
typedef struct pd_watch_reader {
    void (*answer)(void *context, const uint8_t *value, size_t len, const char *error);
    void (*discard)(void *context);
    void *context;
} pd_watch_reader;

pd_watch_channel *pd_watch_new(void);
pd_watch_channel *pd_watch_retain(pd_watch_channel *channel);
void pd_watch_release(pd_watch_channel *channel);
/* Copies `value`. */
void pd_watch_offer(pd_watch_channel *channel, const uint8_t *value, size_t len);
/* The terminal value: never dropped to make room; the channel closes once a
 * reader received it. */
void pd_watch_finish(pd_watch_channel *channel, const uint8_t *value, size_t len);
void pd_watch_next(pd_watch_channel *channel, pd_watch_reader reader);
/* Answers `reply` with the next value (success) or the channel's failure. */
void pd_watch_next_reply(pd_watch_channel *channel, pd_reply reply);
/* Waiting values are discarded, the parked reader fails with STOPPED and
 * later reads fail with CLOSED. */
void pd_watch_close(pd_watch_channel *channel);
bool pd_watch_is_closed(pd_watch_channel *channel);

/* ---- digests, names ------------------------------------------------------------------ */

typedef struct pd_sha256 {
    uint32_t state[8];
    uint64_t length;
    uint8_t block[64];
    size_t used;
} pd_sha256;

void pd_sha256_init(pd_sha256 *hash);
void pd_sha256_update(pd_sha256 *hash, const void *bytes, size_t len);
void pd_sha256_final(pd_sha256 *hash, uint8_t digest[32]);

/* `hex`: lower case, appended to `out`. */
void pd_hex(pd_string *out, const uint8_t *bytes, size_t len);
/* `sha256_hex`: 64 lower-case digits + NUL. */
void pd_sha256_hex(const uint8_t *bytes, size_t len, char out[65]);
/* `uuid`: a random version 4 UUID, 36 characters + NUL. Unique within the
 * process even without system entropy. */
void pd_uuid(char out[37]);
/* Fills `out` from the system's entropy; false when there is none. */
bool pd_random_bytes(uint8_t *out, size_t len);

/* ---- I/O ------------------------------------------------------------------------------ */

/* `io::Error::to_string()` of an OS error: "<message> (os error <n>)" (malloc'd). */
char *pd_io_error_text(int error);

/* A byte source: the count read, 0 at the end, -1 on an error (its message
 * in `*error`, malloc'd). Interrupted reads are retried by the source. */
typedef long (*pd_read_fn)(void *context, void *buffer, size_t capacity, char **error);
/* A byte sink: false on an error (its message in `*error`, malloc'd). */
typedef bool (*pd_write_fn)(void *context, const void *bytes, size_t len, char **error);

typedef enum pd_copy_status {
    PD_COPY_OK = 0,
    PD_COPY_CANCELLED, /* the cancellation flag was set */
    PD_COPY_TOO_LARGE, /* the source holds more than the limit */
    PD_COPY_IO         /* reading or writing failed; `error` holds the text */
} pd_copy_status;

/* `copy_bounded`: copies at most `limit` bytes, checking `*cancel` before
 * every read; `progress` (may be NULL) receives the running total after each
 * chunk. `*copied` is the number of bytes copied. Nothing beyond `limit` is
 * written. */
pd_copy_status pd_copy_bounded(pd_read_fn read, void *reader, pd_write_fn write, void *writer, uint64_t limit,
                               const atomic_bool *cancel, void (*progress)(void *context, uint64_t total),
                               void *progress_context, uint64_t *copied, char **error);

/* storage.rs `write_atomically`: readers see either the old or the new
 * file (write `<stem>.tmp-<pid>`, sync, rename); parent directories are
 * created. On POSIX the file is 0600 and the temporary is opened with
 * O_EXCL | O_NOFOLLOW (a link in its place fails the write). False with
 * errno set on failure. */
bool pd_write_atomically(const char *path, const uint8_t *bytes, size_t len);
/* `fs::create_dir_all`; on POSIX the directories it creates are 0700. */
bool pd_create_dir_all(const char *path);
/* pd_create_dir_all, then (POSIX) an existing `path` owned by the user that
 * group or others can enter becomes 0700. Other owners are left alone. */
bool pd_create_private_dir(const char *path);
/* `fs::read`: the whole file (malloc'd, NUL terminated); false with errno. */
bool pd_read_file(const char *path, uint8_t **bytes, size_t *len);
/* `Path::join` for two UTF-8 paths (malloc'd). */
char *pd_path_join(const char *directory, const char *name);

#ifdef __cplusplus
}
#endif

#endif

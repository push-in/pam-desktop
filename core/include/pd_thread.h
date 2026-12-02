/* Threads, locks and condition variables for the core's background work
 * (module worker pools, serial workers, timers, device polling): POSIX
 * threads on Linux and macOS, Win32 primitives on Windows. Rust's
 * `std::thread`, `Mutex` and `Condvar` as the modules use them. */
#ifndef PD_THREAD_H
#define PD_THREAD_H

#include "pd_base.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_mutex {
#if defined(_WIN32)
    SRWLOCK lock;
#else
    pthread_mutex_t lock;
#endif
} pd_mutex;

typedef struct pd_cond {
#if defined(_WIN32)
    CONDITION_VARIABLE cond;
#else
    pthread_cond_t cond;
#endif
} pd_cond;

void pd_mutex_init(pd_mutex *mutex);
void pd_mutex_destroy(pd_mutex *mutex);
void pd_mutex_lock(pd_mutex *mutex);
void pd_mutex_unlock(pd_mutex *mutex);

/* Waits on the monotonic clock. */
void pd_cond_init(pd_cond *cond);
void pd_cond_destroy(pd_cond *cond);
void pd_cond_wait(pd_cond *cond, pd_mutex *mutex);
/* Returns false when `milliseconds` passed without a wake (spurious wakes
 * return true, as Rust's `wait_timeout` does). */
bool pd_cond_wait_ms(pd_cond *cond, pd_mutex *mutex, uint64_t milliseconds);
void pd_cond_signal(pd_cond *cond);
void pd_cond_broadcast(pd_cond *cond);

/* Starts a detached thread named `name` (at most 15 bytes are used on
 * Linux). False when the system refused (`thread::Builder::spawn` failed). */
bool pd_thread_spawn(const char *name, void (*run)(void *data), void *data);

/* Monotonic clock (Rust `Instant`), milliseconds and nanoseconds. */
uint64_t pd_monotonic_ms(void);
uint64_t pd_monotonic_ns(void);
void pd_sleep_ms(uint64_t milliseconds);

#ifdef __cplusplus
}
#endif

#endif

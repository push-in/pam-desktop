/* Portable threads for the core's background work (see pd_thread.h). */
#include "pd_thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#if defined(_WIN32)

void pd_mutex_init(pd_mutex *mutex) { InitializeSRWLock(&mutex->lock); }
void pd_mutex_destroy(pd_mutex *mutex) { (void)mutex; }
void pd_mutex_lock(pd_mutex *mutex) { AcquireSRWLockExclusive(&mutex->lock); }
void pd_mutex_unlock(pd_mutex *mutex) { ReleaseSRWLockExclusive(&mutex->lock); }

void pd_cond_init(pd_cond *cond) { InitializeConditionVariable(&cond->cond); }
void pd_cond_destroy(pd_cond *cond) { (void)cond; }
void pd_cond_wait(pd_cond *cond, pd_mutex *mutex) { SleepConditionVariableSRW(&cond->cond, &mutex->lock, INFINITE, 0); }
bool pd_cond_wait_ms(pd_cond *cond, pd_mutex *mutex, uint64_t milliseconds) {
    DWORD wait = milliseconds >= 0xFFFFFFFEu ? 0xFFFFFFFEu : (DWORD)milliseconds;
    return SleepConditionVariableSRW(&cond->cond, &mutex->lock, wait, 0) || GetLastError() != ERROR_TIMEOUT;
}
void pd_cond_signal(pd_cond *cond) { WakeConditionVariable(&cond->cond); }
void pd_cond_broadcast(pd_cond *cond) { WakeAllConditionVariable(&cond->cond); }

typedef struct start {
    void (*run)(void *data);
    void *data;
    wchar_t name[32];
} start;

static DWORD WINAPI thread_main(LPVOID argument) {
    start begin = *(start *)argument;
    free(argument);
    typedef HRESULT(WINAPI * set_description)(HANDLE, PCWSTR);
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    set_description describe = kernel ? (set_description)(void *)GetProcAddress(kernel, "SetThreadDescription") : NULL;
    if (describe) {
        describe(GetCurrentThread(), begin.name);
    }
    begin.run(begin.data);
    return 0;
}

bool pd_thread_spawn(const char *name, void (*run)(void *data), void *data) {
    start *begin = pd_xcalloc(1, sizeof *begin);
    begin->run = run;
    begin->data = data;
    MultiByteToWideChar(CP_UTF8, 0, name, -1, begin->name, 31);
    HANDLE thread = CreateThread(NULL, 0, thread_main, begin, 0, NULL);
    if (thread == NULL) {
        free(begin);
        return false;
    }
    CloseHandle(thread);
    return true;
}

uint64_t pd_monotonic_ns(void) {
    static LARGE_INTEGER frequency;
    if (frequency.QuadPart == 0) {
        QueryPerformanceFrequency(&frequency);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t seconds = (uint64_t)now.QuadPart / (uint64_t)frequency.QuadPart;
    uint64_t rest = (uint64_t)now.QuadPart % (uint64_t)frequency.QuadPart;
    return seconds * 1000000000u + rest * 1000000000u / (uint64_t)frequency.QuadPart;
}

void pd_sleep_ms(uint64_t milliseconds) { Sleep(milliseconds >= 0xFFFFFFFEu ? 0xFFFFFFFEu : (DWORD)milliseconds); }

#else

#include <errno.h>
#include <string.h>
#include <unistd.h>

void pd_mutex_init(pd_mutex *mutex) { pthread_mutex_init(&mutex->lock, NULL); }
void pd_mutex_destroy(pd_mutex *mutex) { pthread_mutex_destroy(&mutex->lock); }
void pd_mutex_lock(pd_mutex *mutex) { pthread_mutex_lock(&mutex->lock); }
void pd_mutex_unlock(pd_mutex *mutex) { pthread_mutex_unlock(&mutex->lock); }

void pd_cond_init(pd_cond *cond) {
#if defined(__APPLE__)
    pthread_cond_init(&cond->cond, NULL);
#else
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
    pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    pthread_cond_init(&cond->cond, &attributes);
    pthread_condattr_destroy(&attributes);
#endif
}
void pd_cond_destroy(pd_cond *cond) { pthread_cond_destroy(&cond->cond); }
void pd_cond_wait(pd_cond *cond, pd_mutex *mutex) { pthread_cond_wait(&cond->cond, &mutex->lock); }

bool pd_cond_wait_ms(pd_cond *cond, pd_mutex *mutex, uint64_t milliseconds) {
    if (milliseconds > (uint64_t)365 * 24 * 3600 * 1000) {
        milliseconds = (uint64_t)365 * 24 * 3600 * 1000;
    }
#if defined(__APPLE__)
    struct timespec relative = {(time_t)(milliseconds / 1000), (long)(milliseconds % 1000) * 1000000L};
    return pthread_cond_timedwait_relative_np(&cond->cond, &mutex->lock, &relative) != ETIMEDOUT;
#else
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += (time_t)(milliseconds / 1000);
    deadline.tv_nsec += (long)(milliseconds % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&cond->cond, &mutex->lock, &deadline) != ETIMEDOUT;
#endif
}
void pd_cond_signal(pd_cond *cond) { pthread_cond_signal(&cond->cond); }
void pd_cond_broadcast(pd_cond *cond) { pthread_cond_broadcast(&cond->cond); }

typedef struct start {
    void (*run)(void *data);
    void *data;
    char name[16];
} start;

static void *thread_main(void *argument) {
    start begin = *(start *)argument;
    free(argument);
#if defined(__APPLE__)
    pthread_setname_np(begin.name);
#elif defined(__linux__)
    pthread_setname_np(pthread_self(), begin.name);
#endif
    begin.run(begin.data);
    return NULL;
}

bool pd_thread_spawn(const char *name, void (*run)(void *data), void *data) {
    start *begin = pd_xcalloc(1, sizeof *begin);
    begin->run = run;
    begin->data = data;
    snprintf(begin->name, sizeof begin->name, "%s", name);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    int failed = pthread_create(&thread, &attributes, thread_main, begin);
    pthread_attr_destroy(&attributes);
    if (failed) {
        free(begin);
        return false;
    }
    return true;
}

uint64_t pd_monotonic_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

void pd_sleep_ms(uint64_t milliseconds) {
    struct timespec wait = {(time_t)(milliseconds / 1000), (long)(milliseconds % 1000) * 1000000L};
    while (nanosleep(&wait, &wait) != 0 && errno == EINTR) {
    }
}

#endif

uint64_t pd_monotonic_ms(void) { return pd_monotonic_ns() / 1000000u; }

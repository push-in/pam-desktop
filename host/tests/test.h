/* A minimal test harness: CHECK records failures and goes on; TEST bodies
 * run from main through RUN. */
#ifndef PAM_HOST_TEST_H
#define PAM_HOST_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "process.h"
#include "util.h"

static int test_failures, test_checks, test_count;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        test_checks++;                                                                    \
        if (!(condition)) {                                                               \
            test_failures++;                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
        }                                                                                 \
    } while (0)

#define CHECK_STR(actual, expected)                                                           \
    do {                                                                                      \
        const char *check_actual_ = (actual), *check_expected_ = (expected);                  \
        test_checks++;                                                                        \
        if (!check_actual_ || !check_expected_ || strcmp(check_actual_, check_expected_)) {   \
            test_failures++;                                                                  \
            fprintf(stderr, "%s:%d: expected \"%s\"\n%*s     got \"%s\"\n", __FILE__, __LINE__, \
                    check_expected_ ? check_expected_ : "(null)", 0, "",                      \
                    check_actual_ ? check_actual_ : "(null)");                                \
        }                                                                                     \
    } while (0)

#define RUN(name)                           \
    do {                                    \
        test_count++;                       \
        int before_ = test_failures;        \
        name();                             \
        fprintf(stderr, "%s %s\n", test_failures == before_ ? "ok  " : "FAIL", #name); \
    } while (0)

#define TEST_END()                                                                         \
    do {                                                                                   \
        fprintf(stderr, "%d tests, %d checks, %d failures\n", test_count, test_checks, test_failures); \
        return test_failures ? 1 : 0;                                                      \
    } while (0)

/* setenv(3) and memmem(3) on every system (Windows has neither). */
static inline void test_setenv(const char *name, const char *value) {
#ifdef _WIN32
    char *entry = pam_format("%s=%s", name, value);
    _putenv(entry);
    free(entry);
#else
    setenv(name, value, 1);
#endif
}

static inline void test_unsetenv(const char *name) {
#ifdef _WIN32
    char *entry = pam_format("%s=", name);
    _putenv(entry);
    free(entry);
#else
    unsetenv(name);
#endif
}

static inline const void *test_memmem(const void *haystack, size_t length, const void *needle, size_t size) {
    for (size_t at = 0; size <= length && at <= length - size; at++)
        if (!memcmp((const char *)haystack + at, needle, size)) return (const char *)haystack + at;
    return NULL;
}

/* A fresh, empty scratch directory for one test: under /tmp/claude-1000
 * on POSIX, under %TEMP% on Windows. */
static inline char *test_directory(const char *name) {
#ifdef _WIN32
    const char *base = getenv("TEMP");
    if (!base) base = "C:\\Windows\\Temp";
#else
    const char *base = "/tmp/claude-1000";
    pam_make_dir(base, 0700);
#endif
    static unsigned serial;
    char *leaf = pam_format("pam-%s-%ld-%u", name, (long)pam_current_pid(), serial++);
    char *path = pam_path_join(base, leaf);
    free(leaf);
    pam_remove_dir_all(path);
    if (pam_make_dir(path, 0700) != 0) abort();
    return path;
}

#endif

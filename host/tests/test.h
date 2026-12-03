/* A minimal test harness: CHECK records failures and goes on; TEST bodies
 * run from main through RUN. */
#ifndef PAM_HOST_TEST_H
#define PAM_HOST_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#endif

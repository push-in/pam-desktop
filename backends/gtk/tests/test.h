/* Minimal test harness: each test is a function registered in tests.c. */
#ifndef PGTK_TEST_H
#define PGTK_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int pgtk_test_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            pgtk_test_failures++;                                                \
        }                                                                        \
    } while (0)

#define CHECK_MSG(cond, ...)                                                     \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: check failed: %s: ", __FILE__, __LINE__, #cond); \
            fprintf(stderr, __VA_ARGS__);                                        \
            fputc('\n', stderr);                                                 \
            pgtk_test_failures++;                                                \
        }                                                                        \
    } while (0)

#endif

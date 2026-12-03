/* Minimal test harness for the C ports of the crate's unit tests. */
#ifndef PD_UNIT_TEST_H
#define PD_UNIT_TEST_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_props.h"

extern int pd_test_failures;

#define CHECK(condition)                                                                                       \
    do {                                                                                                       \
        if (!(condition)) {                                                                                    \
            fprintf(stderr, "  %s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition);                    \
            pd_test_failures++;                                                                                \
        }                                                                                                      \
    } while (0)

#define CHECK_STR(actual, expected)                                                                            \
    do {                                                                                                       \
        const char *a_ = (actual), *e_ = (expected);                                                           \
        if (!a_ || strcmp(a_, e_) != 0) {                                                                      \
            fprintf(stderr, "  %s:%d: got \"%s\", want \"%s\"\n", __FILE__, __LINE__, a_ ? a_ : "(null)", e_); \
            pd_test_failures++;                                                                                \
        }                                                                                                      \
    } while (0)

typedef struct pd_test {
    const char *name;
    void (*run)(void);
} pd_test;

/* Property map helpers. */
static inline void pm_int(pd_propmap *map, uint16_t key, int64_t value) {
    pd_propmap_insert_owned(map, key, pd_value_integer(value));
}
static inline void pm_float(pd_propmap *map, uint16_t key, double value) {
    pd_propmap_insert_owned(map, key, pd_value_float(value));
}
static inline void pm_bool(pd_propmap *map, uint16_t key, bool value) {
    pd_propmap_insert_owned(map, key, pd_value_boolean(value));
}
static inline void pm_str(pd_propmap *map, uint16_t key, const char *text) {
    pam_value value = pd_value_string(pd_str_c(text));
    pd_propmap_insert(map, key, &value);
}

extern const pd_test pd_core_tests[];
extern const size_t pd_core_test_count;
extern const pd_test pd_scene_tests[];
extern const size_t pd_scene_test_count;
extern const pd_test pd_presenter_tests[];
extern const size_t pd_presenter_test_count;
extern const pd_test pd_media_tests[];
extern const size_t pd_media_test_count;
extern const pd_test pd_modules_tests[];
extern const size_t pd_modules_test_count;
extern const pd_test pd_chrome_tests[];
extern const size_t pd_chrome_test_count;
extern const pd_test pd_net_tests[];
extern const size_t pd_net_test_count;
extern const pd_test pd_render_tests[];
extern const size_t pd_render_test_count;
extern const pd_test pd_controllers_tests[];
extern const size_t pd_controllers_test_count;
extern const pd_test pd_controls_tests[];
extern const size_t pd_controls_test_count;
extern const pd_test pd_printing_tests[];
extern const size_t pd_printing_test_count;

#endif

/* Runs every unit test; exit status 1 on any failure. */
#include "test.h"

int pd_test_failures;

static int run_all(const pd_test *tests, size_t count, int *passed) {
    int total = 0;
    for (size_t i = 0; i < count; i++) {
        int before = pd_test_failures;
        tests[i].run();
        total++;
        if (pd_test_failures == before) {
            (*passed)++;
        } else {
            fprintf(stderr, "FAIL %s\n", tests[i].name);
        }
    }
    return total;
}

int main(void) {
    int passed = 0, total = 0;
    total += run_all(pd_core_tests, pd_core_test_count, &passed);
    total += run_all(pd_scene_tests, pd_scene_test_count, &passed);
    total += run_all(pd_presenter_tests, pd_presenter_test_count, &passed);
    total += run_all(pd_media_tests, pd_media_test_count, &passed);
    total += run_all(pd_modules_tests, pd_modules_test_count, &passed);
    total += run_all(pd_chrome_tests, pd_chrome_test_count, &passed);
    total += run_all(pd_net_tests, pd_net_test_count, &passed);
    total += run_all(pd_render_tests, pd_render_test_count, &passed);
    total += run_all(pd_controllers_tests, pd_controllers_test_count, &passed);
    total += run_all(pd_controls_tests, pd_controls_test_count, &passed);
    total += run_all(pd_printing_tests, pd_printing_test_count, &passed);
    printf("unit tests: %d/%d passed\n", passed, total);
    return passed == total ? 0 : 1;
}

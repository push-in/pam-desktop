/* Unit tests of the terminal component: C ports of the #[cfg(test)] tests
 * of crates/pam-desktop-ui/src/terminal.rs and src/modules/terminal.rs. */
#include <stdio.h>

#include "check.h"

int check_failures;
void terminal_tests(void);
void hub_tests(void);

int main(void) {
    terminal_tests();
    hub_tests();
    if (check_failures) {
        printf("terminal unit tests: %d failed\n", check_failures);
        return 1;
    }
    printf("terminal unit tests: ok\n");
    return 0;
}

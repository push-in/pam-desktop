/* C side of the stage 5e parity check: reads cases (gen_cases.py) on stdin
 * and prints one block per case; the Rust recorder prints the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"

int main(void) {
    pd_string input = {0};
    char buffer[65536];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, stdin)) > 0) {
        pd_string_push(&input, buffer, n);
    }
    if (!input.ptr) {
        return 0;
    }
    char **lines = NULL;
    size_t count = 0, cap = 0;
    for (char *line = strtok(input.ptr, "\n"); line; line = strtok(NULL, "\n")) {
        PD_VEC_PUSH(lines, count, cap, line);
    }
    pd_string out = {0};
    for (size_t i = 0; i < count; i++) {
        if (strncmp(lines[i], "case ", 5) != 0) {
            fprintf(stderr, "expected a case at line %zu\n", i + 1);
            return 2;
        }
        size_t start = i + 1, end = start;
        while (end < count && strcmp(lines[end], "end") != 0) {
            end++;
        }
        pd_string_push(&out, lines[i], strlen(lines[i]));
        pd_string_push(&out, "\n", 1);
        run_case(lines + start, end - start, &out);
        pd_string_push(&out, "end\n", 4);
        if (out.len > (1u << 20)) {
            fwrite(out.ptr, 1, out.len, stdout);
            out.len = 0;
        }
        i = end;
    }
    if (out.len) {
        fwrite(out.ptr, 1, out.len, stdout);
    }
    pd_string_free(&out);
    free(lines);
    pd_string_free(&input);
    return 0;
}

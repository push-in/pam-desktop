/* Runs the render core on the inputs of a `.pdt` trace and writes the trace
 * it produces (docs/trace-format.md; trace/driver.rs and
 * examples/trace_driver.rs):
 *
 *     trace_driver in.pdt [out.pdt]
 *
 * The runtime runs with a scripted backend and no worker process. Two runs
 * on the same input write the same bytes, and the same bytes as the Rust
 * driver. Exit codes: 0, 1 (unconsumed inputs or an error), 64 usage,
 * 66 unreadable input, 73 output not created. */
#include <errno.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pd_runtime.h"
#include "pd_trace.h"

static int remove_entry(const char *path, const struct stat *status, int flag, struct FTW *walk) {
    (void)status;
    (void)flag;
    (void)walk;
    remove(path);
    return 0;
}

static void remove_tree(const char *path) { nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS); }

static char *join(const char *a, const char *b) {
    size_t n = strlen(a) + strlen(b) + 2;
    char *path = malloc(n);
    snprintf(path, n, "%s/%s", a, b);
    return path;
}

static bool make_dirs(const char *path) {
    char *copy = strdup(path);
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    bool ok = mkdir(copy, 0777) == 0 || errno == EEXIST;
    free(copy);
    return ok;
}

static void noop_waker(void *context) { (void)context; }

typedef struct summary {
    uint64_t drains;
    uint64_t unconsumed;
} summary;

/* `trace::driver::drive`; false with a message in `error`. */
static bool drive(const char *script, size_t len, FILE *out, summary *result, char *error, size_t capacity) {
    pd_trace_header header;
    pd_trace_header_init(&header);
    if (!pd_trace_header_parse(&header, script, len, error, capacity)) {
        pd_trace_header_free(&header);
        fclose(out);
        return false;
    }
    pd_trace_script *parsed = pd_trace_script_parse(script, len, error, capacity);
    if (!parsed) {
        pd_trace_header_free(&header);
        fclose(out);
        return false;
    }
    const char *temporary = getenv("TMPDIR");
    if (!temporary || !*temporary) {
        temporary = "/tmp";
    }
    char name[64];
    snprintf(name, sizeof name, "pam-trace-driver-%ld", (long)getpid());
    char *scratch = join(temporary, name);
    pam_desktop_runtime_config *config = pd_runtime_config_new();
    config->directories.data = join(scratch, "data");
    config->directories.cache = join(scratch, "cache");
    config->directories.state = join(scratch, "state");
    config->directories.assets = strndup(header.assets.ptr ? header.assets.ptr : "", header.assets.len);
    const char *created[] = {config->directories.data, config->directories.cache, config->directories.state};
    for (size_t i = 0; i < 3; i++) {
        if (!make_dirs(created[i])) {
            snprintf(error, capacity, "%s", strerror(errno));
            pd_runtime_config_free(config);
            pd_trace_script_free(parsed);
            pd_trace_header_free(&header);
            free(scratch);
            fclose(out);
            return false;
        }
    }
    pd_trace_start_driving(out, true, &header, parsed);
    const char *platform = "linux";
    if (pd_str_eq_c(pd_str_make(header.platform.ptr ? header.platform.ptr : "", header.platform.len), "macos")) {
        platform = "macos";
    } else if (pd_str_eq_c(pd_str_make(header.platform.ptr ? header.platform.ptr : "", header.platform.len),
                           "windows")) {
        platform = "windows";
    }
    pd_worker_command_init(&config->worker, "pam-trace-worker", "index.php");
    pd_str_release(&config->window.title);
    config->window = header.window;
    config->window.title = pd_str_dup(header.window.title.ptr, header.window.title.len);
    config->platform = platform;
    config->development = header.development;
    pd_set_string(&config->app_version, header.app_version.ptr ? header.app_version.ptr : "");
    pd_set_string(&config->build_number, header.build_number.ptr ? header.build_number.ptr : "");
    if (header.has_launch_url) {
        config->launch_url = strndup(header.launch_url.ptr ? header.launch_url.ptr : "", header.launch_url.len);
    }
    pd_trace_header_free(&header);

    pam_desktop_event_queue *events = pam_desktop_event_queue_new();
    pd_inbox *inbox = pd_inbox_new(noop_waker, NULL);
    pd_scripted_backend scripted;
    pd_scripted_backend_init(&scripted);
    pd_tracing_backend tracing;
    tracing.inner = pd_scripted_backend_make(&scripted);
    pd_runtime *runtime =
        pd_runtime_new(pd_tracing_backend_make(&tracing), inbox, events, config, error, capacity);
    pd_inbox_release(inbox);
    if (!runtime) {
        pd_trace_finish();
        pam_desktop_event_queue_free(events);
        remove_tree(scratch);
        free(scratch);
        return false;
    }
    memset(result, 0, sizeof *result);
    pd_trace_input_kind kind;
    uint64_t time;
    bool events_only;
    while (pd_trace_next_input(&kind, &time, &events_only)) {
        switch (kind) {
        case PD_TRACE_INPUT_PUMP: {
            pd_trace_set_clock(time);
            char line[64];
            snprintf(line, sizeof line, events_only ? "< pump %llu events" : "< pump %llu", (unsigned long long)time);
            pd_trace_write_line(line);
            bool outer = pd_set_events_only(events_only);
            pd_runtime_drain(runtime);
            pd_set_events_only(outer);
            result->drains++;
            break;
        }
        case PD_TRACE_INPUT_CAPTURE:
            pd_trace_capture_marker();
            break;
        case PD_TRACE_INPUT_EVENT:
        case PD_TRACE_INPUT_INBOX:
            result->unconsumed++;
            pd_trace_comment("divergence: an input no drain asked for");
            break;
        }
    }
    pd_runtime_drop(runtime);
    pd_trace_finish();
    pam_desktop_event_queue_free(events);
    remove_tree(scratch);
    free(scratch);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: trace_driver <in.pdt> [out.pdt]\n");
        return 64;
    }
    const char *input = argv[1];
    FILE *file = fopen(input, "rb");
    if (!file) {
        fprintf(stderr, "trace_driver: %s: %s\n", input, strerror(errno));
        return 66;
    }
    pd_string script = {0};
    char buffer[1 << 16];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, file)) > 0) {
        pd_string_push(&script, buffer, n);
    }
    bool read_failed = ferror(file) != 0;
    fclose(file);
    if (read_failed || !pd_utf8_valid(script.ptr ? script.ptr : "", script.len)) {
        fprintf(stderr, "trace_driver: %s: %s\n", input,
                read_failed ? strerror(errno) : "stream did not contain valid UTF-8");
        pd_string_free(&script);
        return 66;
    }
    FILE *out;
    if (argc > 2) {
        out = fopen(argv[2], "wb");
        if (!out) {
            fprintf(stderr, "trace_driver: %s: %s\n", argv[2], strerror(errno));
            pd_string_free(&script);
            return 73;
        }
        setvbuf(out, NULL, _IOFBF, 1 << 20);
    } else {
        out = fdopen(dup(STDOUT_FILENO), "wb");
    }
    summary result;
    char error[512] = "";
    bool ok = drive(script.ptr ? script.ptr : "", script.len, out, &result, error, sizeof error);
    pd_string_free(&script);
    if (!ok) {
        fprintf(stderr, "trace_driver: %s\n", error);
        return 1;
    }
    fprintf(stderr, "trace_driver: %llu drains, %llu unconsumed inputs\n", (unsigned long long)result.drains,
            (unsigned long long)result.unconsumed);
    return result.unconsumed > 0 ? 1 : 0;
}

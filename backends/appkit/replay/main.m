/* Plays the backend calls of a `.pdt` trace into the C AppKit backend,
 * captures the main window to a PNG in process (the layer tree rendered
 * into a bitmap, capture.m), then plays an optional input script; every
 * event the backend pushes can be written as an `< event …` line. The Rust
 * backend has the same entry point in its temporary trace module
 * (crates/pam-desktop-appkit/src/trace.rs), so both runs can be compared
 * line for line and pixel for pixel. Modeled on the Win32 replay
 * (pam-desktop-s9-win32 backends/win32/replay/main.c).
 *
 *   trace_replay <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]
 *
 * The input script holds PAM_DESKTOP_CAPTURE_INPUT steps
 * (`click:x,y;move:x,y;scroll:x,y,dy;sleep:seconds`, content points). */
#import "../src/appkit.h"
#import "../src/capture.h"
#import "../src/window.h"
#include "replay.h"

/* No runtime in the replay: events are never drained in place, like the
   Rust hook, which installs no busy probe. */
bool pam_desktop_runtime_busy(void) { return true; }

/* Runs the main run loop for `ms` milliseconds, delivering native events. */
static void pump_for(unsigned ms)
{
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
    do {
        @autoreleasepool {
            NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                untilDate:until
                                                   inMode:NSDefaultRunLoopMode
                                                  dequeue:YES];
            if (event)
                [NSApp sendEvent:event];
        }
    } while (until.timeIntervalSinceNow > 0);
}

static bool awaited_image(const char *line, uint64_t *key)
{
    const char *rest = NULL;
    if (g_str_has_prefix(line, "< event image-loaded "))
        rest = line + strlen("< event image-loaded ");
    else if (g_str_has_prefix(line, "< event image-failed "))
        rest = line + strlen("< event image-failed ");
    if (!rest || *rest < '0' || *rest > '9')
        return false;
    char *end;
    *key = strtoull(rest, &end, 10);
    return end != rest;
}

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *text = malloc((size_t)(size < 0 ? 0 : size) + 1);
    size_t read = fread(text, 1, (size_t)(size < 0 ? 0 : size), file);
    fclose(file);
    text[read] = 0;
    return text;
}

/* Splits into lines in place (`str::lines`: "\n" or "\r\n"). */
static char **split_lines(char *text, size_t *count)
{
    size_t cap = 64, n = 0;
    char **lines = malloc(cap * sizeof *lines);
    char *at = text;
    while (*at) {
        char *end = strchr(at, '\n');
        if (end) {
            *end = 0;
            if (end > at && end[-1] == '\r')
                end[-1] = 0;
        }
        if (n == cap)
            lines = realloc(lines, (cap *= 2) * sizeof *lines);
        lines[n++] = at;
        if (!end)
            break;
        at = end + 1;
    }
    *count = n;
    return lines;
}

static NSWindow *_Nullable main_window(void)
{
    for (NSWindow *window in NSApp.windows)
        if ([window isKindOfClass:PABWindow.class] && [(PABWindow *)window windowId] == PAM_DESKTOP_MAIN_WINDOW)
            return window;
    return nil;
}

int pam_desktop_appkit_replay(const char *trace, const char *capture_png, unsigned settle_ms,
                              const char *input_script, const char *events_out)
{
    char *text = read_file(trace);
    if (!text) {
        fprintf(stderr, "pam-desktop replay: cannot read %s\n", trace);
        return 1;
    }
    size_t count;
    char **lines = split_lines(text, &count);
    pam_desktop_event_queue *events = pam_desktop_event_queue_new();
    if (events_out && !(events->log = fopen(events_out, "wb"))) {
        fprintf(stderr, "pam-desktop replay: cannot write %s\n", events_out);
        return 1;
    }
    bool failed = false, captured = false;
    size_t applied = 0;
    @autoreleasepool {
        NSApplication *application = NSApplication.sharedApplication;
        application.activationPolicy = NSApplicationActivationPolicyRegular;
        [application finishLaunching];
        events_install(events);
        void *backend = pam_desktop_appkit_new();
        const pam_desktop_backend_vtable *v = &PAM_DESKTOP_APPKIT_VTABLE;
        unsigned waited = 0;
        for (size_t at = 0; at < count; at++) {
            uint64_t key;
            if (awaited_image(lines[at], &key)) {
                while (!replay_decoded(events, key) && waited < 10000) {
                    pump_for(5);
                    waited += 5;
                }
            }
            char *error = NULL;
            Step step;
            @autoreleasepool {
                step = apply(v, backend, lines[at], &error);
            }
            if (step == STEP_APPLIED) {
                applied++;
            } else if (step == STEP_CAPTURE) {
                break;
            } else if (step == STEP_ERROR) {
                fprintf(stderr, "pam-desktop replay: line %zu: %s\n", at + 1, error);
                free(error);
                failed = true;
                break;
            }
        }
        pump_for(settle_ms);
        NSWindow *window = main_window();
        uint32_t width = 0, height = 0;
        captured = window && capture_write_png(window, capture_png, &width, &height);
        if (!captured)
            fprintf(stderr, "pam-desktop replay: capture failed\n");
        if (events->log)
            fprintf(events->log, "# capture %ux%u\n", width, height);
        if (input_script) {
            char *script = read_file(input_script);
            if (!script || !window) {
                fprintf(stderr, "pam-desktop replay: no input script or no window\n");
                failed = true;
            } else {
                pab_input_step *steps = NULL;
                size_t step_count = capture_parse_input(script, &steps);
                __block bool done = false;
                capture_play_input(window, steps, step_count, ^{
                  done = true;
                });
                for (unsigned spent = 0; !done && spent < 60000; spent += 5)
                    pump_for(5);
                pump_for(50);
                free(steps);
            }
            free(script);
        }
        fprintf(stderr, "pam-desktop replay: %zu backend calls applied, %zu events\n", applied, events->count);
        v->quit(backend);
        pump_for(20);
        pam_desktop_appkit_free(backend);
        discard_deferred();
        events_uninstall();
    }
    if (events->log)
        fclose(events->log);
    pam_desktop_event_queue_free(events);
    free(lines);
    free(text);
    return captured && !failed ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr,
                "usage: trace_replay <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]\n");
        return 64;
    }
    unsigned settle = argc > 3 ? (unsigned)strtoul(argv[3], NULL, 10) : 1000;
    const char *script = argc > 4 && strcmp(argv[4], "-") ? argv[4] : NULL;
    const char *events = argc > 5 ? argv[5] : NULL;
    return pam_desktop_appkit_replay(argv[1], argv[2], settle, script, events);
}

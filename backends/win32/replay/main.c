/* Plays the backend calls of a `.pdt` trace into the C Win32 backend,
 * captures the main window to a PNG (in process: Direct2D into an offscreen
 * bitmap, then WIC), then plays an optional input script of synthetic
 * window messages; every event the backend pushes can be written as an
 * `< event …` line. The Rust backend has the same entry point in its
 * temporary trace module (crates/pam-desktop-win32/src/trace.rs), so both
 * runs can be compared line for line and pixel for pixel.
 *
 *   trace_replay.exe <trace.pdt> <capture.png> [settle-ms] [input-script] [events.pdt]
 *
 * Input script, one step per line (`#` comments; coordinates in logical
 * window units; buttons primary|secondary|middle):
 *   wait <ms> | move <x> <y> | down <x> <y> [button] | up <x> <y> [button]
 *   wheel <x> <y> <delta> [horizontal] | key <virtual-key hex> | char <text> */
#include "../src/w32.h"
#include "replay.h"

/* A crash prints where it happened and exits (no debugger, no dialog):
 * the replay runs unattended under Wine and on CI runners. */
static LONG WINAPI crashed(EXCEPTION_POINTERS *info)
{
    const CONTEXT *c = info->ContextRecord;
    uint64_t back = c->Rsp ? *(const uint64_t *)c->Rsp : 0;
    HMODULE module = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)(uintptr_t)back, &module);
    fprintf(stderr, "pam-desktop replay: crash 0x%08lx at %p, returning to %p (module %p, image %p)\n",
            info->ExceptionRecord->ExceptionCode, (void *)(uintptr_t)c->Rip, (void *)(uintptr_t)back,
            (void *)module, (void *)GetModuleHandleW(NULL));
    fflush(stderr);
    ExitProcess(3);
}

static void pump_for(w32_app *app, DWORD ms)
{
    DWORD start = GetTickCount();
    for (;;) {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                continue;
            if (!window_capture_message(app, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        DWORD spent = GetTickCount() - start;
        if (spent >= ms)
            break;
        MsgWaitForMultipleObjects(0, NULL, FALSE, ms - spent, QS_ALLINPUT);
    }
}

static bool awaited_image(const char *line, uint64_t *key)
{
    const char *rest = NULL;
    if (g_str_has_prefix(line, "< event image-loaded "))
        rest = line + strlen("< event image-loaded ");
    else if (g_str_has_prefix(line, "< event image-failed "))
        rest = line + strlen("< event image-failed ");
    if (!rest)
        return false;
    char *end;
    *key = strtoull(rest, &end, 10);
    return end != rest;
}

static char *read_file(const char *path, size_t *len)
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
    *len = read;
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

static bool write_png(const char *path, const uint8_t *pixels, uint32_t width, uint32_t height)
{
    static const GUID png = {0x1b7cfaf4, 0x713f, 0x473c, {0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf}};
    static const GUID bgra = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f}};
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    bool ok = false;
    WCHAR *wpath = wide(path);
    HRESULT hr = S_OK;
#define TRY(call)                                                                                                  \
    if (FAILED(hr = (call))) {                                                                                     \
        fprintf(stderr, "pam-desktop replay: %s failed: 0x%08lx\n", #call, (unsigned long)hr);                    \
        goto done;                                                                                                 \
    }
    if (FAILED(CoCreateInstance(&PD_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &PD_IID_IWICImagingFactory,
                                (void **)&factory)))
        goto done;
    TRY(IWICImagingFactory_CreateStream(factory, &stream));
    TRY(IWICStream_InitializeFromFilename(stream, wpath, GENERIC_WRITE));
    TRY(IWICImagingFactory_CreateEncoder(factory, &png, NULL, &encoder));
    TRY(IWICBitmapEncoder_Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache));
    TRY(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL));
    TRY(IWICBitmapFrameEncode_Initialize(frame, NULL));
    TRY(IWICBitmapFrameEncode_SetSize(frame, width, height));
    /* The premultiplied bytes are stored as they are (BGRA): both backends
       write the same way, so equal files mean equal render targets. */
    WICPixelFormatGUID format = bgra;
    TRY(IWICBitmapFrameEncode_SetPixelFormat(frame, &format));
    if (memcmp(&format, &bgra, sizeof format)) {
        fprintf(stderr, "pam-desktop replay: the PNG encoder does not take BGRA\n");
        goto done;
    }
    TRY(IWICBitmapFrameEncode_WritePixels(frame, height, width * 4, width * 4 * height, (BYTE *)pixels));
    TRY(IWICBitmapFrameEncode_Commit(frame));
    TRY(IWICBitmapEncoder_Commit(encoder));
#undef TRY
    ok = true;
done:
    RELEASE(frame);
    RELEASE(encoder);
    RELEASE(stream);
    RELEASE(factory);
    free(wpath);
    return ok;
}

static pam_desktop_pointer_button parse_button(const char *word)
{
    if (word && !strcmp(word, "secondary"))
        return PAM_DESKTOP_POINTER_SECONDARY;
    if (word && !strcmp(word, "middle"))
        return PAM_DESKTOP_POINTER_MIDDLE;
    return PAM_DESKTOP_POINTER_PRIMARY;
}

/* Plays one input script step; false on a malformed line. */
static bool input_step(w32_app *app, HWND hwnd, float scale, char *line)
{
    char *save = NULL;
    char *verb = strtok_r(line, " \t", &save);
    if (!verb || verb[0] == '#')
        return true;
    char *a = strtok_r(NULL, " \t", &save), *b = strtok_r(NULL, " \t", &save), *c = strtok_r(NULL, " \t", &save);
    char *d = strtok_r(NULL, " \t", &save);
    if (!strcmp(verb, "wait")) {
        pump_for(app, a ? (DWORD)strtoul(a, NULL, 10) : 0);
        return a != NULL;
    }
    if (!strcmp(verb, "char")) {
        /* The rest of the line after "char ". */
        if (!a)
            return false;
        WCHAR *units = wide(a);
        for (WCHAR *u = units; *u; u++)
            PostMessageW(hwnd, WM_CHAR, *u, 1);
        free(units);
        pump_for(app, 0);
        return true;
    }
    if (!strcmp(verb, "key")) {
        if (!a)
            return false;
        UINT vk = (UINT)strtoul(a, NULL, 16);
        UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        PostMessageW(hwnd, WM_KEYDOWN, vk, (LPARAM)(1u | (scan << 16)));
        PostMessageW(hwnd, WM_KEYUP, vk, (LPARAM)(1u | (scan << 16) | (1u << 30) | (1u << 31)));
        pump_for(app, 0);
        return true;
    }
    if (!a || !b)
        return false;
    int32_t x = (int32_t)lroundf(strtof(a, NULL) * scale), y = (int32_t)lroundf(strtof(b, NULL) * scale);
    LPARAM position = MAKELPARAM((WORD)(int16_t)x, (WORD)(int16_t)y);
    if (!strcmp(verb, "move")) {
        PostMessageW(hwnd, WM_MOUSEMOVE, 0, position);
    } else if (!strcmp(verb, "down") || !strcmp(verb, "up")) {
        bool down = verb[0] == 'd';
        pam_desktop_pointer_button button = parse_button(c);
        UINT message = button == PAM_DESKTOP_POINTER_SECONDARY ? (down ? WM_RBUTTONDOWN : WM_RBUTTONUP)
                       : button == PAM_DESKTOP_POINTER_MIDDLE  ? (down ? WM_MBUTTONDOWN : WM_MBUTTONUP)
                                                               : (down ? WM_LBUTTONDOWN : WM_LBUTTONUP);
        WPARAM keys = !down ? 0
                      : button == PAM_DESKTOP_POINTER_SECONDARY ? MK_RBUTTON
                      : button == PAM_DESKTOP_POINTER_MIDDLE    ? MK_MBUTTON
                                                                : MK_LBUTTON;
        PostMessageW(hwnd, message, keys, position);
    } else if (!strcmp(verb, "wheel")) {
        if (!c)
            return false;
        POINT screen = {x, y};
        ClientToScreen(hwnd, &screen);
        int16_t delta = (int16_t)strtol(c, NULL, 10);
        bool horizontal = d && !strcmp(d, "horizontal");
        PostMessageW(hwnd, horizontal ? WM_MOUSEHWHEEL : WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)delta),
                     MAKELPARAM((WORD)(int16_t)screen.x, (WORD)(int16_t)screen.y));
    } else {
        return false;
    }
    pump_for(app, 0);
    return true;
}

int pam_desktop_win32_replay(const char *application_id, const char *trace, const char *capture_png,
                             unsigned settle_ms, const char *input_script, const char *events_out)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(crashed);
    bool steps = getenv("PAM_REPLAY_STEPS") != NULL;
#define STEP(name)                                                                                                 \
    if (steps)                                                                                                     \
    fprintf(stderr, "pam-desktop replay: step %s\n", name)
    size_t len;
    char *text = read_file(trace, &len);
    if (!text) {
        fprintf(stderr, "pam-desktop replay: cannot read %s\n", trace);
        return 1;
    }
    size_t count;
    char **lines = split_lines(text, &count);
    backend_prepare_process(application_id);
    /* The pointer out of the way (the bottom-right pixel of the screen): a
       window opening under it gets a mouse move at an unpredictable time. */
    SetCursorPos(GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1,
                 GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1);
    pam_desktop_event_queue *events = pam_desktop_event_queue_new();
    if (events_out && !(events->log = fopen(events_out, "wb"))) {
        fprintf(stderr, "pam-desktop replay: cannot write %s\n", events_out);
        return 1;
    }
    w32_app *app = NULL;
    HRESULT hr = app_install(GetModuleHandleW(NULL), application_id, events, &app);
    if (FAILED(hr)) {
        char *message = hresult_message(hr);
        fprintf(stderr, "pam-desktop replay: could not start the Windows backend: %s\n", message);
        free(message);
        return 1;
    }
    window_register_class(app);
    const pam_desktop_backend_vtable *v = &W32_VTABLE;
    size_t applied = 0, at = 0;
    bool failed = false;
    DWORD waited = 0;
    for (; at < count; at++) {
        uint64_t key;
        if (awaited_image(lines[at], &key)) {
            while (!replay_decoded(events, key) && waited < 10000) {
                pump_for(app, 5);
                waited += 5;
            }
        }
        char *error = NULL;
        Step step = apply(v, app, lines[at], &error);
        if (step == STEP_APPLIED) {
            applied++;
            app_pump(app);
        } else if (step == STEP_CAPTURE) {
            break;
        } else if (step == STEP_ERROR) {
            fprintf(stderr, "pam-desktop replay: line %zu: %s\n", at + 1, error);
            free(error);
            failed = true;
            break;
        }
    }
    pump_for(app, settle_ms);
    uint8_t *pixels = NULL;
    uint32_t width = 0, height = 0;
    bool captured = false;
    if (app_borrow(app)) {
        captured = render_capture_window(app, PAM_DESKTOP_MAIN_WINDOW, &pixels, &width, &height);
        app_release(app);
    }
    if (!captured)
        fprintf(stderr, "pam-desktop replay: capture failed\n");
    else if (!write_png(capture_png, pixels, width, height)) {
        fprintf(stderr, "pam-desktop replay: cannot write %s\n", capture_png);
        captured = false;
    }
    free(pixels);
    if (events->log)
        fprintf(events->log, "# capture %ux%u\n", width, height);
    if (input_script) {
        size_t script_len;
        char *script = read_file(input_script, &script_len);
        HWND hwnd = NULL;
        float scale = 1.0f;
        if (app_borrow(app)) {
            w32_window *entry = scene_window(&app->scene, PAM_DESKTOP_MAIN_WINDOW);
            if (entry) {
                hwnd = entry->hwnd;
                scale = window_scale(entry);
            }
            app_release(app);
        }
        if (!script || !hwnd) {
            fprintf(stderr, "pam-desktop replay: no input script or no window\n");
            failed = true;
        } else {
            size_t steps;
            char **script_lines = split_lines(script, &steps);
            for (size_t i = 0; i < steps; i++) {
                if (!input_step(app, hwnd, scale, script_lines[i])) {
                    fprintf(stderr, "pam-desktop replay: input line %zu is malformed\n", i + 1);
                    failed = true;
                    break;
                }
            }
            free(script_lines);
            pump_for(app, 50);
        }
        free(script);
    }
    fprintf(stderr, "pam-desktop replay: %zu backend calls applied, %zu events\n", applied, events->count);
    app->quitting = true;
    STEP("close windows");
    window_close_all(app);
    STEP("pump");
    pump_for(app, 20);
    STEP("uninstall");
    app_uninstall(app);
    STEP("free");
    if (steps)
        fprintf(stderr, "pam-desktop replay: d2d factory %p dwrite %p\n", (void *)app->graphics.factory, (void *)app->graphics.dwrite);
    app_free(app);
    if (events->log)
        fclose(events->log);
    pam_desktop_event_queue_free(events);
    free(lines);
    free(text);
    STEP("ole uninitialize");
    OleUninitialize();
    STEP("done");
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
    return pam_desktop_win32_replay("dev.pam.trace.replay", argv[1], argv[2], settle, script, events);
}

/* instance.rs: one process per application (`RuntimeConfig::single_instance`):
 * a named mutex tells a second launch that the application already runs, and
 * the second launch hands its link to the first through `WM_COPYDATA` sent to
 * a message-only window whose class is derived from the application id. */
#include "w32.h"

/* Marks a `WM_COPYDATA` as ours ("PAM1"). */
#define LINK_MAGIC 0x50414D31u
/* Longest link accepted from another launch, in bytes of UTF-8. */
#define MAX_LINK_BYTES 8192u
/* How long a second launch waits for the first to be ready. */
#define HANDOVER_ATTEMPTS 50

/* Keeps the application's mutex until the process ends. */
struct w32_instance_lock {
    HANDLE mutex;
};

/* Names must not contain a backslash after their namespace prefix and are
   limited in length (200 characters of the id). */
static WCHAR *object_name(const char *prefix, const char *application_id)
{
    size_t n = strlen(prefix), cap = n + strlen(application_id) + 1, at = n;
    char *name = malloc(cap);
    memcpy(name, prefix, n);
    int chars = 0;
    for (const char *c = application_id; *c && chars < 200; chars++) {
        size_t length = 1;
        unsigned char lead = (unsigned char)*c;
        if (lead >= 0xF0)
            length = 4;
        else if (lead >= 0xE0)
            length = 3;
        else if (lead >= 0xC0)
            length = 2;
        for (size_t i = 0; i < length && *c; i++, c++)
            name[at++] = *c == '\\' ? '_' : *c;
    }
    name[at] = 0;
    WCHAR *out = wide(name);
    free(name);
    return out;
}

static WCHAR *class_name(const char *application_id) { return object_name("PamDesktopInstance.", application_id); }

/* Claims the application for this process (false, *lock set), or hands
   `launch_url` to the process that already has it (true: exit). */
bool instance_acquire(const char *application_id, const char *launch_url, w32_instance_lock **lock)
{
    *lock = NULL;
    WCHAR *name = object_name("Local\\", application_id);
    HANDLE mutex = CreateMutexW(NULL, FALSE, name);
    bool exists = GetLastError() == ERROR_ALREADY_EXISTS;
    free(name);
    /* Without the mutex nothing can be known: run as the only instance. */
    if (!mutex) {
        *lock = calloc(1, sizeof **lock);
        return false;
    }
    if (!exists) {
        *lock = calloc(1, sizeof **lock);
        (*lock)->mutex = mutex;
        return false;
    }
    WCHAR *wanted = class_name(application_id);
    const char *link = launch_url ? launch_url : "";
    size_t length = strlen(link);
    if (length > MAX_LINK_BYTES)
        length = MAX_LINK_BYTES;
    for (int attempt = 0; attempt < HANDOVER_ATTEMPTS; attempt++) {
        HWND target = FindWindowExW(HWND_MESSAGE, NULL, wanted, NULL);
        if (target) {
            /* This launch has the right to take the foreground; the running
               application gets it. */
            DWORD process = 0;
            GetWindowThreadProcessId(target, &process);
            AllowSetForegroundWindow(process);
            COPYDATASTRUCT data = {LINK_MAGIC, (DWORD)length, (void *)link};
            SendMessageTimeoutW(target, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG, 5000, NULL);
            break;
        }
        /* The first launch holds the mutex but is still starting. */
        Sleep(100);
    }
    free(wanted);
    CloseHandle(mutex);
    return true;
}

void instance_release(w32_instance_lock *lock)
{
    if (!lock)
        return;
    if (lock->mutex)
        CloseHandle(lock->mutex);
    free(lock);
}

static bool utf8_valid(const unsigned char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        unsigned char c = s[i];
        size_t len;
        uint32_t cp;
        if (c < 0x80) {
            i++;
            continue;
        } else if (c >= 0xC2 && c <= 0xDF) {
            len = 2;
            cp = c & 0x1F;
        } else if (c >= 0xE0 && c <= 0xEF) {
            len = 3;
            cp = c & 0x0F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            len = 4;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + len > n)
            return false;
        for (size_t k = 1; k < len; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
            return false;
        i += len;
    }
    return true;
}

/* Another launch arrived: the main window comes forward and the link, when
   there is one, goes to the application. */
static void activated(w32_app *app, const char *link)
{
    pam_desktop_window_command command;
    memset(&command, 0, sizeof command);
    command.kind = PAM_DESKTOP_WINDOW_FOCUS;
    window_command(app, PAM_DESKTOP_MAIN_WINDOW, &command);
    if (link) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_OPEN_URL};
        event.u.open_url.url = str_from(link);
        app_emit(app, &event);
    }
    app_pump(app);
}

static LRESULT CALLBACK instance_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    w32_app *app = message == WM_COPYDATA && lparam ? app_current() : NULL;
    if (app) {
        const COPYDATASTRUCT *data = (const COPYDATASTRUCT *)lparam;
        if (data->dwData == LINK_MAGIC && data->cbData <= MAX_LINK_BYTES) {
            char *link = NULL;
            /* Anything that is not text is dropped (the window still comes forward). */
            if (data->cbData && data->lpData && utf8_valid(data->lpData, data->cbData)) {
                link = malloc(data->cbData + 1);
                memcpy(link, data->lpData, data->cbData);
                link[data->cbData] = 0;
            }
            activated(app, link && link[0] ? link : NULL);
            free(link);
            return 1;
        }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

/* Creates the window other launches look for. Returned so it can be
   destroyed at shutdown. */
HWND instance_listen(w32_app *app)
{
    WCHAR *name = class_name(app->application_id ? app->application_id : "");
    WNDCLASSEXW window_class;
    memset(&window_class, 0, sizeof window_class);
    window_class.cbSize = sizeof window_class;
    window_class.lpfnWndProc = instance_proc;
    window_class.hInstance = app->instance;
    window_class.lpszClassName = name;
    RegisterClassExW(&window_class);
    HWND window = CreateWindowExW(0, name, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, app->instance, NULL);
    free(name);
    return window;
}

void instance_stop(HWND window)
{
    if (window)
        DestroyWindow(window);
}

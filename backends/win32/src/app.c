/* app.rs: the application state of the UI thread, the event outbox, the
 * message-only window that other threads post to, and the frame clock.
 *
 * Rust keeps the state in a RefCell that is borrowed only briefly; nothing
 * that may dispatch window messages runs while it is borrowed. Here the
 * borrow is `app->borrowed` (app_borrow / app_release) and the same rule
 * holds: `app_pump` postpones a drain while the state is borrowed. */
#include "w32.h"

#define MIN_FRAME_INTERVAL_MS 4
#define TIMER_WAKE 1
#define TIMER_BARS 2

static const WCHAR MESSAGE_CLASS[] = L"PamDesktopMessages";

static w32_app *current_app;

/* ---- Outbox -------------------------------------------------------------- */

void app_outbox_push(w32_app *app, const pam_desktop_backend_event *event)
{
    pam_desktop_event_queue_push_deferred(app->queue, event);
    app->pending = true;
}

/* ---- Mailbox ------------------------------------------------------------- */

void mailbox_post(w32_mailbox *mailbox, w32_mail mail)
{
    EnterCriticalSection(&mailbox->lock);
    VEC_PUSH(mailbox->queue, mail);
    LeaveCriticalSection(&mailbox->lock);
    PostMessageW(mailbox->hwnd, WM_APP_MAIL, 0, 0);
}

void mailbox_wake(w32_mailbox *mailbox) { PostMessageW(mailbox->hwnd, WM_APP_WAKE, 0, 0); }

/* ---- FrameClock ---------------------------------------------------------- */

static DWORD WINAPI clock_thread(void *data)
{
    w32_clock *clock = data;
    for (;;) {
        EnterCriticalSection(&clock->lock);
        while (!clock->requested && !clock->stopped)
            SleepConditionVariableCS(&clock->signal, &clock->lock, INFINITE);
        if (clock->stopped) {
            LeaveCriticalSection(&clock->lock);
            return 0;
        }
        clock->requested = false;
        LeaveCriticalSection(&clock->lock);
        ULONGLONG started = GetTickCount64();
        /* DwmFlush waits for the next composition (vblank); without DWM
           (or when it fails) a 60 Hz sleep stands in. */
        if (FAILED(DwmFlush()))
            Sleep(16);
        ULONGLONG waited = GetTickCount64() - started;
        if (waited < MIN_FRAME_INTERVAL_MS)
            Sleep((DWORD)(MIN_FRAME_INTERVAL_MS - waited));
        PostMessageW(clock->hwnd, WM_APP_FRAME, 0, 0);
    }
}

static void clock_start(w32_clock *clock, HWND hwnd)
{
    InitializeCriticalSection(&clock->lock);
    InitializeConditionVariable(&clock->signal);
    clock->hwnd = hwnd;
    clock->thread = CreateThread(NULL, 0, clock_thread, clock, 0, NULL);
}

static void clock_request(w32_clock *clock)
{
    EnterCriticalSection(&clock->lock);
    clock->requested = true;
    LeaveCriticalSection(&clock->lock);
    WakeConditionVariable(&clock->signal);
}

static void clock_stop(w32_clock *clock)
{
    EnterCriticalSection(&clock->lock);
    clock->stopped = true;
    LeaveCriticalSection(&clock->lock);
    WakeConditionVariable(&clock->signal);
    if (clock->thread) {
        WaitForSingleObject(clock->thread, 1000);
        CloseHandle(clock->thread);
        clock->thread = NULL;
    }
    DeleteCriticalSection(&clock->lock);
}

/* ---- Theme ----------------------------------------------------------------- */

w32_theme theme_new(bool dark)
{
    color window = from_colorref(GetSysColor(COLOR_WINDOW));
    color text = from_colorref(GetSysColor(COLOR_WINDOWTEXT));
    color highlight = from_colorref(GetSysColor(COLOR_HIGHLIGHT));
    color highlight_text = from_colorref(GetSysColor(COLOR_HIGHLIGHTTEXT));
    if (dark)
        return (w32_theme){dark, {32, 32, 32, 255}, {255, 255, 255, 255}, highlight, highlight_text, highlight};
    return (w32_theme){dark, window, text, highlight, highlight_text, highlight};
}

/* ---- State ----------------------------------------------------------------- */

uint64_t app_now_ms(w32_app *app)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((now.QuadPart - app->started.QuadPart) * 1000 / app->frequency.QuadPart);
}

void app_request_tick(w32_app *app)
{
    if (!app->tick_pending) {
        app->tick_pending = true;
        clock_request(&app->clock);
    }
}

bool app_any_window_visible(const w32_app *app)
{
    for (size_t i = 0; i < app->scene.windows.len; i++) {
        const w32_window *w = app->scene.windows.data[i];
        if (w->presented && IsWindowVisible(w->hwnd) && !IsIconic(w->hwnd))
            return true;
    }
    return false;
}

void app_resume_frames(w32_app *app)
{
    if (app->core_frame_requested)
        app_request_tick(app);
}

w32_scroll_context app_scrolling(w32_app *app)
{
    return (w32_scroll_context){&app->scene, app, app_now_ms(app), app->reduced_motion};
}

void app_schedule_scroll_work(w32_app *app)
{
    uint64_t now = app_now_ms(app);
    bool animating = false, has_deadline = false;
    uint64_t deadline = 0;
    for (size_t i = 0; i < app->scene.active_scrolls.len; i++) {
        w32_view *view = scene_view(&app->scene, app->scene.active_scrolls.data[i]);
        w32_scroll *scroll = view ? view->scroll : NULL;
        if (!scroll)
            continue;
        if (scroll->animation.kind != ANIM_NONE) {
            animating = true;
        } else if (scroll->bar_opacity > 0.0f && !scroll->bar_held) {
            if (now >= scroll->bar_deadline) {
                animating = true;
            } else {
                deadline = has_deadline ? (deadline < scroll->bar_deadline ? deadline : scroll->bar_deadline)
                                        : scroll->bar_deadline;
                has_deadline = true;
            }
        }
    }
    if (animating) {
        app_request_tick(app);
    } else if (has_deadline) {
        uint64_t delay = deadline > now ? deadline - now : 0;
        if (delay > UINT32_MAX)
            delay = UINT32_MAX;
        if (delay < 1)
            delay = 1;
        SetTimer(app->message_window, TIMER_BARS, (UINT)delay, NULL);
    }
}

bool app_dark(const w32_app *app) { return app->forced_dark == PAM_DESKTOP_UNSET ? app->system_dark : app->forced_dark; }

void app_device_lost(w32_app *app)
{
    for (size_t i = 0; i < app->scene.windows.len; i++) {
        surface_free(app->scene.windows.data[i]->surface);
        app->scene.windows.data[i]->surface = NULL;
    }
    if (app->graphics.device) {
        ID3D11DeviceContext_ClearState(app->graphics.device->d3d_context);
        ID3D11DeviceContext_Flush(app->graphics.device->d3d_context);
    }
    shadow_cache_clear(&app->shadows);
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&app->scene.views, &at, &key, &value);) {
        w32_view *view = value;
        paint_cache_free(view->cache);
        view->cache = NULL;
        if (view->text) {
            layout_free(view->text->layout);
            view->text->layout = NULL;
            view->text->colored_for = 0;
        }
    }
    images_device_lost(app, app->images);
    media_device_lost(app);
    graphics_lose_device(&app->graphics);
    for (size_t i = 0; i < app->scene.windows.len; i++)
        scene_damage_all(&app->scene, app->scene.windows.data[i]->id);
}

/* ---- App ------------------------------------------------------------------- */

static LRESULT CALLBACK message_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

w32_app *app_current(void) { return current_app; }

HRESULT app_install(HINSTANCE instance, const char *application_id, pam_desktop_event_queue *events,
                    w32_app **out)
{
    WNDCLASSEXW class = {0};
    class.cbSize = sizeof class;
    class.lpfnWndProc = message_proc;
    class.hInstance = instance;
    class.lpszClassName = MESSAGE_CLASS;
    RegisterClassExW(&class);
    HWND message_window =
        CreateWindowExW(0, MESSAGE_CLASS, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, instance, NULL);
    if (!message_window)
        return HRESULT_FROM_WIN32(GetLastError());
    w32_app *app = calloc(1, sizeof *app);
    HRESULT hr = graphics_new(&app->graphics);
    if (FAILED(hr)) {
        DestroyWindow(message_window);
        free(app);
        return hr;
    }
    text_engine_init(&app->text, app->graphics.dwrite);
    app->system_dark = shell_system_prefers_dark();
    app->queue = events;
    InitializeCriticalSection(&app->mailbox.lock);
    app->mailbox.hwnd = message_window;
    app->images = images_new();
    app->shell = shell_new();
    app->theme = theme_new(app->system_dark);
    app->forced_dark = PAM_DESKTOP_UNSET;
    app->reduced_motion = shell_reduced_motion();
    app->text_scale = shell_text_scale();
    clock_start(&app->clock, message_window);
    app->message_window = message_window;
    QueryPerformanceFrequency(&app->frequency);
    QueryPerformanceCounter(&app->started);
    app->instance = instance;
    app->application_id = _strdup(application_id);
    current_app = app;
    *out = app;
    return S_OK;
}

void app_uninstall(w32_app *app)
{
    clock_stop(&app->clock);
    current_app = NULL;
    DestroyWindow(app->message_window);
}

void app_free(w32_app *app)
{
    if (!app)
        return;
    /* Views first: they hold device resources. */
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&app->scene.views, &at, &key, &value);) {
        w32_view *view = value;
        /* Players were detached by media_shutdown: only the struct is left. */
        if (view->media)
            media_release(app, view->media);
        view_free(view);
    }
    map_free(&app->scene.views);
    scene_free(&app->scene);
    images_free(app->images);
    shadow_cache_clear(&app->shadows);
    VEC_FREE(app->shadows.entries);
    shell_free(app->shell);
    free(app->media);
    text_engine_free(&app->text);
    graphics_free(&app->graphics);
    EnterCriticalSection(&app->mailbox.lock);
    for (size_t i = 0; i < app->mailbox.queue.len; i++) {
        w32_mail *mail = &app->mailbox.queue.data[i];
        if (mail->kind == MAIL_IMAGE)
            images_decoded(NULL, mail->image);
        free(mail->id);
        free(mail->action);
    }
    VEC_FREE(app->mailbox.queue);
    LeaveCriticalSection(&app->mailbox.lock);
    DeleteCriticalSection(&app->mailbox.lock);
    for (size_t i = app->tasks_head; i < app->tasks.len; i++) {
        w32_task *task = &app->tasks.data[i];
        if (task->drop)
            task->drop(task->data);
        else
            free(task->data);
    }
    VEC_FREE(app->tasks);
    free(app->application_id);
    free(app);
}

bool app_borrow(w32_app *app)
{
    if (app->borrowed)
        return false;
    app->borrowed = 1;
    return true;
}

void app_release(w32_app *app) { app->borrowed = 0; }

void app_emit(w32_app *app, const pam_desktop_backend_event *event) { app_outbox_push(app, event); }

void app_emit_later(w32_app *app, const pam_desktop_backend_event *event)
{
    app_outbox_push(app, event);
    app_post_pump(app);
}

void app_post_pump(w32_app *app)
{
    if (!app->pump_posted) {
        app->pump_posted = true;
        PostMessageW(app->message_window, WM_APP_PUMP, 0, 0);
    }
}

void app_post_pump_if_pending(w32_app *app)
{
    if (app->pending)
        app_post_pump(app);
}

void app_mark_pending(w32_app *app) { app->pending = true; }

void app_pump(w32_app *app)
{
    if (!app->pending && !app->repaint_pending)
        return;
    if (app->draining)
        return;
    if (!app->borrowed) {
        if (app->pending) {
            app->pending = false;
            app->draining = true;
            if (app->pump_hook)
                app->pump_hook(app);
            else
                pam_desktop_pump();
            app->draining = false;
            if (app->pending)
                app_post_pump(app);
        }
        if (app->repaint_pending) {
            app->repaint_pending = false;
            if (app_borrow(app)) {
                for (size_t i = 0; i < app->scene.windows.len; i++)
                    scene_damage_all(&app->scene, app->scene.windows.data[i]->id);
                app_release(app);
            }
        }
    } else {
        app_post_pump(app);
    }
}

void app_note_missed_paint(w32_app *app)
{
    app->repaint_pending = true;
    app_post_pump(app);
}

void app_defer(w32_app *app, w32_task task)
{
    VEC_PUSH(app->tasks, task);
    if (!app->tasks_posted) {
        app->tasks_posted = true;
        PostMessageW(app->message_window, WM_APP_TASKS, 0, 0);
    }
}

static void run_tasks(w32_app *app)
{
    app->tasks_posted = false;
    while (app->tasks_head < app->tasks.len) {
        w32_task task = app->tasks.data[app->tasks_head++];
        if (app->tasks_head == app->tasks.len)
            app->tasks_head = app->tasks.len = 0;
        task.run(app, task.data);
        if (task.drop)
            task.drop(task.data);
        else
            free(task.data);
    }
    app_mark_pending(app);
}

static void on_frame(w32_app *app)
{
    if (!app_borrow(app))
        return;
    app->tick_pending = false;
    uint64_t now = app_now_ms(app);
    uint64_t elapsed = now > app->last_tick_ms ? now - app->last_tick_ms : 0;
    float elapsed_ms = (elapsed == 0 || elapsed > 100) ? 16.0f : (float)elapsed;
    app->last_tick_ms = now;
    w32_scroll_context ctx = app_scrolling(app);
    bool again = scroll_tick(&ctx, elapsed_ms);
    again |= media_tick(app);
    if (again)
        app_request_tick(app);
    app_schedule_scroll_work(app);
    bool emit = false;
    if (app_any_window_visible(app)) {
        emit = app->core_frame_requested;
        app->core_frame_requested = false;
    }
    app_release(app);
    if (emit) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FRAME};
        event.u.frame.time_ms = now;
        app_emit(app, &event);
    }
}

static void on_mail(w32_app *app)
{
    EnterCriticalSection(&app->mailbox.lock);
    w32_mail *mails = app->mailbox.queue.data;
    size_t count = app->mailbox.queue.len;
    app->mailbox.queue.data = NULL;
    app->mailbox.queue.len = app->mailbox.queue.cap = 0;
    LeaveCriticalSection(&app->mailbox.lock);
    for (size_t i = 0; i < count; i++) {
        w32_mail *mail = &mails[i];
        switch (mail->kind) {
        case MAIL_IMAGE:
            images_decoded(app, mail->image);
            break;
        case MAIL_NOTIFICATION: {
            pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED};
            pam_desktop_str action = str_from(mail->action);
            event.u.notification_activated.id = str_from(mail->id);
            event.u.notification_activated.action = mail->action ? &action : NULL;
            app_emit(app, &event);
            free(mail->id);
            free(mail->action);
            break;
        }
        case MAIL_MEDIA:
            media_on_engine_event(app, mail->player, mail->event, mail->first, mail->second);
            break;
        case MAIL_PRINTED:
            break;
        }
    }
    free(mails);
}

void app_schedule_wake(w32_app *app, uint32_t delay_ms)
{
    if (delay_ms == 0) {
        KillTimer(app->message_window, TIMER_WAKE);
        PostMessageW(app->message_window, WM_TIMER, TIMER_WAKE, 0);
    } else {
        SetTimer(app->message_window, TIMER_WAKE, delay_ms, NULL);
    }
}

static LRESULT CALLBACK message_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    w32_app *app = app_current();
    if (!app)
        return DefWindowProcW(hwnd, message, wparam, lparam);
    switch (message) {
    case WM_APP_WAKE:
        app_mark_pending(app);
        break;
    case WM_APP_PUMP:
        app->pump_posted = false;
        break;
    case WM_APP_TASKS:
        run_tasks(app);
        break;
    case WM_APP_FRAME:
        on_frame(app);
        break;
    case WM_APP_MAIL:
        on_mail(app);
        break;
    case WM_TIMER:
        if (wparam == TIMER_WAKE) {
            KillTimer(hwnd, TIMER_WAKE);
            pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WAKE};
            app_emit(app, &event);
        } else if (wparam == TIMER_BARS) {
            KillTimer(hwnd, TIMER_BARS);
            if (app_borrow(app)) {
                app_schedule_scroll_work(app);
                app_release(app);
            }
        } else {
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        break;
    case WM_HOTKEY:
        shell_hot_key(app, (int32_t)wparam);
        break;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    app_pump(app);
    return 0;
}

/* window.rs: top-level windows (WindowEntry), their creation and commands,
 * and the window procedure: painting, pointer, wheel, keyboard, gestures,
 * frameless hit testing, DPI, activation and destruction. */
#include "w32.h"

#define WINDOW_CLASS L"PamDesktopWindow"
#define PAGE_SCROLL UINT32_MAX
#ifndef WM_UAHDRAWMENU
#define WM_UAHDRAWMENU 0x0091
#define WM_UAHDRAWMENUITEM 0x0092
#endif

static w32_window *find_window(w32_app *app, window_id window) { return scene_window(&app->scene, window); }

void window_damage(w32_window *w, const rect *region)
{
    if (w->dirty.kind == DAMAGE_ALL || !region) {
        w->dirty.kind = DAMAGE_ALL;
    } else if (w->dirty.kind == DAMAGE_CLEAN) {
        w->dirty.kind = DAMAGE_REGION;
        w->dirty.region = *region;
    } else {
        w->dirty.region = rect_union(w->dirty.region, *region);
    }
    InvalidateRect(w->hwnd, NULL, FALSE);
}

static DWORD window_style(bool resizable)
{
    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    if (!resizable)
        style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    return style;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

void window_register_class(w32_app *app)
{
    WNDCLASSEXW class;
    memset(&class, 0, sizeof class);
    class.cbSize = sizeof class;
    class.lpfnWndProc = window_proc;
    class.hInstance = app->instance;
    class.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    class.hIcon = LoadIconW(app->instance, MAKEINTRESOURCEW(1));
    class.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&class);
}

static void outer_size(size2 size, DWORD style, bool menu, bool decorated, uint32_t dpi, int32_t *width,
                       int32_t *height)
{
    float scale = (float)dpi / 96.0f;
    RECT r = {0, 0, sat_i32(roundf(size.width * scale)), sat_i32(roundf(size.height * scale))};
    if (decorated)
        AdjustWindowRectExForDpi(&r, style, menu, 0, dpi);
    *width = r.right - r.left;
    *height = r.bottom - r.top;
}

static void client_size(HWND hwnd, uint32_t *width, uint32_t *height)
{
    RECT r = {0};
    GetClientRect(hwnd, &r);
    *width = (uint32_t)(r.right - r.left > 0 ? r.right - r.left : 0);
    *height = (uint32_t)(r.bottom - r.top > 0 ? r.bottom - r.top : 0);
}

static bool has_menu(HWND hwnd) { return GetMenu(hwnd) != NULL; }

static TTTOOLINFOW tool_info(HWND owner, RECT r, WCHAR *text)
{
    TTTOOLINFOW tool;
    memset(&tool, 0, sizeof tool);
    tool.cbSize = (UINT)(sizeof(TTTOOLINFOW) - sizeof(void *));
    tool.hwnd = owner;
    tool.uId = 1;
    tool.rect = r;
    tool.lpszText = text;
    return tool;
}

static HWND create_tooltip(w32_app *app, HWND owner)
{
    HWND tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, owner, NULL,
                                   app->instance, NULL);
    if (!tooltip)
        return NULL;
    WCHAR empty[1] = {0};
    RECT none = {0};
    TTTOOLINFOW tool = tool_info(owner, none, empty);
    SendMessageW(tooltip, TTM_ADDTOOLW, 0, (LPARAM)&tool);
    SendMessageW(tooltip, TTM_SETMAXTIPWIDTH, 0, 480);
    return tooltip;
}

/* `text` NULL: no tooltip. */
static void update_tooltip(HWND tooltip, HWND owner, const char *text, RECT r)
{
    if (!tooltip)
        return;
    WCHAR *wtext = wide(text ? text : "");
    if (!text)
        memset(&r, 0, sizeof r);
    TTTOOLINFOW tool = tool_info(owner, r, wtext);
    SendMessageW(tooltip, TTM_POP, 0, 0);
    SendMessageW(tooltip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&tool);
    SendMessageW(tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&tool);
    free(wtext);
}

static void relay_to_tooltip(HWND tooltip, HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (!tooltip)
        return;
    MSG relayed;
    memset(&relayed, 0, sizeof relayed);
    relayed.hwnd = hwnd;
    relayed.message = message;
    relayed.wParam = wparam;
    relayed.lParam = lparam;
    SendMessageW(tooltip, TTM_RELAYEVENT, 0, (LPARAM)&relayed);
}

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif

static bool protect_content(HWND hwnd, bool enabled)
{
    if (!enabled)
        return SetWindowDisplayAffinity(hwnd, WDA_NONE);
    return SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE) || SetWindowDisplayAffinity(hwnd, WDA_MONITOR);
}

bool window_set_content_protection(w32_app *app, bool enabled)
{
    VEC(HWND) windows = {0};
    if (app_borrow(app)) {
        app->content_protected = enabled;
        for (size_t i = 0; i < app->scene.windows.len; i++)
            VEC_PUSH(windows, app->scene.windows.data[i]->hwnd);
        app_release(app);
    }
    bool enforced = windows.len > 0;
    for (size_t i = 0; i < windows.len; i++)
        enforced &= protect_content(windows.data[i], enabled);
    VEC_FREE(windows);
    return enabled && enforced;
}

void window_open(w32_app *app, window_id window, const pam_desktop_window_config *config)
{
    WCHAR *title = wide_n(config->title.ptr, config->title.len);
    HWND existing = NULL;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        existing = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    if (existing) {
        SetWindowTextW(existing, title);
        free(title);
        pam_desktop_window_command command;
        memset(&command, 0, sizeof command);
        command.kind = PAM_DESKTOP_WINDOW_SET_RESIZABLE;
        command.flag = config->resizable;
        window_command(app, window, &command);
        command.kind = PAM_DESKTOP_WINDOW_SET_MIN_SIZE;
        command.has_value = config->has_min_size;
        command.size = config->min_size;
        window_command(app, window, &command);
        if (window != PAM_DESKTOP_MAIN_WINDOW) {
            command.kind = PAM_DESKTOP_WINDOW_SET_SIZE;
            command.size = config->size;
            window_command(app, window, &command);
        }
        return;
    }
    HWND owner = NULL;
    if (config->has_parent && app_borrow(app)) {
        w32_window *parent = find_window(app, config->parent);
        owner = parent ? parent->hwnd : NULL;
        app_release(app);
    }
    DWORD style = window_style(config->resizable);
    HWND hwnd = CreateWindowExW(0, WINDOW_CLASS, title, style, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                CW_USEDEFAULT, owner, NULL, app->instance, (void *)(uintptr_t)window);
    free(title);
    if (!hwnd)
        return;
    UINT dpi = GetDpiForWindow(hwnd);
    if (dpi < 96)
        dpi = 96;
    HWND tooltip = create_tooltip(app, hwnd);
    w32_window *entry = calloc(1, sizeof *entry);
    entry->id = window;
    entry->hwnd = hwnd;
    entry->dpi = dpi;
    entry->size = config->size;
    entry->dirty.kind = DAMAGE_ALL;
    entry->decorated = config->decorated;
    entry->resizable = config->resizable;
    entry->has_min_size = config->has_min_size;
    entry->min_size = config->min_size;
    entry->modal_owner = config->modal ? owner : NULL;
    entry->cursor = PAM_DESKTOP_CURSOR_DEFAULT;
    entry->tooltip = tooltip;
    entry->press_count = 1;
    entry->gesture_start = 1.0;
    bool dark = false, protected_ = false;
    if (app_borrow(app)) {
        VEC_PUSH(app->scene.windows, entry);
        dark = app_dark(app);
        protected_ = app->content_protected;
        app_release(app);
    } else {
        /* `with_state` failed: the entry is dropped (the HWND lives on). */
        free(entry);
    }
    if (protected_)
        protect_content(hwnd, true);
    int32_t width, height;
    outer_size(config->size, style, false, config->decorated, dpi, &width, &height);
    SetWindowPos(hwnd, NULL, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    if (owner) {
        pam_desktop_window_command center;
        memset(&center, 0, sizeof center);
        center.kind = PAM_DESKTOP_WINDOW_CENTER;
        window_command(app, window, &center);
    }
    uint32_t pixel_width, pixel_height;
    client_size(hwnd, &pixel_width, &pixel_height);
    if (app_borrow(app)) {
        w32_window *placed = find_window(app, window);
        if (placed) {
            float scale = window_scale(placed);
            placed->pixel_width = pixel_width;
            placed->pixel_height = pixel_height;
            placed->size = sz((float)pixel_width / scale, (float)pixel_height / scale);
        }
        app_release(app);
    }
    shell_apply_title_bar_theme(hwnd, dark);
    menu_theme_apply(app, dark, &hwnd, 1);
    dragdrop_register(app, hwnd, window);
}

void window_close(w32_app *app, window_id window)
{
    HWND hwnd = NULL, modal_owner = NULL;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            hwnd = entry->hwnd;
            modal_owner = entry->modal_owner;
        }
        app_release(app);
    }
    if (!hwnd)
        return;
    if (modal_owner)
        EnableWindow(modal_owner, TRUE);
    DestroyWindow(hwnd);
}

void window_metrics(w32_app *app, window_id window, pam_desktop_window_metrics *out)
{
    /* WindowMetrics::default(): scale 1, font scale 1, light, 60 Hz. */
    memset(out, 0, sizeof *out);
    out->scale = 1.0f;
    out->font_scale = 1.0f;
    out->refresh_rate = 60.0f;
    if (!app_borrow(app))
        return;
    w32_window *entry = find_window(app, window);
    if (!entry) {
        app_release(app);
        return;
    }
    HWND hwnd = entry->hwnd;
    out->size = entry->size;
    out->scale = window_scale(entry);
    out->dark = app->system_dark;
    out->reduced_motion = app->reduced_motion;
    app_release(app);
    out->font_scale = shell_text_scale();
    out->refresh_rate = shell_refresh_rate(hwnd);
}

static void present_task(w32_app *app, void *data)
{
    window_id window = (window_id)(uintptr_t)data;
    HWND hwnd = NULL, modal_owner = NULL;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            hwnd = entry->hwnd;
            modal_owner = entry->modal_owner;
        }
        app_release(app);
    }
    if (!hwnd)
        return;
    window_paint(app, hwnd, window);
    if (modal_owner)
        EnableWindow(modal_owner, FALSE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    if (app_borrow(app)) {
        scene_damage_all(&app->scene, window);
        w32_window *entry = find_window(app, window);
        if (entry)
            entry->natives_dirty = true;
        app_resume_frames(app);
        app_release(app);
    }
}

static void no_drop(void *data) { (void)data; }

void window_present(w32_app *app, window_id window)
{
    bool first = false;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry && !entry->presented && entry->has_root) {
            entry->presented = true;
            first = true;
        }
        app_release(app);
    }
    if (!first)
        return;
    w32_task task = {present_task, (void *)(uintptr_t)window, no_drop};
    app_defer(app, task);
}

static pam_desktop_window_state current_state(const w32_window *entry)
{
    pam_desktop_window_state state = {IsZoomed(entry->hwnd) != 0, IsIconic(entry->hwnd) != 0, entry->fullscreen,
                                      entry->active};
    return state;
}

pam_desktop_window_state window_state_of(w32_app *app, window_id window)
{
    pam_desktop_window_state state = {0};
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry)
            state = current_state(entry);
        app_release(app);
    }
    return state;
}

static void report_state(w32_app *app, window_id window)
{
    bool changed = false;
    pam_desktop_window_state now = {0};
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            now = current_state(entry);
            changed = now.maximized != entry->state.maximized || now.minimized != entry->state.minimized ||
                      now.full_screen != entry->state.full_screen;
            entry->state = now;
        }
        app_release(app);
    }
    if (changed) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED};
        event.u.window_state_changed.window = window;
        event.u.window_state_changed.state = now;
        app_emit(app, &event);
    }
}

static bool monitor_rects(HWND hwnd, RECT *monitor, RECT *work)
{
    MONITORINFO info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info))
        return false;
    *monitor = info.rcMonitor;
    *work = info.rcWork;
    return true;
}

static void set_fullscreen(w32_app *app, window_id window, HWND hwnd, bool enabled)
{
    /* 0: nothing to do; 1: enter; 2: leave with `saved`. */
    int action = 0;
    LONG_PTR saved_style = 0;
    WINDOWPLACEMENT saved_placement;
    memset(&saved_placement, 0, sizeof saved_placement);
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry && entry->fullscreen != enabled) {
            if (enabled) {
                WINDOWPLACEMENT placement;
                memset(&placement, 0, sizeof placement);
                placement.length = sizeof placement;
                GetWindowPlacement(hwnd, &placement);
                entry->saved_style = GetWindowLongPtrW(hwnd, GWL_STYLE);
                entry->saved_placement = placement;
                entry->fullscreen = true;
                action = 1;
            } else {
                entry->fullscreen = false;
                saved_style = entry->saved_style;
                saved_placement = entry->saved_placement;
                action = 2;
            }
        }
        app_release(app);
    }
    if (!action)
        return;
    if (action == 1) {
        if (IsZoomed(hwnd))
            ShowWindow(hwnd, SW_RESTORE);
        RECT monitor, work;
        if (!monitor_rects(hwnd, &monitor, &work))
            return;
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE) & ~(LONG_PTR)WS_OVERLAPPEDWINDOW;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style | (LONG_PTR)WS_POPUP);
        SetWindowPos(hwnd, HWND_TOP, monitor.left, monitor.top, monitor.right - monitor.left,
                     monitor.bottom - monitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, saved_style);
        SetWindowPlacement(hwnd, &saved_placement);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    report_state(app, window);
}

void window_command(w32_app *app, window_id window, const pam_desktop_window_command *command)
{
    HWND hwnd = NULL, modal_owner = NULL;
    uint32_t dpi = 96;
    bool decorated = false, resizable = false, fullscreen = false;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            hwnd = entry->hwnd;
            dpi = entry->dpi;
            decorated = entry->decorated;
            resizable = entry->resizable;
            fullscreen = entry->fullscreen;
            modal_owner = entry->modal_owner;
        }
        app_release(app);
    }
    if (!hwnd)
        return;
    switch (command->kind) {
    case PAM_DESKTOP_WINDOW_SET_TITLE: {
        WCHAR *title = wide_n(command->text.ptr, command->text.len);
        SetWindowTextW(hwnd, title);
        free(title);
        break;
    }
    case PAM_DESKTOP_WINDOW_SET_SIZE: {
        int32_t width, height;
        outer_size(command->size, window_style(resizable), has_menu(hwnd), decorated, dpi, &width, &height);
        SetWindowPos(hwnd, NULL, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        break;
    }
    case PAM_DESKTOP_WINDOW_SET_MIN_SIZE:
        if (app_borrow(app)) {
            w32_window *entry = find_window(app, window);
            if (entry) {
                entry->has_min_size = command->has_value;
                entry->min_size = command->size;
            }
            app_release(app);
        }
        break;
    case PAM_DESKTOP_WINDOW_SET_RESIZABLE:
        if (app_borrow(app)) {
            w32_window *entry = find_window(app, window);
            if (entry)
                entry->resizable = command->flag;
            app_release(app);
        }
        if (!fullscreen) {
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            LONG_PTR sizing = (LONG_PTR)(WS_THICKFRAME | WS_MAXIMIZEBOX);
            LONG_PTR next = command->flag ? style | sizing : style & ~sizing;
            if (next != style) {
                SetWindowLongPtrW(hwnd, GWL_STYLE, next);
                SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            }
        }
        break;
    case PAM_DESKTOP_WINDOW_MINIMIZE:
        ShowWindow(hwnd, SW_MINIMIZE);
        break;
    case PAM_DESKTOP_WINDOW_MAXIMIZE:
        ShowWindow(hwnd, SW_MAXIMIZE);
        break;
    case PAM_DESKTOP_WINDOW_RESTORE:
        if (fullscreen)
            set_fullscreen(app, window, hwnd, false);
        else
            ShowWindow(hwnd, SW_RESTORE);
        break;
    case PAM_DESKTOP_WINDOW_SET_FULL_SCREEN:
        set_fullscreen(app, window, hwnd, command->flag);
        break;
    case PAM_DESKTOP_WINDOW_FOCUS:
        ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(hwnd);
        break;
    case PAM_DESKTOP_WINDOW_CENTER: {
        RECT r, monitor, work;
        if (GetWindowRect(hwnd, &r) && monitor_rects(hwnd, &monitor, &work)) {
            int32_t width = r.right - r.left, height = r.bottom - r.top;
            int32_t x = work.left + ((work.right - work.left) - width) / 2;
            int32_t y = work.top + ((work.bottom - work.top) - height) / 2;
            SetWindowPos(hwnd, NULL, x, y > work.top ? y : work.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        break;
    }
    case PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP:
        SetWindowPos(hwnd, command->flag ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        break;
    case PAM_DESKTOP_WINDOW_SHOW:
        if (modal_owner)
            EnableWindow(modal_owner, FALSE);
        ShowWindow(hwnd, SW_SHOW);
        if (app_borrow(app)) {
            app_resume_frames(app);
            app_release(app);
        }
        break;
    case PAM_DESKTOP_WINDOW_HIDE:
        if (modal_owner)
            EnableWindow(modal_owner, TRUE);
        ShowWindow(hwnd, SW_HIDE);
        break;
    case PAM_DESKTOP_WINDOW_CLOSE:
        window_close(app, window);
        break;
    case PAM_DESKTOP_WINDOW_SET_PROGRESS:
        shell_taskbar_progress(hwnd, command->has_value, command->progress);
        break;
    case PAM_DESKTOP_WINDOW_SET_BADGE:
        shell_taskbar_badge(app, command->has_value, command->badge);
        break;
    }
}

static void begin_drag_task(w32_app *app, void *data)
{
    window_id window = (window_id)(uintptr_t)data;
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        hwnd = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    if (!hwnd)
        return;
    POINT cursor = {0};
    GetCursorPos(&cursor);
    ReleaseCapture();
    uint32_t position = ((uint32_t)(uint16_t)cursor.y << 16) | (uint32_t)(uint16_t)cursor.x;
    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, (LPARAM)position);
}

void window_begin_drag(w32_app *app, window_id window)
{
    w32_task task = {begin_drag_task, (void *)(uintptr_t)window, no_drop};
    app_defer(app, task);
}

LPCWSTR window_system_cursor(pam_desktop_cursor cursor)
{
    switch (cursor) {
    case PAM_DESKTOP_CURSOR_POINTER:
    case PAM_DESKTOP_CURSOR_GRAB:
        return (LPCWSTR)IDC_HAND;
    case PAM_DESKTOP_CURSOR_TEXT:
        return (LPCWSTR)IDC_IBEAM;
    case PAM_DESKTOP_CURSOR_GRABBING:
    case PAM_DESKTOP_CURSOR_MOVE:
        return (LPCWSTR)IDC_SIZEALL;
    case PAM_DESKTOP_CURSOR_NOT_ALLOWED:
        return (LPCWSTR)IDC_NO;
    case PAM_DESKTOP_CURSOR_CROSSHAIR:
        return (LPCWSTR)IDC_CROSS;
    case PAM_DESKTOP_CURSOR_WAIT:
        return (LPCWSTR)IDC_WAIT;
    case PAM_DESKTOP_CURSOR_RESIZE_HORIZONTAL:
        return (LPCWSTR)IDC_SIZEWE;
    case PAM_DESKTOP_CURSOR_RESIZE_VERTICAL:
        return (LPCWSTR)IDC_SIZENS;
    default:
        return (LPCWSTR)IDC_ARROW;
    }
}

static void apply_cursor(pam_desktop_cursor cursor)
{
    HCURSOR handle = LoadCursorW(NULL, window_system_cursor(cursor));
    if (handle)
        SetCursor(handle);
}

typedef struct pointer_plan {
    bool has_event;
    pam_desktop_pointer_event event;
    bool capture, release, track;
    bool has_cursor;
    pam_desktop_cursor cursor;
    bool has_tooltip;     /* Some(..) */
    char *tooltip_text;   /* NULL: Some(None) */
    RECT tooltip_rect;
    HWND tooltip_window;
} pointer_plan;

static uint8_t button_bit(pam_desktop_pointer_button button)
{
    return button == PAM_DESKTOP_POINTER_PRIMARY ? 1 : button == PAM_DESKTOP_POINTER_SECONDARY ? 2 : 4;
}

static void hover(w32_app *app, window_id window, point position, pointer_plan *plan)
{
    w32_window *entry = find_window(app, window);
    if (!entry)
        return;
    node_vec path = entry->path;
    entry->path = (node_vec){0};
    scene_hit_path(&app->scene, window, position, &path);
    w32_scroll_context scrolling = app_scrolling(app);
    scroll_hover(&scrolling, path.data, path.len, position);
    pam_desktop_cursor cursor = PAM_DESKTOP_CURSOR_DEFAULT;
    for (size_t i = path.len; i-- > 0;) {
        w32_view *view = scene_view(&app->scene, path.data[i]);
        if (view && view->cursor != PAM_DESKTOP_CURSOR_DEFAULT) {
            cursor = view->cursor;
            break;
        }
    }
    bool has_tooltip_node = false;
    node_id tooltip_node = 0;
    for (size_t i = path.len; i-- > 0;) {
        w32_view *view = scene_view(&app->scene, path.data[i]);
        if (view && view->tooltip) {
            has_tooltip_node = true;
            tooltip_node = path.data[i];
            break;
        }
    }
    char *tooltip_text = NULL;
    RECT tooltip_rect = {0};
    if (has_tooltip_node) {
        w32_view *view = scene_view(&app->scene, tooltip_node);
        window_id of;
        affine transform;
        w32_window *owner = find_window(app, window);
        if (view && view->tooltip && scene_world_transform(&app->scene, tooltip_node, &of, &transform) && owner) {
            tooltip_text = _strdup(view->tooltip);
            tooltip_rect = pixel_rect(affine_bounds(&transform, view_bounds(view)), window_scale(owner));
        }
    }
    bool has_hovered = path.len > 0;
    node_id hovered = has_hovered ? path.data[path.len - 1] : 0;
    entry = find_window(app, window);
    if (entry) {
        VEC_FREE(entry->path);
        entry->path = path;
        entry->has_hover = has_hovered;
        entry->hover = hovered;
        if (entry->cursor != cursor) {
            entry->cursor = cursor;
            plan->has_cursor = true;
            plan->cursor = cursor;
        }
        if (entry->has_tooltip_node != has_tooltip_node ||
            (has_tooltip_node && entry->tooltip_node != tooltip_node)) {
            entry->has_tooltip_node = has_tooltip_node;
            entry->tooltip_node = tooltip_node;
            plan->has_tooltip = true;
            free(plan->tooltip_text);
            plan->tooltip_text = tooltip_text;
            plan->tooltip_rect = tooltip_rect;
            tooltip_text = NULL;
        }
        plan->tooltip_window = entry->tooltip;
    } else {
        VEC_FREE(path);
    }
    free(tooltip_text);
}

static void clear_bar_hold(w32_app *app, node_id id)
{
    w32_view *view = scene_view(&app->scene, id);
    if (view && view->scroll)
        view->scroll->bar_held = false;
}

static bool pointer(w32_app *app, HWND hwnd, window_id window, UINT message, WPARAM wparam, LPARAM lparam,
                    LRESULT *result)
{
    pam_desktop_pointer_phase phase;
    pam_desktop_pointer_button button;
    switch (message) {
    case WM_MOUSEMOVE:
        phase = PAM_DESKTOP_POINTER_MOVE, button = PAM_DESKTOP_POINTER_PRIMARY;
        break;
    case WM_LBUTTONDOWN:
        phase = PAM_DESKTOP_POINTER_DOWN, button = PAM_DESKTOP_POINTER_PRIMARY;
        break;
    case WM_LBUTTONUP:
        phase = PAM_DESKTOP_POINTER_UP, button = PAM_DESKTOP_POINTER_PRIMARY;
        break;
    case WM_RBUTTONDOWN:
        phase = PAM_DESKTOP_POINTER_DOWN, button = PAM_DESKTOP_POINTER_SECONDARY;
        break;
    case WM_RBUTTONUP:
        phase = PAM_DESKTOP_POINTER_UP, button = PAM_DESKTOP_POINTER_SECONDARY;
        break;
    case WM_MBUTTONDOWN:
        phase = PAM_DESKTOP_POINTER_DOWN, button = PAM_DESKTOP_POINTER_MIDDLE;
        break;
    default:
        phase = PAM_DESKTOP_POINTER_UP, button = PAM_DESKTOP_POINTER_MIDDLE;
        break;
    }
    int32_t x, y;
    lparam_point(lparam, &x, &y);
    int32_t time = (int32_t)GetMessageTime(), double_time = (int32_t)GetDoubleClickTime();
    int32_t double_x = GetSystemMetrics(SM_CXDOUBLECLK), double_y = GetSystemMetrics(SM_CYDOUBLECLK);
    pam_desktop_modifiers modifiers = events_modifiers();
    if (!app_borrow(app))
        return false;
    pointer_plan plan;
    memset(&plan, 0, sizeof plan);
    bool planned = false;
    uint64_t now = app_now_ms(app);
    w32_window *entry = find_window(app, window);
    if (!entry)
        goto unplanned;
    planned = true;
    float scale = window_scale(entry);
    point position = pt((float)x / scale, (float)y / scale);
    entry->pointer = position;
    if (!entry->tracking_leave) {
        entry->tracking_leave = true;
        plan.track = true;
    }
    if (entry->has_bar_drag) {
        w32_bar_drag drag = entry->bar_drag;
        if (phase == PAM_DESKTOP_POINTER_UP && button == PAM_DESKTOP_POINTER_PRIMARY) {
            entry->has_bar_drag = false;
            entry->buttons &= (uint8_t)~button_bit(button);
            plan.release = entry->buttons == 0;
            clear_bar_hold(app, drag.id);
        } else if (phase == PAM_DESKTOP_POINTER_MOVE) {
            w32_scroll_context scrolling = app_scrolling(app);
            scroll_drag(&scrolling, drag, position);
        }
        app_schedule_scroll_work(app);
        goto planned_done;
    }
    if (entry->has_scrub) {
        node_id id = entry->scrub;
        if (phase == PAM_DESKTOP_POINTER_UP && button == PAM_DESKTOP_POINTER_PRIMARY) {
            entry->has_scrub = false;
            entry->buttons &= (uint8_t)~button_bit(button);
            plan.release = entry->buttons == 0;
            media_scrub(app, id, &position, true);
        } else if (phase == PAM_DESKTOP_POINTER_MOVE) {
            media_scrub(app, id, &position, false);
        }
        goto planned_done;
    }
    if (phase == PAM_DESKTOP_POINTER_DOWN) {
        uint8_t count = 1;
        if (entry->has_last_click) {
            w32_click last = entry->last_click;
            if (last.button == button && (int32_t)((uint32_t)time - (uint32_t)last.time) <= double_time &&
                abs(x - last.x) <= double_x / 2 && abs(y - last.y) <= double_y / 2)
                count = last.count == UINT8_MAX ? UINT8_MAX : (uint8_t)(last.count + 1);
        }
        entry->has_last_click = true;
        entry->last_click = (w32_click){time, x, y, button, count};
        entry->press_count = count;
        plan.capture = entry->buttons == 0;
        entry->buttons |= button_bit(button);
    } else if (phase == PAM_DESKTOP_POINTER_UP) {
        entry->buttons &= (uint8_t)~button_bit(button);
        plan.release = entry->buttons == 0;
    }
    uint8_t click_count = entry->buttons != 0 || phase == PAM_DESKTOP_POINTER_UP ? entry->press_count : 1;
    hover(app, window, position, &plan);
    if (phase == PAM_DESKTOP_POINTER_DOWN) {
        if (app->scene.focus_visible) {
            app->scene.focus_visible = false;
            if (app->scene.has_focus)
                scene_damage_view(&app->scene, app->scene.focus);
        }
        if (button == PAM_DESKTOP_POINTER_PRIMARY) {
            entry = find_window(app, window);
            node_vec path = {0};
            if (entry) {
                path = entry->path;
                entry->path = (node_vec){0};
            }
            w32_scroll_context scrolling = app_scrolling(app);
            w32_bar_drag grabbed;
            bool has_grabbed = scroll_press(&scrolling, path.data, path.len, position, &grabbed);
            media_press media = MEDIA_MISSED;
            node_id scrub = 0;
            if (!has_grabbed)
                media = media_press_at(app, path.data, path.len, position, &scrub);
            entry = find_window(app, window);
            if (entry) {
                VEC_FREE(entry->path);
                entry->path = path;
                entry->has_bar_drag = has_grabbed;
                if (has_grabbed)
                    entry->bar_drag = grabbed;
                entry->has_scrub = media == MEDIA_SCRUB;
                entry->scrub = scrub;
            } else {
                VEC_FREE(path);
            }
            if (has_grabbed || media != MEDIA_MISSED) {
                app_schedule_scroll_work(app);
                goto planned_done;
            }
        }
    } else if (phase == PAM_DESKTOP_POINTER_MOVE) {
        media_hover(app, window, position);
    }
    app_schedule_scroll_work(app);
    plan.has_event = true;
    plan.event = (pam_desktop_pointer_event){window, phase, position, button, modifiers, click_count, now};
planned_done:
unplanned:
    app_release(app);
    if (!planned)
        return false;
    if (plan.track) {
        TRACKMOUSEEVENT track = {sizeof track, TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
    }
    if (plan.capture)
        SetCapture(hwnd);
    if (plan.release && GetCapture() == hwnd)
        ReleaseCapture();
    if (plan.has_cursor)
        apply_cursor(plan.cursor);
    if (plan.has_tooltip)
        update_tooltip(plan.tooltip_window, hwnd, plan.tooltip_text, plan.tooltip_rect);
    free(plan.tooltip_text);
    relay_to_tooltip(plan.tooltip_window, hwnd, message, wparam, lparam);
    if (plan.has_event) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_POINTER};
        event.u.pointer = plan.event;
        app_emit(app, &event);
    }
    *result = 0;
    return true;
}

static bool find_by_hwnd(w32_app *app, HWND root, window_id *out)
{
    w32_window *entry = scene_window_by_hwnd(&app->scene, root);
    if (!entry)
        return false;
    *out = entry->id;
    return true;
}

void window_pointer_from_child(w32_app *app, HWND child, pam_desktop_pointer_phase phase,
                               pam_desktop_pointer_button button, LPARAM lparam)
{
    int32_t x, y;
    lparam_point(lparam, &x, &y);
    POINT p = {x, y};
    ClientToScreen(child, &p);
    HWND root = GetAncestor(child, GA_ROOT);
    ScreenToClient(root, &p);
    pam_desktop_modifiers modifiers = events_modifiers();
    bool found = false;
    pam_desktop_pointer_event pointer_event;
    if (app_borrow(app)) {
        uint64_t now = app_now_ms(app);
        w32_window *entry = scene_window_by_hwnd(&app->scene, root);
        if (entry) {
            float scale = window_scale(entry);
            point position = pt((float)p.x / scale, (float)p.y / scale);
            entry->pointer = position;
            pointer_event = (pam_desktop_pointer_event){entry->id, phase, position, button, modifiers, 1, now};
            found = true;
        }
        app_release(app);
    }
    if (found) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_POINTER};
        event.u.pointer = pointer_event;
        app_emit_later(app, &event);
    }
}

static void pointer_left(w32_app *app, HWND hwnd, window_id window, bool from_child)
{
    POINT cursor = {0};
    GetCursorPos(&cursor);
    HWND under = WindowFromPoint(cursor);
    bool still_inside = under == hwnd || IsChild(hwnd, under);
    bool has_event = false, had_tooltip = false;
    HWND tooltip = NULL;
    pam_desktop_pointer_event pointer_event;
    if (app_borrow(app)) {
        uint64_t now = app_now_ms(app);
        w32_window *entry = find_window(app, window);
        if (entry) {
            if (!from_child)
                entry->tracking_leave = false;
            if (!still_inside) {
                entry->has_hover = false;
                entry->cursor = PAM_DESKTOP_CURSOR_DEFAULT;
                had_tooltip = entry->has_tooltip_node;
                entry->has_tooltip_node = false;
                tooltip = entry->tooltip;
                point position = entry->pointer;
                w32_scroll_context scrolling = app_scrolling(app);
                scroll_hover(&scrolling, NULL, 0, position);
                media_hover(app, window, pt(-1.0f, -1.0f));
                app_schedule_scroll_work(app);
                pointer_event = (pam_desktop_pointer_event){
                    window, PAM_DESKTOP_POINTER_LEAVE, position, PAM_DESKTOP_POINTER_PRIMARY, events_modifiers(), 1,
                    now};
                has_event = true;
            }
        }
        app_release(app);
    }
    if (has_event) {
        if (had_tooltip) {
            RECT none = {0};
            update_tooltip(tooltip, hwnd, NULL, none);
        }
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_POINTER};
        event.u.pointer = pointer_event;
        app_emit(app, &event);
    }
}

void window_pointer_left_child(w32_app *app, HWND child)
{
    HWND root = GetAncestor(child, GA_ROOT);
    window_id window = 0;
    bool found = false;
    if (app_borrow(app)) {
        found = find_by_hwnd(app, root, &window);
        app_release(app);
    }
    if (found) {
        pointer_left(app, root, window, true);
        app_post_pump_if_pending(app);
    }
}

static bool wheel(w32_app *app, HWND hwnd, window_id window, bool horizontal, WPARAM wparam, LPARAM lparam,
                  LRESULT *result)
{
    float rotation = (float)(int16_t)hiword(wparam);
    int32_t screen_x, screen_y;
    lparam_point(lparam, &screen_x, &screen_y);
    POINT p = {screen_x, screen_y};
    UINT lines = 3;
    ScreenToClient(hwnd, &p);
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    pam_desktop_modifiers modifiers = events_modifiers();
    bool notched = (int32_t)rotation % WHEEL_DELTA == 0;
    bool has_event = false;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WHEEL};
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            float scale = window_scale(entry);
            point position = pt((float)p.x / scale, (float)p.y / scale);
            float per_notch =
                lines == PAGE_SCROLL ? entry->size.height * 0.9f : (float)(lines > 1 ? lines : 1) * SCROLL_LINE_EXTENT;
            float amount = rotation / (float)WHEEL_DELTA * per_notch;
            point delta = horizontal ? pt(amount, 0.0f) : modifiers.shift ? pt(-amount, 0.0f) : pt(0.0f, -amount);
            node_vec path = entry->path;
            entry->path = (node_vec){0};
            scene_hit_path(&app->scene, window, position, &path);
            bool consumed = false;
            if (!modifiers.control) {
                w32_scroll_context scrolling = app_scrolling(app);
                consumed = scroll_wheel(&scrolling, path.data, path.len, delta, notched);
            }
            entry = find_window(app, window);
            if (entry) {
                VEC_FREE(entry->path);
                entry->path = path;
            } else {
                VEC_FREE(path);
            }
            app_schedule_scroll_work(app);
            if (!consumed) {
                has_event = true;
                event.u.wheel.window = window;
                event.u.wheel.position = position;
                event.u.wheel.delta = delta;
                event.u.wheel.modifiers = modifiers;
            }
        }
        app_release(app);
    }
    if (has_event)
        app_emit(app, &event);
    *result = 0;
    return true;
}

static bool focus_captures(w32_app *app, const char *name)
{
    bool captured = false;
    if (app_borrow(app)) {
        captured = app->scene.has_focus && scene_captures_key(&app->scene, app->scene.focus, name);
        app_release(app);
    }
    return captured;
}

bool window_capture_message(w32_app *app, const MSG *message)
{
    bool pressed;
    switch (message->message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        pressed = true;
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        pressed = false;
        break;
    default:
        return false;
    }
    pam_desktop_modifiers modifiers = events_modifiers();
    if (modifiers.control || modifiers.alt || modifiers.meta)
        return false;
    uint32_t bits = (uint32_t)message->lParam;
    char *name = events_key_name((uint32_t)message->wParam, (bits >> 16) & 0xFF);
    bool captured = focus_captures(app, name);
    free(name);
    if (!captured)
        return false;
    window_key_from_child(app, message->hwnd, pressed, message->wParam, message->lParam);
    return true;
}

static void emit_key(w32_app *app, window_id window, bool pressed, const char *name, pam_desktop_modifiers modifiers,
                     bool repeat, bool later)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_KEY};
    event.u.key.window = window;
    event.u.key.pressed = pressed;
    event.u.key.key = str_from(name);
    event.u.key.modifiers = modifiers;
    event.u.key.repeat = repeat;
    if (later)
        app_emit_later(app, &event);
    else
        app_emit(app, &event);
}

/* `char::is_control`: Cc. */
static bool is_control(uint32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

static bool produces_text(const char *name, pam_desktop_modifiers modifiers)
{
    bool printable = !strcmp(name, "Dead");
    if (!printable && name[0]) {
        /* Exactly one character, not a control. */
        size_t n = strlen(name);
        WCHAR units[4];
        int count = MultiByteToWideChar(CP_UTF8, 0, name, (int)n, units, 4);
        uint32_t c = 0;
        bool single = false;
        if (count == 1) {
            c = units[0];
            single = true;
        } else if (count == 2 && units[0] >= 0xD800 && units[0] < 0xDC00 && units[1] >= 0xDC00 && units[1] < 0xE000) {
            c = 0x10000 + (((uint32_t)units[0] - 0xD800) << 10) + ((uint32_t)units[1] - 0xDC00);
            single = true;
        }
        printable = single && !is_control(c);
    }
    bool altgr = modifiers.control && modifiers.alt;
    return printable && !modifiers.meta && (altgr || (!modifiers.control && !modifiers.alt));
}

static bool focused_text_input(w32_app *app)
{
    bool text = false;
    if (app_borrow(app)) {
        w32_view *view = app->scene.has_focus ? scene_view(&app->scene, app->scene.focus) : NULL;
        text = view && view->text_input;
        app_release(app);
    }
    return text;
}

static bool key(w32_app *app, window_id window, bool pressed, bool system, WPARAM wparam, LPARAM lparam,
                LRESULT *result)
{
    uint32_t code = (uint32_t)wparam;
    uint32_t bits = (uint32_t)lparam;
    uint32_t scan_code = (bits >> 16) & 0xFF;
    bool repeat = pressed && (bits & (1u << 30)) != 0;
    char *name = events_key_name(code, scan_code);
    pam_desktop_modifiers modifiers = events_modifiers();
    if (pressed && !events_is_modifier(code) && app_borrow(app)) {
        if (!app->scene.focus_visible) {
            app->scene.focus_visible = true;
            if (app->scene.has_focus)
                scene_damage_view(&app->scene, app->scene.focus);
        }
        app_release(app);
    }
    bool captured = !modifiers.control && !modifiers.alt && !modifiers.meta && focus_captures(app, name);
    *result = 0;
    if (captured) {
        emit_key(app, window, pressed, name, modifiers, repeat, false);
        free(name);
        return true;
    }
    if (produces_text(name, modifiers) && focused_text_input(app)) {
        free(name);
        return true;
    }
    if (pressed && !strcmp(name, "Tab") && !modifiers.control && !modifiers.alt &&
        focus_advance(app, window, !modifiers.shift)) {
        free(name);
        return true;
    }
    bool scrolled = false;
    if (pressed && !modifiers.alt && app_borrow(app)) {
        w32_scroll_context scrolling = app_scrolling(app);
        scrolled = scroll_key(&scrolling, name, modifiers.control);
        app_schedule_scroll_work(app);
        app_release(app);
    }
    if (!scrolled)
        emit_key(app, window, pressed, name, modifiers, repeat, false);
    free(name);
    return !system;
}

static WCHAR high_surrogate; /* 0 for None (thread_local: the UI thread only) */

static bool character(w32_app *app, WPARAM wparam, LRESULT *result)
{
    WCHAR unit = (WCHAR)wparam;
    *result = 0;
    if (unit >= 0xD800 && unit < 0xDC00) {
        high_surrogate = unit;
        return true;
    }
    WCHAR units[2];
    int count = 0;
    WCHAR high = high_surrogate;
    high_surrogate = 0;
    if (high && unit >= 0xDC00 && unit < 0xE000) {
        units[count++] = high;
        units[count++] = unit;
    } else {
        units[count++] = unit;
    }
    char *text = from_wide(units, count);
    /* Any control character (lossy decoding never yields one). */
    for (const unsigned char *at = (const unsigned char *)text; *at;) {
        uint32_t c = *at;
        size_t n = 1;
        if (c >= 0xC0 && (c & 0xE0) == 0xC0) {
            c = ((c & 0x1F) << 6) | (at[1] & 0x3F);
            n = 2;
        } else if (c >= 0xE0) {
            n = (c & 0xF0) == 0xE0 ? 3 : 4;
            c = 0x100; /* never a control */
        }
        if (is_control(c)) {
            free(text);
            return true;
        }
        at += n;
    }
    bool has_focus = false;
    node_id id = 0;
    if (app_borrow(app)) {
        if (app->scene.has_focus) {
            w32_view *view = scene_view(&app->scene, app->scene.focus);
            if (view && view->text_input) {
                has_focus = true;
                id = app->scene.focus;
            }
        }
        app_release(app);
    }
    if (has_focus) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_TEXT_COMMITTED};
        event.u.text_committed.id = id;
        event.u.text_committed.text = str_from(text);
        app_emit(app, &event);
    }
    free(text);
    return true;
}

void window_key_from_child(w32_app *app, HWND child, bool pressed, WPARAM wparam, LPARAM lparam)
{
    HWND root = GetAncestor(child, GA_ROOT);
    window_id window = 0;
    bool found = false;
    if (app_borrow(app)) {
        found = find_by_hwnd(app, root, &window);
        app_release(app);
    }
    if (!found)
        return;
    uint32_t bits = (uint32_t)lparam;
    char *name = events_key_name((uint32_t)wparam, (bits >> 16) & 0xFF);
    bool repeat = pressed && (bits & (1u << 30)) != 0;
    emit_key(app, window, pressed, name, events_modifiers(), repeat, true);
    free(name);
}

static bool gesture(w32_app *app, HWND hwnd, window_id window, LPARAM lparam, LRESULT *result)
{
    GESTUREINFO info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    HGESTUREINFO handle = (HGESTUREINFO)lparam;
    if (!GetGestureInfo(handle, &info))
        return false;
    bool zoom = info.dwID == GID_ZOOM, rotate = info.dwID == GID_ROTATE, pan = info.dwID == GID_PAN;
    if (!zoom && !rotate && !pan)
        return false;
    POINT p = {info.ptsLocation.x, info.ptsLocation.y};
    ScreenToClient(hwnd, &p);
    CloseGestureInfoHandle(handle);
    pam_desktop_gesture_phase phase = info.dwFlags & GF_BEGIN ? PAM_DESKTOP_GESTURE_BEGIN
                                      : info.dwFlags & GF_END ? PAM_DESKTOP_GESTURE_END
                                                              : PAM_DESKTOP_GESTURE_UPDATE;
    *result = 0;
    bool has_event = false;
    pam_desktop_backend_event event;
    memset(&event, 0, sizeof event);
    if (pan) {
        pam_desktop_modifiers modifiers = events_modifiers();
        if (app_borrow(app)) {
            w32_window *entry = find_window(app, window);
            if (entry) {
                float scale = window_scale(entry);
                bool had_previous = entry->has_pan_from;
                int32_t from_x = entry->pan_from_x, from_y = entry->pan_from_y;
                entry->has_pan_from = true;
                entry->pan_from_x = p.x;
                entry->pan_from_y = p.y;
                if (phase == PAM_DESKTOP_GESTURE_END)
                    entry->has_pan_from = false;
                if (had_previous && phase != PAM_DESKTOP_GESTURE_BEGIN) {
                    point delta = pt((float)(from_x - p.x) / scale, (float)(from_y - p.y) / scale);
                    if (!point_eq(delta, pt(0.0f, 0.0f))) {
                        point position = pt((float)p.x / scale, (float)p.y / scale);
                        node_vec path = entry->path;
                        entry->path = (node_vec){0};
                        scene_hit_path(&app->scene, window, position, &path);
                        w32_scroll_context scrolling = app_scrolling(app);
                        bool consumed = scroll_wheel(&scrolling, path.data, path.len, delta, false);
                        entry = find_window(app, window);
                        if (entry) {
                            VEC_FREE(entry->path);
                            entry->path = path;
                        } else {
                            VEC_FREE(path);
                        }
                        app_schedule_scroll_work(app);
                        if (!consumed) {
                            has_event = true;
                            event.kind = PAM_DESKTOP_EVENT_WHEEL;
                            event.u.wheel.window = window;
                            event.u.wheel.position = position;
                            event.u.wheel.delta = delta;
                            event.u.wheel.modifiers = modifiers;
                        }
                    }
                }
            }
            app_release(app);
        }
        if (has_event)
            app_emit(app, &event);
        return true;
    }
    double argument = (double)(info.ullArguments & 0xFFFFFFFFull);
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            float scale = window_scale(entry);
            point position = pt((float)p.x / scale, (float)p.y / scale);
            has_event = true;
            if (zoom) {
                if (phase == PAM_DESKTOP_GESTURE_BEGIN)
                    entry->gesture_start = argument > 1.0 ? argument : 1.0;
                float factor = (float)(argument / entry->gesture_start);
                event.kind = PAM_DESKTOP_EVENT_MAGNIFY;
                event.u.magnify.window = window;
                event.u.magnify.position = position;
                event.u.magnify.phase = phase;
                event.u.magnify.value = phase == PAM_DESKTOP_GESTURE_BEGIN ? 1.0f : factor;
            } else {
                const double pi = 3.14159265358979323846;
                double angle = (argument / 65535.0) * 4.0 * pi - 2.0 * pi;
                event.kind = PAM_DESKTOP_EVENT_ROTATE;
                event.u.rotate.window = window;
                event.u.rotate.position = position;
                event.u.rotate.phase = phase;
                event.u.rotate.value = phase == PAM_DESKTOP_GESTURE_BEGIN ? 0.0f : (float)-angle;
            }
        }
        app_release(app);
    }
    if (has_event)
        app_emit(app, &event);
    return true;
}

static LRESULT frameless_hit_test(HWND hwnd, LPARAM lparam, uint32_t dpi, bool resizable)
{
    int32_t x, y;
    lparam_point(lparam, &x, &y);
    RECT r = {0};
    GetWindowRect(hwnd, &r);
    int32_t border = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    bool maximized = IsZoomed(hwnd) != 0;
    if (!resizable || maximized)
        return HTCLIENT;
    bool left = x < r.left + border, right = x >= r.right - border;
    bool top = y < r.top + border, bottom = y >= r.bottom - border;
    if (left && top)
        return HTTOPLEFT;
    if (right && top)
        return HTTOPRIGHT;
    if (left && bottom)
        return HTBOTTOMLEFT;
    if (right && bottom)
        return HTBOTTOMRIGHT;
    if (left)
        return HTLEFT;
    if (right)
        return HTRIGHT;
    if (top)
        return HTTOP;
    if (bottom)
        return HTBOTTOM;
    return HTCLIENT;
}

void window_paint(w32_app *app, HWND hwnd, window_id window)
{
    ValidateRect(hwnd, NULL);
    if (!app_borrow(app)) {
        app_note_missed_paint(app);
        return;
    }
    w32_window *entry = find_window(app, window);
    bool needs_natives = entry && entry->natives_dirty;
    if (entry)
        entry->natives_dirty = false;
    app_release(app);
    if (needs_natives)
        native_sync(app, window);
    bool lost = false;
    if (!app_borrow(app)) {
        app_note_missed_paint(app);
        return;
    }
    entry = find_window(app, window);
    if (entry) {
        bool never_presented = !entry->surface || !entry->surface->presented;
        bool minimized = IsIconic(entry->hwnd) != 0;
        if (!(minimized || (entry->dirty.kind == DAMAGE_CLEAN && !never_presented)))
            lost = render_window(app, window) == OUTCOME_DEVICE_LOST;
    }
    app_release(app);
    if (lost)
        media_recover(app);
}

static void resized(w32_app *app, HWND hwnd, window_id window, uint32_t kind)
{
    if (kind == SIZE_MINIMIZED) {
        report_state(app, window);
        return;
    }
    uint32_t width, height;
    client_size(hwnd, &width, &height);
    bool changed = false;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_RESIZED};
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            float scale = window_scale(entry);
            size2 size = sz((float)width / scale, (float)height / scale);
            changed = entry->pixel_width != width || entry->pixel_height != height;
            entry->pixel_width = width;
            entry->pixel_height = height;
            entry->size = size;
            scene_damage_all(&app->scene, window);
            app_resume_frames(app);
            event.u.window_resized.window = window;
            event.u.window_resized.size = size;
            event.u.window_resized.scale = scale;
        }
        app_release(app);
    }
    if (changed)
        app_emit(app, &event);
    report_state(app, window);
}

static void dpi_changed(w32_app *app, HWND hwnd, window_id window, WPARAM wparam, LPARAM lparam)
{
    uint32_t dpi = hiword(wparam);
    if (dpi < 96)
        dpi = 96;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            entry->dpi = dpi;
            if (entry->surface)
                RELEASE(entry->surface->target);
        }
        scene_damage_all(&app->scene, window);
        app_release(app);
    }
    RECT suggested = *(const RECT *)lparam;
    SetWindowPos(hwnd, NULL, suggested.left, suggested.top, suggested.right - suggested.left,
                 suggested.bottom - suggested.top, SWP_NOZORDER | SWP_NOACTIVATE);
    uint32_t width, height;
    client_size(hwnd, &width, &height);
    bool has_event = false;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_RESIZED};
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            float scale = window_scale(entry);
            entry->pixel_width = width;
            entry->pixel_height = height;
            entry->size = sz((float)width / scale, (float)height / scale);
            entry->natives_dirty = true;
            has_event = true;
            event.u.window_resized.window = window;
            event.u.window_resized.size = entry->size;
            event.u.window_resized.scale = scale;
        }
        app_release(app);
    }
    if (has_event)
        app_emit(app, &event);
}

static void destroyed(w32_app *app, HWND hwnd, window_id window)
{
    dragdrop_revoke(hwnd);
    bool known = false;
    size_t remaining = 0;
    if (app_borrow(app)) {
        for (size_t i = 0; i < app->scene.windows.len; i++) {
            w32_window *entry = app->scene.windows.data[i];
            if (entry->id != window)
                continue;
            memmove(&app->scene.windows.data[i], &app->scene.windows.data[i + 1],
                    (app->scene.windows.len - i - 1) * sizeof(w32_window *));
            app->scene.windows.len--;
            node_vec layers = {0};
            if (entry->has_root)
                VEC_PUSH(layers, entry->root);
            for (size_t k = 0; k < entry->overlays.len; k++)
                VEC_PUSH(layers, entry->overlays.data[k]);
            for (size_t k = 0; k < layers.len; k++) {
                w32_view *view = scene_view(&app->scene, layers.data[k]);
                if (view)
                    view->has_layer_of = false;
            }
            VEC_FREE(layers);
            surface_free(entry->surface);
            VEC_FREE(entry->overlays);
            VEC_FREE(entry->path);
            if (entry->automation)
                ((IUnknown *)entry->automation)->lpVtbl->Release((IUnknown *)entry->automation);
            free(entry);
            break;
        }
        native_parent_destroyed(app, hwnd);
        remaining = app->scene.windows.len;
        known = true;
        app_release(app);
    }
    web_close_retired();
    accessibility_window_destroyed(hwnd);
    if (known && remaining == 0 && !app->quitting)
        PostQuitMessage(0);
}

static bool window_of(w32_app *app, window_id window, w32_window *copy)
{
    bool found = false;
    if (app_borrow(app)) {
        w32_window *entry = find_window(app, window);
        if (entry) {
            *copy = *entry;
            found = true;
        }
        app_release(app);
    }
    return found;
}

/* `handle`: false for None (DefWindowProc). */
static bool handle(w32_app *app, HWND hwnd, window_id window, UINT message, WPARAM wparam, LPARAM lparam,
                   LRESULT *result)
{
    *result = 0;
    switch (message) {
    case WM_PAINT:
        window_paint(app, hwnd, window);
        return true;
    case WM_ERASEBKGND:
        *result = 1;
        return true;
    case WM_SIZE:
        resized(app, hwnd, window, (uint32_t)wparam);
        return true;
    case WM_DPICHANGED:
        dpi_changed(app, hwnd, window, wparam, lparam);
        return true;
    case WM_MOVE:
        web_window_moved(app, window);
        return false;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        return pointer(app, hwnd, window, message, wparam, lparam, result);
    case WM_MOUSELEAVE:
        pointer_left(app, hwnd, window, false);
        return true;
    case WM_XBUTTONUP:
        if (hiword(wparam) == XBUTTON1) {
            pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_BACK_REQUESTED};
            event.u.back_requested.window = window;
            app_emit(app, &event);
        }
        *result = 1;
        return true;
    case WM_APPCOMMAND: {
        uint32_t command = hiword((uintptr_t)lparam) & 0x0FFF;
        if (command == APPCOMMAND_BROWSER_BACKWARD) {
            pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_BACK_REQUESTED};
            event.u.back_requested.window = window;
            app_emit(app, &event);
            *result = 1;
            return true;
        }
        return false;
    }
    case WM_CAPTURECHANGED: {
        bool cancelled = false;
        pam_desktop_pointer_event pointer_event;
        if (app_borrow(app)) {
            uint64_t now = app_now_ms(app);
            w32_window *entry = find_window(app, window);
            if (entry && entry->buttons != 0 && lparam != (LPARAM)hwnd) {
                entry->buttons = 0;
                point position = entry->pointer;
                if (entry->has_bar_drag) {
                    entry->has_bar_drag = false;
                    clear_bar_hold(app, entry->bar_drag.id);
                    app_schedule_scroll_work(app);
                }
                entry = find_window(app, window);
                if (entry && entry->has_scrub) {
                    entry->has_scrub = false;
                    media_scrub(app, entry->scrub, NULL, true);
                }
                pointer_event = (pam_desktop_pointer_event){window,
                                                            PAM_DESKTOP_POINTER_CANCEL,
                                                            position,
                                                            PAM_DESKTOP_POINTER_PRIMARY,
                                                            events_modifiers(),
                                                            1,
                                                            now};
                cancelled = true;
            }
            app_release(app);
        }
        if (cancelled) {
            pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_POINTER};
            event.u.pointer = pointer_event;
            app_emit(app, &event);
        }
        return true;
    }
    case WM_MOUSEWHEEL:
        return wheel(app, hwnd, window, false, wparam, lparam, result);
    case WM_MOUSEHWHEEL:
        return wheel(app, hwnd, window, true, wparam, lparam, result);
    case WM_KEYDOWN:
        return key(app, window, true, false, wparam, lparam, result);
    case WM_KEYUP:
        return key(app, window, false, false, wparam, lparam, result);
    case WM_SYSKEYDOWN:
        return key(app, window, true, true, wparam, lparam, result);
    case WM_SYSKEYUP:
        return key(app, window, false, true, wparam, lparam, result);
    case WM_CHAR:
        return character(app, wparam, result);
    case WM_SYSCHAR:
        return !(has_menu(hwnd) || wparam == 0x20);
    case WM_GESTURENOTIFY: {
        GESTURECONFIG wanted[2] = {
            {GID_ROTATE, GC_ROTATE, 0},
            {GID_PAN,
             GC_PAN | GC_PAN_WITH_SINGLE_FINGER_VERTICALLY | GC_PAN_WITH_SINGLE_FINGER_HORIZONTALLY |
                 GC_PAN_WITH_INERTIA,
             GC_PAN_WITH_GUTTER}};
        SetGestureConfig(hwnd, 0, 2, wanted, sizeof(GESTURECONFIG));
        return false;
    }
    case WM_GESTURE:
        return gesture(app, hwnd, window, lparam, result);
    case WM_SETCURSOR:
        if (loword((uintptr_t)lparam) == HTCLIENT && wparam == (WPARAM)hwnd) {
            w32_window copy;
            if (!window_of(app, window, &copy))
                return false;
            apply_cursor(copy.cursor);
            *result = 1;
            return true;
        }
        return false;
    case WM_ACTIVATE: {
        bool active = loword(wparam) != WA_INACTIVE;
        HWND focused = GetFocus();
        HWND focused_child = !active && focused != hwnd && IsChild(hwnd, focused) ? focused : NULL;
        bool has_tooltip = false;
        HWND tooltip = NULL;
        if (app_borrow(app)) {
            w32_window *entry = find_window(app, window);
            if (entry) {
                entry->active = active;
                entry->state.focused = active;
                if (!active) {
                    entry->focus_restore = focused_child;
                    entry->has_tooltip_node = false;
                }
                has_tooltip = true;
                tooltip = entry->tooltip;
            }
            app_release(app);
        }
        if (!active && has_tooltip) {
            RECT none = {0};
            update_tooltip(tooltip, hwnd, NULL, none);
        }
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED};
        event.u.window_focus_changed.window = window;
        event.u.window_focus_changed.focused = active;
        app_emit(app, &event);
        return false;
    }
    case WM_SETFOCUS: {
        HWND restore = NULL;
        if (app_borrow(app)) {
            w32_window *entry = find_window(app, window);
            if (entry) {
                restore = entry->focus_restore;
                entry->focus_restore = NULL;
            }
            app_release(app);
        }
        if (restore && IsWindow(restore) && IsChild(hwnd, restore))
            SetFocus(restore);
        return true;
    }
    case WM_CLOSE: {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED};
        event.u.window_close_requested.window = window;
        app_emit(app, &event);
        return true;
    }
    case WM_DESTROY:
        destroyed(app, hwnd, window);
        return true;
    case WM_GETMINMAXINFO: {
        w32_window copy;
        if (!window_of(app, window, &copy) || !copy.has_min_size)
            return false;
        int32_t width, height;
        outer_size(copy.min_size, window_style(copy.resizable), has_menu(hwnd), copy.decorated, copy.dpi, &width,
                   &height);
        MINMAXINFO *info = (MINMAXINFO *)lparam;
        info->ptMinTrackSize.x = width;
        info->ptMinTrackSize.y = height;
        return true;
    }
    case WM_NCCALCSIZE: {
        if (wparam == 0)
            return false;
        w32_window copy;
        if (!window_of(app, window, &copy))
            return false;
        if (copy.decorated || copy.fullscreen)
            return false;
        WINDOWPLACEMENT placement;
        memset(&placement, 0, sizeof placement);
        placement.length = sizeof placement;
        GetWindowPlacement(hwnd, &placement);
        if (placement.showCmd == SW_SHOWMAXIMIZED) {
            NCCALCSIZE_PARAMS *parameters = (NCCALCSIZE_PARAMS *)lparam;
            int32_t padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, copy.dpi);
            int32_t frame_x = GetSystemMetricsForDpi(SM_CXFRAME, copy.dpi) + padding;
            int32_t frame_y = GetSystemMetricsForDpi(SM_CYFRAME, copy.dpi) + padding;
            parameters->rgrc[0].left += frame_x;
            parameters->rgrc[0].right -= frame_x;
            parameters->rgrc[0].top += frame_y;
            parameters->rgrc[0].bottom -= frame_y;
        }
        return true;
    }
    case WM_NCACTIVATE: {
        w32_window copy;
        if (!window_of(app, window, &copy))
            return false;
        if (copy.decorated) {
            if (!(app->menus_dark && has_menu(hwnd)))
                return false;
            *result = DefWindowProcW(hwnd, message, wparam, lparam);
            menu_theme_paint_bar_edge(hwnd);
            return true;
        }
        *result = DefWindowProcW(hwnd, message, wparam, -1);
        return true;
    }
    case WM_NCPAINT:
        if (app->menus_dark && has_menu(hwnd)) {
            *result = DefWindowProcW(hwnd, message, wparam, lparam);
            menu_theme_paint_bar_edge(hwnd);
            return true;
        }
        return false;
    case WM_UAHDRAWMENU:
    case WM_UAHDRAWMENUITEM:
        if (app->menus_dark)
            return menu_theme_draw_bar(hwnd, message, lparam);
        return false;
    case WM_NCHITTEST: {
        w32_window copy;
        if (!window_of(app, window, &copy))
            return false;
        if (copy.decorated || copy.fullscreen)
            return false;
        *result = frameless_hit_test(hwnd, lparam, copy.dpi, copy.resizable);
        return true;
    }
    case WM_COMMAND:
        if (lparam == 0)
            shell_menu_command(app, window, loword(wparam));
        else
            input_notification(app, (HWND)lparam, hiword(wparam));
        return true;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        return input_control_colors(app, (HWND)lparam, wparam, result);
    case WM_SETTINGCHANGE:
        if (lparam != 0 && !wcscmp((const WCHAR *)lparam, L"ImmersiveColorSet"))
            shell_system_appearance_changed(app);
        shell_system_metrics_changed(app);
        return false;
    case WM_GETOBJECT:
        return accessibility_get_object(app, hwnd, window, wparam, lparam, result);
    default:
        return false;
    }
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE) {
        const CREATESTRUCTW *create = (const CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)create->lpCreateParams);
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    w32_app *app = app_current();
    if (!app)
        return DefWindowProcW(hwnd, message, wparam, lparam);
    window_id window = (window_id)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (window == 0)
        return DefWindowProcW(hwnd, message, wparam, lparam);
    LRESULT result = 0;
    bool handled = handle(app, hwnd, window, message, wparam, lparam, &result);
    bool from_control = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORSTATIC || message == WM_PARENTNOTIFY ||
                        message == WM_NOTIFY || (message == WM_COMMAND && lparam != 0);
    if (from_control)
        app_post_pump_if_pending(app);
    else
        app_pump(app);
    return handled ? result : DefWindowProcW(hwnd, message, wparam, lparam);
}

void window_close_all(w32_app *app)
{
    node_vec windows = {0};
    if (app_borrow(app)) {
        for (size_t i = 0; i < app->scene.windows.len; i++)
            VEC_PUSH(windows, app->scene.windows.data[i]->id);
        app_release(app);
    }
    for (size_t i = 0; i < windows.len; i++)
        window_close(app, windows.data[i]);
    VEC_FREE(windows);
}

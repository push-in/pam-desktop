/* shell.rs: the desktop shell on Win32: the menu bar and its accelerators,
 * context menus, the notification area icon, file dialogs, notifications,
 * alerts, the clipboard, global hot keys and the system appearance.
 *
 * Everything modal (menus, dialogs) runs from deferred tasks, never from
 * inside a backend method: the runtime is not on the stack while a nested
 * message loop spins. */
#include "w32.h"
#include "winrt_min.h"

#include <commctrl.h>
#include <shobjidl.h>

#define TRAY_CLASS L"PamDesktopTray"
#define TRAY_ICON_ID 1
/* The icon was activated with the keyboard (NIN_SELECT | NINF_KEY). */
#define NIN_KEYSELECT_ (NIN_SELECT | 0x1)
/* Toasts kept alive so their activation handlers still fire. */
#define TOAST_HISTORY 16

/* What choosing a menu item does: report the id, or run a role. */
typedef struct menu_item {
    bool report;
    char *id;
    int8_t role;
    /* PAM_DESKTOP_UNSET: not a check item. */
    int8_t checked;
} menu_item;

typedef VEC(menu_item) menu_items;

typedef struct menu_bar {
    HMENU menu;
    HACCEL accelerators;
    /* Item `n` has command id `n + 1`. */
    menu_items items;
} menu_bar;

typedef struct tray {
    HICON icon;
    /* The icon was made by us and must be destroyed. */
    bool owns_icon;
    char *tooltip;
    pam_desktop_menu_node *menu;
    size_t menu_count;
    /* Shown only to carry a balloon notification. */
    bool temporary;
    /* The notification the balloon on screen stands for. */
    char *balloon;
} tray;

struct w32_shell {
    menu_bar *menu_bar;
    tray *tray;
    /* The hidden window notification area messages go to, made once. */
    HWND tray_window;
    /* Registered global hot keys: their id is the index plus one. */
    VEC(char *) hot_keys;
    ITaskbarList3 *taskbar;
    VEC(void *) toasts;
    /* Broadcast when the taskbar is recreated (Explorer restarted). */
    UINT taskbar_created;
};

w32_shell *shell_new(void) { return calloc(1, sizeof(w32_shell)); }

static void items_clear(menu_items *items)
{
    for (size_t i = 0; i < items->len; i++)
        free(items->data[i].id);
    VEC_FREE(*items);
}

static void tray_free(tray *t)
{
    if (!t)
        return;
    free(t->tooltip);
    free(t->balloon);
    menu_free(t->menu, t->menu_count);
    free(t);
}

void shell_free(w32_shell *shell)
{
    if (!shell)
        return;
    if (shell->menu_bar) {
        items_clear(&shell->menu_bar->items);
        free(shell->menu_bar);
    }
    tray_free(shell->tray);
    for (size_t i = 0; i < shell->hot_keys.len; i++)
        free(shell->hot_keys.data[i]);
    VEC_FREE(shell->hot_keys);
    RELEASE(shell->taskbar);
    for (size_t i = 0; i < shell->toasts.len; i++)
        RELEASE(shell->toasts.data[i]);
    VEC_FREE(shell->toasts);
    free(shell);
}

static char *cstr(pam_desktop_str text)
{
    char *out = malloc(text.len + 1);
    if (text.len)
        memcpy(out, text.ptr, text.len);
    out[text.len] = 0;
    return out;
}


static bool registry_dword(const WCHAR *path, const WCHAR *value, DWORD *out)
{
    DWORD data = 0, size = sizeof data;
    if (RegGetValueW(HKEY_CURRENT_USER, path, value, RRF_RT_REG_DWORD, NULL, &data, &size) != ERROR_SUCCESS)
        return false;
    *out = data;
    return true;
}

bool shell_system_prefers_dark(void)
{
    DWORD value;
    return registry_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                          &value) &&
           value == 0;
}

float shell_text_scale(void)
{
    DWORD percent;
    if (!registry_dword(L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", &percent))
        return 1.0f;
    return clampf((float)percent / 100.0f, 0.5f, 4.0f);
}

bool shell_reduced_motion(void)
{
    BOOL enabled = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && !enabled;
}

float shell_refresh_rate(HWND hwnd)
{
    MONITORINFOEXW info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    DEVMODEW mode;
    memset(&mode, 0, sizeof mode);
    mode.dmSize = sizeof mode;
    bool found = GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&info) &&
                 EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    return found && mode.dmDisplayFrequency > 1 ? (float)mode.dmDisplayFrequency : 60.0f;
}

void shell_apply_title_bar_theme(HWND hwnd, bool dark)
{
    BOOL value = dark;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &value, sizeof value)))
        DwmSetWindowAttribute(hwnd, 19, &value, sizeof value);
}

static void refresh_appearance(w32_app *app)
{
    if (!app_borrow(app))
        return;
    bool dark = app_dark(app);
    app->theme = theme_new(dark);
    uint64_t key;
    void *value;
    for (size_t at = 0; map_next(&app->scene.views, &at, &key, &value);) {
        w32_view *view = value;
        if (view->text)
            view->text->colored_for = 0;
    }
    VEC(HWND) windows = {0};
    for (size_t i = 0; i < app->scene.windows.len; i++) {
        scene_damage_all(&app->scene, app->scene.windows.data[i]->id);
        VEC_PUSH(windows, app->scene.windows.data[i]->hwnd);
    }
    app_release(app);
    for (size_t i = 0; i < windows.len; i++)
        shell_apply_title_bar_theme(windows.data[i], dark);
    menu_theme_apply(app, dark, windows.data, windows.len);
    VEC_FREE(windows);
}

void shell_set_appearance(w32_app *app, int8_t dark)
{
    bool changed = false;
    if (app_borrow(app)) {
        changed = app->forced_dark != dark;
        app->forced_dark = dark;
        app_release(app);
    }
    if (changed)
        refresh_appearance(app);
}

void shell_system_metrics_changed(w32_app *app)
{
    bool motion = shell_reduced_motion();
    float scale = shell_text_scale();
    bool changed = false;
    if (app_borrow(app)) {
        changed = app->reduced_motion != motion || fabsf(app->text_scale - scale) > FLT_EPSILON;
        app->reduced_motion = motion;
        app->text_scale = scale;
        app_release(app);
    }
    if (changed) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_METRICS_CHANGED};
        app_emit(app, &event);
    }
}

void shell_system_appearance_changed(w32_app *app)
{
    bool dark = shell_system_prefers_dark();
    bool changed = false;
    if (app_borrow(app)) {
        app->reduced_motion = shell_reduced_motion();
        changed = app->system_dark != dark;
        app->system_dark = dark;
        app_release(app);
    }
    if (changed) {
        refresh_appearance(app);
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_APPEARANCE_CHANGED};
        event.u.appearance_changed.dark = dark;
        app_emit(app, &event);
    }
}

void shell_clipboard_set_text(w32_app *app, pam_desktop_str text)
{
    WCHAR *units = wide_n(text.ptr, text.len);
    size_t count = wcslen(units) + 1;
    if (OpenClipboard(app->message_window)) {
        EmptyClipboard();
        HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, count * 2);
        if (block) {
            WCHAR *target = GlobalLock(block);
            if (!target) {
                GlobalFree(block);
            } else {
                memcpy(target, units, count * 2);
                GlobalUnlock(block);
                if (!SetClipboardData(CF_UNICODETEXT, block))
                    GlobalFree(block);
            }
        }
        CloseClipboard();
    }
    free(units);
}

/* NULL for None, malloc'ed. */
static char *clipboard_read(w32_app *app)
{
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(app->message_window))
        return NULL;
    char *text = NULL;
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    if (handle) {
        const WCHAR *source = GlobalLock(handle);
        if (source) {
            size_t units = GlobalSize(handle) / 2;
            /* `from_wide`: up to the first NUL. */
            size_t n = 0;
            while (n < units && source[n])
                n++;
            text = from_wide(source, (ptrdiff_t)n);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return text;
}

typedef struct clipboard_request {
    pam_desktop_clipboard_done done;
    void *context;
} clipboard_request;

static void clipboard_task(w32_app *app, void *data)
{
    clipboard_request *request = data;
    char *text = clipboard_read(app);
    if (text) {
        pam_desktop_str value = str_from(text);
        request->done(request->context, &value);
        free(text);
    } else {
        request->done(request->context, NULL);
    }
    app_pump(app);
}

void shell_clipboard_text(w32_app *app, pam_desktop_clipboard_done done, void *context)
{
    clipboard_request *request = malloc(sizeof *request);
    request->done = done;
    request->context = context;
    w32_task task = {clipboard_task, request, NULL};
    app_defer(app, task);
}


/* ---- menus ---------------------------------------------------------------- */

/* Roles that only exist on macOS have no item here. */
static bool role_exists(int8_t role)
{
    return role != PAM_DESKTOP_MENU_ROLE_HIDE && role != PAM_DESKTOP_MENU_ROLE_HIDE_OTHERS &&
           role != PAM_DESKTOP_MENU_ROLE_SHOW_ALL;
}

/* A label as menu text: an ampersand would otherwise mark a mnemonic. */
static char *menu_label(const char *label)
{
    size_t extra = 0;
    for (const char *c = label; *c; c++)
        extra += *c == '&';
    char *out = malloc(strlen(label) + extra + 1), *at = out;
    for (const char *c = label; *c; c++) {
        *at++ = *c;
        if (*c == '&')
            *at++ = '&';
    }
    *at = 0;
    return out;
}

typedef VEC(ACCEL) accel_table;

/* Builds a native menu. Items get command ids `items.len` (1-based);
   accelerators are collected when `accelerators` is given. */
static HMENU build_menu(const pam_desktop_menu_node *nodes, size_t count, bool popup, menu_items *items,
                        accel_table *accelerators)
{
    HMENU menu = popup ? CreatePopupMenu() : CreateMenu();
    if (!menu)
        return NULL;
    for (size_t i = 0; i < count; i++) {
        const pam_desktop_menu_node *node = &nodes[i];
        if (node->kind == PAM_DESKTOP_MENU_SEPARATOR) {
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        } else if (node->kind == PAM_DESKTOP_MENU_SUBMENU) {
            HMENU submenu = build_menu(node->children, node->child_count, true, items, accelerators);
            if (!submenu)
                continue;
            char *raw = cstr(node->label), *label = menu_label(raw);
            WCHAR *text = wide(label);
            UINT flags = MF_POPUP | (node->enabled ? 0 : MF_GRAYED);
            if (!AppendMenuW(menu, flags, (UINT_PTR)submenu, text))
                DestroyMenu(submenu);
            free(text);
            free(label);
            free(raw);
        } else {
            if (node->role != PAM_DESKTOP_UNSET && !role_exists(node->role))
                continue;
            menu_item item = {node->role == PAM_DESKTOP_UNSET, node->role == PAM_DESKTOP_UNSET ? cstr(node->id) : NULL,
                              node->role, node->checked};
            VEC_PUSH(*items, item);
            size_t command = items->len;
            char *raw = cstr(node->label);
            char *localized = pam_desktop_i18n_menu_label(raw, node->role, NULL);
            char *text = menu_label(localized);
            free(localized);
            free(raw);
            if (node->has_accelerator) {
                char *shortcut = events_accelerator_label(&node->accelerator);
                size_t a = strlen(text), b = strlen(shortcut);
                text = realloc(text, a + b + 2);
                text[a] = '\t';
                memcpy(text + a + 1, shortcut, b + 1);
                free(shortcut);
                /* The Windows key cannot be part of an accelerator table. */
                char *key_name = cstr(node->accelerator.key);
                uint16_t key;
                if (accelerators && events_virtual_key(key_name, &key) && !node->accelerator.modifiers.meta &&
                    command <= UINT16_MAX) {
                    BYTE flags = FVIRTKEY;
                    if (node->accelerator.modifiers.control)
                        flags |= FCONTROL;
                    if (node->accelerator.modifiers.alt)
                        flags |= FALT;
                    if (node->accelerator.modifiers.shift)
                        flags |= FSHIFT;
                    ACCEL accel = {flags, key, (WORD)command};
                    VEC_PUSH(*accelerators, accel);
                }
                free(key_name);
            }
            WCHAR *wtext = wide(text);
            UINT flags = MF_STRING;
            if (!node->enabled)
                flags |= MF_GRAYED;
            if (node->checked == 1)
                flags |= MF_CHECKED;
            AppendMenuW(menu, flags, command, wtext);
            free(wtext);
            free(text);
        }
    }
    return menu;
}

static bool main_window(w32_app *app, HWND *hwnd, bool *decorated)
{
    bool found = false;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, PAM_DESKTOP_MAIN_WINDOW);
        if (entry) {
            *hwnd = entry->hwnd;
            *decorated = entry->decorated;
            found = true;
        }
        app_release(app);
    }
    return found;
}

/* Attaching or removing the menu bar of a normal window keeps its client
   area: the bar is added to the frame, as the window's size is its content's.
   (Rust let the bar take the content's top rows; with the remembered size,
   the content then shrank by one bar on every launch.) */
static void keep_client_size(HWND hwnd, bool had_menu, const RECT *before)
{
    bool has_menu = GetMenu(hwnd) != NULL;
    if (had_menu == has_menu || IsZoomed(hwnd) || IsIconic(hwnd) || before->right <= 0 || before->bottom <= 0)
        return;
    RECT after = {0};
    GetClientRect(hwnd, &after);
    if (after.right == before->right && after.bottom == before->bottom)
        return;
    RECT frame = {0, 0, before->right, before->bottom};
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!AdjustWindowRectExForDpi(&frame, style, has_menu, ex_style, GetDpiForWindow(hwnd)))
        return;
    SetWindowPos(hwnd, NULL, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Backend::set_menu_bar. Runs outside any state borrow. */
void shell_set_menu_bar(w32_app *app, pam_desktop_menu menu)
{
    menu_bar *built = NULL;
    if (menu.count) {
        menu_items items = {0};
        accel_table table = {0};
        HMENU handle = build_menu(menu.nodes, menu.count, false, &items, &table);
        if (handle) {
            built = calloc(1, sizeof *built);
            built->menu = handle;
            built->accelerators = table.len ? CreateAcceleratorTableW(table.data, (int)table.len) : NULL;
            built->items = items;
        } else {
            items_clear(&items);
        }
        VEC_FREE(table);
    }
    HMENU attach = built ? built->menu : NULL;
    /* `built` stays set only when the state could not be borrowed. */
    menu_bar *previous = NULL;
    if (app_borrow(app)) {
        previous = app->shell->menu_bar;
        app->shell->menu_bar = built;
        app_release(app);
        built = NULL;
    }
    /* Changing the menu resizes the client area, so no state borrow is held. */
    HWND hwnd;
    bool decorated;
    if (main_window(app, &hwnd, &decorated) && decorated) {
        /* A window that draws its own frame has no place for a menu bar;
           its accelerators still work. */
        RECT before = {0};
        bool had_menu = GetMenu(hwnd) != NULL;
        GetClientRect(hwnd, &before);
        SetMenu(hwnd, attach);
        DrawMenuBar(hwnd);
        keep_client_size(hwnd, had_menu, &before);
    }
    menu_bar *drops[2] = {previous, built};
    for (int i = 0; i < 2; i++) {
        if (!drops[i])
            continue;
        DestroyMenu(drops[i]->menu);
        if (drops[i]->accelerators)
            DestroyAcceleratorTable(drops[i]->accelerators);
        items_clear(&drops[i]->items);
        free(drops[i]);
    }
}

/* Lets the menu bar's accelerators see a message before it is dispatched. */
bool shell_translate_accelerator(w32_app *app, const MSG *message)
{
    if (message->message != WM_KEYDOWN && message->message != WM_SYSKEYDOWN)
        return false;
    HACCEL accelerators = NULL;
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, PAM_DESKTOP_MAIN_WINDOW);
        if (app->shell->menu_bar && app->shell->menu_bar->accelerators && entry) {
            accelerators = app->shell->menu_bar->accelerators;
            hwnd = entry->hwnd;
        }
        app_release(app);
    }
    if (!accelerators)
        return false;
    pam_desktop_modifiers modifiers = events_modifiers();
    /* While a text control has the focus, plain keys are typing. */
    HWND focused = GetFocus();
    bool typing = focused != hwnd && focused;
    bool function_key = message->wParam >= 0x70 && message->wParam <= 0x87;
    if (typing && !modifiers.control && !modifiers.alt && !function_key)
        return false;
    return TranslateAcceleratorW(hwnd, accelerators, (MSG *)message) != 0;
}

static void emit_menu_action(w32_app *app, const char *id)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_MENU_ACTION};
    event.u.menu_action.id = str_from(id);
    app_emit(app, &event);
}

static void run_role(w32_app *app, window_id window, int8_t role)
{
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, window);
        hwnd = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    pam_desktop_window_command command;
    memset(&command, 0, sizeof command);
    switch (role) {
    case PAM_DESKTOP_MENU_ROLE_QUIT:
    case PAM_DESKTOP_MENU_ROLE_CLOSE_WINDOW: {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED};
        event.u.window_close_requested.window = PAM_DESKTOP_MAIN_WINDOW;
        app_emit(app, &event);
        break;
    }
    /* The EDIT control has a single undo level: undoing again redoes. */
    case PAM_DESKTOP_MENU_ROLE_UNDO:
    case PAM_DESKTOP_MENU_ROLE_REDO: input_edit_command(EM_UNDO); break;
    case PAM_DESKTOP_MENU_ROLE_CUT: input_edit_command(WM_CUT); break;
    case PAM_DESKTOP_MENU_ROLE_COPY: input_edit_command(WM_COPY); break;
    case PAM_DESKTOP_MENU_ROLE_PASTE: input_edit_command(WM_PASTE); break;
    case PAM_DESKTOP_MENU_ROLE_SELECT_ALL: input_edit_command(EM_SETSEL); break;
    case PAM_DESKTOP_MENU_ROLE_MINIMIZE:
        command.kind = PAM_DESKTOP_WINDOW_MINIMIZE;
        window_command(app, window, &command);
        break;
    case PAM_DESKTOP_MENU_ROLE_ZOOM:
        command.kind = hwnd && IsZoomed(hwnd) ? PAM_DESKTOP_WINDOW_RESTORE : PAM_DESKTOP_WINDOW_MAXIMIZE;
        window_command(app, window, &command);
        break;
    case PAM_DESKTOP_MENU_ROLE_TOGGLE_FULL_SCREEN:
        command.kind = PAM_DESKTOP_WINDOW_SET_FULL_SCREEN;
        command.flag = !window_state_of(app, window).full_screen;
        window_command(app, window, &command);
        break;
    /* The application decides what these show. */
    case PAM_DESKTOP_MENU_ROLE_ABOUT: emit_menu_action(app, "role:about"); break;
    case PAM_DESKTOP_MENU_ROLE_PREFERENCES: emit_menu_action(app, "role:preferences"); break;
    default: break;
    }
}

/* WM_COMMAND from the menu bar or one of its accelerators. */
void shell_menu_command(w32_app *app, window_id window, uint32_t command)
{
    bool chosen = false, report = false, toggled = false, checked = false;
    char *id = NULL;
    int8_t role = PAM_DESKTOP_UNSET;
    HMENU menu = NULL;
    if (app_borrow(app)) {
        menu_bar *bar = app->shell->menu_bar;
        if (bar && command >= 1 && command <= bar->items.len) {
            menu_item *item = &bar->items.data[command - 1];
            /* Check items flip at once; the application confirms with its next menu. */
            if (item->checked != PAM_DESKTOP_UNSET) {
                item->checked = !item->checked;
                toggled = true;
                checked = item->checked;
            }
            report = item->report;
            id = item->id ? _strdup(item->id) : NULL;
            role = item->role;
            menu = bar->menu;
            chosen = true;
        }
        app_release(app);
    }
    if (!chosen)
        return;
    if (toggled)
        CheckMenuItem(menu, command, MF_BYCOMMAND | (checked ? MF_CHECKED : MF_UNCHECKED));
    if (report)
        emit_menu_action(app, id);
    else
        run_role(app, window, role);
    free(id);
}

/* Shows a popup menu at a screen position; returns the chosen item (its id
   or role) or false. */
static bool track_menu(HWND owner, const pam_desktop_menu_node *nodes, size_t count, int x, int y,
                       menu_item *chosen)
{
    menu_items items = {0};
    HMENU handle = build_menu(nodes, count, true, &items, NULL);
    if (!handle) {
        items_clear(&items);
        return false;
    }
    /* The owner must be the foreground window or the menu does not close
       when the user clicks elsewhere. */
    SetForegroundWindow(owner);
    int command = (int)TrackPopupMenuEx(handle, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, owner, NULL);
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(handle);
    bool found = command >= 1 && (size_t)command <= items.len;
    if (found) {
        *chosen = items.data[command - 1];
        items.data[command - 1].id = NULL;
    }
    items_clear(&items);
    return found;
}

typedef struct popup_request {
    window_id window;
    point position;
    pam_desktop_menu_node *menu;
    size_t count;
    pam_desktop_menu_done done;
    void *context;
} popup_request;

static void popup_request_free(void *data)
{
    popup_request *request = data;
    menu_free(request->menu, request->count);
    free(request);
}

static void popup_task(w32_app *app, void *data)
{
    popup_request *request = data;
    HWND hwnd = NULL;
    float scale = 1.0f;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, request->window);
        if (entry) {
            hwnd = entry->hwnd;
            scale = window_scale(entry);
        }
        app_release(app);
    }
    if (!hwnd) {
        request->done(request->context, NULL);
        return;
    }
    POINT p = {sat_i32(roundf(request->position.x * scale)), sat_i32(roundf(request->position.y * scale))};
    ClientToScreen(hwnd, &p);
    menu_item chosen;
    if (track_menu(hwnd, request->menu, request->count, p.x, p.y, &chosen)) {
        if (chosen.report) {
            pam_desktop_str id = str_from(chosen.id);
            request->done(request->context, &id);
        } else {
            run_role(app, request->window, chosen.role);
            request->done(request->context, NULL);
        }
        free(chosen.id);
    } else {
        request->done(request->context, NULL);
    }
    app_pump(app);
}

/* Backend::popup_menu. */
void shell_popup_menu(w32_app *app, window_id window, point position, pam_desktop_menu menu,
                      pam_desktop_menu_done done, void *context)
{
    popup_request *request = calloc(1, sizeof *request);
    request->window = window;
    request->position = position;
    request->menu = menu_copy(menu.nodes, menu.count);
    request->count = menu.count;
    request->done = done;
    request->context = context;
    app_defer(app, (w32_task){popup_task, request, popup_request_free});
}

/* ---- notification area ------------------------------------------------------ */

static NOTIFYICONDATAW tray_data(HWND window)
{
    NOTIFYICONDATAW data;
    memset(&data, 0, sizeof data);
    data.cbSize = sizeof data;
    data.hWnd = window;
    data.uID = TRAY_ICON_ID;
    return data;
}

static void copy_text(WCHAR *target, size_t capacity, const char *text)
{
    WCHAR *units = wide(text);
    size_t limit = capacity ? capacity - 1 : 0, n = wcslen(units);
    if (n > limit)
        n = limit;
    /* Never cut a surrogate pair in half. */
    if (n && units[n - 1] >= 0xD800 && units[n - 1] < 0xDC00)
        n--;
    memcpy(target, units, n * sizeof(WCHAR));
    target[n] = 0;
    free(units);
}

/* The icon of the executable, or the generic application icon, and whether
   it must be destroyed (an extracted icon is ours, a stock one is not). */
static HICON application_icon(bool *owns)
{
    WCHAR path[1024];
    DWORD length = GetModuleFileNameW(NULL, path, 1024);
    if (length > 0 && length < 1024) {
        HICON small = NULL;
        if (ExtractIconExW(path, 0, NULL, &small, 1) > 0 && small) {
            *owns = true;
            return small;
        }
    }
    *owns = false;
    return LoadIconW(NULL, IDI_APPLICATION);
}

/* Decodes an image file into a small icon. */
static HICON icon_from_file(const char *path)
{
    WCHAR *wpath = wide(path);
    uint32_t width = (uint32_t)(GetSystemMetrics(SM_CXSMICON) > 16 ? GetSystemMetrics(SM_CXSMICON) : 16);
    uint32_t height = (uint32_t)(GetSystemMetrics(SM_CYSMICON) > 16 ? GetSystemMetrics(SM_CYSMICON) : 16);
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *converter = NULL;
    HICON icon = NULL;
    uint8_t *pixels = NULL, *mask_bits = NULL;
    if (FAILED(CoCreateInstance(&PD_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &PD_IID_IWICImagingFactory,
                                (void **)&factory)) ||
        FAILED(IWICImagingFactory_CreateDecoderFromFilename(factory, wpath, NULL, GENERIC_READ,
                                                            WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) ||
        FAILED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler)) ||
        FAILED(IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)frame, width, height,
                                           WICBitmapInterpolationModeFant)) ||
        FAILED(IWICImagingFactory_CreateFormatConverter(factory, &converter)) ||
        FAILED(IWICFormatConverter_Initialize(converter, (IWICBitmapSource *)scaler, &PD_GUID_WICPixelFormat32bppBGRA,
                                              WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeMedianCut)))
        goto done;
    pixels = calloc((size_t)width * height * 4, 1);
    if (FAILED(IWICFormatConverter_CopyPixels(converter, NULL, width * 4, width * height * 4, pixels)))
        goto done;
    {
        HBITMAP colour = CreateBitmap((int)width, (int)height, 1, 32, pixels);
        /* The alpha channel decides transparency; the mask is all zeros (rows
           are padded to 16 bits). */
        mask_bits = calloc((size_t)((width + 15) / 16 * 2 * height), 1);
        HBITMAP mask = CreateBitmap((int)width, (int)height, 1, 1, mask_bits);
        ICONINFO info = {TRUE, 0, 0, mask, colour};
        icon = CreateIconIndirect(&info);
        DeleteObject(colour);
        DeleteObject(mask);
    }
done:
    free(pixels);
    free(mask_bits);
    RELEASE(converter);
    RELEASE(scaler);
    RELEASE(frame);
    RELEASE(decoder);
    RELEASE(factory);
    free(wpath);
    return icon;
}

static LRESULT CALLBACK tray_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

static HWND ensure_tray_window(w32_app *app)
{
    HWND existing = NULL;
    if (app_borrow(app)) {
        existing = app->shell->tray_window;
        app_release(app);
    }
    if (existing)
        return existing;
    WNDCLASSEXW window_class;
    memset(&window_class, 0, sizeof window_class);
    window_class.cbSize = sizeof window_class;
    window_class.lpfnWndProc = tray_proc;
    window_class.hInstance = app->instance;
    window_class.lpszClassName = TRAY_CLASS;
    /* A hidden top-level window (not message-only: it must receive broadcasts
       and be able to own a popup menu). */
    RegisterClassExW(&window_class);
    UINT created = RegisterWindowMessageW(L"TaskbarCreated");
    if (app_borrow(app)) {
        app->shell->taskbar_created = created;
        app_release(app);
    }
    HWND window = CreateWindowExW(0, TRAY_CLASS, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, app->instance, NULL);
    if (!window)
        return NULL;
    if (app_borrow(app)) {
        app->shell->tray_window = window;
        app_release(app);
    }
    return window;
}

/* Adds or updates the icon in the notification area. */
static void show_tray_icon(HWND window, HICON icon, const char *tooltip, bool add)
{
    NOTIFYICONDATAW data = tray_data(window);
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = WM_APP_TRAY;
    data.hIcon = icon;
    copy_text(data.szTip, sizeof data.szTip / sizeof *data.szTip, tooltip);
    if (add) {
        Shell_NotifyIconW(NIM_ADD, &data);
        data.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &data);
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }
}

/* Removes the icon from the notification area and releases it. */
static void remove_tray(HWND window, tray *t)
{
    NOTIFYICONDATAW data = tray_data(window);
    Shell_NotifyIconW(NIM_DELETE, &data);
    if (t->owns_icon && t->icon)
        DestroyIcon(t->icon);
    tray_free(t);
}

/* Backend::set_tray. Runs outside any state borrow. */
void shell_set_tray(w32_app *app, const pam_desktop_tray_config *config)
{
    HWND window = NULL;
    if (config) {
        window = ensure_tray_window(app);
    } else if (app_borrow(app)) {
        window = app->shell->tray_window;
        app_release(app);
    }
    if (!window)
        return;
    if (!config) {
        tray *taken = NULL;
        if (app_borrow(app)) {
            taken = app->shell->tray;
            app->shell->tray = NULL;
            app_release(app);
        }
        if (taken)
            remove_tray(window, taken);
        return;
    }
    HICON icon = NULL;
    bool owns_icon = false;
    if (config->has_icon) {
        char *path = cstr(config->icon);
        icon = icon_from_file(path);
        free(path);
        owns_icon = icon != NULL;
    }
    if (!icon)
        icon = application_icon(&owns_icon);
    tray *fresh = calloc(1, sizeof *fresh);
    fresh->icon = icon;
    fresh->owns_icon = owns_icon;
    fresh->tooltip = cstr(config->tooltip);
    fresh->menu = menu_copy(config->menu.nodes, config->menu.count);
    fresh->menu_count = config->menu.count;
    fresh->balloon = _strdup("");
    tray *previous = NULL;
    bool stored = false;
    if (app_borrow(app)) {
        previous = app->shell->tray;
        app->shell->tray = fresh;
        stored = true;
        app_release(app);
    }
    if (!stored) {
        /* `with_state` failed: the new tray is dropped with its icon handle
           (Rust drops `tray` without destroying the icon). */
        tray_free(fresh);
        return;
    }
    show_tray_icon(window, icon, fresh->tooltip, previous == NULL);
    if (previous) {
        /* The previous icon is no longer shown. */
        if (previous->owns_icon && previous->icon)
            DestroyIcon(previous->icon);
        tray_free(previous);
    }
}

static void emit_simple(w32_app *app, pam_desktop_backend_event_kind kind)
{
    pam_desktop_backend_event event = {.kind = kind};
    app_emit(app, &event);
}

/* An icon that only existed to show a balloon goes away with it. */
static void end_balloon(w32_app *app)
{
    HWND window = NULL;
    tray *temporary = NULL;
    if (app_borrow(app)) {
        window = app->shell->tray_window;
        if (window && app->shell->tray && app->shell->tray->temporary) {
            temporary = app->shell->tray;
            app->shell->tray = NULL;
        }
        app_release(app);
    }
    if (temporary)
        remove_tray(window, temporary);
}

typedef struct tray_menu_request {
    HWND hwnd;
    pam_desktop_menu_node *menu;
    size_t count;
} tray_menu_request;

static void tray_menu_request_free(void *data)
{
    tray_menu_request *request = data;
    menu_free(request->menu, request->count);
    free(request);
}

static void tray_menu_task(w32_app *app, void *data)
{
    tray_menu_request *request = data;
    POINT cursor = {0, 0};
    GetCursorPos(&cursor);
    menu_item chosen;
    if (track_menu(request->hwnd, request->menu, request->count, cursor.x, cursor.y, &chosen)) {
        if (chosen.report)
            emit_menu_action(app, chosen.id);
        else
            run_role(app, PAM_DESKTOP_MAIN_WINDOW, chosen.role);
        free(chosen.id);
    }
    app_pump(app);
}

static void tray_event(w32_app *app, HWND hwnd, uint32_t event)
{
    switch (event) {
    /* Version 4 reports a click as NIN_SELECT (after the raw button messages,
       which are ignored so one click activates once). */
    case NIN_SELECT:
    case NIN_KEYSELECT_:
        emit_simple(app, PAM_DESKTOP_EVENT_TRAY_ACTIVATED);
        app_pump(app);
        break;
    case WM_CONTEXTMENU: {
        tray_menu_request *request = NULL;
        if (app_borrow(app)) {
            tray *t = app->shell->tray;
            if (t && t->menu_count) {
                request = calloc(1, sizeof *request);
                request->hwnd = hwnd;
                request->menu = menu_copy(t->menu, t->menu_count);
                request->count = t->menu_count;
            }
            app_release(app);
        }
        if (request)
            app_defer(app, (w32_task){tray_menu_task, request, tray_menu_request_free});
        break;
    }
    case NIN_BALLOONUSERCLICK: {
        char *id = NULL;
        if (app_borrow(app)) {
            tray *t = app->shell->tray;
            if (t) {
                id = t->balloon;
                t->balloon = _strdup("");
            }
            app_release(app);
        }
        pam_desktop_backend_event activated = {.kind = PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED};
        activated.u.notification_activated.id = str_from(id ? id : "");
        activated.u.notification_activated.action = NULL;
        app_emit(app, &activated);
        free(id);
        end_balloon(app);
        app_pump(app);
        break;
    }
    case NIN_BALLOONTIMEOUT:
    case NIN_BALLOONHIDE: end_balloon(app); break;
    default: break;
    }
}

static LRESULT CALLBACK tray_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    w32_app *app = app_current();
    if (app) {
        if (message == WM_APP_TRAY) {
            /* Version 4 packs the event in the low word of lParam. */
            tray_event(app, hwnd, LOWORD((uintptr_t)lparam));
            return 0;
        }
        bool recreated = false;
        HICON icon = NULL;
        char *tooltip = NULL;
        if (app_borrow(app)) {
            recreated = app->shell->taskbar_created && message == app->shell->taskbar_created;
            if (recreated && app->shell->tray && !app->shell->tray->temporary) {
                icon = app->shell->tray->icon;
                tooltip = _strdup(app->shell->tray->tooltip);
            }
            app_release(app);
        }
        /* Explorer restarted: the icon must be added again. */
        if (tooltip) {
            show_tray_icon(hwnd, icon, tooltip, true);
            free(tooltip);
        }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

/* ---- notifications ------------------------------------------------------------- */

typedef VEC(char) strbuf;

static void buf_add(strbuf *b, const char *text)
{
    size_t n = strlen(text);
    for (size_t i = 0; i < n; i++)
        VEC_PUSH(*b, text[i]);
}

/* escape_xml: control characters other than '\n' are dropped. */
static void buf_add_xml(strbuf *b, const char *text, size_t len)
{
    for (size_t i = 0; i < len;) {
        unsigned char c = (unsigned char)text[i];
        if (c == '&')
            buf_add(b, "&amp;");
        else if (c == '<')
            buf_add(b, "&lt;");
        else if (c == '>')
            buf_add(b, "&gt;");
        else if (c == '"')
            buf_add(b, "&quot;");
        else if (c == '\'')
            buf_add(b, "&apos;");
        else if ((c < 0x20 && c != '\n') || c == 0x7F) {
        } else if (c == 0xC2 && i + 1 < len && (unsigned char)text[i + 1] >= 0x80 &&
                   (unsigned char)text[i + 1] <= 0x9F) {
            /* C1 controls (U+0080..U+009F) are `char::is_control` too. */
            i += 2;
            continue;
        } else
            VEC_PUSH(*b, (char)c);
        i++;
    }
}

/* The explicit AppUserModelID of the process, when it has one. */
static char *app_user_model_id(void)
{
    WCHAR *id = NULL;
    if (FAILED(GetCurrentProcessExplicitAppUserModelID(&id)) || !id)
        return NULL;
    char *text = from_wide(id, -1);
    CoTaskMemFree(id);
    if (!text[0]) {
        free(text);
        return NULL;
    }
    return text;
}

/* Unpackaged applications show toasts once their AppUserModelID has a
   display name in the registry (no Start menu shortcut needed). */
static void register_toast_identity(w32_app *app, const char *identity)
{
    char path[512];
    snprintf(path, sizeof path, "Software\\Classes\\AppUserModelId\\%s", identity);
    WCHAR *wpath = wide(path);
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, wpath, 0, NULL, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, NULL, &key,
                        NULL) != ERROR_SUCCESS) {
        free(wpath);
        return;
    }
    free(wpath);
    if (RegQueryValueExW(key, L"DisplayName", NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
        WCHAR title[256];
        int length = 0;
        HWND hwnd;
        bool decorated;
        if (main_window(app, &hwnd, &decorated)) {
            length = GetWindowTextW(hwnd, title, 256);
            if (length < 0)
                length = 0;
        }
        WCHAR *value = length > 0 ? NULL : wide(identity);
        const WCHAR *name = value ? value : title;
        if (!value)
            title[length] = 0;
        RegSetValueExW(key, L"DisplayName", 0, REG_SZ, (const BYTE *)name, (DWORD)((wcslen(name) + 1) * 2));
        free(value);
    }
    RegCloseKey(key);
}

/* Prefix of the arguments of a toast button (its id follows). */
#define TOAST_ACTION "pam-action:"

/* An XmlDocument loaded with `xml`. */
static HRESULT xml_document(const char *xml, pd_IInspectable **out)
{
    *out = NULL;
    HSTRING class_name = NULL, text = NULL;
    pd_IInspectable *document = NULL;
    pd_IXmlDocumentIO *io = NULL;
    HRESULT hr = winrt_string("Windows.Data.Xml.Dom.XmlDocument", &class_name);
    if (SUCCEEDED(hr))
        hr = RoActivateInstance(class_name, (IInspectable **)&document);
    if (SUCCEEDED(hr))
        hr = WRT(IInspectable, document, QueryInterface, &PD_IID_IXmlDocumentIO, (void **)&io);
    if (SUCCEEDED(hr))
        hr = winrt_string(xml, &text);
    if (SUCCEEDED(hr))
        hr = WRT(IXmlDocumentIO, io, LoadXml, text);
    if (SUCCEEDED(hr)) {
        *out = document;
        document = NULL;
    }
    RELEASE(io);
    RELEASE(document);
    WindowsDeleteString(text);
    WindowsDeleteString(class_name);
    return hr;
}

static HRESULT activation_factory(const char *class_name, const GUID *iid, void **out)
{
    HSTRING name = NULL;
    HRESULT hr = winrt_string(class_name, &name);
    if (SUCCEEDED(hr))
        hr = RoGetActivationFactory(name, iid, out);
    WindowsDeleteString(name);
    return hr;
}

/* The count badge on the taskbar button, through the application's
   notification identity (the shell shows it where it supports badges). */
void shell_taskbar_badge(w32_app *app, bool has_value, uint32_t count)
{
    char *identity = app_user_model_id();
    if (!identity)
        return;
    register_toast_identity(app, identity);
    pd_IBadgeUpdateManagerStatics *statics = NULL;
    pd_IBadgeUpdater *updater = NULL;
    pd_IBadgeNotificationFactory *factory = NULL;
    pd_IInspectable *document = NULL, *badge = NULL;
    HSTRING id = NULL;
    if (FAILED(activation_factory("Windows.UI.Notifications.BadgeUpdateManager", &PD_IID_IBadgeUpdateManagerStatics,
                                  (void **)&statics)) ||
        FAILED(winrt_string(identity, &id)) ||
        FAILED(WRT(IBadgeUpdateManagerStatics, statics, CreateBadgeUpdaterForApplicationWithId, id, (void **)&updater)))
        goto done;
    if (has_value && count > 0) {
        char xml[64];
        snprintf(xml, sizeof xml, "<badge value=\"%u\"/>", count);
        if (SUCCEEDED(xml_document(xml, &document)) &&
            SUCCEEDED(activation_factory("Windows.UI.Notifications.BadgeNotification",
                                         &PD_IID_IBadgeNotificationFactory, (void **)&factory)) &&
            SUCCEEDED(WRT(IBadgeNotificationFactory, factory, CreateBadgeNotification, document, (void **)&badge)))
            WRT(IBadgeUpdater, updater, Update, badge);
    } else {
        WRT(IBadgeUpdater, updater, Clear);
    }
done:
    RELEASE(badge);
    RELEASE(document);
    RELEASE(factory);
    RELEASE(updater);
    RELEASE(statics);
    WindowsDeleteString(id);
    free(identity);
}

/* TypedEventHandler<ToastNotification, IInspectable> for Activated. The
   handler runs on a system thread: it only posts to the UI thread. */
typedef struct activation_handler {
    const struct activation_handler_vtbl *vtbl;
    LONG refs;
    w32_mailbox *mailbox;
    char *id;
} activation_handler;

struct activation_handler_vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(activation_handler *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(activation_handler *);
    ULONG(STDMETHODCALLTYPE *Release)(activation_handler *);
    HRESULT(STDMETHODCALLTYPE *Invoke)(activation_handler *, void *sender, pd_IInspectable *arguments);
};

static HRESULT STDMETHODCALLTYPE handler_query(activation_handler *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &PD_IID_IAgileObject) ||
        IsEqualGUID(iid, &PD_IID_ToastActivatedHandler)) {
        InterlockedIncrement(&self->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handler_add_ref(activation_handler *self)
{
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG STDMETHODCALLTYPE handler_release(activation_handler *self)
{
    LONG refs = InterlockedDecrement(&self->refs);
    if (!refs) {
        free(self->id);
        free(self);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE handler_invoke(activation_handler *self, void *sender, pd_IInspectable *arguments)
{
    /* A button's arguments name it; the toast body has the launch string. */
    char *action = NULL;
    pd_IToastActivatedEventArgs *args = NULL;
    if (arguments &&
        SUCCEEDED(WRT(IInspectable, arguments, QueryInterface, &PD_IID_IToastActivatedEventArgs, (void **)&args))) {
        HSTRING value = NULL;
        if (SUCCEEDED(WRT(IToastActivatedEventArgs, args, get_Arguments, &value))) {
            UINT32 length = 0;
            const WCHAR *raw = WindowsGetStringRawBuffer(value, &length);
            char *text = from_wide(raw, (ptrdiff_t)length);
            if (!strncmp(text, TOAST_ACTION, strlen(TOAST_ACTION)))
                action = _strdup(text + strlen(TOAST_ACTION));
            free(text);
            WindowsDeleteString(value);
        }
        RELEASE(args);
    }
    w32_mail mail;
    memset(&mail, 0, sizeof mail);
    mail.kind = MAIL_NOTIFICATION;
    mail.id = _strdup(self->id);
    mail.action = action;
    mailbox_post(self->mailbox, mail);
    return S_OK;
}

static const struct activation_handler_vtbl HANDLER_VTBL = {handler_query, handler_add_ref, handler_release,
                                                             handler_invoke};

static HRESULT show_toast(w32_app *app, const pam_desktop_notification_config *notification)
{
    char *identity = app_user_model_id();
    if (!identity)
        return E_FAIL;
    register_toast_identity(app, identity);
    strbuf xml = {0};
    buf_add(&xml, "<toast launch=\"");
    buf_add_xml(&xml, notification->id.ptr, notification->id.len);
    buf_add(&xml, "\"><visual><binding template=\"ToastGeneric\"><text>");
    buf_add_xml(&xml, notification->title.ptr, notification->title.len);
    buf_add(&xml, "</text>");
    if (notification->body.len) {
        buf_add(&xml, "<text>");
        buf_add_xml(&xml, notification->body.ptr, notification->body.len);
        buf_add(&xml, "</text>");
    }
    buf_add(&xml, "</binding></visual>");
    if (notification->action_count) {
        buf_add(&xml, "<actions>");
        for (size_t i = 0; i < notification->action_count; i++) {
            buf_add(&xml, "<action content=\"");
            buf_add_xml(&xml, notification->actions[i].label.ptr, notification->actions[i].label.len);
            buf_add(&xml, "\" arguments=\"" TOAST_ACTION);
            buf_add_xml(&xml, notification->actions[i].id.ptr, notification->actions[i].id.len);
            buf_add(&xml, "\" activationType=\"foreground\"/>");
        }
        buf_add(&xml, "</actions>");
    }
    buf_add(&xml, "</toast>");
    VEC_PUSH(xml, 0);
    pd_IInspectable *document = NULL;
    pd_IToastNotificationFactory *factory = NULL;
    pd_IToastNotification *toast = NULL;
    pd_IToastNotification2 *toast2 = NULL;
    pd_IToastNotificationManagerStatics *manager = NULL;
    pd_IToastNotifier *notifier = NULL;
    HSTRING id = NULL;
    pd_event_token token;
    HRESULT hr = xml_document(xml.data, &document);
    if (SUCCEEDED(hr))
        hr = activation_factory("Windows.UI.Notifications.ToastNotification", &PD_IID_IToastNotificationFactory,
                                (void **)&factory);
    if (SUCCEEDED(hr))
        hr = WRT(IToastNotificationFactory, factory, CreateToastNotification, document, (void **)&toast);
    if (SUCCEEDED(hr) && notification->id.len &&
        SUCCEEDED(WRT(IInspectable, (pd_IInspectable *)toast, QueryInterface, &PD_IID_IToastNotification2,
                      (void **)&toast2))) {
        /* A newer notification with the same id replaces the older one (the
           tag is its first 64 characters). */
        char *full = cstr(notification->id);
        size_t at = 0;
        for (int chars = 0; full[at] && chars < 64; chars++) {
            at++;
            while ((full[at] & 0xC0) == 0x80)
                at++;
        }
        full[at] = 0;
        HSTRING tag = NULL;
        if (SUCCEEDED(winrt_string(full, &tag)))
            WRT(IToastNotification2, toast2, put_Tag, tag);
        WindowsDeleteString(tag);
        free(full);
    }
    if (SUCCEEDED(hr)) {
        activation_handler *handler = calloc(1, sizeof *handler);
        handler->vtbl = &HANDLER_VTBL;
        handler->refs = 1;
        handler->mailbox = &app->mailbox;
        handler->id = cstr(notification->id);
        hr = WRT(IToastNotification, toast, add_Activated, handler, &token);
        handler_release(handler);
    }
    if (SUCCEEDED(hr))
        hr = activation_factory("Windows.UI.Notifications.ToastNotificationManager",
                                &PD_IID_IToastNotificationManagerStatics, (void **)&manager);
    if (SUCCEEDED(hr))
        hr = winrt_string(identity, &id);
    if (SUCCEEDED(hr))
        hr = WRT(IToastNotificationManagerStatics, manager, CreateToastNotifierWithId, id, (void **)&notifier);
    if (SUCCEEDED(hr))
        hr = WRT(IToastNotifier, notifier, Show, toast);
    if (SUCCEEDED(hr) && app_borrow(app)) {
        w32_shell *shell = app->shell;
        if (shell->toasts.len >= TOAST_HISTORY) {
            RELEASE(shell->toasts.data[0]);
            memmove(shell->toasts.data, shell->toasts.data + 1, (shell->toasts.len - 1) * sizeof(void *));
            shell->toasts.len--;
        }
        VEC_PUSH(shell->toasts, (void *)toast);
        toast = NULL;
        app_release(app);
    }
    RELEASE(notifier);
    RELEASE(manager);
    RELEASE(toast2);
    RELEASE(toast);
    RELEASE(factory);
    RELEASE(document);
    WindowsDeleteString(id);
    VEC_FREE(xml);
    free(identity);
    return hr;
}

/* A balloon from the notification area icon (added for the occasion when
   the application has none). */
static void show_balloon(w32_app *app, const pam_desktop_notification_config *notification)
{
    HWND window = ensure_tray_window(app);
    if (!window)
        return;
    char *title = cstr(notification->title);
    bool missing = false;
    if (app_borrow(app)) {
        missing = app->shell->tray == NULL;
        app_release(app);
    }
    if (missing) {
        bool owns_icon;
        HICON icon = application_icon(&owns_icon);
        tray *t = calloc(1, sizeof *t);
        t->icon = icon;
        t->owns_icon = owns_icon;
        t->tooltip = _strdup(title);
        t->temporary = true;
        t->balloon = _strdup("");
        bool stored = false;
        if (app_borrow(app)) {
            tray_free(app->shell->tray);
            app->shell->tray = t;
            stored = true;
            app_release(app);
        }
        if (!stored)
            tray_free(t);
        show_tray_icon(window, icon, title, true);
    }
    if (app_borrow(app)) {
        if (app->shell->tray) {
            free(app->shell->tray->balloon);
            app->shell->tray->balloon = cstr(notification->id);
        }
        app_release(app);
    }
    NOTIFYICONDATAW data = tray_data(window);
    data.uFlags = NIF_INFO;
    data.dwInfoFlags = NIIF_INFO;
    copy_text(data.szInfoTitle, sizeof data.szInfoTitle / sizeof *data.szInfoTitle, title);
    /* An empty text removes the balloon instead of showing it. */
    char *body = notification->body.len ? cstr(notification->body) : _strdup(" ");
    copy_text(data.szInfo, sizeof data.szInfo / sizeof *data.szInfo, body);
    Shell_NotifyIconW(NIM_MODIFY, &data);
    free(body);
    free(title);
}

/* An owned copy of a notification config. */
typedef struct notify_request {
    pam_desktop_notification_config config;
} notify_request;

static void notify_request_free(void *data)
{
    notify_request *request = data;
    str_clear(&request->config.id);
    str_clear(&request->config.title);
    str_clear(&request->config.body);
    pam_desktop_notification_action *actions = (pam_desktop_notification_action *)request->config.actions;
    for (size_t i = 0; i < request->config.action_count; i++) {
        str_clear(&actions[i].id);
        str_clear(&actions[i].label);
    }
    free(actions);
    free(request);
}

static void notify_task(w32_app *app, void *data)
{
    notify_request *request = data;
    if (FAILED(show_toast(app, &request->config)))
        show_balloon(app, &request->config);
}

/* Backend::notify. */
void shell_notify(w32_app *app, const pam_desktop_notification_config *notification)
{
    notify_request *request = calloc(1, sizeof *request);
    request->config.id = str_dup(notification->id);
    request->config.title = str_dup(notification->title);
    request->config.body = str_dup(notification->body);
    pam_desktop_notification_action *actions = calloc(notification->action_count + 1, sizeof *actions);
    for (size_t i = 0; i < notification->action_count; i++) {
        actions[i].id = str_dup(notification->actions[i].id);
        actions[i].label = str_dup(notification->actions[i].label);
    }
    request->config.actions = actions;
    request->config.action_count = notification->action_count;
    /* Toast activation talks to another process: keep it out of the runtime. */
    app_defer(app, (w32_task){notify_task, request, notify_request_free});
}

/* ---- file dialogs ----------------------------------------------------------------- */

static char *shell_item_path(IShellItem *item)
{
    WCHAR *name = NULL;
    if (FAILED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &name)) || !name)
        return NULL;
    char *path = from_wide(name, -1);
    CoTaskMemFree(name);
    return path;
}

typedef VEC(char *) path_list;

static void run_file_dialog(HWND owner, const pam_desktop_file_dialog_config *config, path_list *out)
{
    bool save = config->kind == PAM_DESKTOP_FILE_DIALOG_SAVE;
    IFileDialog *dialog = NULL;
    if (FAILED(CoCreateInstance(save ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IFileDialog, (void **)&dialog)))
        return;
    FILEOPENDIALOGOPTIONS options = 0;
    if (FAILED(IFileDialog_GetOptions(dialog, &options)))
        goto done;
    options |= FOS_FORCEFILESYSTEM;
    if (config->kind == PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE)
        options |= FOS_ALLOWMULTISELECT;
    else if (config->kind == PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER)
        options |= FOS_PICKFOLDERS;
    if (FAILED(IFileDialog_SetOptions(dialog, options)))
        goto done;
    if (config->title.len) {
        WCHAR *title = wide_n(config->title.ptr, config->title.len);
        IFileDialog_SetTitle(dialog, title);
        free(title);
    }
    if (config->default_name.len) {
        WCHAR *name = wide_n(config->default_name.ptr, config->default_name.len);
        IFileDialog_SetFileName(dialog, name);
        free(name);
    }
    if (config->has_directory) {
        WCHAR *directory = wide_n(config->directory.ptr, config->directory.len);
        IShellItem *folder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(directory, NULL, &IID_IShellItem, (void **)&folder))) {
            IFileDialog_SetFolder(dialog, folder);
            IShellItem_Release(folder);
        }
        free(directory);
    }
    if (config->filter_count && config->kind != PAM_DESKTOP_FILE_DIALOG_SELECT_FOLDER) {
        COMDLG_FILTERSPEC *specs = calloc(config->filter_count, sizeof *specs);
        for (size_t i = 0; i < config->filter_count; i++) {
            const pam_desktop_file_filter *filter = &config->filters[i];
            strbuf pattern = {0};
            for (size_t e = 0; e < filter->extensions.count; e++) {
                pam_desktop_str extension = filter->extensions.items[e];
                if (e)
                    VEC_PUSH(pattern, ';');
                if (extension.len == 1 && extension.ptr[0] == '*') {
                    buf_add(&pattern, "*.*");
                } else {
                    buf_add(&pattern, "*.");
                    for (size_t c = 0; c < extension.len; c++)
                        VEC_PUSH(pattern, extension.ptr[c]);
                }
            }
            if (!pattern.len)
                buf_add(&pattern, "*.*");
            VEC_PUSH(pattern, 0);
            specs[i].pszName = wide_n(filter->name.ptr, filter->name.len);
            specs[i].pszSpec = wide(pattern.data);
            VEC_FREE(pattern);
        }
        IFileDialog_SetFileTypes(dialog, (UINT)config->filter_count, specs);
        for (size_t i = 0; i < config->filter_count; i++) {
            free((void *)specs[i].pszName);
            free((void *)specs[i].pszSpec);
        }
        free(specs);
        if (save && config->filters[0].extensions.count) {
            /* The first extension of the first filter completes a name typed
               without one. */
            pam_desktop_str extension = config->filters[0].extensions.items[0];
            if (!(extension.len == 1 && extension.ptr[0] == '*')) {
                WCHAR *text = wide_n(extension.ptr, extension.len);
                IFileDialog_SetDefaultExtension(dialog, text);
                free(text);
            }
        }
    }
    /* Cancelling is reported as an error: no paths. */
    if (FAILED(IFileDialog_Show(dialog, owner)))
        goto done;
    if (config->kind == PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE) {
        IFileOpenDialog *open = NULL;
        IShellItemArray *results = NULL;
        DWORD count = 0;
        if (SUCCEEDED(IFileDialog_QueryInterface(dialog, &IID_IFileOpenDialog, (void **)&open)) &&
            SUCCEEDED(IFileOpenDialog_GetResults(open, &results)) &&
            SUCCEEDED(IShellItemArray_GetCount(results, &count))) {
            for (DWORD i = 0; i < count; i++) {
                IShellItem *item = NULL;
                if (SUCCEEDED(IShellItemArray_GetItemAt(results, i, &item))) {
                    char *path = shell_item_path(item);
                    if (path)
                        VEC_PUSH(*out, path);
                    IShellItem_Release(item);
                }
            }
        }
        RELEASE(results);
        RELEASE(open);
        goto done;
    }
    IShellItem *result = NULL;
    if (SUCCEEDED(IFileDialog_GetResult(dialog, &result))) {
        char *path = shell_item_path(result);
        if (path)
            VEC_PUSH(*out, path);
        IShellItem_Release(result);
    }
done:
    IFileDialog_Release(dialog);
}

typedef struct files_request {
    window_id window;
    pam_desktop_file_dialog_config config;
    pam_desktop_files_done done;
    void *context;
} files_request;

static void files_request_free(void *data)
{
    files_request *request = data;
    pam_desktop_file_dialog_config *c = &request->config;
    str_clear(&c->title);
    str_clear(&c->default_name);
    str_clear(&c->directory);
    pam_desktop_file_filter *filters = (pam_desktop_file_filter *)c->filters;
    for (size_t i = 0; i < c->filter_count; i++) {
        str_clear(&filters[i].name);
        pam_desktop_str *items = (pam_desktop_str *)filters[i].extensions.items;
        for (size_t e = 0; e < filters[i].extensions.count; e++)
            str_clear(&items[e]);
        free(items);
    }
    free(filters);
    free(request);
}

static void files_task(w32_app *app, void *data)
{
    files_request *request = data;
    HWND owner = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, request->window);
        owner = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    path_list paths = {0};
    run_file_dialog(owner, &request->config, &paths);
    pam_desktop_str *values = calloc(paths.len + 1, sizeof *values);
    for (size_t i = 0; i < paths.len; i++)
        values[i] = str_from(paths.data[i]);
    request->done(request->context, values, paths.len);
    for (size_t i = 0; i < paths.len; i++)
        free(paths.data[i]);
    VEC_FREE(paths);
    free(values);
    app_pump(app);
}

/* Backend::pick_files. */
void shell_pick_files(w32_app *app, window_id window, const pam_desktop_file_dialog_config *config,
                      pam_desktop_files_done done, void *context)
{
    files_request *request = calloc(1, sizeof *request);
    request->window = window;
    request->done = done;
    request->context = context;
    pam_desktop_file_dialog_config *c = &request->config;
    *c = *config;
    c->title = str_dup(config->title);
    c->default_name = str_dup(config->default_name);
    c->directory = str_dup(config->directory);
    pam_desktop_file_filter *filters = calloc(config->filter_count + 1, sizeof *filters);
    for (size_t i = 0; i < config->filter_count; i++) {
        filters[i].name = str_dup(config->filters[i].name);
        size_t count = config->filters[i].extensions.count;
        pam_desktop_str *items = calloc(count + 1, sizeof *items);
        for (size_t e = 0; e < count; e++)
            items[e] = str_dup(config->filters[i].extensions.items[e]);
        filters[i].extensions.items = items;
        filters[i].extensions.count = count;
    }
    c->filters = filters;
    app_defer(app, (w32_task){files_task, request, files_request_free});
}

/* ---- alerts ---------------------------------------------------------------------- */

typedef HRESULT(WINAPI *task_dialog_fn)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);

/* TaskDialogIndirect lives in comctl32 version 6 only; without the manifest
   that selects it, the lookup fails and a message box is shown instead. */
static task_dialog_fn task_dialog(void)
{
    HMODULE module = LoadLibraryW(L"comctl32.dll");
    return module ? (task_dialog_fn)(void (*)(void))GetProcAddress(module, "TaskDialogIndirect") : NULL;
}

#define ALERT_BUTTON_BASE 100

/* Returns the pressed button index, or -1 when dismissed. */
static ptrdiff_t run_alert(HWND owner, const pam_desktop_alert_config *alert)
{
    WCHAR *title = wide_n(alert->title.ptr, alert->title.len);
    WCHAR *message = wide_n(alert->message.ptr, alert->message.len);
    size_t count = alert->button_count < 3 ? alert->button_count : 3;
    WCHAR *labels[3] = {NULL, NULL, NULL};
    for (size_t i = 0; i < count; i++)
        labels[i] = wide_n(alert->buttons[i].label.ptr, alert->buttons[i].label.len);
    ptrdiff_t cancel = -1, preferred = -1;
    for (size_t i = 0; i < count; i++) {
        if (cancel < 0 && alert->buttons[i].style == PAM_DESKTOP_ALERT_BUTTON_CANCEL)
            cancel = (ptrdiff_t)i;
        if (preferred < 0 && alert->buttons[i].style != PAM_DESKTOP_ALERT_BUTTON_CANCEL)
            preferred = (ptrdiff_t)i;
    }
    if (preferred < 0)
        preferred = 0;
    ptrdiff_t answer = -1;
    task_dialog_fn show = task_dialog();
    if (show) {
        TASKDIALOG_BUTTON buttons[3];
        for (size_t i = 0; i < count; i++) {
            buttons[i].nButtonID = (ptrdiff_t)i == cancel ? IDCANCEL : ALERT_BUTTON_BASE + (int)i;
            buttons[i].pszButtonText = labels[i];
        }
        TASKDIALOGCONFIG config;
        memset(&config, 0, sizeof config);
        config.cbSize = sizeof config;
        config.hwndParent = owner;
        config.dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | (cancel >= 0 || !count ? TDF_ALLOW_DIALOG_CANCELLATION : 0);
        config.pszWindowTitle = title;
        config.pszMainInstruction = title;
        config.pszContent = message;
        if (!count) {
            config.dwCommonButtons = TDCBF_OK_BUTTON;
        } else {
            config.cButtons = (UINT)count;
            config.pButtons = buttons;
            config.nDefaultButton = preferred == cancel ? IDCANCEL : ALERT_BUTTON_BASE + (int)preferred;
        }
        int pressed = 0;
        if (SUCCEEDED(show(&config, &pressed, NULL, NULL))) {
            if (pressed == IDCANCEL)
                answer = cancel;
            else if (pressed == IDOK && !count)
                answer = 0;
            else if (pressed >= ALERT_BUTTON_BASE && (size_t)(pressed - ALERT_BUTTON_BASE) < count)
                answer = pressed - ALERT_BUTTON_BASE;
            goto done;
        }
    }
    {
        UINT style = count <= 1 ? MB_OK : count == 2 ? MB_OKCANCEL : MB_YESNOCANCEL;
        WCHAR *text;
        if (!alert->message.len) {
            text = wide_n(alert->title.ptr, alert->title.len);
        } else {
            size_t a = alert->title.len, b = alert->message.len;
            char *joined = malloc(a + b + 3);
            memcpy(joined, alert->title.ptr, a);
            memcpy(joined + a, "\n\n", 2);
            memcpy(joined + a + 2, alert->message.ptr, b);
            joined[a + b + 2] = 0;
            text = wide(joined);
            free(joined);
        }
        int pressed = MessageBoxW(owner, text, title, style);
        free(text);
        if (count <= 1 && pressed == IDOK)
            answer = 0;
        else if (count == 2 && pressed == IDOK)
            answer = 0;
        else if (count == 2 && pressed == IDCANCEL)
            answer = 1;
        else if (pressed == IDYES)
            answer = 0;
        else if (pressed == IDNO)
            answer = 1;
        else if (count == 3 && pressed == IDCANCEL)
            answer = 2;
    }
done:
    for (size_t i = 0; i < count; i++)
        free(labels[i]);
    free(title);
    free(message);
    return answer;
}

typedef struct alert_request {
    window_id window;
    pam_desktop_alert_config config;
    pam_desktop_alert_done done;
    void *context;
} alert_request;

static void alert_request_free(void *data)
{
    alert_request *request = data;
    str_clear(&request->config.title);
    str_clear(&request->config.message);
    pam_desktop_alert_button *buttons = (pam_desktop_alert_button *)request->config.buttons;
    for (size_t i = 0; i < request->config.button_count; i++)
        str_clear(&buttons[i].label);
    free(buttons);
    free(request);
}

static void alert_task(w32_app *app, void *data)
{
    alert_request *request = data;
    HWND owner = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, request->window);
        owner = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    ptrdiff_t answer = run_alert(owner, &request->config);
    request->done(request->context, answer >= 0, answer >= 0 ? (size_t)answer : 0);
    app_pump(app);
}

/* Backend::show_alert. */
void shell_show_alert(w32_app *app, window_id window, const pam_desktop_alert_config *alert,
                      pam_desktop_alert_done done, void *context)
{
    alert_request *request = calloc(1, sizeof *request);
    request->window = window;
    request->done = done;
    request->context = context;
    request->config.title = str_dup(alert->title);
    request->config.message = str_dup(alert->message);
    pam_desktop_alert_button *buttons = calloc(alert->button_count + 1, sizeof *buttons);
    for (size_t i = 0; i < alert->button_count; i++) {
        buttons[i].label = str_dup(alert->buttons[i].label);
        buttons[i].style = alert->buttons[i].style;
    }
    request->config.buttons = buttons;
    request->config.button_count = alert->button_count;
    app_defer(app, (w32_task){alert_task, request, alert_request_free});
}

/* ---- global shortcuts -------------------------------------------------------------- */

/* Backend::set_shortcuts: registers the global ones as hot keys. */
void shell_set_shortcuts(w32_app *app, const pam_desktop_shortcut *shortcuts, size_t count)
{
    size_t previous = 0;
    if (app_borrow(app)) {
        previous = app->shell->hot_keys.len;
        for (size_t i = 0; i < app->shell->hot_keys.len; i++)
            free(app->shell->hot_keys.data[i]);
        VEC_FREE(app->shell->hot_keys);
        app_release(app);
    }
    for (size_t i = 0; i < previous; i++)
        UnregisterHotKey(app->message_window, (int)i + 1);
    VEC(char *) registered = {0};
    for (size_t i = 0; i < count; i++) {
        const pam_desktop_shortcut *shortcut = &shortcuts[i];
        if (!shortcut->global)
            continue;
        char *key_name = cstr(shortcut->accelerator.key);
        uint16_t key;
        bool known = events_virtual_key(key_name, &key);
        free(key_name);
        if (!known)
            continue;
        UINT modifiers = MOD_NOREPEAT;
        pam_desktop_modifiers held = shortcut->accelerator.modifiers;
        if (held.control)
            modifiers |= MOD_CONTROL;
        if (held.alt)
            modifiers |= MOD_ALT;
        if (held.shift)
            modifiers |= MOD_SHIFT;
        if (held.meta)
            modifiers |= MOD_WIN;
        int id = (int)registered.len + 1;
        if (RegisterHotKey(app->message_window, id, modifiers, key)) {
            char *name = cstr(shortcut->id);
            VEC_PUSH(registered, name);
        }
    }
    if (app_borrow(app)) {
        app->shell->hot_keys.data = registered.data;
        app->shell->hot_keys.len = registered.len;
        app->shell->hot_keys.cap = registered.cap;
        app_release(app);
    } else {
        for (size_t i = 0; i < registered.len; i++)
            free(registered.data[i]);
        VEC_FREE(registered);
    }
}

/* WM_HOTKEY. */
void shell_hot_key(w32_app *app, int32_t id)
{
    char *shortcut = NULL;
    if (app_borrow(app)) {
        if (id >= 1 && (size_t)id <= app->shell->hot_keys.len)
            shortcut = _strdup(app->shell->hot_keys.data[id - 1]);
        app_release(app);
    }
    if (shortcut) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_SHORTCUT};
        event.u.shortcut.id = str_from(shortcut);
        app_emit(app, &event);
        free(shortcut);
    }
}

/* ---- taskbar ----------------------------------------------------------------------- */

/* Taskbar button progress (ITaskbarList3). */
void shell_taskbar_progress(HWND hwnd, bool has_value, float progress)
{
    w32_app *app = app_current();
    if (!app)
        return;
    ITaskbarList3 *taskbar = NULL;
    bool borrowed = false;
    if (app_borrow(app)) {
        borrowed = true;
        taskbar = app->shell->taskbar;
        if (taskbar)
            ITaskbarList3_AddRef(taskbar);
        app_release(app);
    }
    if (!taskbar) {
        ITaskbarList3 *created = NULL;
        if (SUCCEEDED(CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3,
                                       (void **)&created)) &&
            FAILED(ITaskbarList3_HrInit(created)))
            RELEASE(created);
        if (borrowed && app_borrow(app)) {
            RELEASE(app->shell->taskbar);
            app->shell->taskbar = created;
            if (created)
                ITaskbarList3_AddRef(created);
            app_release(app);
        }
        taskbar = created;
    }
    if (!taskbar)
        return;
    if (has_value) {
        ITaskbarList3_SetProgressState(taskbar, hwnd, TBPF_NORMAL);
        ITaskbarList3_SetProgressValue(taskbar, hwnd, (ULONGLONG)roundf(clampf(progress, 0.0f, 1.0f) * 1000.0f), 1000);
    } else {
        ITaskbarList3_SetProgressState(taskbar, hwnd, TBPF_NOPROGRESS);
    }
    ITaskbarList3_Release(taskbar);
}

/* Removes the menu bar, hot keys and tray icon. */
void shell_shutdown(w32_app *app)
{
    pam_desktop_menu empty = {NULL, 0};
    shell_set_menu_bar(app, empty);
    shell_set_shortcuts(app, NULL, 0);
    shell_set_tray(app, NULL);
    HWND window = NULL;
    if (app_borrow(app)) {
        window = app->shell->tray_window;
        app->shell->tray_window = NULL;
        app_release(app);
    }
    if (window)
        DestroyWindow(window);
}

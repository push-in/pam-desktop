/* menu_theme.rs: dark menus. Win32 has no public dark mode for them: popup
 * and context menus follow the application mode of uxtheme, set through
 * entry points exported by ordinal only, and the menu bar is drawn by the
 * window from the undocumented messages the theme engine sends for it.
 * Open-source Win32 applications have done both since Windows 10 1809.
 *
 * Nothing here runs while the appearance has only ever been light. */
#include "w32.h"

#include <uxtheme.h>
#include <vssym32.h>

/* Sent to a window to draw the background of its menu bar. */
#define WM_UAHDRAWMENU 0x0091
/* Sent to a window to draw one item of its menu bar. */
#define WM_UAHDRAWMENUITEM 0x0092

/* The first build with the dark mode entry points (Windows 10 1809). */
#define FIRST_DARK_BUILD 17763u
/* From this build (Windows 10 1903) ordinal 135 takes a mode; before, it
   took a boolean (`AllowDarkModeForApp`). */
#define FIRST_APP_MODE_BUILD 18362u
/* `PreferredAppMode::ForceDark`: dark whatever the system setting is, since
   the application may choose its own appearance. */
#define APP_MODE_FORCE_DARK 2

/* The colors of the system's own dark popup menus. */
#define BAR_COLOR 0x002B2B2Bu
#define LIT_ITEM 0x00414141u
#define TEXT_COLOR 0x00FFFFFFu
#define DISABLED_TEXT 0x006D6D6Du

/* The dark mode entry points of uxtheme. */
typedef struct dark_mode {
    /* Ordinal 133, `AllowDarkModeForWindow`. */
    BOOLEAN(WINAPI *allow_for_window)(HWND, BOOLEAN);
    /* Ordinal 135, `SetPreferredAppMode`. */
    INT(WINAPI *set_app_mode)(INT);
    /* Ordinal 136, `FlushMenuThemes`. */
    void(WINAPI *flush_menu_themes)(void);
    /* Ordinal 135 takes a mode, not a boolean. */
    bool modes;
} dark_mode;

/* The build number of Windows 10 or later; false on anything older. */
static bool windows_build(DWORD *build)
{
    /* `RtlGetVersion`: unlike `GetVersionExW` it does not depend on the manifest. */
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll)
        return false;
    typedef LONG(WINAPI * get_version_fn)(OSVERSIONINFOW *);
    get_version_fn get_version = (get_version_fn)(void (*)(void))GetProcAddress(ntdll, "RtlGetVersion");
    if (!get_version)
        return false;
    OSVERSIONINFOW version;
    memset(&version, 0, sizeof version);
    version.dwOSVersionInfoSize = sizeof version;
    if (get_version(&version) < 0 || version.dwMajorVersion < 10)
        return false;
    *build = version.dwBuildNumber;
    return true;
}

/* The entry points, resolved once. NULL before Windows 10 1809 and when
   uxtheme does not export one of them. */
static const dark_mode *dark_mode_calls(void)
{
    static bool resolved;
    static dark_mode calls;
    static bool available;
    if (resolved)
        return available ? &calls : NULL;
    resolved = true;
    DWORD build;
    if (!windows_build(&build) || build < FIRST_DARK_BUILD)
        return NULL;
    /* uxtheme stays loaded for the life of the process. A name below 64K is
       an ordinal. */
    HMODULE uxtheme = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme)
        return NULL;
    FARPROC allow = GetProcAddress(uxtheme, MAKEINTRESOURCEA(133));
    FARPROC mode = GetProcAddress(uxtheme, MAKEINTRESOURCEA(135));
    FARPROC flush = GetProcAddress(uxtheme, MAKEINTRESOURCEA(136));
    if (!allow || !mode || !flush)
        return NULL;
    calls.allow_for_window = (BOOLEAN(WINAPI *)(HWND, BOOLEAN))(void (*)(void))allow;
    calls.set_app_mode = (INT(WINAPI *)(INT))(void (*)(void))mode;
    calls.flush_menu_themes = (void(WINAPI *)(void))(void (*)(void))flush;
    calls.modes = build >= FIRST_APP_MODE_BUILD;
    available = true;
    return &calls;
}

/* Makes menus follow the appearance: the popup and context menus of the
   application, and the menu bar of each of `windows`. Does nothing on a
   system without the entry points, and nothing while the appearance has
   only ever been light. Dispatches no message: the bars are repainted with
   the next paint. */
void menu_theme_apply(w32_app *app, bool dark, const HWND *windows, size_t count)
{
    bool changed = app->menus_dark != dark;
    if (!changed && !dark)
        return;
    const dark_mode *calls = dark_mode_calls();
    if (!calls)
        return;
    if (changed) {
        /* Before modes: dark menus are allowed, and the system setting decides. */
        int mode = dark ? (calls->modes ? APP_MODE_FORCE_DARK : 1) : 0;
        calls->set_app_mode(mode);
        calls->flush_menu_themes();
        app->menus_dark = dark;
    }
    for (size_t i = 0; i < count; i++) {
        calls->allow_for_window(windows[i], dark);
        if (changed && GetMenu(windows[i]))
            RedrawWindow(windows[i], NULL, NULL, RDW_FRAME | RDW_INVALIDATE);
    }
}

/* `UAHMENU`, what `WM_UAHDRAWMENU` points to. */
typedef struct uah_menu {
    HMENU hmenu;
    HDC hdc;
    DWORD flags;
} uah_menu;

/* The start of `UAHDRAWMENUITEM`, what `WM_UAHDRAWMENUITEM` points to. The
   item metrics that follow the position are not read. */
typedef struct uah_draw_menu_item {
    DRAWITEMSTRUCT item;
    uah_menu menu;
    /* Position of the item in the bar. */
    int position;
} uah_draw_menu_item;

static bool fill(HDC hdc, const RECT *r, COLORREF c)
{
    HBRUSH brush = CreateSolidBrush(c);
    if (!brush)
        return false;
    bool filled = FillRect(hdc, r, brush) != 0;
    DeleteObject(brush);
    return filled;
}

/* The menu bar of `hwnd` in the coordinates of its window, the ones a window
   device context draws in. */
static bool bar_rect(HWND hwnd, RECT *out)
{
    MENUBARINFO info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    RECT window;
    if (!GetMenuBarInfo(hwnd, OBJID_MENU, 0, &info) || !GetWindowRect(hwnd, &window))
        return false;
    out->left = info.rcBar.left - window.left;
    out->top = info.rcBar.top - window.top;
    out->right = info.rcBar.right - window.left;
    out->bottom = info.rcBar.bottom - window.top;
    return true;
}

/* Draws the background of the menu bar (`WM_UAHDRAWMENU`) or one of its items
   (`WM_UAHDRAWMENUITEM`) dark. `false` leaves the message to the default
   procedure, which draws it light. */
bool menu_theme_draw_bar(HWND hwnd, UINT message, LPARAM lparam)
{
    if (!lparam)
        return false;
    if (message == WM_UAHDRAWMENU) {
        const uah_menu *menu = (const uah_menu *)lparam;
        RECT bar;
        return bar_rect(hwnd, &bar) && fill(menu->hdc, &bar, BAR_COLOR);
    }
    const uah_draw_menu_item *draw = (const uah_draw_menu_item *)lparam;
    if (draw->position < 0)
        return false;
    WCHAR label[256];
    MENUITEMINFOW info;
    memset(&info, 0, sizeof info);
    info.cbSize = sizeof info;
    info.fMask = MIIM_STRING;
    info.dwTypeData = label;
    /* Room is left for the terminator. */
    info.cch = 255;
    UINT state = draw->item.itemState;
    bool lit = (state & (ODS_HOTLIGHT | ODS_SELECTED)) != 0;
    bool disabled = (state & (ODS_GRAYED | ODS_DISABLED)) != 0;
    DWORD format = DT_CENTER | DT_SINGLELINE | DT_VCENTER;
    if (state & ODS_NOACCEL)
        format |= DT_HIDEPREFIX;
    DTTOPTS options;
    memset(&options, 0, sizeof options);
    options.dwSize = sizeof options;
    options.dwFlags = DTT_TEXTCOLOR;
    options.crText = disabled ? DISABLED_TEXT : TEXT_COLOR;
    RECT r = draw->item.rcItem;
    if (!GetMenuItemInfoW(draw->menu.hmenu, (UINT)draw->position, TRUE, &info))
        return false;
    int length = (int)(info.cch < 255 ? info.cch : 255);
    /* The text is drawn the way the theme draws it (font, prefix), only in
       another color. */
    HTHEME theme = OpenThemeData(hwnd, L"Menu");
    if (!theme)
        return false;
    bool drawn = fill(draw->menu.hdc, &r, lit ? LIT_ITEM : BAR_COLOR) &&
                 SUCCEEDED(DrawThemeTextEx(theme, draw->menu.hdc, MENU_BARITEM, MBI_NORMAL, label, length, format, &r,
                                           &options));
    CloseThemeData(theme);
    return drawn;
}

/* Paints over the light line the system leaves between the menu bar and the
   client area. Called after the default procedure painted the frame. */
void menu_theme_paint_bar_edge(HWND hwnd)
{
    RECT bar, client, window;
    if (!bar_rect(hwnd, &bar))
        return;
    if (!GetClientRect(hwnd, &client) || !GetWindowRect(hwnd, &window))
        return;
    /* The client area in screen coordinates. */
    POINT corners[2] = {{client.left, client.top}, {client.right, client.bottom}};
    MapWindowPoints(hwnd, NULL, corners, 2);
    /* The row of pixels right above it, in window coordinates. */
    RECT line = {corners[0].x - window.left, corners[0].y - window.top - 1, corners[1].x - window.left,
                 corners[0].y - window.top};
    HDC dc = GetWindowDC(hwnd);
    if (!dc)
        return;
    fill(dc, &line, BAR_COLOR);
    ReleaseDC(hwnd, dc);
}

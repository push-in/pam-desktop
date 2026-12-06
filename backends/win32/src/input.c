/* input.rs: native text entry, a child EDIT control over the node,
 * single-line for PAM_DESKTOP_VIEW_INPUT and multi-line for TEXT_AREA. The
 * box around it (background, border, radius) is painted by the view, so the
 * field looks as the application styled it while typing, selection, input
 * methods and accessibility stay native.
 *
 * The control is created when its view first reaches a window; until then
 * configuration, text and selection are kept here and applied on creation. */
#include "w32.h"

#include <commctrl.h>

/* The bullet shown for each character of a secure field. */
#define PASSWORD_CHARACTER 0x25CF
#define SUBCLASS_ID 0x50414D31u

/* GDI objects of a control, released with it. */
typedef struct resources {
    HFONT font;
    /* Height of one text line in pixels. */
    int32_t line_height;
    /* Scale and font the GDI font was made for. */
    float made_scale;
    pam_desktop_font_spec made_font;
    HBRUSH brush;
    COLORREF brush_color;
} resources;

struct w32_input {
    bool multiline;
    HWND hwnd;
    /* The top-level window the control was created in. */
    HWND parent;
    pam_desktop_input_config config;
    /* The text of the field (line breaks as `\n`). */
    char *text;
    /* Selection in UTF-16 units of `text`. */
    uint32_t sel_start, sel_end;
    /* The host itself is changing the control: no events. */
    bool updating;
    /* Style bits that can only be set at creation. */
    uint32_t created_style;
    resources *res;
    bool has_placement;
    w32_placement placement;
    /* Keyboard focus was asked before the control existed. */
    bool focus_pending;
    /* Line count last reported with CONTENT_SIZE_CHANGED. */
    int32_t lines;
    /* Background and text colors the control last painted with. */
    bool has_painted;
    COLORREF painted_background, painted_text;
    /* The first half of a character outside the basic plane, waiting for
       the second WM_CHAR. */
    uint16_t high_surrogate;
    /* TrackMouseEvent is armed for the control. */
    bool tracking_leave;
};

/* Control handle to node, for the subclass procedure (thread-local in Rust:
   the UI thread is the only one). */
static VEC(struct control_node { HWND hwnd; node_id id; }) controls;

static bool node_of(HWND hwnd, node_id *id)
{
    for (size_t i = 0; i < controls.len; i++)
        if (controls.data[i].hwnd == hwnd) {
            *id = controls.data[i].id;
            return true;
        }
    return false;
}

static void controls_insert(HWND hwnd, node_id id)
{
    struct control_node entry = {hwnd, id};
    for (size_t i = 0; i < controls.len; i++)
        if (controls.data[i].hwnd == hwnd) {
            controls.data[i] = entry;
            return;
        }
    VEC_PUSH(controls, entry);
}

static void controls_remove(HWND hwnd)
{
    for (size_t i = 0; i < controls.len; i++)
        if (controls.data[i].hwnd == hwnd) {
            controls.data[i] = controls.data[--controls.len];
            return;
        }
    if (!controls.len)
        VEC_FREE(controls);
}

static void font_spec_copy(pam_desktop_font_spec *dst, const pam_desktop_font_spec *src)
{
    *dst = *src;
    dst->family = str_dup(src->family);
    dst->features = str_dup(src->features);
}

static void resources_free(resources *r)
{
    if (!r)
        return;
    if (r->font)
        DeleteObject(r->font);
    if (r->brush)
        DeleteObject(r->brush);
    str_clear(&r->made_font.family);
    str_clear(&r->made_font.features);
    free(r);
}

static void host_free(w32_input *host)
{
    resources_free(host->res);
    input_config_clear(&host->config);
    free(host->text);
    free(host);
}

w32_input *input_host_new(bool multiline)
{
    w32_input *host = calloc(1, sizeof *host);
    host->multiline = multiline;
    host->text = _strdup("");
    /* InputConfig::default() */
    host->config.font.size = 14.0f;
    host->config.font.weight = 400;
    host->config.editable = true;
    host->config.enabled = true;
    host->config.spellcheck = true;
    return host;
}

bool input_is_enabled(const w32_input *input) { return input->config.enabled; }

/* The control, NULL before it exists. */
HWND input_hwnd(const w32_input *input) { return input->hwnd; }

/* Forgets a focus request made before the control existed. */
void input_cancel_focus(w32_input *input) { input->focus_pending = false; }

static uint32_t creation_style(const w32_input *host)
{
    uint32_t alignment = host->config.align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? ES_CENTER
                         : host->config.align == PAM_DESKTOP_TEXT_ALIGN_END  ? ES_RIGHT
                                                                             : ES_LEFT;
    /* Password masking is switched at run time (EM_SETPASSWORDCHAR), so it
       is not a reason to rebuild the control. */
    uint32_t kind = host->multiline ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN : ES_AUTOHSCROLL;
    return alignment | kind;
}

/* The control's text uses CR LF line breaks; the protocol uses LF. */
static WCHAR *to_control(const char *text, bool multiline)
{
    WCHAR *units = wide(text);
    if (!multiline)
        return units;
    size_t len = wcslen(units), breaks = 0;
    for (size_t i = 0; i < len; i++)
        breaks += units[i] == L'\n';
    WCHAR *out = malloc((len + breaks + 1) * sizeof(WCHAR));
    WCHAR previous = 0;
    size_t at = 0;
    for (size_t i = 0; i < len; i++) {
        if (units[i] == L'\n' && previous != L'\r')
            out[at++] = L'\r';
        out[at++] = units[i];
        previous = units[i];
    }
    out[at] = 0;
    free(units);
    return out;
}

/* Control offset (UTF-16 units, CR LF breaks) to protocol offset (LF breaks). */
static uint32_t from_control_offset(const WCHAR *control_text, size_t len, uint32_t offset, bool multiline)
{
    if (!multiline)
        return offset;
    size_t end = offset < len ? offset : len;
    uint32_t breaks = 0;
    for (size_t i = 0; i + 1 < end; i++)
        breaks += control_text[i] == L'\r' && control_text[i + 1] == L'\n';
    return offset > breaks ? offset - breaks : 0;
}

/* Protocol offset to control offset. */
static uint32_t to_control_offset(const char *text, uint32_t offset, bool multiline)
{
    if (!multiline)
        return offset;
    WCHAR *units = wide(text);
    uint32_t breaks = 0;
    for (size_t i = 0; i < offset && units[i]; i++)
        breaks += units[i] == L'\n';
    free(units);
    return offset + breaks;
}

static WCHAR *read_text(HWND hwnd, size_t *len)
{
    int length = GetWindowTextLengthW(hwnd);
    if (length < 0)
        length = 0;
    WCHAR *buffer = calloc((size_t)length + 1, sizeof(WCHAR));
    int copied = GetWindowTextW(hwnd, buffer, length + 1);
    if (copied < 0)
        copied = 0;
    buffer[copied] = 0;
    *len = (size_t)copied;
    return buffer;
}

static void read_selection(HWND hwnd, uint32_t *start, uint32_t *end)
{
    DWORD from = 0, to = 0;
    SendMessageW(hwnd, EM_GETSEL, (WPARAM)&from, (LPARAM)&to);
    *start = from;
    *end = to;
}

static char *protocol_text(const WCHAR *control_text, size_t len, bool multiline)
{
    char *text = from_wide(control_text, (ptrdiff_t)len);
    if (multiline) {
        char *out = text;
        for (const char *in = text; *in; in++)
            if (!(in[0] == '\r' && in[1] == '\n'))
                *out++ = *in;
        *out = 0;
    }
    return text;
}

static LRESULT send_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    return SendMessageW(hwnd, message, wparam, lparam);
}

static w32_input *host_of(w32_app *app, node_id id)
{
    w32_view *view = scene_view(&app->scene, id);
    return view ? view->input : NULL;
}

/* The color behind the control: the nearest opaque background up the tree. */
static color background_of(w32_app *app, node_id id)
{
    w32_view *view = scene_view(&app->scene, id);
    while (view) {
        if (color_is_opaque(view->decoration.background))
            return view->decoration.background;
        view = view->has_parent ? scene_view(&app->scene, view->parent) : NULL;
    }
    return app->theme.window;
}

/* Color::lerp: premultiplied, so fading to transparent never darkens. */
static color color_lerp(color from, color to, float t)
{
    t = clampf(t, 0.0f, 1.0f);
    float a0 = from.a / 255.0f, a1 = to.a / 255.0f;
    float alpha = a0 + (a1 - a0) * t;
    if (alpha <= FLT_EPSILON)
        return (color){0, 0, 0, 0};
#define CHANNEL(c0, c1)                                                                                            \
    (uint8_t)roundf(clampf(((c0) / 255.0f * a0 + ((c1) / 255.0f * a1 - (c0) / 255.0f * a0) * t) / alpha, 0.0f, 1.0f) * \
                    255.0f)
    color out = {CHANNEL(from.r, to.r), CHANNEL(from.g, to.g), CHANNEL(from.b, to.b),
                 (uint8_t)roundf(clampf(alpha, 0.0f, 1.0f) * 255.0f)};
#undef CHANNEL
    return out;
}

static HFONT make_font(const char *family, const pam_desktop_input_config *config, float scale)
{
    WCHAR *face = wide(family);
    int32_t size = sat_i32(roundf(config->font.size * scale));
    int height = -(size > 1 ? size : 1);
    uint16_t weight = config->font.weight < 1 ? 1 : config->font.weight > 1000 ? 1000 : config->font.weight;
    HFONT font = CreateFontW(height, 0, 0, 0, weight, config->font.italic, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, face);
    free(face);
    return font;
}

static int32_t line_height_of(HWND hwnd, HFONT font)
{
    HDC dc = GetDC(hwnd);
    HGDIOBJ previous = SelectObject(dc, font);
    TEXTMETRICW metrics;
    memset(&metrics, 0, sizeof metrics);
    GetTextMetricsW(dc, &metrics);
    SelectObject(dc, previous);
    ReleaseDC(hwnd, dc);
    return metrics.tmHeight > 1 ? metrics.tmHeight : 1;
}

static LRESULT CALLBACK edit_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR subclass,
                                  DWORD_PTR data);
static void report_content_size(w32_app *app, node_id id, HWND hwnd);

static void move_control(HWND hwnd, const w32_placement *placement, const pam_desktop_input_config *config,
                         bool multiline, int32_t line_height)
{
    float scale = placement->scale;
    rect r = placement->r;
    rect content = rc(r.x + config->insets.left, r.y + config->insets.top,
                      maxf(r.width - insets_horizontal(config->insets), 0.0f),
                      maxf(r.height - insets_vertical(config->insets), 0.0f));
    RECT px = pixel_rect_nearest(content, scale);
    if (!multiline) {
        /* A single-line control has no vertical alignment of its own: it is
           exactly one line tall and placed inside the box. */
        int32_t free_space = px.bottom - px.top - line_height;
        if (free_space < 0)
            free_space = 0;
        int32_t top = px.top + (config->vertical == PAM_DESKTOP_VERTICAL_CENTER   ? free_space / 2
                                : config->vertical == PAM_DESKTOP_VERTICAL_BOTTOM ? free_space
                                                                                  : 0);
        int32_t limit = px.bottom > top + 1 ? px.bottom : top + 1;
        px.bottom = top + line_height < limit ? top + line_height : limit;
        px.top = top;
    }
    int32_t width = px.right - px.left, height = px.bottom - px.top;
    if (width < 0)
        width = 0;
    if (height < 0)
        height = 0;
    if (!(placement->visible && width > 0 && height > 0)) {
        ShowWindow(hwnd, SW_HIDE);
        return;
    }
    SetWindowPos(hwnd, NULL, px.left, px.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    if (placement->has_clip) {
        RECT clip = pixel_rect_nearest(placement->clip, scale);
        HRGN region =
            CreateRectRgn(clip.left - px.left, clip.top - px.top, clip.right - px.left, clip.bottom - px.top);
        SetWindowRgn(hwnd, region, TRUE);
    } else {
        SetWindowRgn(hwnd, NULL, TRUE);
    }
    ShowWindow(hwnd, SW_SHOWNA);
}

typedef HRESULT(WINAPI *set_input_scope_fn)(HWND, int);

static void apply_config(HWND hwnd, const pam_desktop_input_config *config, bool multiline)
{
    if (!multiline)
        send_message(hwnd, EM_SETPASSWORDCHAR, config->secure ? PASSWORD_CHARACTER : 0, 0);
    /* Zero restores the control's own (very large) limit. */
    send_message(hwnd, EM_SETLIMITTEXT, config->has_max_length ? config->max_length : 0, 0);
    send_message(hwnd, EM_SETREADONLY, !config->editable, 0);
    int scope = 0;
    if (config->secure)
        scope = 31;
    else
        switch (config->purpose) {
        case PAM_DESKTOP_INPUT_PURPOSE_URL: scope = 1; break;
        case PAM_DESKTOP_INPUT_PURPOSE_EMAIL: scope = 5; break;
        case PAM_DESKTOP_INPUT_PURPOSE_NUMBER: scope = 28; break;
        case PAM_DESKTOP_INPUT_PURPOSE_DECIMAL: scope = 29; break;
        case PAM_DESKTOP_INPUT_PURPOSE_PHONE: scope = 32; break;
        case PAM_DESKTOP_INPUT_PURPOSE_SEARCH: scope = 50; break;
        default: scope = 0; break;
        }
    /* The input scope only hints the touch keyboard; failing to set it
       changes nothing else. */
    static set_input_scope_fn set_input_scope;
    static bool looked_up;
    if (!looked_up) {
        looked_up = true;
        HMODULE msctf = LoadLibraryW(L"msctf.dll");
        if (msctf)
            set_input_scope = (set_input_scope_fn)(void (*)(void))GetProcAddress(msctf, "SetInputScope");
    }
    if (set_input_scope)
        set_input_scope(hwnd, scope);
    if (!config->enabled && GetFocus() == hwnd)
        /* A disabled window that keeps the focus swallows the keyboard. */
        SetFocus(GetAncestor(hwnd, GA_ROOT));
    EnableWindow(hwnd, config->enabled);
    InvalidateRect(hwnd, NULL, TRUE);
}

static void destroy_control(HWND hwnd)
{
    controls_remove(hwnd);
    DestroyWindow(hwnd);
}

/* What must be done to a control, computed under the state borrow and
   carried out after it. */
typedef struct plan {
    HWND hwnd;
    HWND parent;
    bool create;
    uint32_t style;
    /* A stale control to destroy (its creation style changed). */
    HWND replace;
    pam_desktop_input_config config;
    bool multiline;
    char *family;
    char *text;
    uint32_t sel_start, sel_end;
    bool font_stale;
    bool focus;
    /* The colors around the control changed since it last painted. */
    bool repaint;
    w32_placement placement;
    bool has_previous;
    w32_placement previous;
} plan;

static bool placement_eq(const w32_placement *a, const w32_placement *b)
{
    return a->window == b->window && rect_eq(a->r, b->r) && a->has_clip == b->has_clip &&
           (!a->has_clip || rect_eq(a->clip, b->clip)) && a->visible == b->visible && a->scale == b->scale;
}

/* Creates the control when needed and moves it over its node. */
void input_place(w32_app *app, node_id id, const w32_placement *placement)
{
    plan p;
    memset(&p, 0, sizeof p);
    bool planned = false;
    resources *dropped = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, placement->window);
        w32_input *host = host_of(app, id);
        if (entry && host) {
            HWND parent = entry->hwnd;
            bool window_shown = IsWindowVisible(parent);
            COLORREF wanted_background = colorref(background_of(app, id));
            COLORREF wanted_text = colorref(host->config.has_color ? host->config.color : app->theme.text);
            p.family = _strdup(text_engine_family(&app->text, &host->config.font));
            uint32_t style = creation_style(host);
            if (host->hwnd && (host->created_style != style || host->parent != parent)) {
                p.replace = host->hwnd;
                host->hwnd = NULL;
                dropped = host->res;
                host->res = NULL;
            }
            p.font_stale = !host->res || host->res->made_scale != placement->scale ||
                           !font_spec_eq(&host->res->made_font, &host->config.font);
            p.has_previous = host->has_placement;
            p.previous = host->placement;
            host->has_placement = true;
            host->placement = *placement;
            p.hwnd = host->hwnd;
            p.parent = parent;
            p.create = !host->hwnd;
            p.style = style;
            input_config_copy(&p.config, &host->config);
            p.multiline = host->multiline;
            p.text = _strdup(host->text);
            p.sel_start = host->sel_start;
            p.sel_end = host->sel_end;
            /* A window that is not shown yet would take the focus away again
               when it is activated: the request waits for it. */
            p.focus = window_shown && host->focus_pending;
            if (window_shown)
                host->focus_pending = false;
            p.repaint = host->has_painted &&
                        (host->painted_background != wanted_background || host->painted_text != wanted_text);
            p.placement = *placement;
            planned = true;
        }
        app_release(app);
    }
    if (!planned) {
        resources_free(dropped);
        return;
    }
    if (p.replace) {
        /* The replacement keeps the keyboard focus of the control it replaces. */
        p.focus |= GetFocus() == p.replace;
        destroy_control(p.replace);
    }
    resources_free(dropped);
    bool created = p.create;
    if (p.create) {
        /* No WM_PARENTNOTIFY: the parent has no use for it. */
        HWND hwnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"EDIT", NULL, WS_CHILD | WS_CLIPSIBLINGS | p.style, 0, 0,
                                    0, 0, p.parent, NULL, app->instance, NULL);
        if (!hwnd)
            goto done;
        controls_insert(hwnd, id);
        SetWindowSubclass(hwnd, edit_proc, SUBCLASS_ID, 0);
        p.hwnd = hwnd;
        if (app_borrow(app)) {
            w32_input *host = host_of(app, id);
            if (host) {
                host->hwnd = hwnd;
                host->parent = p.parent;
                host->created_style = p.style;
                host->updating = true;
            }
            app_release(app);
        }
        apply_config(hwnd, &p.config, p.multiline);
        WCHAR *text = to_control(p.text, p.multiline);
        SetWindowTextW(hwnd, text);
        free(text);
        send_message(hwnd, EM_SETSEL, to_control_offset(p.text, p.sel_start, p.multiline),
             to_control_offset(p.text, p.sel_end, p.multiline));
        if (app_borrow(app)) {
            w32_input *host = host_of(app, id);
            if (host) {
                host->updating = false;
                /* The change notification of the initial text moved it. */
                host->sel_start = p.sel_start;
                host->sel_end = p.sel_end;
            }
            app_release(app);
        }
        accessibility_control_created(app, id, hwnd);
    }
    if (!p.hwnd)
        goto done;
    HWND hwnd = p.hwnd;
    int32_t line_height = 0;
    bool has_line_height = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host && host->res) {
            line_height = host->res->line_height;
            has_line_height = true;
        }
        app_release(app);
    }
    if (p.font_stale || created || !has_line_height) {
        HFONT font = make_font(p.family, &p.config, p.placement.scale);
        send_message(hwnd, WM_SETFONT, (WPARAM)font, 1);
        /* The control adds margins of its own when the font changes. */
        send_message(hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        int32_t height = line_height_of(hwnd, font);
        line_height = height;
        has_line_height = true;
        resources *old = NULL;
        bool stored = false;
        if (app_borrow(app)) {
            w32_input *host = host_of(app, id);
            if (host) {
                resources *fresh = calloc(1, sizeof *fresh);
                fresh->font = font;
                fresh->line_height = height;
                fresh->made_scale = p.placement.scale;
                font_spec_copy(&fresh->made_font, &p.config.font);
                if (host->res) {
                    fresh->brush = host->res->brush;
                    fresh->brush_color = host->res->brush_color;
                    host->res->brush = NULL;
                }
                old = host->res;
                host->res = fresh;
                stored = true;
            }
            app_release(app);
        }
        resources_free(old);
        if (!stored)
            DeleteObject(font);
    }
    if (!p.has_previous || !placement_eq(&p.previous, &p.placement) || created || p.font_stale) {
        move_control(hwnd, &p.placement, &p.config, p.multiline, has_line_height ? line_height : 16);
        /* A new width or font wraps the text differently. */
        report_content_size(app, id, hwnd);
    }
    if (p.repaint)
        /* The box behind the control changed color (focus or hover style,
           appearance): the control paints its background again. */
        InvalidateRect(hwnd, NULL, TRUE);
    if (p.focus)
        SetFocus(hwnd);
done:
    input_config_clear(&p.config);
    free(p.family);
    free(p.text);
}

/* Hides the control of a view that is no longer in a window. `parent` is
   the window being synchronized: controls of other windows are left alone. */
void input_detach(w32_app *app, node_id id, HWND parent)
{
    HWND hidden = NULL;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        /* Forgetting the placement makes the control be placed again when
           the view returns. */
        if (host && host->parent == parent && host->has_placement) {
            host->has_placement = false;
            hidden = host->hwnd;
        }
        app_release(app);
    }
    if (hidden)
        ShowWindow(hidden, SW_HIDE);
}

/* Backend::set_input_config. */
void input_configure(w32_app *app, node_id id, const pam_desktop_input_config *config)
{
    bool known = false, multiline = false;
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            input_config_clear(&host->config);
            input_config_copy(&host->config, config);
            /* Font, insets or alignment may move or rebuild the control. */
            host->has_placement = false;
            hwnd = host->hwnd;
            multiline = host->multiline;
            window_id window;
            if (scene_window_of(&app->scene, id, &window)) {
                w32_window *entry = scene_window(&app->scene, window);
                if (entry) {
                    entry->natives_dirty = true;
                    window_damage(entry, NULL);
                }
            }
            known = true;
        }
        app_release(app);
    }
    if (known && hwnd)
        apply_config(hwnd, config, multiline);
}

/* Backend::set_input_text. */
void input_set_text(w32_app *app, node_id id, pam_desktop_str text, bool has_selection, uint32_t start,
                    uint32_t end)
{
    uint32_t length = utf16_len(text.ptr, text.len);
    if (!has_selection)
        start = end = length;
    char *owned = malloc(text.len + 1);
    memcpy(owned, text.ptr, text.len);
    owned[text.len] = 0;
    HWND hwnd = NULL;
    bool multiline = false, changed = false, emptiness_changed = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            changed = strcmp(host->text, owned) != 0;
            bool was_empty = !host->text[0];
            if (changed) {
                free(host->text);
                host->text = _strdup(owned);
            }
            host->sel_start = start;
            host->sel_end = end;
            hwnd = host->hwnd;
            if (hwnd) {
                host->updating = true;
                multiline = host->multiline;
                emptiness_changed = was_empty != (text.len == 0);
            }
        }
        app_release(app);
    }
    if (!hwnd) {
        free(owned);
        return;
    }
    if (changed) {
        WCHAR *units = to_control(owned, multiline);
        SetWindowTextW(hwnd, units);
        free(units);
    }
    send_message(hwnd, EM_SETSEL, to_control_offset(owned, start, multiline), to_control_offset(owned, end, multiline));
    send_message(hwnd, EM_SCROLLCARET, 0, 0);
    if (emptiness_changed)
        /* The placeholder appears or goes. */
        InvalidateRect(hwnd, NULL, TRUE);
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            host->updating = false;
            /* What the change notification recorded was the caret before the
               selection was applied. */
            host->sel_start = start;
            host->sel_end = end;
        }
        app_release(app);
    }
    free(owned);
    /* A multi-line control sends no change notification for a text set by
       code: its height is reported here. */
    report_content_size(app, id, hwnd);
}

/* Backend::set_input_selection. */
void input_set_selection(w32_app *app, node_id id, uint32_t start, uint32_t end)
{
    HWND hwnd = NULL;
    uint32_t from = 0, to = 0;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            host->sel_start = start;
            host->sel_end = end;
            hwnd = host->hwnd;
            if (hwnd) {
                host->updating = true;
                from = to_control_offset(host->text, start, host->multiline);
                to = to_control_offset(host->text, end, host->multiline);
            }
        }
        app_release(app);
    }
    if (!hwnd)
        return;
    send_message(hwnd, EM_SETSEL, from, to);
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host)
            host->updating = false;
        app_release(app);
    }
}

/* Gives keyboard focus to the control of `id` (now, or once it exists). */
bool input_focus(w32_app *app, node_id id)
{
    bool known = false;
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            known = true;
            hwnd = host->hwnd;
            if (!hwnd)
                host->focus_pending = true;
        }
        app_release(app);
    }
    if (known && hwnd)
        SetFocus(hwnd);
    return known;
}

/* Sends an edit command (WM_COPY, WM_PASTE…) to the focused control. */
void input_edit_command(UINT message)
{
    HWND focused = GetFocus();
    if (!focused)
        return;
    if (message == EM_UNDO)
        SendMessageW(focused, EM_UNDO, 0, 0);
    else if (message == EM_SETSEL)
        SendMessageW(focused, EM_SETSEL, 0, -1);
    else
        SendMessageW(focused, message, 0, 0);
}

static void release_task(w32_app *app, void *data)
{
    w32_input *host = data;
    /* The GDI objects go after the control that used them: the task's drop
       (host_free) runs after this, so freeing here was a double free. */
    destroy_control(host->hwnd);
}

/* Releases the control of a destroyed view. The window is hidden at once
   and destroyed from the message loop: it may be inside its own procedure. */
void input_release(w32_app *app, w32_input *host)
{
    if (!host->hwnd) {
        host_free(host);
        return;
    }
    controls_remove(host->hwnd);
    ShowWindow(host->hwnd, SW_HIDE);
    app_defer(app, (w32_task){release_task, host, (void (*)(void *))host_free});
}

/* The top-level window died and took its child controls with it. */
void input_parent_destroyed(w32_input *host, HWND parent)
{
    if (host->parent != parent)
        return;
    if (host->hwnd) {
        controls_remove(host->hwnd);
        host->hwnd = NULL;
    }
    host->has_placement = false;
    resources_free(host->res);
    host->res = NULL;
}

static void emit_input(w32_app *app, node_id id, pam_desktop_input_event input)
{
    pam_desktop_backend_event event;
    memset(&event, 0, sizeof event);
    event.kind = PAM_DESKTOP_EVENT_INPUT;
    event.u.input.id = id;
    event.u.input.event = input;
    app_emit_later(app, &event);
}

/* Reports the size of the laid out text of a multi-line control when its
   line count changed (controls that grow with their content). */
static void report_content_size(w32_app *app, node_id id, HWND hwnd)
{
    int32_t lines = (int32_t)send_message(hwnd, EM_GETLINECOUNT, 0, 0);
    bool report = false;
    size2 size = {0, 0};
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host && host->multiline && lines != host->lines) {
            host->lines = lines;
            if (host->has_placement) {
                int32_t line_height = host->res ? host->res->line_height : 16;
                float width = maxf(host->placement.r.width - insets_horizontal(host->config.insets), 0.0f);
                size = sz(width, (float)(lines > 1 ? lines : 1) * (float)line_height / host->placement.scale);
                report = true;
            }
        }
        app_release(app);
    }
    if (report) {
        pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED, .size = size};
        emit_input(app, id, input);
    }
}

/* WM_COMMAND notification from a control (sent to its parent). */
void input_notification(w32_app *app, HWND hwnd, uint32_t code)
{
    if (code != EN_CHANGE)
        return;
    node_id id;
    if (!node_of(hwnd, &id))
        return;
    size_t len;
    WCHAR *control_text = read_text(hwnd, &len);
    uint32_t ignored, caret;
    read_selection(hwnd, &ignored, &caret);
    bool reported = false, updating = false, emptiness_changed = false;
    char *text = NULL;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            text = protocol_text(control_text, len, host->multiline);
            caret = from_control_offset(control_text, len, caret, host->multiline);
            emptiness_changed = (host->text[0] == 0) != (text[0] == 0);
            free(host->text);
            host->text = _strdup(text);
            if (!host->updating) {
                /* A change made by code keeps the selection it asked for. */
                host->sel_start = caret;
                host->sel_end = caret;
            }
            updating = host->updating;
            reported = true;
        }
        app_release(app);
    }
    free(control_text);
    if (!reported)
        return;
    if (emptiness_changed)
        InvalidateRect(hwnd, NULL, TRUE);
    report_content_size(app, id, hwnd);
    if (!updating) {
        pam_desktop_input_event input = {
            .kind = PAM_DESKTOP_INPUT_EDITED, .text = str_from(text), .start = caret, .end = caret};
        emit_input(app, id, input);
    }
    free(text);
}

/* WM_CTLCOLOREDIT / WM_CTLCOLORSTATIC: the colors the control paints with. */
bool input_control_colors(w32_app *app, HWND hwnd, WPARAM wparam, LRESULT *result)
{
    node_id id;
    if (!node_of(hwnd, &id))
        return false;
    HDC dc = (HDC)wparam;
    bool answered = false;
    if (app_borrow(app)) {
        color background = background_of(app, id);
        color default_text = app->theme.text;
        w32_input *host = host_of(app, id);
        if (host && host->res) {
            color text = host->config.has_color ? host->config.color : default_text;
            resources *res = host->res;
            COLORREF wanted = colorref(background);
            if (!res->brush || res->brush_color != wanted) {
                if (res->brush)
                    DeleteObject(res->brush);
                res->brush = CreateSolidBrush(wanted);
                res->brush_color = wanted;
            }
            SetTextColor(dc, colorref(text));
            SetBkColor(dc, wanted);
            host->has_painted = true;
            host->painted_background = wanted;
            host->painted_text = colorref(text);
            *result = (LRESULT)res->brush;
            answered = true;
        }
        app_release(app);
    }
    return answered;
}

static void paint_placeholder(w32_app *app, HWND hwnd, node_id id)
{
    WCHAR *text = NULL;
    color hint = {0, 0, 0, 0};
    pam_desktop_text_align align = PAM_DESKTOP_TEXT_ALIGN_START;
    bool multiline = false;
    HFONT font = NULL;
    if (app_borrow(app)) {
        color background = background_of(app, id);
        color default_text = app->theme.text;
        w32_input *host = host_of(app, id);
        if (host && !host->text[0] && host->config.placeholder.len && host->res) {
            /* Without an authored color the hint is a dimmed version of the text. */
            hint = host->config.has_placeholder_color
                       ? host->config.placeholder_color
                       : color_lerp(background, host->config.has_color ? host->config.color : default_text, 0.45f);
            text = wide_n(host->config.placeholder.ptr, host->config.placeholder.len);
            align = host->config.align;
            multiline = host->multiline;
            font = host->res->font;
        }
        app_release(app);
    }
    if (!text)
        return;
    RECT r = {0, 0, 0, 0};
    SendMessageW(hwnd, EM_GETRECT, 0, (LPARAM)&r);
    if (r.right <= r.left)
        GetClientRect(hwnd, &r);
    HDC dc = GetDC(hwnd);
    HGDIOBJ previous = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, colorref(hint));
    UINT alignment = align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? DT_CENTER
                     : align == PAM_DESKTOP_TEXT_ALIGN_END  ? DT_RIGHT
                                                            : DT_LEFT;
    UINT layout = multiline ? DT_WORDBREAK | DT_EDITCONTROL : DT_SINGLELINE;
    DrawTextW(dc, text, (int)wcslen(text), &r, DT_NOPREFIX | alignment | layout);
    SelectObject(dc, previous);
    ReleaseDC(hwnd, dc);
    free(text);
}

/* Reports a changed selection after a message that may have moved it. */
static void check_selection(w32_app *app, HWND hwnd, node_id id)
{
    uint32_t start, end;
    read_selection(hwnd, &start, &end);
    bool multiline = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        multiline = host && host->multiline;
        app_release(app);
    }
    /* Offsets of a multi-line control count CR LF line breaks. */
    if (multiline) {
        size_t len;
        WCHAR *control_text = read_text(hwnd, &len);
        start = from_control_offset(control_text, len, start, true);
        end = from_control_offset(control_text, len, end, true);
        free(control_text);
    }
    bool changed = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host && !(host->sel_start == start && host->sel_end == end)) {
            host->sel_start = start;
            host->sel_end = end;
            changed = !host->updating;
        }
        app_release(app);
    }
    if (changed) {
        pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_SELECTION_CHANGED, .start = start, .end = end};
        emit_input(app, id, input);
    }
}

/* An empty control shows its placeholder, which the control knows nothing
   about: whenever it may have drawn over it, it paints again. */
static void refresh_placeholder(w32_app *app, HWND hwnd, node_id id)
{
    bool shows = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        shows = host && !host->text[0] && host->config.placeholder.len;
        app_release(app);
    }
    if (shows)
        InvalidateRect(hwnd, NULL, FALSE);
}

/* Reports a focus change of the control and returns what the control does
   on focus: (select everything, hide the caret). */
static void focus_changed(w32_app *app, node_id id, bool focused, bool *select_all, bool *caret_hidden)
{
    focus_native_changed(app, id, focused);
    *select_all = *caret_hidden = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            *select_all = host->config.select_on_focus;
            *caret_hidden = host->config.caret_hidden;
        }
        app_release(app);
    }
}

/* Editing chords the control implements itself. */
static bool is_edit_chord(uint32_t key, bool control, bool shift)
{
    enum { HOME = 0x24, END = 0x23, LEFT = 0x25, DOWN = 0x28, INSERT = 0x2D, DELETE_KEY = 0x2E };
    if (control)
        return key == 0x41 || key == 0x43 || key == 0x56 || key == 0x58 || key == 0x59 || key == 0x5A ||
               key == HOME || key == END || key == INSERT || key == DELETE_KEY || (key >= LEFT && key <= DOWN) ||
               key == VK_BACK;
    return shift && (key == INSERT || key == DELETE_KEY);
}

static bool host_flags(w32_app *app, node_id id, bool *multiline, bool *submit_on_enter)
{
    bool found = false;
    if (app_borrow(app)) {
        w32_input *host = host_of(app, id);
        if (host) {
            *multiline = host->multiline;
            *submit_on_enter = host->config.submit_on_enter;
            found = true;
        }
        app_release(app);
    }
    return found;
}

static void key_pressed(w32_app *app, node_id id, const char *key)
{
    pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_KEY_PRESSED, .text = str_from(key)};
    emit_input(app, id, input);
}

/* Returns true with *result when the message was handled. */
static bool edit_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, LRESULT *result)
{
    if (message == WM_NCDESTROY) {
        controls_remove(hwnd);
        RemoveWindowSubclass(hwnd, edit_proc, SUBCLASS_ID);
        return false;
    }
    w32_app *app = app_current();
    node_id id;
    if (!app || !node_of(hwnd, &id))
        return false;
    switch (message) {
    case WM_SETFOCUS: {
        bool select_all, caret_hidden;
        focus_changed(app, id, true, &select_all, &caret_hidden);
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        refresh_placeholder(app, hwnd, id);
        /* Selecting is posted so it runs after the click that focused the
           control placed the caret. */
        if (caret_hidden)
            HideCaret(hwnd);
        if (select_all)
            PostMessageW(hwnd, EM_SETSEL, 0, -1);
        return true;
    }
    case WM_KILLFOCUS: {
        bool select_all, caret_hidden;
        focus_changed(app, id, false, &select_all, &caret_hidden);
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        refresh_placeholder(app, hwnd, id);
        return true;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        uint32_t key = (uint32_t)wparam;
        pam_desktop_modifiers modifiers = events_modifiers();
        bool multiline, submit_on_enter;
        if (!host_flags(app, id, &multiline, &submit_on_enter))
            return false;
        bool chord = modifiers.control || modifiers.alt || modifiers.meta;
        if (key == VK_TAB && !chord) {
            /* Tab moves the focus; an EDIT would insert it or ignore it. */
            HWND root = GetAncestor(hwnd, GA_ROOT);
            bool found = false;
            window_id window = 0;
            if (app_borrow(app)) {
                w32_window *entry = scene_window_by_hwnd(&app->scene, root);
                if (entry) {
                    window = entry->id;
                    found = true;
                }
                app_release(app);
            }
            if (found) {
                if (app_borrow(app)) {
                    app->scene.focus_visible = true;
                    app_release(app);
                }
                focus_advance(app, window, !modifiers.shift);
            }
            *result = 0;
            return true;
        }
        if (key == VK_RETURN && !chord) {
            key_pressed(app, id, "Enter");
            if (!multiline || (submit_on_enter && !modifiers.shift)) {
                pam_desktop_input_event input = {.kind = PAM_DESKTOP_INPUT_SUBMITTED};
                emit_input(app, id, input);
                *result = 0;
                return true;
            }
        } else if (key == VK_BACK && !chord) {
            key_pressed(app, id, "Backspace");
        }
        /* Keys the control has no use for go to the window: Escape, function
           keys and chords that are not editing commands. */
        bool unused = key == VK_ESCAPE || (key >= VK_F1 && key <= VK_F24) ||
                      (chord && !events_is_modifier(key) &&
                       !is_edit_chord(key, modifiers.control && !modifiers.alt, modifiers.shift));
        if (unused) {
            window_key_from_child(app, hwnd, true, wparam, lparam);
            if (message == WM_SYSKEYDOWN)
                /* Alt chords keep their system meaning (menus, Alt+F4). */
                return false;
            *result = 0;
            return true;
        }
        if (modifiers.control && !modifiers.alt && key == 0x41) {
            /* Select all, also where the control does not implement it. */
            send_message(hwnd, EM_SETSEL, 0, -1);
            check_selection(app, hwnd, id);
            *result = 0;
            return true;
        }
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        check_selection(app, hwnd, id);
        return true;
    }
    case WM_KEYUP: {
        uint32_t key = (uint32_t)wparam;
        if (key == VK_ESCAPE || (key >= VK_F1 && key <= VK_F24))
            window_key_from_child(app, hwnd, false, wparam, lparam);
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        check_selection(app, hwnd, id);
        return true;
    }
    case WM_CHAR: {
        uint32_t unit = (uint32_t)wparam;
        bool multiline, submit_on_enter;
        if (!host_flags(app, id, &multiline, &submit_on_enter))
            return false;
        pam_desktop_modifiers modifiers = events_modifiers();
        /* Tab and Escape were handled as keys; a single-line control would
           only beep at them and at Enter. */
        if (unit == 0x09 || unit == 0x1B) {
            *result = 0;
            return true;
        }
        if (unit == 0x0D && (!multiline || (submit_on_enter && !modifiers.shift))) {
            *result = 0;
            return true;
        }
        /* Control+Enter (a line feed) and Control+Backspace (DEL) were
           reported as keys; the control would insert them. */
        if (unit == 0x0A || unit == 0x7F) {
            *result = 0;
            return true;
        }
        /* Control characters of chords that were reported as keys (copy,
           paste, cut, undo and redo are the control's own). */
        if (unit >= 0x01 && unit <= 0x1F && unit != 0x08 && unit != 0x0D && unit != 0x03 && unit != 0x16 &&
            unit != 0x18 && unit != 0x1A && unit != 0x19) {
            *result = 0;
            return true;
        }
        if (unit >= 0x20) {
            /* A character outside the basic plane arrives as two messages,
               one per surrogate half: the pair is one key. */
            uint16_t u = (uint16_t)unit;
            char *typed = NULL;
            if (app_borrow(app)) {
                w32_input *host = host_of(app, id);
                if (host) {
                    if (u >= 0xD800 && u < 0xDC00) {
                        host->high_surrogate = u;
                    } else {
                        WCHAR units[2];
                        size_t count = 0;
                        uint16_t high = host->high_surrogate;
                        host->high_surrogate = 0;
                        if (high && u >= 0xDC00 && u < 0xE000)
                            units[count++] = high;
                        units[count++] = u;
                        /* String::from_utf16 fails on a lone surrogate. */
                        bool lone = count == 1 && u >= 0xD800 && u < 0xE000;
                        if (!lone)
                            typed = from_wide(units, (ptrdiff_t)count);
                    }
                }
                app_release(app);
            }
            if (typed) {
                key_pressed(app, id, typed);
                free(typed);
            }
        }
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        check_selection(app, hwnd, id);
        refresh_placeholder(app, hwnd, id);
        return true;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MOUSEMOVE: {
        /* The core keeps hover and press state for the node under the control. */
        pam_desktop_pointer_phase phase = PAM_DESKTOP_POINTER_MOVE;
        pam_desktop_pointer_button button = PAM_DESKTOP_POINTER_PRIMARY;
        if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK)
            phase = PAM_DESKTOP_POINTER_DOWN;
        else if (message == WM_LBUTTONUP)
            phase = PAM_DESKTOP_POINTER_UP;
        else if (message == WM_RBUTTONDOWN) {
            phase = PAM_DESKTOP_POINTER_DOWN;
            button = PAM_DESKTOP_POINTER_SECONDARY;
        } else if (message == WM_RBUTTONUP) {
            phase = PAM_DESKTOP_POINTER_UP;
            button = PAM_DESKTOP_POINTER_SECONDARY;
        }
        /* The control's own context menu answers the secondary button. */
        if (button == PAM_DESKTOP_POINTER_PRIMARY)
            window_pointer_from_child(app, hwnd, phase, button, lparam);
        if (message == WM_MOUSEMOVE) {
            /* The window's own leave tracking ended when the pointer entered
               the control: the control watches for the exit. */
            bool arm = false;
            if (app_borrow(app)) {
                w32_input *host = host_of(app, id);
                if (host && !host->tracking_leave) {
                    host->tracking_leave = true;
                    arm = true;
                }
                app_release(app);
            }
            if (arm) {
                TRACKMOUSEEVENT track = {sizeof track, TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&track);
            }
        }
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        if (message != WM_MOUSEMOVE || (wparam & 0x0001)) {
            check_selection(app, hwnd, id);
            refresh_placeholder(app, hwnd, id);
        }
        return true;
    }
    case WM_MOUSELEAVE:
        if (app_borrow(app)) {
            w32_input *host = host_of(app, id);
            if (host)
                host->tracking_leave = false;
            app_release(app);
        }
        window_pointer_left_child(app, hwnd);
        return false;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        bool multiline, submit_on_enter;
        if (!host_flags(app, id, &multiline, &submit_on_enter))
            return false;
        /* A field that does not scroll (a single line, or an editor already
           at its end) leaves the wheel to the scroll view around it. */
        LRESULT before = send_message(hwnd, EM_GETFIRSTVISIBLELINE, 0, 0);
        *result = multiline ? DefSubclassProc(hwnd, message, wparam, lparam) : 0;
        if (!multiline || send_message(hwnd, EM_GETFIRSTVISIBLELINE, 0, 0) == before)
            PostMessageW(GetAncestor(hwnd, GA_ROOT), message, wparam, lparam);
        return true;
    }
    case WM_CONTEXTMENU: {
        bool hidden = false, found = false;
        if (app_borrow(app)) {
            w32_input *host = host_of(app, id);
            if (host) {
                hidden = host->config.context_menu_hidden;
                found = true;
            }
            app_release(app);
        }
        if (found && hidden) {
            *result = 0;
            return true;
        }
        return false;
    }
    case WM_PAINT:
        *result = DefSubclassProc(hwnd, message, wparam, lparam);
        paint_placeholder(app, hwnd, id);
        return true;
    default:
        return false;
    }
}

/* Subclass procedure of every input control. */
static LRESULT CALLBACK edit_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR subclass,
                                  DWORD_PTR data)
{
    LRESULT result = 0;
    if (edit_message(hwnd, message, wparam, lparam, &result))
        return result;
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

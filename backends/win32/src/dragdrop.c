/* dragdrop.rs: OLE drag and drop: files and text dropped on a window, and
 * text dragged out of the application. */
#include "w32.h"

#include <ole2.h>
#include <shellapi.h>
#include <shobjidl.h>

/* shlobj.h does not build alongside w32.h's headers; its one declaration
   used here. */
SHSTDAPI SHCreateDataObject(PCIDLIST_ABSOLUTE folder, UINT count, PCUITEMID_CHILD_ARRAY items, IDataObject *inner,
                            REFIID iid, void **out);
static const GUID PD_CLSID_DragDropHelper = {0x4657278a, 0x411b, 0x11d2, {0x83, 0x9a, 0x00, 0xc0, 0x4f, 0xd9, 0x18, 0xd0}};

static FORMATETC format(CLIPFORMAT clipboard_format)
{
    FORMATETC f = {clipboard_format, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return f;
}

static bool offers(IDataObject *data, CLIPFORMAT clipboard_format)
{
    FORMATETC f = format(clipboard_format);
    return IDataObject_QueryGetData(data, &f) == S_OK;
}

/* ---- drop target ------------------------------------------------------------------- */

typedef struct drop_target {
    IDropTarget iface;
    LONG refs;
    HWND hwnd;
    window_id window;
    /* The drag in progress carries files or text. */
    bool accepts;
} drop_target;

static void set_effect(drop_target *self, DWORD *allowed)
{
    if (!allowed)
        return;
    *allowed = self->accepts && (*allowed & DROPEFFECT_COPY) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
}

static bool drop_position(drop_target *self, POINTL at, point *out)
{
    w32_app *app = app_current();
    if (!app)
        return false;
    POINT client = {at.x, at.y};
    ScreenToClient(self->hwnd, &client);
    bool found = false;
    float scale = 1.0f;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, self->window);
        if (entry) {
            scale = window_scale(entry);
            found = true;
        }
        app_release(app);
    }
    if (!found)
        return false;
    *out = pt((float)client.x / scale, (float)client.y / scale);
    return true;
}

typedef VEC(char *) path_vec;

static void dropped_files(IDataObject *data, path_vec *paths)
{
    FORMATETC f = format(CF_HDROP);
    STGMEDIUM medium;
    if (FAILED(IDataObject_GetData(data, &f, &medium)))
        return;
    HDROP drop = (HDROP)medium.hGlobal;
    UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, NULL, 0);
    for (UINT index = 0; index < count; index++) {
        UINT length = DragQueryFileW(drop, index, NULL, 0);
        WCHAR *buffer = calloc((size_t)length + 1, sizeof(WCHAR));
        UINT copied = DragQueryFileW(drop, index, buffer, length + 1);
        if (copied > 0)
            VEC_PUSH(*paths, from_wide(buffer, (ptrdiff_t)(copied < length ? copied : length)));
        free(buffer);
    }
    ReleaseStgMedium(&medium);
}

/* NULL for None, malloc'ed. */
static char *dropped_text(IDataObject *data)
{
    FORMATETC f = format(CF_UNICODETEXT);
    STGMEDIUM medium;
    if (FAILED(IDataObject_GetData(data, &f, &medium)))
        return NULL;
    HGLOBAL block = medium.hGlobal;
    char *text = NULL;
    const WCHAR *source = GlobalLock(block);
    if (source) {
        /* `from_wide`: up to the first NUL. */
        size_t units = GlobalSize(block) / 2, n = 0;
        while (n < units && source[n])
            n++;
        text = from_wide(source, (ptrdiff_t)n);
        GlobalUnlock(block);
    }
    ReleaseStgMedium(&medium);
    return text;
}

static void emit_motion(drop_target *self, const point *position)
{
    w32_app *app = app_current();
    if (!app)
        return;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_DRAG_MOTION};
    event.u.drag_motion.window = self->window;
    event.u.drag_motion.has_position = position != NULL;
    if (position)
        event.u.drag_motion.position = *position;
    app_emit(app, &event);
    app_pump(app);
}

static HRESULT STDMETHODCALLTYPE target_query(IDropTarget *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDropTarget)) {
        InterlockedIncrement(&((drop_target *)self)->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE target_add_ref(IDropTarget *self)
{
    return (ULONG)InterlockedIncrement(&((drop_target *)self)->refs);
}

static ULONG STDMETHODCALLTYPE target_release(IDropTarget *self)
{
    LONG refs = InterlockedDecrement(&((drop_target *)self)->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE target_enter(IDropTarget *iface, IDataObject *data, DWORD keys, POINTL at,
                                              DWORD *effect)
{
    drop_target *self = (drop_target *)iface;
    point position;
    if (drop_position(self, at, &position))
        emit_motion(self, &position);
    self->accepts = data && (offers(data, CF_HDROP) || offers(data, CF_UNICODETEXT));
    set_effect(self, effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_over(IDropTarget *iface, DWORD keys, POINTL at, DWORD *effect)
{
    drop_target *self = (drop_target *)iface;
    point position;
    if (drop_position(self, at, &position))
        emit_motion(self, &position);
    set_effect(self, effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_leave(IDropTarget *iface)
{
    drop_target *self = (drop_target *)iface;
    emit_motion(self, NULL);
    self->accepts = false;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE target_drop(IDropTarget *iface, IDataObject *data, DWORD keys, POINTL at,
                                             DWORD *effect)
{
    drop_target *self = (drop_target *)iface;
    set_effect(self, effect);
    self->accepts = false;
    w32_app *app = app_current();
    point position;
    if (!app || !data || !drop_position(self, at, &position))
        return S_OK;
    path_vec paths = {0};
    if (offers(data, CF_HDROP))
        dropped_files(data, &paths);
    if (paths.len) {
        pam_desktop_str *items = calloc(paths.len, sizeof *items);
        for (size_t i = 0; i < paths.len; i++)
            items[i] = str_from(paths.data[i]);
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FILES_DROPPED};
        event.u.files_dropped.window = self->window;
        event.u.files_dropped.position = position;
        event.u.files_dropped.paths = (pam_desktop_str_list){items, paths.len};
        app_emit(app, &event);
        free(items);
    } else {
        char *text = dropped_text(data);
        if (text) {
            pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_TEXT_DROPPED};
            event.u.text_dropped.window = self->window;
            event.u.text_dropped.position = position;
            event.u.text_dropped.text = str_from(text);
            app_emit(app, &event);
            free(text);
        }
    }
    for (size_t i = 0; i < paths.len; i++)
        free(paths.data[i]);
    VEC_FREE(paths);
    /* OLE calls from its own message handling: drain once we are done. */
    app_pump(app);
    return S_OK;
}

static IDropTargetVtbl TARGET_VTBL = {target_query, target_add_ref, target_release, target_enter,
                                      target_over,  target_leave,   target_drop};

/* Makes a window accept dropped files and text. */
void dragdrop_register(w32_app *app, HWND hwnd, window_id window)
{
    drop_target *target = calloc(1, sizeof *target);
    target->iface.lpVtbl = &TARGET_VTBL;
    target->refs = 1;
    target->hwnd = hwnd;
    target->window = window;
    /* OLE keeps its own reference while registered. */
    RegisterDragDrop(hwnd, &target->iface);
    target_release(&target->iface);
}

void dragdrop_revoke(HWND hwnd) { RevokeDragDrop(hwnd); }

/* ---- drag source ---------------------------------------------------------------------- */

typedef struct drop_source {
    IDropSource iface;
    LONG refs;
} drop_source;

static HRESULT STDMETHODCALLTYPE source_query(IDropSource *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDropSource)) {
        InterlockedIncrement(&((drop_source *)self)->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE source_add_ref(IDropSource *self)
{
    return (ULONG)InterlockedIncrement(&((drop_source *)self)->refs);
}

static ULONG STDMETHODCALLTYPE source_release(IDropSource *self)
{
    LONG refs = InterlockedDecrement(&((drop_source *)self)->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE source_continue(IDropSource *self, BOOL escape_pressed, DWORD keys)
{
    if (escape_pressed)
        return DRAGDROP_S_CANCEL;
    /* The button that started the drag was released: drop. */
    if (!(keys & MK_LBUTTON))
        return DRAGDROP_S_DROP;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE source_feedback(IDropSource *self, DWORD effect)
{
    return DRAGDROP_S_USEDEFAULTCURSORS;
}

static IDropSourceVtbl SOURCE_VTBL = {source_query, source_add_ref, source_release, source_continue,
                                      source_feedback};

/* A shell data object carrying `text` as Unicode text. */
static IDataObject *text_data_object(const char *text)
{
    WCHAR *units = wide(text);
    size_t count = wcslen(units) + 1;
    IDataObject *data = NULL;
    if (FAILED(SHCreateDataObject(NULL, 0, NULL, NULL, &IID_IDataObject, (void **)&data)) || !data) {
        free(units);
        return NULL;
    }
    HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, count * 2);
    WCHAR *target = block ? GlobalLock(block) : NULL;
    if (!target) {
        if (block)
            GlobalFree(block);
        free(units);
        RELEASE(data);
        return NULL;
    }
    memcpy(target, units, count * 2);
    GlobalUnlock(block);
    free(units);
    /* The data object takes ownership of the block (release flag set). */
    FORMATETC f = format(CF_UNICODETEXT);
    STGMEDIUM medium;
    memset(&medium, 0, sizeof medium);
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = block;
    if (FAILED(IDataObject_SetData(data, &f, &medium, TRUE))) {
        GlobalFree(block);
        RELEASE(data);
        return NULL;
    }
    return data;
}

/* Gives the drag a picture of the source view. Without it the system shows
   its plain drag cursor. */
static void attach_drag_image(w32_app *app, IDataObject *data, node_id source)
{
    uint8_t *pixels = NULL;
    uint32_t width = 0, height = 0;
    int grab_x = 0, grab_y = 0;
    bool ready = false;
    if (app_borrow(app)) {
        window_id window;
        affine transform, inverse;
        w32_window *entry;
        if (render_snapshot_view(app, source, &pixels, &width, &height)) {
            /* The image hangs from the point of the view that was pressed. */
            if (scene_world_transform(&app->scene, source, &window, &transform) &&
                (entry = scene_window(&app->scene, window))) {
                float scale = window_scale(entry);
                grab_x = (int)(width / 2);
                grab_y = (int)(height / 2);
                if (affine_invert(&transform, &inverse)) {
                    point pressed = affine_apply(&inverse, entry->pointer);
                    int x = sat_i32(roundf(pressed.x * scale)), y = sat_i32(roundf(pressed.y * scale));
                    grab_x = x < 0 ? 0 : x > (int)width ? (int)width : x;
                    grab_y = y < 0 ? 0 : y > (int)height ? (int)height : y;
                }
                ready = true;
            }
        }
        app_release(app);
    }
    if (!ready) {
        free(pixels);
        return;
    }
    IDragSourceHelper *helper = NULL;
    if (FAILED(CoCreateInstance(&PD_CLSID_DragDropHelper, NULL, CLSCTX_INPROC_SERVER, &IID_IDragSourceHelper,
                                (void **)&helper))) {
        free(pixels);
        return;
    }
    BITMAPINFO info;
    memset(&info, 0, sizeof info);
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = (LONG)width;
    /* Negative: rows run top to bottom, like the snapshot. */
    info.bmiHeader.biHeight = -(LONG)height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bitmap && !bits) {
        DeleteObject(bitmap);
        bitmap = NULL;
    }
    if (bitmap) {
        memcpy(bits, pixels, (size_t)width * height * 4);
        SHDRAGIMAGE image;
        memset(&image, 0, sizeof image);
        image.sizeDragImage.cx = (LONG)width;
        image.sizeDragImage.cy = (LONG)height;
        image.ptOffset.x = grab_x;
        image.ptOffset.y = grab_y;
        image.hbmpDragImage = bitmap;
        image.crColorKey = 0xFFFFFFFF;
        /* On success the drag helper owns the bitmap. */
        if (FAILED(IDragSourceHelper_InitializeFromBitmap(helper, &image, data)))
            DeleteObject(bitmap);
    }
    IDragSourceHelper_Release(helper);
    free(pixels);
}

typedef struct text_drag {
    node_id source;
    char *text;
} text_drag;

static void text_drag_free(void *data)
{
    text_drag *drag = data;
    free(drag->text);
    free(drag);
}

static void text_drag_task(w32_app *app, void *data)
{
    text_drag *drag = data;
    bool dropped = false;
    IDataObject *object = text_data_object(drag->text);
    if (object) {
        attach_drag_image(app, object, drag->source);
        drop_source *source = calloc(1, sizeof *source);
        source->iface.lpVtbl = &SOURCE_VTBL;
        source->refs = 1;
        DWORD effect = DROPEFFECT_NONE;
        /* Only copying is offered: the text shown stays where it is, and a
           target that moves expects the source to delete. No state borrow
           is held while OLE spins its drag loop. */
        HRESULT result = DoDragDrop(object, &source->iface, DROPEFFECT_COPY, &effect);
        dropped = result == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
        source_release(&source->iface);
        IDataObject_Release(object);
    }
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_DRAG_FINISHED};
    event.u.drag_finished.source = drag->source;
    event.u.drag_finished.dropped = dropped;
    app_emit(app, &event);
    app_pump(app);
}

/* `Backend::begin_text_drag`: the modal drag loop runs from the message
   loop, with the button that started it still down. */
void dragdrop_begin_text_drag(w32_app *app, window_id window, node_id source, pam_desktop_str text)
{
    text_drag *drag = calloc(1, sizeof *drag);
    drag->source = source;
    drag->text = malloc(text.len + 1);
    if (text.len)
        memcpy(drag->text, text.ptr, text.len);
    drag->text[text.len] = 0;
    app_defer(app, (w32_task){text_drag_task, drag, text_drag_free});
}

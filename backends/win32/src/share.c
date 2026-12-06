/* share.rs: the share sheet of the system (`Backend::share`), through the
 * WinRT `DataTransferManager` of the window.
 *
 * The sheet asks for the content with a `DataRequested` event after it was
 * told to open. Everything it needs (title, text, storage items) is prepared
 * before, on the UI thread, and kept in a static slot (the event is raised on
 * the thread of the window). The WinRT interfaces are plain C vtables laid
 * out as in the `windows` crate 0.62; the IIDs of the parameterized ones are
 * derived as WinRT does (UUID v5 over the type signature). */
#include "w32.h"

#include "winrt_min.h"

/* How long resolving the shared files may take before sharing gives up. */
#define RESOLVE_TIMEOUT_MS 3000

PD_WINRT_INTERFACE(IStorageFileStatics, HRESULT(STDMETHODCALLTYPE *GetFileFromPathAsync)(void *, HSTRING, void **);)
PD_WINRT_INTERFACE(IAsyncInfo, HRESULT(STDMETHODCALLTYPE *get_Id)(void *, UINT32 *);
                   HRESULT(STDMETHODCALLTYPE *get_Status)(void *, INT32 *);
                   HRESULT(STDMETHODCALLTYPE *get_ErrorCode)(void *, HRESULT *);
                   HRESULT(STDMETHODCALLTYPE *Cancel)(void *);
                   HRESULT(STDMETHODCALLTYPE *Close)(void *);)
PD_WINRT_INTERFACE(IAsyncOperation, HRESULT(STDMETHODCALLTYPE *put_Completed)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *get_Completed)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *GetResults)(void *, void **);)
PD_WINRT_INTERFACE(IDataTransferManager,
                   HRESULT(STDMETHODCALLTYPE *add_DataRequested)(void *, void *, pd_event_token *);
                   HRESULT(STDMETHODCALLTYPE *remove_DataRequested)(void *, pd_event_token);)
PD_WINRT_INTERFACE(IDataRequestedEventArgs, HRESULT(STDMETHODCALLTYPE *get_Request)(void *, void **);)
PD_WINRT_INTERFACE(IDataRequest, HRESULT(STDMETHODCALLTYPE *get_Data)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *put_Data)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *get_Deadline)(void *, INT64 *);
                   HRESULT(STDMETHODCALLTYPE *FailWithDisplayText)(void *, HSTRING);)
PD_WINRT_INTERFACE(IDataPackage, HRESULT(STDMETHODCALLTYPE *GetView)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *get_Properties)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *get_RequestedOperation)(void *, INT32 *);
                   HRESULT(STDMETHODCALLTYPE *put_RequestedOperation)(void *, INT32);
                   HRESULT(STDMETHODCALLTYPE *add_OperationCompleted)(void *, void *, pd_event_token *);
                   HRESULT(STDMETHODCALLTYPE *remove_OperationCompleted)(void *, pd_event_token);
                   HRESULT(STDMETHODCALLTYPE *add_Destroyed)(void *, void *, pd_event_token *);
                   HRESULT(STDMETHODCALLTYPE *remove_Destroyed)(void *, pd_event_token);
                   HRESULT(STDMETHODCALLTYPE *SetData)(void *, HSTRING, void *);
                   HRESULT(STDMETHODCALLTYPE *SetDataProvider)(void *, HSTRING, void *);
                   HRESULT(STDMETHODCALLTYPE *SetText)(void *, HSTRING);
                   HRESULT(STDMETHODCALLTYPE *SetUri)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *SetHtmlFormat)(void *, HSTRING);
                   HRESULT(STDMETHODCALLTYPE *get_ResourceMap)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *SetRtf)(void *, HSTRING);
                   HRESULT(STDMETHODCALLTYPE *SetBitmap)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *SetStorageItemsReadOnly)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *SetStorageItems)(void *, void *, boolean);)
PD_WINRT_INTERFACE(IDataPackagePropertySet, HRESULT(STDMETHODCALLTYPE *get_Title)(void *, HSTRING *);
                   HRESULT(STDMETHODCALLTYPE *put_Title)(void *, HSTRING);)

/* IDataTransferManagerInterop derives from IUnknown. */
typedef struct pd_interop_vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);
    ULONG(STDMETHODCALLTYPE *Release)(void *);
    HRESULT(STDMETHODCALLTYPE *GetForWindow)(void *, HWND, REFIID, void **);
    HRESULT(STDMETHODCALLTYPE *ShowShareUIForWindow)(void *, HWND);
} pd_interop_vtbl;
#define INTEROP(o) ((const pd_interop_vtbl *)(*(void *const *)(o)))

static const GUID IID_INSPECTABLE = {0xaf86e2e0, 0xb12d, 0x4c6a, {0x9c, 0x5a, 0xd7, 0xaa, 0x65, 0x10, 0x1e, 0x90}};
static const GUID IID_INTEROP = {0x3a3dcd6c, 0x3eab, 0x43dc, {0xbc, 0xde, 0x45, 0x67, 0x1c, 0xe8, 0x00, 0xc8}};
static const GUID IID_MANAGER = {0xa5caee9b, 0x8708, 0x49d1, {0x8d, 0x36, 0x67, 0xd2, 0x5a, 0x8d, 0xa0, 0x0c}};
static const GUID IID_FILE_STATICS = {0x5984c710, 0xdaf2, 0x43c8, {0x8b, 0xb4, 0xa4, 0xd3, 0xea, 0xcf, 0xd0, 0x3f}};
static const GUID IID_ASYNC_INFO = {0x00000036, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_STORAGE_ITEM = {0x4207a996, 0xca2f, 0x42f7, {0xbd, 0xe8, 0x8b, 0x10, 0x45, 0x7a, 0x7f, 0x30}};
/* IIterable<IStorageItem>, IIterator<IStorageItem>. */
static const GUID IID_ITEMS = {0xbb8b8418, 0x65d1, 0x544b, {0xb0, 0x83, 0x6d, 0x17, 0x2f, 0x56, 0x8c, 0x73}};
static const GUID IID_ITEMS_ITERATOR = {0x05b487c2, 0x3830, 0x5d3c, {0x98, 0xda, 0x25, 0xfa, 0x11, 0x54, 0x2d, 0xbd}};
/* TypedEventHandler<DataTransferManager, DataRequestedEventArgs>. */
static const GUID IID_REQUESTED_HANDLER = {
    0xec6f9cc8, 0x46d0, 0x5e0e, {0xb4, 0xd2, 0x7d, 0x77, 0x73, 0xae, 0x37, 0xa0}};

enum { ASYNC_STARTED = 0 };

/* The share in progress: what the sheet will be given, and the handler
   registration to undo once it was served or replaced. */
typedef struct share_state {
    pd_IDataTransferManager *manager;
    pd_event_token token;
    HSTRING title;
    HSTRING text;
    /* IStorageItem pointers. */
    void **files;
    size_t file_count;
} share_state;

static share_state *active;

static void release(void *object)
{
    if (object)
        WRT(IInspectable, object, Release);
}

static void items_free(void **items, size_t count)
{
    for (size_t i = 0; i < count; i++)
        release(items[i]);
    free(items);
}

/* Unregisters the handler of the previous share, if any. */
static void finish(void)
{
    share_state *share = active;
    if (!share)
        return;
    active = NULL;
    WRT(IDataTransferManager, share->manager, remove_DataRequested, share->token);
    release(share->manager);
    WindowsDeleteString(share->title);
    WindowsDeleteString(share->text);
    items_free(share->files, share->file_count);
    free(share);
}

/* ---- IIterable<IStorageItem> over a fixed array ----------------------------------- */

typedef struct item_list {
    const void *vtbl;
    LONG refs;
    void **items;
    size_t count;
} item_list;

typedef struct item_cursor {
    const void *vtbl;
    LONG refs;
    item_list *list;
    size_t at;
} item_cursor;

static HRESULT STDMETHODCALLTYPE no_iids(void *self, ULONG *count, IID **iids)
{
    *count = 0;
    *iids = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE no_class_name(void *self, HSTRING *name)
{
    *name = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE base_trust(void *self, int *level)
{
    *level = 0;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE list_add_ref(void *self) { return (ULONG)InterlockedIncrement(&((item_list *)self)->refs); }

static ULONG STDMETHODCALLTYPE list_release(void *self)
{
    item_list *list = self;
    LONG refs = InterlockedDecrement(&list->refs);
    if (!refs) {
        items_free(list->items, list->count);
        free(list);
    }
    return (ULONG)refs;
}

static HRESULT inspectable_query(void *self, REFIID iid, const GUID *own, ULONG(STDMETHODCALLTYPE *add_ref)(void *),
                                 void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_INSPECTABLE) ||
        IsEqualGUID(iid, &PD_IID_IAgileObject) || IsEqualGUID(iid, own)) {
        add_ref(self);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE list_query(void *self, REFIID iid, void **out)
{
    return inspectable_query(self, iid, &IID_ITEMS, list_add_ref, out);
}

static ULONG STDMETHODCALLTYPE cursor_add_ref(void *self)
{
    return (ULONG)InterlockedIncrement(&((item_cursor *)self)->refs);
}

static ULONG STDMETHODCALLTYPE cursor_release(void *self)
{
    item_cursor *cursor = self;
    LONG refs = InterlockedDecrement(&cursor->refs);
    if (!refs) {
        list_release(cursor->list);
        free(cursor);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE cursor_query(void *self, REFIID iid, void **out)
{
    return inspectable_query(self, iid, &IID_ITEMS_ITERATOR, cursor_add_ref, out);
}

static HRESULT STDMETHODCALLTYPE cursor_current(void *self, void **out)
{
    item_cursor *cursor = self;
    *out = NULL;
    if (cursor->at >= cursor->list->count)
        return (HRESULT)0x8000000BL; /* E_BOUNDS */
    void *item = cursor->list->items[cursor->at];
    WRT(IInspectable, item, AddRef);
    *out = item;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE cursor_has_current(void *self, boolean *out)
{
    item_cursor *cursor = self;
    *out = cursor->at < cursor->list->count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE cursor_move_next(void *self, boolean *out)
{
    item_cursor *cursor = self;
    if (cursor->at < cursor->list->count)
        cursor->at++;
    *out = cursor->at < cursor->list->count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE cursor_get_many(void *self, UINT32 capacity, void **items, UINT32 *actual)
{
    item_cursor *cursor = self;
    UINT32 n = 0;
    while (n < capacity && cursor->at < cursor->list->count) {
        void *item = cursor->list->items[cursor->at++];
        WRT(IInspectable, item, AddRef);
        items[n++] = item;
    }
    *actual = n;
    return S_OK;
}

static const struct {
    PD_INSPECTABLE_METHODS
    HRESULT(STDMETHODCALLTYPE *Current)(void *, void **);
    HRESULT(STDMETHODCALLTYPE *HasCurrent)(void *, boolean *);
    HRESULT(STDMETHODCALLTYPE *MoveNext)(void *, boolean *);
    HRESULT(STDMETHODCALLTYPE *GetMany)(void *, UINT32, void **, UINT32 *);
} CURSOR_VTBL = {cursor_query,   cursor_add_ref,     cursor_release,   no_iids,        no_class_name,
                 base_trust,     cursor_current,     cursor_has_current, cursor_move_next, cursor_get_many};

static HRESULT STDMETHODCALLTYPE list_first(void *self, void **out)
{
    item_list *list = self;
    item_cursor *cursor = calloc(1, sizeof *cursor);
    if (!cursor) {
        *out = NULL;
        return E_OUTOFMEMORY;
    }
    cursor->vtbl = &CURSOR_VTBL;
    cursor->refs = 1;
    cursor->list = list;
    list_add_ref(list);
    *out = cursor;
    return S_OK;
}

static const struct {
    PD_INSPECTABLE_METHODS
    HRESULT(STDMETHODCALLTYPE *First)(void *, void **);
} LIST_VTBL = {list_query, list_add_ref, list_release, no_iids, no_class_name, base_trust, list_first};

/* A new iterable holding its own references to `items`. */
static item_list *item_list_new(void *const *items, size_t count)
{
    item_list *list = calloc(1, sizeof *list);
    list->vtbl = &LIST_VTBL;
    list->refs = 1;
    list->items = calloc(count ? count : 1, sizeof *list->items);
    list->count = count;
    for (size_t i = 0; i < count; i++) {
        list->items[i] = items[i];
        WRT(IInspectable, items[i], AddRef);
    }
    return list;
}

/* ---- preparing the content ------------------------------------------------------------- */

static HRESULT activation_factory(const char *class_name, REFIID iid, void **out)
{
    HSTRING name;
    HRESULT hr = winrt_string(class_name, &name);
    if (FAILED(hr))
        return hr;
    hr = RoGetActivationFactory(name, iid, out);
    WindowsDeleteString(name);
    return hr;
}

/* The storage items of the shared files. The lookups are asynchronous but
   local and quick: they are waited for here (bounded), so the sheet only
   opens with everything it will be asked for. */
static HRESULT resolve(const pam_desktop_str_list *files, void ***out, size_t *out_count)
{
    *out = NULL;
    *out_count = 0;
    if (!files->count)
        return S_OK;
    pd_IStorageFileStatics *statics = NULL;
    HRESULT hr = activation_factory("Windows.Storage.StorageFile", &IID_FILE_STATICS, (void **)&statics);
    if (FAILED(hr))
        return hr;
    void **pending = calloc(files->count, sizeof *pending);
    void **items = calloc(files->count, sizeof *items);
    size_t started = 0, resolved = 0;
    for (; started < files->count; started++) {
        WCHAR *path = wide_n(files->items[started].ptr, files->items[started].len);
        HSTRING text;
        hr = WindowsCreateString(path, (UINT32)wcslen(path), &text);
        free(path);
        if (FAILED(hr))
            break;
        hr = WRT(IStorageFileStatics, statics, GetFileFromPathAsync, text, &pending[started]);
        WindowsDeleteString(text);
        if (FAILED(hr))
            break;
    }
    release(statics);
    ULONGLONG deadline = GetTickCount64() + RESOLVE_TIMEOUT_MS;
    for (size_t i = 0; SUCCEEDED(hr) && i < started; i++) {
        pd_IAsyncInfo *info = NULL;
        hr = WRT(IInspectable, pending[i], QueryInterface, &IID_ASYNC_INFO, (void **)&info);
        INT32 status = ASYNC_STARTED;
        while (SUCCEEDED(hr) && SUCCEEDED(hr = WRT(IAsyncInfo, info, get_Status, &status)) &&
               status == ASYNC_STARTED) {
            if (GetTickCount64() >= deadline) {
                WRT(IAsyncInfo, info, Cancel);
                hr = E_FAIL;
                break;
            }
            Sleep(2);
        }
        release(info);
        void *file = NULL;
        if (SUCCEEDED(hr))
            hr = WRT(IAsyncOperation, pending[i], GetResults, &file);
        if (SUCCEEDED(hr)) {
            hr = file ? WRT(IInspectable, file, QueryInterface, &IID_STORAGE_ITEM, &items[resolved]) : E_POINTER;
            if (SUCCEEDED(hr))
                resolved++;
        }
        release(file);
    }
    for (size_t i = 0; i < started; i++)
        release(pending[i]);
    free(pending);
    if (FAILED(hr)) {
        items_free(items, resolved);
        return hr;
    }
    *out = items;
    *out_count = resolved;
    return S_OK;
}

/* Hands the prepared content to the sheet. */
static HRESULT fill_data(pd_IDataRequest *request)
{
    share_state *share = active;
    if (!share)
        return E_FAIL;
    pd_IDataPackage *data = NULL;
    pd_IDataPackagePropertySet *properties = NULL;
    HRESULT hr = WRT(IDataRequest, request, get_Data, (void **)&data);
    if (SUCCEEDED(hr))
        hr = WRT(IDataPackage, data, get_Properties, (void **)&properties);
    /* A package without a title is rejected by the sheet. */
    if (SUCCEEDED(hr))
        hr = WRT(IDataPackagePropertySet, properties, put_Title, share->title);
    if (SUCCEEDED(hr) && WindowsGetStringLen(share->text))
        hr = WRT(IDataPackage, data, SetText, share->text);
    if (SUCCEEDED(hr) && share->file_count) {
        item_list *list = item_list_new(share->files, share->file_count);
        hr = WRT(IDataPackage, data, SetStorageItems, list, TRUE);
        list_release(list);
    }
    release(properties);
    release(data);
    return hr;
}

static HRESULT fill(pd_IDataRequestedEventArgs *arguments)
{
    pd_IDataRequest *request = NULL;
    HRESULT hr = WRT(IDataRequestedEventArgs, arguments, get_Request, (void **)&request);
    if (FAILED(hr))
        return hr;
    hr = fill_data(request);
    if (FAILED(hr)) {
        HSTRING text;
        if (SUCCEEDED(winrt_string("Nothing to share", &text))) {
            WRT(IDataRequest, request, FailWithDisplayText, text);
            WindowsDeleteString(text);
        }
    }
    release(request);
    return hr;
}

/* ---- the DataRequested handler -------------------------------------------------------------- */

typedef struct requested_handler {
    const struct requested_handler_vtbl *vtbl;
    LONG refs;
} requested_handler;

struct requested_handler_vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(requested_handler *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(requested_handler *);
    ULONG(STDMETHODCALLTYPE *Release)(requested_handler *);
    HRESULT(STDMETHODCALLTYPE *Invoke)(requested_handler *, void *sender, pd_IDataRequestedEventArgs *arguments);
};

static HRESULT STDMETHODCALLTYPE handler_query(requested_handler *self, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &PD_IID_IAgileObject) ||
        IsEqualGUID(iid, &IID_REQUESTED_HANDLER)) {
        InterlockedIncrement(&self->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handler_add_ref(requested_handler *self)
{
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG STDMETHODCALLTYPE handler_release(requested_handler *self)
{
    LONG refs = InterlockedDecrement(&self->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

static void finish_task(w32_app *app, void *data) { finish(); }

static HRESULT STDMETHODCALLTYPE handler_invoke(requested_handler *self, void *sender,
                                                pd_IDataRequestedEventArgs *arguments)
{
    HRESULT served = arguments ? fill(arguments) : E_FAIL;
    /* The request was answered: the registration goes away from the message
       loop (never from inside its own invocation). */
    w32_app *app = app_current();
    if (app)
        app_defer(app, (w32_task){finish_task, NULL, NULL});
    return served;
}

static const struct requested_handler_vtbl HANDLER_VTBL = {handler_query, handler_add_ref, handler_release,
                                                           handler_invoke};

/* ---- opening the sheet ----------------------------------------------------------------------- */

static HRESULT open_sheet(HWND hwnd, const pam_desktop_share_request *request)
{
    finish();
    void *interop = NULL;
    HRESULT hr =
        activation_factory("Windows.ApplicationModel.DataTransfer.DataTransferManager", &IID_INTEROP, &interop);
    if (FAILED(hr))
        return hr;
    void **files = NULL;
    size_t file_count = 0;
    hr = resolve(&request->files, &files, &file_count);
    if (FAILED(hr)) {
        release(interop);
        return hr;
    }
    char *title;
    if (request->title.len) {
        title = malloc(request->title.len + 1);
        memcpy(title, request->title.ptr, request->title.len);
        title[request->title.len] = 0;
    } else {
        WCHAR buffer[256];
        int length = GetWindowTextW(hwnd, buffer, 256);
        title = from_wide(buffer, length > 0 && length < 256 ? length : 0);
        if (!title[0]) {
            free(title);
            title = _strdup("Share");
        }
    }
    pd_IDataTransferManager *manager = NULL;
    hr = INTEROP(interop)->GetForWindow(interop, hwnd, &IID_MANAGER, (void **)&manager);
    pd_event_token token = {0};
    if (SUCCEEDED(hr)) {
        requested_handler *handler = calloc(1, sizeof *handler);
        handler->vtbl = &HANDLER_VTBL;
        handler->refs = 1;
        hr = WRT(IDataTransferManager, manager, add_DataRequested, handler, &token);
        handler_release(handler);
    }
    if (FAILED(hr)) {
        release(manager);
        items_free(files, file_count);
        free(title);
        release(interop);
        return hr;
    }
    share_state *share = calloc(1, sizeof *share);
    share->manager = manager;
    share->token = token;
    winrt_string(title, &share->title);
    WCHAR *text = wide_n(request->text.ptr, request->text.len);
    WindowsCreateString(text, (UINT32)wcslen(text), &share->text);
    free(text);
    free(title);
    share->files = files;
    share->file_count = file_count;
    active = share;
    /* No state borrow is held while the shell is called. */
    hr = INTEROP(interop)->ShowShareUIForWindow(interop, hwnd);
    if (FAILED(hr))
        finish();
    release(interop);
    return hr;
}

/* `Backend::share`: asks the system to open its share sheet over `window`.
   Answers whether it was asked; any failure is "not available". */
bool share_share(w32_app *app, window_id window, const pam_desktop_share_request *request)
{
    if (!request->text.len && !request->files.count)
        return false;
    HWND hwnd = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, window);
        hwnd = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    if (!hwnd)
        return false;
    return SUCCEEDED(open_sheet(hwnd, request));
}

/* Drops the registration of a share still pending at shutdown. */
void share_shutdown(void) { finish(); }

/* webview.rs: the page of a `WebView` view, through WebView2 (the Evergreen
 * runtime of Edge) in a child window over the node.
 *
 * WebView2 is created asynchronously: the environment once per process, then
 * one controller per view, both completing from the message loop. The state
 * the core asked for is kept and applied when the page exists. A missing
 * runtime is reported as `WebViewEvent::Failed`.
 *
 * The WebView2 interfaces are called through include/webview2_vtbl.h
 * (generated); WebView2Loader.dll is loaded at run time (mingw-w64 cannot
 * link Microsoft's static loader). */
#include "w32.h"

#include "../include/webview2_vtbl.h"

#define HOST_CLASS L"PamDesktopWebHost"
/* Keeps a page from scrolling (`scroll_enabled == false`), or lets it again. */
#define SCROLL_LOCK                                                                                                    \
    "(function(lock){var id='__pam_scroll_lock';var style=document.getElementById(id);if(lock){if(!style&&document."  \
    "documentElement){style=document.createElement('style');style.id=id;style.textContent='html,body{overflow:hidden " \
    "!important;}';document.documentElement.appendChild(style);}}else if(style){style.remove();}})"
/* `CORE_WEBVIEW_TARGET_PRODUCT_VERSION` of the SDK the Rust backend is built with. */
#define TARGET_BROWSER_VERSION L"145.0.3800.47"

#define MOVE_FOCUS_PROGRAMMATIC 0
#define MOVE_FOCUS_NEXT 1
#define MOVE_FOCUS_PREVIOUS 2
#define PERMISSION_STATE_DENY 2
#define WEB_ERROR_STATUS_UNKNOWN 0
#define WEB_ERROR_STATUS_OPERATION_CANCELED 14

typedef void ICoreWebView2Environment, ICoreWebView2Controller, ICoreWebView2;

/* The WebView2 environment shared by every page of the process (the Rust
   thread-local: there is one UI thread). */
static struct {
    ICoreWebView2Environment *environment;
    bool creating;
    /* Why the environment could not be created (malloc'ed). */
    char *failure;
    /* Views waiting for the environment. */
    node_vec waiting;
    bool class_registered;
    /* Controllers of destroyed windows, closed once the state is free. */
    VEC(ICoreWebView2Controller *) retired;
} shared;

typedef struct web_state {
    pam_desktop_web_view_state value;
} web_state;

struct w32_web {
    node_id id;
    /* The child window the page lives in. */
    HWND container;
    /* The top-level window the container was created in. */
    HWND parent;
    ICoreWebView2Controller *controller;
    ICoreWebView2 *webview;
    /* A controller is being created for `container`. */
    bool creating;
    /* Why the page could not be created (malloc'ed). */
    char *failure;
    /* What the page should be; `applied` is what it was last brought to. */
    web_state *wanted, *applied;
    /* A main-frame page finished and nothing new started since. */
    bool loaded;
    /* The engine's own user agent, to restore it. */
    char *default_user_agent;
    bool has_placement;
    w32_placement placement;
    /* A failure was already reported for the current request. */
    bool failed;
};

w32_web *web_host_new(node_id id)
{
    w32_web *host = calloc(1, sizeof *host);
    host->id = id;
    host->default_user_agent = _strdup("");
    return host;
}

/* ---- owned copies of the wanted state ------------------------------------------------ */

static web_state *state_copy(const pam_desktop_web_view_state *source)
{
    web_state *copy = calloc(1, sizeof *copy);
    pam_desktop_web_view_state *v = &copy->value;
    *v = *source;
    v->source = str_dup(source->source);
    v->user_agent = str_dup(source->user_agent);
    v->injected_script = str_dup(source->injected_script);
    pam_desktop_str *hosts = calloc(source->allowed_hosts.count + 1, sizeof *hosts);
    for (size_t i = 0; i < source->allowed_hosts.count; i++)
        hosts[i] = str_dup(source->allowed_hosts.items[i]);
    v->allowed_hosts.items = hosts;
    return copy;
}

static void state_free(web_state *state)
{
    if (!state)
        return;
    pam_desktop_web_view_state *v = &state->value;
    str_clear(&v->source);
    str_clear(&v->user_agent);
    str_clear(&v->injected_script);
    pam_desktop_str *hosts = (pam_desktop_str *)v->allowed_hosts.items;
    for (size_t i = 0; i < v->allowed_hosts.count; i++)
        str_clear(&hosts[i]);
    free(hosts);
    free(state);
}

static bool str_same(pam_desktop_str a, pam_desktop_str b)
{
    return a.len == b.len && (!a.len || !memcmp(a.ptr, b.ptr, a.len));
}

/* `WebSource` equality: None, Url(..) or Html(..). */
static bool same_source(const pam_desktop_web_view_state *a, const pam_desktop_web_view_state *b)
{
    if (a->source_kind != b->source_kind)
        return false;
    return a->source_kind == PAM_DESKTOP_WEB_SOURCE_NONE || str_same(a->source, b->source);
}

static bool source_is_none(const pam_desktop_web_view_state *s) { return s->source_kind == PAM_DESKTOP_WEB_SOURCE_NONE; }

static char *cstr(pam_desktop_str text)
{
    char *out = malloc(text.len + 1);
    if (text.len)
        memcpy(out, text.ptr, text.len);
    out[text.len] = 0;
    return out;
}

static char *with_message(const char *prefix, HRESULT hr)
{
    char *message = hresult_message(hr);
    size_t n = strlen(prefix) + strlen(message) + 4;
    char *text = malloc(n);
    snprintf(text, n, "%s (%s)", prefix, message);
    free(message);
    return text;
}

/* ---- helpers ------------------------------------------------------------------------------- */

/* Forgets the page (its window is gone or going); returns the controller. */
static ICoreWebView2Controller *host_reset(w32_web *host)
{
    host->container = NULL;
    RELEASE(host->webview);
    host->creating = false;
    state_free(host->applied);
    host->applied = NULL;
    host->loaded = false;
    host->has_placement = false;
    ICoreWebView2Controller *controller = host->controller;
    host->controller = NULL;
    return controller;
}

static w32_web *host_of(w32_app *app, node_id id)
{
    w32_view *view = scene_view(&app->scene, id);
    return view ? view->web : NULL;
}

/* Copies a string WebView2 allocated and frees it. */
static char *take_string(LPWSTR text)
{
    if (!text)
        return _strdup("");
    char *copy = from_wide(text, -1);
    CoTaskMemFree(text);
    return copy;
}

static char *source_of(ICoreWebView2 *webview)
{
    LPWSTR uri = NULL;
    if (SUCCEEDED(WV(ICoreWebView2, webview, Source, &uri)))
        return take_string(uri);
    return _strdup("");
}

static void *handler_new(int kind, node_id id, HWND container);

enum handler_kind {
    H_ENVIRONMENT,
    H_CONTROLLER,
    H_SCRIPT_ADDED,
    H_SCRIPT_DONE,
    H_STARTING,
    H_FRAME_STARTING,
    H_COMPLETED,
    H_MESSAGE,
    H_NEW_WINDOW,
    H_PERMISSION,
    H_PROCESS_FAILED,
    H_GOT_FOCUS,
    H_LOST_FOCUS,
    H_MOVE_FOCUS,
    H_DOWNLOAD,
};

static void execute(ICoreWebView2 *webview, const char *script)
{
    if (!script[0])
        return;
    void *handler = handler_new(H_SCRIPT_DONE, 0, NULL);
    WCHAR *text = wide(script);
    WV(ICoreWebView2, webview, ExecuteScript, text, handler);
    free(text);
    IUnknown_Release((IUnknown *)handler);
}

static void lock_scroll(ICoreWebView2 *webview, bool scroll_enabled)
{
    execute(webview, scroll_enabled ? SCROLL_LOCK "(false);" : SCROLL_LOCK "(true);");
}

/* No state borrow is held (closing destroys windows of the page). */
static void close_controller(ICoreWebView2Controller *controller) { WV(ICoreWebView2Controller, controller, Close); }

/* Reports an event of the page. WebView2 is calling us: the runtime is
   drained after it returns, so the core can never close the page from
   inside its own callback. */
static void report(w32_app *app, node_id id, pam_desktop_web_view_event_kind kind, const char *message,
                   const char *url)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WEB_VIEW};
    event.u.web_view.id = id;
    event.u.web_view.event.kind = kind;
    event.u.web_view.event.message = str_from(message ? message : "");
    event.u.web_view.event.url = str_from(url ? url : "");
    app_emit_later(app, &event);
}

/* Reports a failure once per requested page. */
static void fail(w32_app *app, node_id id, const char *message)
{
    bool first = false;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host) {
            first = !host->failed;
            host->failed = true;
        }
        app_release(app);
    }
    if (first)
        report(app, id, PAM_DESKTOP_WEB_VIEW_FAILED, message, NULL);
}

static WCHAR *user_data_folder(w32_app *app)
{
    /* Next to the executable is the default, which is rarely writable. */
    WCHAR base[MAX_PATH + 1];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH)
        n = GetTempPathW(MAX_PATH, base);
    if (n >= MAX_PATH)
        n = 0;
    base[n] = 0;
    WCHAR *id = wide(app->application_id ? app->application_id : "");
    size_t size = n + wcslen(id) + 16;
    WCHAR *folder = malloc(size * sizeof(WCHAR));
    bool separator = n && (base[n - 1] == L'\\' || base[n - 1] == L'/');
    _snwprintf(folder, size, L"%ls%ls%ls\\WebView2", base, separator || !n ? L"" : L"\\", id);
    folder[size - 1] = 0;
    free(id);
    return folder;
}

/* ---- environment options (CoreWebView2EnvironmentOptions) ------------------------------------ */

typedef struct options {
    const pd_ICoreWebView2EnvironmentOptions_Vtbl *vtbl;
    LONG refs;
    WCHAR *arguments, *language, *version;
    BOOL single_sign_on;
} options;

static HRESULT STDMETHODCALLTYPE options_query(void *self, const GUID *iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &PD_IID_ICoreWebView2EnvironmentOptions)) {
        InterlockedIncrement(&((options *)self)->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE options_add_ref(void *self) { return (ULONG)InterlockedIncrement(&((options *)self)->refs); }

static ULONG STDMETHODCALLTYPE options_release(void *self)
{
    options *o = self;
    LONG refs = InterlockedDecrement(&o->refs);
    if (!refs) {
        free(o->arguments);
        free(o->language);
        free(o->version);
        free(o);
    }
    return (ULONG)refs;
}

static HRESULT get_text(const WCHAR *value, LPWSTR *out)
{
    size_t bytes = (wcslen(value) + 1) * sizeof(WCHAR);
    *out = CoTaskMemAlloc(bytes);
    if (!*out)
        return E_OUTOFMEMORY;
    memcpy(*out, value, bytes);
    return S_OK;
}

static HRESULT set_text(WCHAR **slot, LPCWSTR value)
{
    free(*slot);
    *slot = _wcsdup(value ? value : L"");
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE options_arguments(void *self, LPWSTR *out) { return get_text(((options *)self)->arguments, out); }
static HRESULT STDMETHODCALLTYPE options_set_arguments(void *self, LPCWSTR value) { return set_text(&((options *)self)->arguments, value); }
static HRESULT STDMETHODCALLTYPE options_language(void *self, LPWSTR *out) { return get_text(((options *)self)->language, out); }
static HRESULT STDMETHODCALLTYPE options_set_language(void *self, LPCWSTR value) { return set_text(&((options *)self)->language, value); }
static HRESULT STDMETHODCALLTYPE options_version(void *self, LPWSTR *out) { return get_text(((options *)self)->version, out); }
static HRESULT STDMETHODCALLTYPE options_set_version(void *self, LPCWSTR value) { return set_text(&((options *)self)->version, value); }

static HRESULT STDMETHODCALLTYPE options_sign_on(void *self, BOOL *out)
{
    *out = ((options *)self)->single_sign_on;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE options_set_sign_on(void *self, BOOL value)
{
    ((options *)self)->single_sign_on = value;
    return S_OK;
}

static const pd_ICoreWebView2EnvironmentOptions_Vtbl OPTIONS_VTBL = {
    options_query,     options_add_ref,      options_release, options_arguments,   options_set_arguments,
    options_language,  options_set_language, options_version, options_set_version, options_sign_on,
    options_set_sign_on};

/* ---- completion and event handlers ------------------------------------------------------------ */

/* One object per registration; `kind` says which interface it is. The
   handlers run on the UI thread from the message loop. */
typedef struct handler {
    const void *vtbl;
    LONG refs;
    int kind;
    node_id id;
    HWND container;
} handler;

static const GUID *handler_iid(int kind)
{
    switch (kind) {
    case H_ENVIRONMENT: return &PD_IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler;
    case H_CONTROLLER: return &PD_IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler;
    case H_SCRIPT_ADDED: return &PD_IID_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler;
    case H_SCRIPT_DONE: return &PD_IID_ICoreWebView2ExecuteScriptCompletedHandler;
    case H_STARTING:
    case H_FRAME_STARTING: return &PD_IID_ICoreWebView2NavigationStartingEventHandler;
    case H_COMPLETED: return &PD_IID_ICoreWebView2NavigationCompletedEventHandler;
    case H_MESSAGE: return &PD_IID_ICoreWebView2WebMessageReceivedEventHandler;
    case H_NEW_WINDOW: return &PD_IID_ICoreWebView2NewWindowRequestedEventHandler;
    case H_PERMISSION: return &PD_IID_ICoreWebView2PermissionRequestedEventHandler;
    case H_PROCESS_FAILED: return &PD_IID_ICoreWebView2ProcessFailedEventHandler;
    case H_GOT_FOCUS:
    case H_LOST_FOCUS: return &PD_IID_ICoreWebView2FocusChangedEventHandler;
    case H_DOWNLOAD: return &PD_IID_ICoreWebView2DownloadStartingEventHandler;
    default: return &PD_IID_ICoreWebView2MoveFocusRequestedEventHandler;
    }
}

static HRESULT STDMETHODCALLTYPE handler_query(void *self, const GUID *iid, void **out)
{
    handler *h = self;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, handler_iid(h->kind))) {
        InterlockedIncrement(&h->refs);
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handler_add_ref(void *self) { return (ULONG)InterlockedIncrement(&((handler *)self)->refs); }

static ULONG STDMETHODCALLTYPE handler_release(void *self)
{
    LONG refs = InterlockedDecrement(&((handler *)self)->refs);
    if (!refs)
        free(self);
    return (ULONG)refs;
}

static void create_controller(w32_app *app, node_id id);
static void controller_ready(w32_app *app, node_id id, HWND container, ICoreWebView2Controller *controller);
static void creation_failed(w32_app *app, node_id id, bool has_container, HWND container, const char *message);
static void synchronize(w32_app *app, node_id id);

static void environment_done(HRESULT result, ICoreWebView2Environment *environment)
{
    w32_app *app = app_current();
    if (!app)
        return;
    shared.creating = false;
    if (SUCCEEDED(result) && environment) {
        IUnknown_AddRef((IUnknown *)environment);
        shared.environment = environment;
    } else {
        free(shared.failure);
        shared.failure = FAILED(result) ? with_message("WebView2 could not start", result)
                                        : _strdup("WebView2 could not start");
    }
    node_vec waiting = shared.waiting;
    shared.waiting = (node_vec){0};
    for (size_t i = 0; i < waiting.len; i++)
        create_controller(app, waiting.data[i]);
    VEC_FREE(waiting);
}

/* Invoke(HRESULT, pointer): completions. */
static HRESULT STDMETHODCALLTYPE handler_result(void *self, HRESULT result, void *value)
{
    handler *h = self;
    w32_app *app = app_current();
    switch (h->kind) {
    case H_ENVIRONMENT: environment_done(result, value); break;
    case H_CONTROLLER:
        if (!app)
            break;
        if (SUCCEEDED(result) && value) {
            controller_ready(app, h->id, h->container, value);
        } else if (FAILED(result)) {
            char *message = with_message("WebView2 could not create the page", result);
            creation_failed(app, h->id, true, h->container, message);
            free(message);
        } else {
            creation_failed(app, h->id, true, h->container, "WebView2 could not create the page");
        }
        break;
    case H_SCRIPT_ADDED:
        if (app)
            synchronize(app, h->id);
        break;
    default: break;
    }
    return S_OK;
}

/* `frame`: an iframe's navigation (FrameNavigationStarting), held to the
   same hosts as the page's; it does not start a new page load. */
static HRESULT navigation_starting(w32_app *app, node_id id, void *arguments, bool frame)
{
    LPWSTR uri = NULL;
    HRESULT hr = WV(ICoreWebView2NavigationStartingEventArgs, arguments, Uri, &uri);
    if (FAILED(hr))
        return hr;
    char *url = take_string(uri);
    bool allowed = true;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host) {
            allowed = !host->wanted ||
                      pam_desktop_webview_navigation_allowed(&host->wanted->value.allowed_hosts, url);
            if (allowed && !frame)
                host->loaded = false;
        }
        app_release(app);
    }
    if (!allowed) {
        hr = WV(ICoreWebView2NavigationStartingEventArgs, arguments, SetCancel, TRUE);
        if (SUCCEEDED(hr))
            report(app, id, PAM_DESKTOP_WEB_VIEW_BLOCKED, NULL, url);
    }
    free(url);
    return FAILED(hr) ? hr : S_OK;
}

static HRESULT navigation_completed(w32_app *app, node_id id, ICoreWebView2 *webview, void *arguments)
{
    BOOL success = FALSE;
    HRESULT hr = WV(ICoreWebView2NavigationCompletedEventArgs, arguments, IsSuccess, &success);
    if (FAILED(hr))
        return hr;
    INT32 status = WEB_ERROR_STATUS_UNKNOWN;
    WV(ICoreWebView2NavigationCompletedEventArgs, arguments, WebErrorStatus, &status);
    /* An HTTP error status still shows a page: that is a load. */
    INT32 http_status = 0;
    void *detailed = NULL;
    if (SUCCEEDED(WV(ICoreWebView2NavigationCompletedEventArgs, arguments, QueryInterface,
                     &PD_IID_ICoreWebView2NavigationCompletedEventArgs2, &detailed))) {
        WV(ICoreWebView2NavigationCompletedEventArgs2, detailed, HttpStatusCode, &http_status);
        IUnknown_Release((IUnknown *)detailed);
    }
    bool shown = success || (status == WEB_ERROR_STATUS_UNKNOWN && http_status >= 400);
    if (!shown) {
        /* A stopped or replaced load is not a failure of the page. */
        if (status != WEB_ERROR_STATUS_OPERATION_CANCELED) {
            char text[96];
            snprintf(text, sizeof text, "The page could not be loaded (WebView2 error %d)", (int)status);
            report(app, id, PAM_DESKTOP_WEB_VIEW_FAILED, text, NULL);
        }
        return S_OK;
    }
    web_state *wanted = NULL;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host) {
            host->loaded = true;
            if (host->wanted)
                wanted = state_copy(&host->wanted->value);
        }
        app_release(app);
    }
    if (wanted) {
        if (!wanted->value.scroll_enabled)
            lock_scroll(webview, false);
        if (wanted->value.javascript) {
            char *script = cstr(wanted->value.injected_script);
            execute(webview, script);
            free(script);
        }
        state_free(wanted);
    }
    char *url = source_of(webview);
    report(app, id, PAM_DESKTOP_WEB_VIEW_LOADED, NULL, url);
    free(url);
    return S_OK;
}

/* Invoke(sender, arguments): events. */
static HRESULT STDMETHODCALLTYPE handler_event(void *self, void *sender, void *arguments)
{
    handler *h = self;
    w32_app *app = app_current();
    switch (h->kind) {
    case H_STARTING:
    case H_FRAME_STARTING:
        if (app && arguments)
            return navigation_starting(app, h->id, arguments, h->kind == H_FRAME_STARTING);
        break;
    case H_COMPLETED:
        if (app && sender && arguments)
            return navigation_completed(app, h->id, sender, arguments);
        break;
    case H_MESSAGE:
        if (app && sender && arguments) {
            LPWSTR text = NULL;
            /* Only strings are messages; other JSON values are ignored. */
            if (SUCCEEDED(WV(ICoreWebView2WebMessageReceivedEventArgs, arguments, TryGetWebMessageAsString, &text))) {
                char *message = take_string(text), *url = source_of(sender);
                report(app, h->id, PAM_DESKTOP_WEB_VIEW_MESSAGE, message, url);
                free(message);
                free(url);
            }
        }
        break;
    /* New windows are never opened. */
    case H_NEW_WINDOW:
        if (arguments)
            return WV(ICoreWebView2NewWindowRequestedEventArgs, arguments, SetHandled, TRUE);
        break;
    /* Permission prompts (camera, location, notifications…) are denied. */
    case H_PERMISSION:
        if (arguments)
            return WV(ICoreWebView2PermissionRequestedEventArgs, arguments, SetState, PERMISSION_STATE_DENY);
        break;
    /* The view never downloads, as on Linux and macOS (push-in/pam-team#1379):
       without this, WebView2 saves to Downloads and offers "Open" in its
       flyout. */
    case H_DOWNLOAD:
        if (arguments) {
            HRESULT hr = WV(ICoreWebView2DownloadStartingEventArgs, arguments, SetCancel, TRUE);
            if (app)
                report(app, h->id, PAM_DESKTOP_WEB_VIEW_FAILED, "WebView blocked a download", NULL);
            return hr;
        }
        break;
    /* A crashed renderer leaves a blank page: the application is told. */
    case H_PROCESS_FAILED:
        if (app)
            report(app, h->id, PAM_DESKTOP_WEB_VIEW_FAILED, "The web page process ended unexpectedly", NULL);
        break;
    /* Keyboard focus inside the page is the view's focus. */
    case H_GOT_FOCUS:
    case H_LOST_FOCUS:
        if (app)
            focus_native_changed(app, h->id, h->kind == H_GOT_FOCUS);
        break;
    /* Tab past the last (or first) element of the page leaves it. */
    case H_MOVE_FOCUS:
        if (app && arguments) {
            INT32 reason = MOVE_FOCUS_PROGRAMMATIC;
            HRESULT hr = WV(ICoreWebView2MoveFocusRequestedEventArgs, arguments, Reason, &reason);
            if (FAILED(hr))
                return hr;
            bool forward = reason != MOVE_FOCUS_PREVIOUS;
            if (reason == MOVE_FOCUS_NEXT || reason == MOVE_FOCUS_PREVIOUS) {
                window_id window;
                bool found = false;
                if (app_borrow(app)) {
                    found = scene_window_of(&app->scene, h->id, &window);
                    app_release(app);
                }
                if (found) {
                    hr = WV(ICoreWebView2MoveFocusRequestedEventArgs, arguments, SetHandled,
                            focus_advance(app, window, forward));
                    if (FAILED(hr))
                        return hr;
                    app_post_pump(app);
                }
            }
        }
        break;
    default: break;
    }
    return S_OK;
}

typedef struct result_vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);
    ULONG(STDMETHODCALLTYPE *Release)(void *);
    HRESULT(STDMETHODCALLTYPE *Invoke)(void *, HRESULT, void *);
} result_vtbl;

typedef struct event_vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);
    ULONG(STDMETHODCALLTYPE *Release)(void *);
    HRESULT(STDMETHODCALLTYPE *Invoke)(void *, void *, void *);
} event_vtbl;

static const result_vtbl RESULT_VTBL = {handler_query, handler_add_ref, handler_release, handler_result};
static const event_vtbl EVENT_VTBL = {handler_query, handler_add_ref, handler_release, handler_event};

static void *handler_new(int kind, node_id id, HWND container)
{
    handler *h = calloc(1, sizeof *h);
    bool completion = kind == H_ENVIRONMENT || kind == H_CONTROLLER || kind == H_SCRIPT_ADDED || kind == H_SCRIPT_DONE;
    h->vtbl = completion ? (const void *)&RESULT_VTBL : (const void *)&EVENT_VTBL;
    h->refs = 1;
    h->kind = kind;
    h->id = id;
    h->container = container;
    return h;
}

/* ---- creation ------------------------------------------------------------------------------------ */

typedef HRESULT(STDAPICALLTYPE *create_environment_fn)(LPCWSTR, LPCWSTR, void *, void *);
/* EmbeddedBrowserWebView.dll's entry point, what the static loader calls:
   (check for a running instance, runtime type 0 = installed, user data
   folder, options, completion handler). */
typedef HRESULT(STDAPICALLTYPE *create_internal_fn)(BOOL, int, LPCWSTR, void *, void *);

/* The Evergreen runtime's client DLL, found the way Microsoft's static
   loader (which the Rust backend linked) finds it: the EdgeUpdate client
   key of the WebView2 runtime, machine-wide (32-bit view) then per user,
   "location"\"pv"\EBWebView\<arch>\EmbeddedBrowserWebView.dll. NULL
   when no runtime is installed. */
static HMODULE load_runtime_client(void)
{
    static const WCHAR KEY[] = L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
#if defined(_M_ARM64) || defined(__aarch64__)
    static const WCHAR ARCH[] = L"arm64";
#elif defined(_WIN64)
    static const WCHAR ARCH[] = L"x64";
#else
    static const WCHAR ARCH[] = L"x86";
#endif
    static const struct {
        HKEY root;
        DWORD flags;
    } places[] = {{HKEY_LOCAL_MACHINE, RRF_SUBKEY_WOW6432KEY}, {HKEY_CURRENT_USER, 0}};
    for (size_t i = 0; i < sizeof places / sizeof *places; i++) {
        WCHAR version[64], location[MAX_PATH];
        DWORD version_size = sizeof version, location_size = sizeof location;
        if (RegGetValueW(places[i].root, KEY, L"pv", RRF_RT_REG_SZ | places[i].flags, NULL, version, &version_size) !=
                ERROR_SUCCESS ||
            RegGetValueW(places[i].root, KEY, L"location", RRF_RT_REG_SZ | places[i].flags, NULL, location,
                         &location_size) != ERROR_SUCCESS ||
            !version[0] || !wcscmp(version, L"0.0.0.0"))
            continue;
        WCHAR path[MAX_PATH * 2];
        if (_snwprintf(path, sizeof path / sizeof *path, L"%ls\\%ls\\EBWebView\\%ls\\EmbeddedBrowserWebView.dll",
                       location, version, ARCH) < 0)
            continue;
        path[sizeof path / sizeof *path - 1] = 0;
        HMODULE client = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (client)
            return client;
    }
    SetLastError(ERROR_FILE_NOT_FOUND);
    return NULL;
}

/* Starts creating the shared environment; views in `waiting` continue when
   it completes. `autoplay` lets media play without a user gesture (a
   process-wide browser switch: the first page decides). */
static void create_environment(w32_app *app, bool autoplay)
{
    HRESULT started;
    /* A WebView2Loader.dll next to the executable wins (the parity runs
       use one); otherwise the runtime is found as the static loader does,
       so pam-desktop.exe ships alone, as the Rust one did. */
    HMODULE loader = LoadLibraryExW(L"WebView2Loader.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
    create_environment_fn create =
        loader ? (create_environment_fn)(void (*)(void))GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions")
               : NULL;
    create_internal_fn internal = NULL;
    if (!create) {
        HMODULE client = load_runtime_client();
        internal = client ? (create_internal_fn)(void (*)(void))GetProcAddress(
                                client, "CreateWebViewEnvironmentWithOptionsInternal")
                          : NULL;
    }
    if (!create && !internal) {
        started = HRESULT_FROM_WIN32(GetLastError());
        if (SUCCEEDED(started))
            started = E_FAIL;
    } else {
        void *done = handler_new(H_ENVIRONMENT, 0, NULL);
        WCHAR *folder = user_data_folder(app);
        options *settings = calloc(1, sizeof *settings);
        settings->vtbl = &OPTIONS_VTBL;
        settings->refs = 1;
        settings->arguments = _wcsdup(autoplay ? L"--autoplay-policy=no-user-gesture-required" : L"");
        settings->language = _wcsdup(L"");
        settings->version = _wcsdup(TARGET_BROWSER_VERSION);
        /* A null browser folder selects the installed Evergreen runtime. */
        started = create ? create(NULL, folder, settings, done) : internal(TRUE, 0, folder, settings, done);
        options_release(settings);
        handler_release(done);
        free(folder);
    }
    if (FAILED(started)) {
        /* The loader fails at once when no runtime is installed. */
        shared.creating = false;
        free(shared.failure);
        shared.failure = with_message("The WebView2 runtime is not installed", started);
        node_vec waiting = shared.waiting;
        shared.waiting = (node_vec){0};
        for (size_t i = 0; i < waiting.len; i++)
            create_controller(app, waiting.data[i]);
        VEC_FREE(waiting);
    }
}

/* The page could not be created: remembered, so later requests fail too. */
static void creation_failed(w32_app *app, node_id id, bool has_container, HWND container, const char *message)
{
    bool current = false;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        /* A callback for a container that was replaced meanwhile is stale. */
        if (host && !(has_container && host->container != container)) {
            host->creating = false;
            free(host->failure);
            host->failure = _strdup(message);
            current = true;
        }
        app_release(app);
    }
    if (current)
        fail(app, id, message);
}

/* Creates the page of `id` in its container, once the environment exists. */
static void create_controller(w32_app *app, node_id id)
{
    ICoreWebView2Environment *environment = shared.environment;
    if (!environment) {
        if (shared.failure) {
            char *message = _strdup(shared.failure);
            creation_failed(app, id, false, NULL, message);
            free(message);
            return;
        }
        if (!node_vec_contains(&shared.waiting, id))
            VEC_PUSH(shared.waiting, id);
        if (shared.creating)
            return;
        shared.creating = true;
        bool autoplay = true;
        if (app_borrow(app)) {
            w32_web *host = host_of(app, id);
            if (host && host->wanted)
                autoplay = host->wanted->value.inline_media;
            app_release(app);
        }
        create_environment(app, autoplay);
        return;
    }
    HWND container = NULL;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        container = host ? host->container : NULL;
        app_release(app);
    }
    if (!container)
        return;
    void *done = handler_new(H_CONTROLLER, id, container);
    HRESULT hr = WV(ICoreWebView2Environment, environment, CreateCoreWebView2Controller, container, done);
    handler_release(done);
    if (FAILED(hr)) {
        char *message = with_message("WebView2 could not create the page", hr);
        creation_failed(app, id, true, container, message);
        free(message);
    }
}

static void add_handler(void *target, HRESULT(STDMETHODCALLTYPE *add)(void *, void *, INT64 *), int kind, node_id id)
{
    INT64 token = 0;
    void *h = handler_new(kind, id, NULL);
    add(target, h, &token);
    handler_release(h);
}

/* The page exists: wire its events, then bring it to the wanted state. */
static void controller_ready(w32_app *app, node_id id, HWND container, ICoreWebView2Controller *controller)
{
    ICoreWebView2 *webview = NULL;
    if (FAILED(WV(ICoreWebView2Controller, controller, CoreWebView2, &webview)) || !webview) {
        close_controller(controller);
        creation_failed(app, id, true, container, "WebView2 could not create the page");
        return;
    }
    char *default_user_agent = NULL;
    void *settings = NULL, *settings2 = NULL;
    if (SUCCEEDED(WV(ICoreWebView2, webview, Settings, &settings)) && settings &&
        SUCCEEDED(WV(ICoreWebView2Settings, settings, QueryInterface, &PD_IID_ICoreWebView2Settings2, &settings2))) {
        LPWSTR agent = NULL;
        if (SUCCEEDED(WV(ICoreWebView2Settings2, settings2, UserAgent, &agent)))
            default_user_agent = take_string(agent);
    }
    RELEASE(settings2);
    RELEASE(settings);
    if (!default_user_agent)
        default_user_agent = _strdup("");
    bool adopted = false;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        /* The view moved to another window (or lost its window) while the
           page was being created: this page is for a dead container. */
        if (host && host->container == container && !host->controller) {
            host->creating = false;
            free(host->failure);
            host->failure = NULL;
            IUnknown_AddRef((IUnknown *)controller);
            host->controller = controller;
            IUnknown_AddRef((IUnknown *)webview);
            host->webview = webview;
            free(host->default_user_agent);
            host->default_user_agent = default_user_agent;
            default_user_agent = NULL;
            state_free(host->applied);
            host->applied = NULL;
            /* The container is placed again, now with a page to size and show. */
            host->has_placement = false;
            window_id window;
            if (scene_window_of(&app->scene, id, &window))
                scene_damage_all(&app->scene, window);
            adopted = true;
        }
        app_release(app);
    }
    free(default_user_agent);
    if (!adopted) {
        close_controller(controller);
        RELEASE(webview);
        return;
    }
    if (SUCCEEDED(WV(ICoreWebView2, webview, Settings, &settings)) && settings) {
        WV(ICoreWebView2Settings, settings, SetIsWebMessageEnabled, TRUE);
        WV(ICoreWebView2Settings, settings, SetAreDevToolsEnabled, FALSE);
        WV(ICoreWebView2Settings, settings, SetIsStatusBarEnabled, FALSE);
        RELEASE(settings);
    }
    const pd_ICoreWebView2_Vtbl *page = *(const pd_ICoreWebView2_Vtbl *const *)webview;
    const pd_ICoreWebView2Controller_Vtbl *control = *(const pd_ICoreWebView2Controller_Vtbl *const *)controller;
    add_handler(webview, page->add_NavigationStarting, H_STARTING, id);
    /* Iframes are held to the allowed hosts too, as on Linux and macOS. */
    add_handler(webview, page->add_FrameNavigationStarting, H_FRAME_STARTING, id);
    add_handler(webview, page->add_NavigationCompleted, H_COMPLETED, id);
    /* Only the top-level document posts here: an iframe's
       `chrome.webview.postMessage` goes to its ICoreWebView2Frame
       (WebMessageReceived of ICoreWebView2Frame2), which is not listened to.
       https://learn.microsoft.com/microsoft-edge/webview2/reference/win32/icorewebview2#add_webmessagereceived */
    add_handler(webview, page->add_WebMessageReceived, H_MESSAGE, id);
    add_handler(webview, page->add_NewWindowRequested, H_NEW_WINDOW, id);
    add_handler(webview, page->add_PermissionRequested, H_PERMISSION, id);
    add_handler(webview, page->add_ProcessFailed, H_PROCESS_FAILED, id);
    /* DownloadStarting needs ICoreWebView2_4 (WebView2 Runtime 92+). Without
       it, an outdated runtime, downloads keep WebView2's default. */
    void *webview4 = NULL;
    if (SUCCEEDED(WV(ICoreWebView2, webview, QueryInterface, &PD_IID_ICoreWebView2_4, &webview4)) && webview4) {
        const pd_ICoreWebView2_4_Vtbl *page4 = *(const pd_ICoreWebView2_4_Vtbl *const *)webview4;
        add_handler(webview4, page4->add_DownloadStarting, H_DOWNLOAD, id);
        RELEASE(webview4);
    } else {
        fprintf(stderr, "pam-desktop: WebView2 Runtime without ICoreWebView2_4: downloads are not blocked\n");
    }
    add_handler(controller, control->add_GotFocus, H_GOT_FOCUS, id);
    add_handler(controller, control->add_LostFocus, H_LOST_FOCUS, id);
    add_handler(controller, control->add_MoveFocusRequested, H_MOVE_FOCUS, id);
    /* Pages reach the application through `PamNative.postMessage` (main
       frame only). The script is only guaranteed to run in documents
       created after its registration completed, so the first navigation
       waits for that. */
    const char *post = "window.chrome.webview.postMessage", *marker = "__PAM_POST__";
    const char *script = PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT;
    VEC(char) bridge = {0};
    const char *prefix = "if(window.top===window){";
    for (const char *c = prefix; *c; c++)
        VEC_PUSH(bridge, *c);
    for (const char *c = script; *c;) {
        if (!strncmp(c, marker, strlen(marker))) {
            for (const char *p = post; *p; p++)
                VEC_PUSH(bridge, *p);
            c += strlen(marker);
        } else {
            VEC_PUSH(bridge, *c++);
        }
    }
    VEC_PUSH(bridge, '}');
    VEC_PUSH(bridge, 0);
    WCHAR *text = wide(bridge.data);
    void *registered = handler_new(H_SCRIPT_ADDED, id, NULL);
    HRESULT hr = WV(ICoreWebView2, webview, AddScriptToExecuteOnDocumentCreated, text, registered);
    handler_release(registered);
    free(text);
    VEC_FREE(bridge);
    RELEASE(webview);
    if (FAILED(hr))
        synchronize(app, id);
}

/* Brings the page to the wanted state, comparing with what was applied. */
static void synchronize(w32_app *app, node_id id)
{
    ICoreWebView2 *webview = NULL;
    web_state *wanted = NULL, *previous = NULL;
    bool loaded = false;
    char *default_user_agent = NULL;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host && host->webview && host->wanted) {
            webview = host->webview;
            IUnknown_AddRef((IUnknown *)webview);
            wanted = state_copy(&host->wanted->value);
            previous = host->applied;
            host->applied = state_copy(&host->wanted->value);
            if ((!previous || !same_source(&previous->value, &wanted->value)) && !source_is_none(&wanted->value))
                host->loaded = false;
            loaded = host->loaded;
            default_user_agent = _strdup(host->default_user_agent);
        }
        app_release(app);
    }
    if (!webview)
        return;
    const pam_desktop_web_view_state *w = &wanted->value;
    const pam_desktop_web_view_state *p = previous ? &previous->value : NULL;
    void *settings = NULL, *settings2 = NULL;
    if (SUCCEEDED(WV(ICoreWebView2, webview, Settings, &settings)) && settings) {
        WV(ICoreWebView2Settings, settings, SetIsScriptEnabled, w->javascript);
        if (SUCCEEDED(WV(ICoreWebView2Settings, settings, QueryInterface, &PD_IID_ICoreWebView2Settings2, &settings2))) {
            char *agent = w->user_agent.len ? cstr(w->user_agent) : _strdup(default_user_agent);
            if (agent[0]) {
                WCHAR *text = wide(agent);
                WV(ICoreWebView2Settings2, settings2, SetUserAgent, text);
                free(text);
            }
            free(agent);
            RELEASE(settings2);
        }
        RELEASE(settings);
    }
    if (p && p->stop != w->stop)
        WV(ICoreWebView2, webview, Stop);
    bool source_changed = !p || !same_source(p, w);
    if (source_changed) {
        if (source_is_none(w)) {
            if (p)
                WV(ICoreWebView2, webview, Stop);
        } else {
            WCHAR *text = wide_n(w->source.ptr, w->source.len);
            HRESULT hr = w->source_kind == PAM_DESKTOP_WEB_SOURCE_URL ? WV(ICoreWebView2, webview, Navigate, text)
                                                                       : WV(ICoreWebView2, webview, NavigateToString, text);
            free(text);
            if (FAILED(hr)) {
                char *message = with_message("The page could not be loaded", hr);
                fail(app, id, message);
                free(message);
            }
        }
    } else if (loaded) {
        bool script_changed = p && !str_same(p->injected_script, w->injected_script);
        if (script_changed && w->javascript) {
            char *script = cstr(w->injected_script);
            execute(webview, script);
            free(script);
        }
        if (p && p->scroll_enabled != w->scroll_enabled)
            lock_scroll(webview, w->scroll_enabled);
    }
    free(default_user_agent);
    state_free(wanted);
    state_free(previous);
    RELEASE(webview);
}

/* `Backend::set_web_view`. */
void web_apply(w32_app *app, node_id id, const pam_desktop_web_view_state *wanted)
{
    bool known = false, ready = false, navigates = false;
    char *failure = NULL;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host) {
            known = true;
            navigates = (!host->wanted || !same_source(&host->wanted->value, wanted)) && !source_is_none(wanted);
            /* A new page may fail (and be reported) again. */
            if (navigates)
                host->failed = false;
            state_free(host->wanted);
            host->wanted = state_copy(wanted);
            ready = host->webview != NULL;
            failure = host->failure ? _strdup(host->failure) : NULL;
            window_id window;
            /* The page is created when the view is placed in a window. */
            if (!ready && scene_window_of(&app->scene, id, &window))
                scene_damage_all(&app->scene, window);
        }
        app_release(app);
    }
    if (known && ready) {
        synchronize(app, id);
    } else if (known && navigates) {
        /* Without a runtime (or a page) there is nothing to load into. */
        if (!failure && shared.failure)
            failure = _strdup(shared.failure);
        if (failure)
            fail(app, id, failure);
    }
    free(failure);
}

static LRESULT CALLBACK host_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    /* The container has no behaviour of its own. */
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

static HWND create_container(w32_app *app, HWND parent)
{
    bool registered = shared.class_registered;
    shared.class_registered = true;
    if (!registered) {
        WNDCLASSEXW window_class;
        memset(&window_class, 0, sizeof window_class);
        window_class.cbSize = sizeof window_class;
        window_class.lpfnWndProc = host_proc;
        window_class.hInstance = app->instance;
        window_class.lpszClassName = HOST_CLASS;
        RegisterClassExW(&window_class);
    }
    return CreateWindowExW(0, HOST_CLASS, NULL, WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 0, 0, parent, NULL,
                           app->instance, NULL);
}

static bool placement_eq(const w32_placement *a, const w32_placement *b)
{
    return a->window == b->window && rect_eq(a->r, b->r) && a->has_clip == b->has_clip &&
           (!a->has_clip || rect_eq(a->clip, b->clip)) && a->visible == b->visible && a->scale == b->scale;
}

/* Creates the container and the page when needed and moves them over the node. */
void web_place(w32_app *app, node_id id, const w32_placement *placement)
{
    bool planned = false, moved = false, stale = false;
    HWND parent = NULL, container = NULL, stale_container = NULL;
    ICoreWebView2Controller *controller = NULL, *stale_controller = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, placement->window);
        w32_web *host = host_of(app, id);
        /* A page is only created once something is asked of it. */
        if (entry && host && host->wanted) {
            parent = entry->hwnd;
            moved = !host->has_placement || !placement_eq(&host->placement, placement);
            host->has_placement = true;
            host->placement = *placement;
            /* The view is now in another top-level window: WebView2 cannot
               follow, so the page starts over there. */
            if (host->container && host->parent != parent) {
                stale = true;
                stale_container = host->container;
                stale_controller = host_reset(host);
            }
            container = host->container;
            controller = host->controller;
            if (controller)
                IUnknown_AddRef((IUnknown *)controller);
            planned = true;
        }
        app_release(app);
    }
    if (!planned)
        return;
    if (stale) {
        if (stale_controller) {
            close_controller(stale_controller);
            RELEASE(stale_controller);
        }
        /* Destroying our own child window; no state borrow is held. */
        if (stale_container)
            DestroyWindow(stale_container);
    }
    bool start = false;
    if (!container) {
        container = create_container(app, parent);
        if (!container) {
            creation_failed(app, id, false, NULL, "WebView2 could not create its window");
            RELEASE(controller);
            return;
        }
        if (app_borrow(app)) {
            w32_web *host = host_of(app, id);
            if (host) {
                host->container = container;
                host->parent = parent;
                host->creating = true;
                free(host->failure);
                host->failure = NULL;
            }
            app_release(app);
        }
        start = true;
    }
    if (moved || start) {
        RECT r = pixel_rect_nearest(placement->r, placement->scale);
        int width = r.right - r.left > 0 ? r.right - r.left : 0;
        int height = r.bottom - r.top > 0 ? r.bottom - r.top : 0;
        /* Without a page the container would be an unpainted hole over the node. */
        bool visible = placement->visible && width > 0 && height > 0 && controller;
        /* These calls dispatch messages; no state borrow is held. The region
           passed to SetWindowRgn is owned by the system afterwards. */
        if (visible) {
            SetWindowPos(container, NULL, r.left, r.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
            if (placement->has_clip) {
                RECT clip = pixel_rect_nearest(placement->clip, placement->scale);
                SetWindowRgn(container,
                             CreateRectRgn(clip.left - r.left, clip.top - r.top, clip.right - r.left, clip.bottom - r.top),
                             TRUE);
            } else {
                SetWindowRgn(container, NULL, TRUE);
            }
            ShowWindow(container, SW_SHOWNA);
        } else {
            ShowWindow(container, SW_HIDE);
        }
        if (controller) {
            RECT bounds = {0, 0, width, height};
            WV(ICoreWebView2Controller, controller, SetBounds, bounds);
            WV(ICoreWebView2Controller, controller, SetIsVisible, visible);
            WV(ICoreWebView2Controller, controller, NotifyParentWindowPositionChanged);
        }
    }
    RELEASE(controller);
    if (start)
        create_controller(app, id);
}

/* Hides the page of a view that is no longer in a window. `parent` is the
   window being synchronized: pages of other windows are left alone. */
void web_detach(w32_app *app, node_id id, HWND parent)
{
    HWND container = NULL;
    ICoreWebView2Controller *controller = NULL;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host && host->parent == parent && host->has_placement) {
            host->has_placement = false;
            container = host->container;
            if (container && host->controller) {
                controller = host->controller;
                IUnknown_AddRef((IUnknown *)controller);
            }
        }
        app_release(app);
    }
    if (container) {
        ShowWindow(container, SW_HIDE);
        if (controller)
            WV(ICoreWebView2Controller, controller, SetIsVisible, FALSE);
    }
    RELEASE(controller);
}

/* The top-level window died and took the container with it. The page is
   closed by `web_close_retired`, once the state is free. */
void web_parent_destroyed(w32_web *host, HWND parent)
{
    if (host->parent != parent)
        return;
    ICoreWebView2Controller *controller = host_reset(host);
    if (controller)
        VEC_PUSH(shared.retired, controller);
}

/* Closes the pages of destroyed windows. Runs outside any state borrow. */
void web_close_retired(void)
{
    size_t count = shared.retired.len;
    ICoreWebView2Controller **retired = shared.retired.data;
    shared.retired.data = NULL;
    shared.retired.len = shared.retired.cap = 0;
    for (size_t i = 0; i < count; i++) {
        close_controller(retired[i]);
        IUnknown_Release((IUnknown *)retired[i]);
    }
    free(retired);
}

/* The top-level window moved on screen: pages reposition their popups
   (select lists, context menus) by it. */
void web_window_moved(w32_app *app, window_id window)
{
    VEC(ICoreWebView2Controller *) controllers = {0};
    if (app_borrow(app)) {
        for (size_t i = 0; i < app->scene.natives.len; i++) {
            node_id id = app->scene.natives.data[i];
            window_id of;
            w32_web *host = host_of(app, id);
            if (host && host->controller && scene_window_of(&app->scene, id, &of) && of == window) {
                IUnknown_AddRef((IUnknown *)host->controller);
                VEC_PUSH(controllers, host->controller);
            }
        }
        app_release(app);
    }
    for (size_t i = 0; i < controllers.len; i++) {
        WV(ICoreWebView2Controller, controllers.data[i], NotifyParentWindowPositionChanged);
        IUnknown_Release((IUnknown *)controllers.data[i]);
    }
    VEC_FREE(controllers);
}

/* Moves keyboard focus into the page of `id`. Returns whether the view is a
   web view. */
bool web_focus(w32_app *app, node_id id)
{
    bool is_web = false;
    ICoreWebView2Controller *controller = NULL;
    if (app_borrow(app)) {
        w32_web *host = host_of(app, id);
        if (host) {
            is_web = true;
            controller = host->controller;
            if (controller)
                IUnknown_AddRef((IUnknown *)controller);
        }
        app_release(app);
    }
    if (controller) {
        WV(ICoreWebView2Controller, controller, MoveFocus, MOVE_FOCUS_PROGRAMMATIC);
        IUnknown_Release((IUnknown *)controller);
    }
    return is_web;
}

typedef struct release_job {
    ICoreWebView2Controller *controller;
    HWND container;
} release_job;

static void release_task(w32_app *app, void *data)
{
    release_job *job = data;
    if (job->controller)
        close_controller(job->controller);
    /* Destroying our own child window; no state borrow is held. */
    if (job->container)
        DestroyWindow(job->container);
}

static void release_drop(void *data)
{
    release_job *job = data;
    RELEASE(job->controller);
    free(job);
}

/* Releases the page of a destroyed view. */
void web_release(w32_app *app, w32_web *host)
{
    node_id id = host->id;
    size_t kept = 0;
    for (size_t i = 0; i < shared.waiting.len; i++)
        if (shared.waiting.data[i] != id)
            shared.waiting.data[kept++] = shared.waiting.data[i];
    shared.waiting.len = kept;
    release_job *job = calloc(1, sizeof *job);
    job->controller = host->controller;
    host->controller = NULL;
    job->container = host->container;
    if (job->container)
        ShowWindow(job->container, SW_HIDE);
    RELEASE(host->webview);
    state_free(host->wanted);
    state_free(host->applied);
    free(host->failure);
    free(host->default_user_agent);
    free(host);
    /* Closed from the message loop: the view may be destroyed in answer to an
       event the page itself is still delivering. */
    app_defer(app, (w32_task){release_task, job, release_drop});
}

/* Releases the environment before COM is uninitialized. */
void web_shutdown(void)
{
    web_close_retired();
    VEC_FREE(shared.retired);
    RELEASE(shared.environment);
    free(shared.failure);
    shared.failure = NULL;
    VEC_FREE(shared.waiting);
    shared.creating = false;
    shared.class_registered = false;
}

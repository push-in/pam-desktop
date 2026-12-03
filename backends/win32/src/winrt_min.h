/* The few WinRT interfaces shell.c needs (toasts, badges, XmlDocument), as
 * plain C vtables. mingw-w64 ships no windows.ui.notifications.h; the
 * layouts and IIDs follow the `windows` crate 0.62 (Windows.UI.Notifications
 * and Windows.Data.Xml.Dom). Methods past the last one used are omitted. */
#ifndef PAM_WIN32_WINRT_MIN_H
#define PAM_WIN32_WINRT_MIN_H

#include <roapi.h>
#include <winstring.h>

/* pd_event_token (eventtoken.h is C++-only in some mingw-w64 versions). */
typedef struct pd_event_token {
    INT64 value;
} pd_event_token;

/* WRT(Interface, object, Method, args...): a call through these vtables. */
#define WRT(I, o, m, ...) (((const pd_##I##_Vtbl *)(*(void *const *)(o)))->m((void *)(o), ##__VA_ARGS__))

#define PD_INSPECTABLE_METHODS                                                                                       \
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);                                             \
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);                                                                        \
    ULONG(STDMETHODCALLTYPE *Release)(void *);                                                                       \
    HRESULT(STDMETHODCALLTYPE *GetIids)(void *, ULONG *, IID **);                                                    \
    HRESULT(STDMETHODCALLTYPE *GetRuntimeClassName)(void *, HSTRING *);                                              \
    HRESULT(STDMETHODCALLTYPE *GetTrustLevel)(void *, int *);

#define PD_WINRT_INTERFACE(name, ...)                                                                                \
    typedef struct pd_##name pd_##name;                                                                              \
    typedef struct pd_##name##_Vtbl {                                                                                \
        PD_INSPECTABLE_METHODS                                                                                       \
        __VA_ARGS__                                                                                                  \
    } pd_##name##_Vtbl;

PD_WINRT_INTERFACE(IInspectable, void *base_only_; /* no methods past IInspectable */)
PD_WINRT_INTERFACE(IXmlDocumentIO, HRESULT(STDMETHODCALLTYPE *LoadXml)(void *, HSTRING);)
PD_WINRT_INTERFACE(IToastNotificationFactory,
                   HRESULT(STDMETHODCALLTYPE *CreateToastNotification)(void *, void *content, void **out);)
PD_WINRT_INTERFACE(IToastNotification, HRESULT(STDMETHODCALLTYPE *get_Content)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *put_ExpirationTime)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *get_ExpirationTime)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *add_Dismissed)(void *, void *, pd_event_token *);
                   HRESULT(STDMETHODCALLTYPE *remove_Dismissed)(void *, pd_event_token);
                   HRESULT(STDMETHODCALLTYPE *add_Activated)(void *, void *, pd_event_token *);)
PD_WINRT_INTERFACE(IToastNotification2, HRESULT(STDMETHODCALLTYPE *put_Tag)(void *, HSTRING);)
PD_WINRT_INTERFACE(IToastNotificationManagerStatics, HRESULT(STDMETHODCALLTYPE *CreateToastNotifier)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *CreateToastNotifierWithId)(void *, HSTRING, void **);)
PD_WINRT_INTERFACE(IToastNotifier, HRESULT(STDMETHODCALLTYPE *Show)(void *, void *);)
PD_WINRT_INTERFACE(IToastActivatedEventArgs, HRESULT(STDMETHODCALLTYPE *get_Arguments)(void *, HSTRING *);)
PD_WINRT_INTERFACE(IBadgeUpdateManagerStatics,
                   HRESULT(STDMETHODCALLTYPE *CreateBadgeUpdaterForApplication)(void *, void **);
                   HRESULT(STDMETHODCALLTYPE *CreateBadgeUpdaterForApplicationWithId)(void *, HSTRING, void **);)
PD_WINRT_INTERFACE(IBadgeNotificationFactory,
                   HRESULT(STDMETHODCALLTYPE *CreateBadgeNotification)(void *, void *content, void **out);)
PD_WINRT_INTERFACE(IBadgeUpdater, HRESULT(STDMETHODCALLTYPE *Update)(void *, void *);
                   HRESULT(STDMETHODCALLTYPE *Clear)(void *);)

static const GUID PD_IID_IXmlDocumentIO = {0x6cd0e74e, 0xee65, 0x4489, {0x9e, 0xbf, 0xca, 0x43, 0xe8, 0x7b, 0xa6, 0x37}};
static const GUID PD_IID_IToastNotificationFactory = {
    0x04124b20, 0x82c6, 0x4229, {0xb1, 0x09, 0xfd, 0x9e, 0xd4, 0x66, 0x2b, 0x53}};
static const GUID PD_IID_IToastNotificationManagerStatics = {
    0x50ac103f, 0xd235, 0x4598, {0xbb, 0xef, 0x98, 0xfe, 0x4d, 0x1a, 0x3a, 0xd4}};
static const GUID PD_IID_IToastNotification2 = {
    0x9dfb9fd1, 0x143a, 0x490e, {0x90, 0xbf, 0xb9, 0xfb, 0xa7, 0x13, 0x2d, 0xe7}};
static const GUID PD_IID_IToastActivatedEventArgs = {
    0xe3bf92f3, 0xc197, 0x436f, {0x82, 0x65, 0x06, 0x25, 0x82, 0x4f, 0x8d, 0xac}};
static const GUID PD_IID_IBadgeUpdateManagerStatics = {
    0x33400faa, 0x6dd5, 0x4105, {0xae, 0xbc, 0x9b, 0x50, 0xfc, 0xa4, 0x92, 0xda}};
static const GUID PD_IID_IBadgeNotificationFactory = {
    0xedf255ce, 0x0618, 0x4d59, {0x94, 0x8a, 0x5a, 0x61, 0x04, 0x0c, 0x52, 0xf9}};
static const GUID PD_IID_IAgileObject = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
/* TypedEventHandler<ToastNotification, IInspectable>: the parameterized IID
 * (RFC 4122 v5 over the WinRT signature), as the `windows` crate derives it. */
static const GUID PD_IID_ToastActivatedHandler = {
    0xab54de2d, 0x97d9, 0x5528, {0xb6, 0xad, 0x10, 0x5a, 0xfe, 0x15, 0x65, 0x30}};

static inline HRESULT winrt_string(const char *text, HSTRING *out)
{
    WCHAR *units = wide(text);
    HRESULT hr = WindowsCreateString(units, (UINT32)wcslen(units), out);
    free(units);
    return hr;
}

#endif

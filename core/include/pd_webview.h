/* Web views (webview.rs): what page a `WebView` node shows, the navigation
 * policy, the load timeout and the page bridge events. The backend owns the
 * platform web engine; it receives a pam_desktop_web_view_state and reports
 * loads, failures and messages posted by the page. */
#ifndef PD_WEBVIEW_H
#define PD_WEBVIEW_H

#include "pam_desktop_backend.h"
#include "pd_base.h"
#include "pd_animator.h"
#include "pd_context.h"
#include "pd_controller.h"
#include "pd_module_support.h"
#include "pd_net_modules.h"
#include "pd_runtime.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `MAX_MESSAGE_CHARS`: longest message a page may post. */
#define PD_WEBVIEW_MAX_MESSAGE_CHARS ((size_t)1048576)

/* `BRIDGE_SCRIPT`, with `__PAM_POST__` where the platform's post function goes. */
#define PD_WEBVIEW_BRIDGE_TEXT                                                                                  \
    "(function(){if(window.PamNative)return;var post=function(value){__PAM_POST__(String(value));};var "       \
    "bridge=Object.freeze({postMessage:post});window.PamNative=bridge;window.ReactNativeWebView=bridge;})();"
extern const char PD_WEBVIEW_BRIDGE_SCRIPT[];

/* `navigation_allowed(allowed_hosts, url)`: an empty list allows
 * everything; `about:` and `data:` always pass. */
bool pd_webview_navigation_allowed(const pd_str *allowed_hosts, size_t count, pd_str url);
/* `host_of(url)`: the lower-cased host without credentials or port,
 * appended to `out`; false for None. */
bool pd_webview_host_of(pd_str url, pd_string *out);
/* `blocked_message(url)`, appended to `out`. */
void pd_webview_blocked_message(pd_str url, pd_string *out);
/* The serialized origin of a main-frame page, appended to `out`: http and
 * https give `scheme://host` (lower case, IPv6 in brackets) plus `:port`
 * when the port is not the scheme's default; every other page (inline HTML
 * on `about:blank`, `data:`, `file:`) gives the opaque origin `null`. Same
 * values as pam-native-webview 0.3.0 on Android and iOS. */
void pd_webview_origin_of(pd_str url, pd_string *out);
/* Whether a message the main frame posted from `url` reaches PHP. Without
 * allowed hosts every page posts. With them, an http(s) page posts when its
 * host is listed (any port, as for navigation), and a page with an opaque
 * origin only when the view shows inline HTML (`inline_source`): a `data:`
 * or `about:` page that a listed site opened is not the app's content. */
bool pd_webview_message_allowed(const pd_str *allowed_hosts, size_t count, pd_str url, bool inline_source);

/* ---- the `WebViews` controller (opaque, pd_controller.h) ------ */

pd_controller *pd_web_views_new(const pd_controller_env *env);
void pd_web_views_free(pd_controller *self);
void pd_web_views_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_web_views_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_web_views_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_web_views_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_web_view_event *event);

#ifdef __cplusplus
}
#endif

#endif

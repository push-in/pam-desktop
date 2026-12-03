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

/* ---- the `WebViews` controller (5b's pd_controllers_assumed.h shapes) ------ */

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

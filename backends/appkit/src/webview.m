/* webview.rs: web pages with WKWebView. Pages talk to the application
 * through a script message handler; navigation outside the allowed hosts
 * is blocked and reported. */
#import "webview.h"
#import "values.h"

#import <WebKit/WebKit.h>

/* Name of the message handler pages post to. */
static NSString *const HANDLER = @"pam";
/* Adds or removes the rule that stops the page from scrolling. */
static NSString *const LOCK_SCROLL =
    @"(function(){if(document.getElementById('pam-no-scroll'))return;var "
    @"style=document.createElement('style');style.id='pam-no-scroll';style.textContent='html,body{overflow:hidden "
    @"!important;}';(document.head||document.documentElement).appendChild(style);})();";
static NSString *const UNLOCK_SCROLL =
    @"(function(){var style=document.getElementById('pam-no-scroll');if(style)style.remove();})();";

static void evaluate(WKWebView *view, NSString *script)
{
    if (script.length > 0)
        [view evaluateJavaScript:script completionHandler:nil];
}

static NSString *address(WKWebView *view) { return view.URL.absoluteString ?: @""; }

/* State shared with the delegate of the web view. */
@interface PABWebDelegate : NSObject <WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler> {
  @public
    pam_desktop_node_id node_id;
    NSArray<NSString *> *allowed_hosts;
    /* Evaluated after every page finish. */
    NSString *script;
    bool javascript;
    /* A main-frame page finished and nothing new started since. */
    bool loaded;
}
@end

@implementation PABWebDelegate
- (void)emitKind:(pam_desktop_web_view_event_kind)kind message:(nullable NSString *)message url:(nullable NSString *)url
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WEB_VIEW};
    event.u.web_view.id = node_id;
    event.u.web_view.event.kind = kind;
    event.u.web_view.event.message = pab_str(message ?: @"");
    event.u.web_view.event.url = pab_str(url ?: @"");
    events_push(&event);
}

- (void)failed:(NSError *)error
{
    bool cancelled = ([error.domain isEqualToString:@"NSURLErrorDomain"] && error.code == -999) ||
                     ([error.domain isEqualToString:@"WebKitErrorDomain"] && error.code == 102);
    if (!cancelled)
        [self emitKind:PAM_DESKTOP_WEB_VIEW_FAILED message:error.localizedDescription url:nil];
}

- (bool)allowed:(NSString *)url
{
    NSUInteger count = allowed_hosts.count;
    pam_desktop_str *items = calloc(count + 1, sizeof *items);
    for (NSUInteger i = 0; i < count; i++)
        items[i] = pab_str(allowed_hosts[i]);
    pam_desktop_str_list list = {items, count};
    bool allowed = pam_desktop_webview_navigation_allowed(&list, url.UTF8String ?: "");
    free(items);
    return allowed;
}

/* Permission prompts (camera, microphone) are denied. */
- (void)webView:(WKWebView *)view
    requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)origin
                          initiatedByFrame:(WKFrameInfo *)frame
                                      type:(WKMediaCaptureType)type
                           decisionHandler:(void (^)(WKPermissionDecision))decision API_AVAILABLE(macos(12.0))
{
    decision(WKPermissionDecisionDeny);
}

- (void)webView:(WKWebView *)view
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                        preferences:(WKWebpagePreferences *)preferences
                    decisionHandler:(void (^)(WKNavigationActionPolicy, WKWebpagePreferences *))decision
    API_AVAILABLE(macos(10.15))
{
    preferences.allowsContentJavaScript = javascript;
    WKNavigationActionPolicy policy;
    /* Every frame is restricted, iframes included, as on Linux and Windows. */
    if (!action.targetFrame) {
        policy = WKNavigationActionPolicyCancel;
    } else if (action.shouldPerformDownload) {
        /* The view never downloads (`<a download>`, `data:`, `blob:`), as on
           Linux and Windows; the application is told (push-in/pam-team#1379). */
        [self emitKind:PAM_DESKTOP_WEB_VIEW_FAILED message:@"WebView blocked a download" url:nil];
        policy = WKNavigationActionPolicyCancel;
    } else {
        NSString *url = action.request.URL.absoluteString ?: @"";
        if ([self allowed:url]) {
            policy = WKNavigationActionPolicyAllow;
        } else {
            [self emitKind:PAM_DESKTOP_WEB_VIEW_BLOCKED message:nil url:url];
            policy = WKNavigationActionPolicyCancel;
        }
    }
    decision(policy, preferences);
}

/* A response the view cannot show (an attachment, an unknown type) is not
   downloaded either. */
- (void)webView:(WKWebView *)view
    decidePolicyForNavigationResponse:(WKNavigationResponse *)response
                      decisionHandler:(void (^)(WKNavigationResponsePolicy))decision
{
    if (response.canShowMIMEType) {
        decision(WKNavigationResponsePolicyAllow);
        return;
    }
    [self emitKind:PAM_DESKTOP_WEB_VIEW_FAILED message:@"WebView blocked a download" url:nil];
    decision(WKNavigationResponsePolicyCancel);
}

- (void)webView:(WKWebView *)view didStartProvisionalNavigation:(WKNavigation *)navigation { loaded = false; }

- (void)webView:(WKWebView *)view didFinishNavigation:(WKNavigation *)navigation
{
    loaded = true;
    if (javascript)
        evaluate(view, script ?: @"");
    [self emitKind:PAM_DESKTOP_WEB_VIEW_LOADED message:nil url:address(view)];
}

- (void)webView:(WKWebView *)view didFailNavigation:(WKNavigation *)navigation withError:(NSError *)error
{
    [self failed:error];
}

- (void)webView:(WKWebView *)view
    didFailProvisionalNavigation:(WKNavigation *)navigation
                       withError:(NSError *)error
{
    [self failed:error];
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)view
{
    loaded = false;
    [self emitKind:PAM_DESKTOP_WEB_VIEW_FAILED message:@"The page stopped responding" url:nil];
}

/* New windows are never opened. */
- (WKWebView *)webView:(WKWebView *)view
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features
{
    return nil;
}

/* The page called `PamNative.postMessage(text)`. The handler is reachable
   from every frame (`window.webkit.messageHandlers.pam`), so only the main
   frame's messages are taken; the URL is the main frame's. */
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message
{
    if (![message.body isKindOfClass:NSString.class] || !message.frameInfo.isMainFrame)
        return;
    WKWebView *view = message.webView;
    [self emitKind:PAM_DESKTOP_WEB_VIEW_MESSAGE message:message.body url:view ? address(view) : @""];
}
@end

@implementation PABWebHost {
    PABWebDelegate *delegate;
    WKWebView *view;
    /* What the page was last asked to be. */
    bool has_state;
    pam_desktop_web_view_state state;
    /* The page last loaded, to load it again in a rebuilt view. */
    pam_desktop_web_source_kind current_kind;
    NSString *current;
    pam_desktop_size size;
}

- (instancetype)initWithId:(pam_desktop_node_id)nodeId
{
    if ((self = [super init])) {
        delegate = [PABWebDelegate new];
        delegate->node_id = nodeId;
        delegate->allowed_hosts = @[];
        delegate->script = @"";
        delegate->javascript = true;
        current_kind = PAM_DESKTOP_WEB_SOURCE_NONE;
        current = @"";
    }
    return self;
}

- (void)dealloc
{
    if (has_state)
        web_view_state_clear(&state);
}

- (NSView *)view { return view; }

/* The scripts every page gets: the bridge, and the scroll lock. */
- (void)installScripts:(WKUserContentController *)controller scrollEnabled:(bool)scroll_enabled
{
    NSString *bridge = [@(PAM_DESKTOP_WEBVIEW_BRIDGE_SCRIPT)
        stringByReplacingOccurrencesOfString:@"__PAM_POST__"
                                  withString:@"window.webkit.messageHandlers.pam.postMessage"];
    [controller removeAllUserScripts];
    [controller addUserScript:[[WKUserScript alloc] initWithSource:bridge
                                                     injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                  forMainFrameOnly:YES]];
    if (!scroll_enabled)
        [controller addUserScript:[[WKUserScript alloc] initWithSource:LOCK_SCROLL
                                                         injectionTime:WKUserScriptInjectionTimeAtDocumentEnd
                                                      forMainFrameOnly:YES]];
}

/* Storage and media policy are fixed when a web view is created. */
- (void)create:(const pam_desktop_web_view_state *)next parent:(NSView *)parent
{
    [self remove];
    WKWebViewConfiguration *configuration = [WKWebViewConfiguration new];
    WKUserContentController *controller = configuration.userContentController;
    [self installScripts:controller scrollEnabled:next->scroll_enabled];
    [controller addScriptMessageHandler:delegate name:HANDLER];
    configuration.websiteDataStore =
        next->dom_storage ? WKWebsiteDataStore.defaultDataStore : WKWebsiteDataStore.nonPersistentDataStore;
    configuration.mediaTypesRequiringUserActionForPlayback =
        next->inline_media ? WKAudiovisualMediaTypeNone : WKAudiovisualMediaTypeAll;
    configuration.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    WKWebView *created = [[WKWebView alloc] initWithFrame:CGRectMake(0, 0, (CGFloat)size.width, (CGFloat)size.height)
                                            configuration:configuration];
    created.navigationDelegate = delegate;
    created.UIDelegate = delegate;
    [parent addSubview:created positioned:NSWindowBelow relativeTo:nil];
    delegate->loaded = false;
    view = created;
}

- (void)remove
{
    WKWebView *old = view;
    if (!old)
        return;
    view = nil;
    [old stopLoading];
    old.navigationDelegate = nil;
    old.UIDelegate = nil;
    [old.configuration.userContentController removeScriptMessageHandlerForName:HANDLER];
    [old removeFromSuperview];
}

- (void)layout:(pam_desktop_size)next
{
    size = next;
    view.frame = CGRectMake(0, 0, (CGFloat)next.width, (CGFloat)next.height);
}

- (void)apply:(const pam_desktop_web_view_state *)next parent:(NSView *)parent
{
    bool had = has_state;
    const pam_desktop_web_view_state *previous = &state;
    NSMutableArray<NSString *> *hosts = [NSMutableArray new];
    for (size_t i = 0; i < next->allowed_hosts.count; i++)
        [hosts addObject:ns_string(next->allowed_hosts.items[i])];
    delegate->allowed_hosts = hosts;
    delegate->javascript = next->javascript;
    bool script_changed = had && !str_eq(previous->injected_script, next->injected_script);
    delegate->script = ns_string(next->injected_script);

    bool rebuilt = !view || (had && (previous->dom_storage != next->dom_storage ||
                                     previous->inline_media != next->inline_media));
    if (rebuilt)
        [self create:next parent:parent];
    WKWebView *page = view;
    if (page) {
        page.customUserAgent = next->user_agent.len ? ns_string(next->user_agent) : nil;
        if (had && previous->stop != next->stop)
            [page stopLoading];
        if (!rebuilt && (!had || previous->scroll_enabled != next->scroll_enabled)) {
            [self installScripts:page.configuration.userContentController scrollEnabled:next->scroll_enabled];
            if (delegate->loaded && next->javascript)
                evaluate(page, next->scroll_enabled ? UNLOCK_SCROLL : LOCK_SCROLL);
        }
        bool source_changed = !had || !web_source_eq(previous, next);
        bool has_source = true;
        pam_desktop_web_source_kind kind;
        NSString *source;
        if (source_changed) {
            kind = next->source_kind;
            source = ns_string(next->source);
        } else if (rebuilt) {
            kind = current_kind;
            source = current;
        } else {
            has_source = false;
            kind = PAM_DESKTOP_WEB_SOURCE_NONE;
            source = @"";
        }
        if (has_source && kind != PAM_DESKTOP_WEB_SOURCE_NONE) {
            current_kind = kind;
            current = source;
        }
        if (has_source) {
            switch (kind) {
            case PAM_DESKTOP_WEB_SOURCE_NONE: [page stopLoading]; break;
            case PAM_DESKTOP_WEB_SOURCE_URL: {
                delegate->loaded = false;
                NSString *trimmed = [source stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
                NSURL *url = [NSURL URLWithString:trimmed];
                if (url)
                    [page loadRequest:[NSURLRequest requestWithURL:url]];
                else
                    [delegate emitKind:PAM_DESKTOP_WEB_VIEW_FAILED message:@"The address is not valid" url:nil];
                break;
            }
            case PAM_DESKTOP_WEB_SOURCE_HTML:
                delegate->loaded = false;
                [page loadHTMLString:source baseURL:nil];
                break;
            }
        } else if (script_changed && delegate->loaded && next->javascript) {
            evaluate(page, ns_string(next->injected_script));
        }
    }
    if (has_state)
        web_view_state_clear(&state);
    web_view_state_copy(&state, next);
    has_state = true;
}

- (void)destroy { [self remove]; }
@end

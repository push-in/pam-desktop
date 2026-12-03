/* webview.rs: web pages with WKWebView. */
#ifndef PAB_WEBVIEW_H
#define PAB_WEBVIEW_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN

@interface PABWebHost : NSObject
- (instancetype)initWithId:(pam_desktop_node_id)nodeId;
- (nullable NSView *)view;
- (void)layout:(pam_desktop_size)size;
- (void)apply:(const pam_desktop_web_view_state *)state parent:(NSView *)parent;
- (void)destroy;
@end

NS_ASSUME_NONNULL_END
#endif

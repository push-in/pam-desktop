/* window.rs: windows, their delegate and their content view. */
#ifndef PAB_WINDOW_H
#define PAB_WINDOW_H
#import "appkit.h"
#import "view.h"

NS_ASSUME_NONNULL_BEGIN

@interface PABWindow : NSWindow
- (instancetype)initWithId:(pam_desktop_window_id)windowId content:(NSRect)content style:(NSWindowStyleMask)style;
- (pam_desktop_window_id)windowId;
/* Starts moving the window with the press being handled. */
- (void)beginDrag;
/* The press being handled, for drags that start from it. */
- (nullable NSEvent *)pressEvent;
@end

@interface PABWindowDelegate : NSObject <NSWindowDelegate>
- (instancetype)initWithId:(pam_desktop_window_id)windowId window:(NSWindow *)window;
@end

/* The content view of a window: the parent of the root node and the
   overlays, the pointer's tracking area and the drop target. */
@interface PABHostView : NSView <NSDraggingSource>
- (instancetype)initWithWindowId:(pam_desktop_window_id)windowId;
- (void)setDragSource:(pam_desktop_node_id)source;
@end

pam_desktop_window_state window_state(NSWindow *window);
/* Size of the content area; device pixels per logical unit in `scale`. */
pam_desktop_size content_metrics(NSWindow *window, float *scale);

NS_ASSUME_NONNULL_END
#endif

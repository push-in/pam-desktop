/* accessibility.rs: what assistive technology sees of a node. */
#ifndef PAB_ACCESSIBILITY_H
#define PAB_ACCESSIBILITY_H
#import "appkit.h"
#import "view.h"

NS_ASSUME_NONNULL_BEGIN

/* What was last applied to a view and must be compared or undone. */
@interface PABApplied : NSObject {
  @public
    /* The accessible name, so live regions only speak when it changes. */
    NSString *announced;
    /* The view's children were hidden from assistive technology. */
    bool children_hidden;
}
@end

void announce_in(NSWindow *window, NSString *text, bool assertive);
bool screen_reader_active(void);
/* `text` (NULL for none) is what the view shows; `control` the native text
   control inside the view. */
void accessibility_apply(PABPamView *view, NSView *_Nullable control, pam_desktop_node_id node_id,
                         const pam_desktop_accessibility *_Nullable accessibility, NSString *_Nullable text,
                         PABApplied *applied);

NS_ASSUME_NONNULL_END
#endif

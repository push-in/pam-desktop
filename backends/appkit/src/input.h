/* input.rs: native text entry. */
#ifndef PAB_INPUT_H
#define PAB_INPUT_H
#import "appkit.h"
#import "view.h"

NS_ASSUME_NONNULL_BEGIN

@interface PABInputHost : NSObject
- (instancetype)initWithId:(pam_desktop_node_id)nodeId
                 multiline:(bool)multiline
                 container:(PABPamView *)container
                    parent:(NSView *)parent;
/* The view placed inside the node's view. */
- (NSView *)view;
/* The view that takes keyboard focus and speaks for the control. */
- (NSView *)focusTarget;
- (void)focus;
- (void)layout:(pam_desktop_size)size;
- (void)configure:(const pam_desktop_input_config *)config container:(PABPamView *)container parent:(NSView *)parent;
- (void)setText:(pam_desktop_str)value selection:(const uint32_t *_Nullable)selection;
- (void)setSelectionStart:(uint32_t)start end:(uint32_t)end;
- (void)destroy;
@end

NS_ASSUME_NONNULL_END
#endif

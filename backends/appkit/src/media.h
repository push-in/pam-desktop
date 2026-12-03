/* media.rs: audio and video with AVFoundation. */
#ifndef PAB_MEDIA_H
#define PAB_MEDIA_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN

@interface PABMediaHost : NSObject
- (instancetype)initWithId:(pam_desktop_node_id)nodeId;
/* The view placed inside the node's view, once there is one. */
- (nullable NSView *)view;
- (void)layout:(pam_desktop_size)size;
- (void)apply:(const pam_desktop_media_state *)state parent:(NSView *)parent;
/* Current position and duration of a prepared player, in seconds. */
- (bool)position:(double *)position duration:(double *)duration;
- (void)destroy;
@end

/* Where the video sits in a box of `bounds` (tests). */
pam_desktop_rect surface_frame(pam_desktop_size bounds, pam_desktop_image_fit fit, pam_desktop_size natural);

NS_ASSUME_NONNULL_END
#endif

/* scroll.rs: scrolling viewports. */
#ifndef PAB_SCROLL_H
#define PAB_SCROLL_H
#import "appkit.h"
#import "view.h"

NS_ASSUME_NONNULL_BEGIN

/* A classic bar's geometry across the bar. */
typedef struct pab_bar_geometry {
    double thickness, thumb, outer, margin;
} pab_bar_geometry;

pab_bar_geometry bar_geometry_for_config(bool has_thickness, float thickness, float inset);

/* The scroll view of a scroll node and its document (Rust `ScrollHost`). */
@interface PABScrollHost : NSObject
- (instancetype)initWithId:(pam_desktop_node_id)nodeId parent:(NSView *)parent;
/* Where the node's children live, in content coordinates. */
@property(readonly) PABPlainView *document;
- (NSView *)view;
- (void)setViewport:(pam_desktop_size)size;
- (void)setContent:(pam_desktop_size)size;
- (void)configure:(const pam_desktop_scroll_config *)config;
- (void)scrollTo:(pam_desktop_point)offset animated:(bool)animated;
- (void)destroy;
@end

NS_ASSUME_NONNULL_END
#endif

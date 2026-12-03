/* backdrop.rs */
#ifndef PAB_BACKDROP_H
#define PAB_BACKDROP_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN
void backdrop_register(NSView *host, NSArray<NSView *> *covers, float radius, float corner, bool has_fill,
                       pam_desktop_color fill, const pam_desktop_backdrop_box *_Nullable boxes, size_t box_count);
void backdrop_unregister(NSView *host);
void backdrop_invalidate(void);
void backdrop_refresh(void);
NS_ASSUME_NONNULL_END
#endif

/* fonts.rs */
#ifndef PAB_FONTS_H
#define PAB_FONTS_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN
void fonts_set_root(const char *root);
/* The file of an `asset://` font inside `root` (malloc'ed), NULL when it is
   not one. */
char *_Nullable fonts_asset_path(const char *_Nullable root, const char *source);
NSFont *_Nullable fonts_font(const char *source, CGFloat size);
NS_ASSUME_NONNULL_END

#endif

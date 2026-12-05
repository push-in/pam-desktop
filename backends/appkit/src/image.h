/* image.rs */
#ifndef PAB_IMAGE_H
#define PAB_IMAGE_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN
void image_store_install(void);
void image_store_uninstall(void);
/* Decodes off the main thread; takes `source->bytes` (released once). */
void image_store_load(pam_desktop_image_key key, const pam_desktop_image_source *source, bool has_max_dimension,
                      uint32_t max_dimension);
void image_store_release(pam_desktop_image_key key);
/* The decoded image of `key`, or NULL (not retained for the caller). */
CGImageRef _Nullable image_store_get(pam_desktop_image_key key);

bool image_is_svg(const uint8_t *bytes, size_t len);
/* The pixel size an SVG of `natural` points is drawn at; false when none. */
bool image_svg_pixels(double width, double height, bool has_max, uint32_t max_dimension, double *out_width,
                      double *out_height);
NS_ASSUME_NONNULL_END

#endif

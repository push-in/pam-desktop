/* paint.rs */
#ifndef PAB_PAINT_H
#define PAB_PAINT_H
#import "appkit.h"

/* A rectangle whose corners are quarter ellipses: (horizontal, vertical)
   radii for the top-left, top-right, bottom-right and bottom-left corners. */
typedef struct pab_rounded_rect {
    pam_desktop_rect rect;
    float corners[4][2];
} pab_rounded_rect;

pab_rounded_rect rounded_rect_new(pam_desktop_size size, pam_desktop_radii radii, pam_desktop_insets insets);
pab_rounded_rect rounded_rect_outset(const pab_rounded_rect *self, float amount);
pab_rounded_rect rounded_rect_translate(const pab_rounded_rect *self, float dx, float dy);
bool rounded_rect_is_rect(const pab_rounded_rect *self);
bool rounded_rect_uniform_radius(const pab_rounded_rect *self, float *radius);
void rounded_rect_add_to_context(const pab_rounded_rect *self, CGContextRef context);
CGPathRef rounded_rect_path(const pab_rounded_rect *self) CF_RETURNS_RETAINED;
CGPathRef rounded_rect_cutout_path(const pab_rounded_rect *self, pam_desktop_rect frame) CF_RETURNS_RETAINED;

CGSize shadow_offset(pam_desktop_point offset);
void paint_background(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration);
void paint_border(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration);
void clip_to_padding_box(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration);
void paint_image(CGContextRef context, pam_desktop_size size, const pam_desktop_decoration *decoration,
                 const pam_desktop_image_content *content, CGImageRef image);
void paint_drawing(CGContextRef context, const pam_desktop_draw_command *commands, size_t count, float hairline);
CGAffineTransform cg_affine(pam_desktop_affine transform);

#endif

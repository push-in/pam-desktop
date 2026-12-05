/* text.rs */
#ifndef PAB_TEXT_H
#define PAB_TEXT_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN

/* A paragraph ready to be laid out by the shared typesetter. */
@interface PABParagraph : NSObject
- (instancetype)initWithBlock:(const pam_desktop_text_block *)block;
/* Size of the paragraph wrapped to `width`. */
- (pam_desktop_text_metrics)measure:(float)width;
/* How far the paragraph must move down so its first baseline sits where
   Chromium puts it. */
- (float)baselineShift:(float)width;
/* The size the glyphs take when wrapped to `width`, uncapped. */
- (pam_desktop_size)inkSize:(float)width;
/* Where the next draw starts: the exact top minus the snapped one, in
   device pixels at `scale`. */
- (void)setLinePhase:(float)phase scale:(float)scale;
/* Paints with the top-left corner at `origin` in the current (flipped)
   graphics context; `selection` (start, end) is highlighted, or NULL. */
- (void)draw:(CGContextRef)context
       origin:(CGPoint)origin
         wrap:(float)width
    selection:(const uint32_t *_Nullable)selection;
/* Paints into a printed page: glyphs keep their exact positions. */
- (void)drawPrinted:(CGContextRef)context origin:(CGPoint)origin wrap:(float)width;
/* The UTF-16 offset of the character boundary nearest to `point`. */
- (uint32_t)indexAt:(float)width point:(CGPoint)point;
/* Tests: the drawn top of each line (`snapped_lines` from `origin` zero). */
- (NSArray<NSNumber *> *)snappedLineTops;
@end

/* Measures a paragraph exactly as a view will draw it (cached). */
pam_desktop_text_metrics text_measure(const pam_desktop_text_block *block, float max_width);
/* Blink's text-field metrics of the block's first font. */
bool text_control_metrics(const pam_desktop_text_block *block, pam_desktop_char_metrics *out);
/* The platform font of a font description (cached). */
NSFont *text_font(const pam_desktop_font_spec *spec);
/* Height of one line of `font` as TextKit lays it out. */
float text_line_height(NSFont *font);
NSTextAlignment text_alignment(pam_desktop_text_align align);

NS_ASSUME_NONNULL_END

#endif

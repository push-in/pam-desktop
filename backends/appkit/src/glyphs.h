/* glyphs.rs */
#ifndef PAB_GLYPHS_H
#define PAB_GLYPHS_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN
/* Whether glyphs are drawn as Chromium's masks: PAM_DESKTOP_TEXT_GAMMA=1. */
bool glyphs_enabled(void);
/* Drops every cached mask, font and buffer (no window is visible). */
void glyphs_release(void);
/* Draws `glyphs` of `font` at `positions` (user space of a flipped context)
   like Chromium; false, having drawn nothing, when the font or the context
   is not one the pipeline handles. */
bool glyphs_draw(CGContextRef context, NSFont *font, const CGGlyph *glyphs, const CGPoint *positions, size_t count,
                 NSColor *_Nullable color, bool smooth);
uint32_t glyphs_pow2(uint32_t value);
void glyphs_correcting_table(uint8_t table[256], uint32_t source);
NS_ASSUME_NONNULL_END

#endif

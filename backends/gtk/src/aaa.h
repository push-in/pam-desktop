/* Skia's analytic AA path filler for glyph masks (aaa.rs). */
#ifndef PGTK_AAA_H
#define PGTK_AAA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { AAA_MOVE, AAA_LINE, AAA_QUAD, AAA_CLOSE } AaaVerbKind;

/* One path verb in device pixels (y down); quads use cx, cy. */
typedef struct {
    AaaVerbKind kind;
    float cx, cy, x, y;
} AaaVerb;

/* A filled A8 mask: width * height coverage bytes at (left, top). */
typedef struct {
    int32_t left, top;
    size_t width, height;
    uint8_t *data;
} AaaMask;

/* Fills `path` (non-zero winding) like Skia fills a glyph path into its A8
   mask; false when nothing is filled. Free with aaa_mask_free. */
bool aaa_fill(const AaaVerb *path, size_t len, AaaMask *out);
void aaa_mask_free(AaaMask *mask);

#endif

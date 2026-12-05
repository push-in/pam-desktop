/* Two text behaviours that need the platform's typesetter (textlayout.rs):
 * `TextLayout` (how a paragraph wrapped: line counts and truncation) and
 * `SpanPress` (a press on a pressable run inside a paragraph, such as a
 * link). */
#ifndef PD_TEXTLAYOUT_H
#define PD_TEXTLAYOUT_H

#include "pd_context.h"
#include "pd_geometry.h"
#include "pd_input_config.h"
#include "pd_scene.h"
#include "pd_text.h"
#include "pd_hash.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The layout last reported to a listener (`Option<(u32, u32, f32, f32)>`). */
typedef struct pd_reported_layout {
    bool some;
    uint32_t lines;
    uint32_t visible_lines;
    float width;
    float height;
} pd_reported_layout;

typedef struct pd_text_layouts {
    pd_idmap listeners; /* pd_reported_layout */
    bool dirty;
    /* The pressable run under the pointer when the button went down. */
    bool has_pressed;
    pd_node_id pressed_id;
    uint32_t pressed_slot;
} pd_text_layouts;

void pd_text_layouts_init(pd_text_layouts *layouts);
void pd_text_layouts_free(pd_text_layouts *layouts);
void pd_text_layouts_on_change(pd_text_layouts *layouts, pd_ctx *ctx, const pd_change *change);
/* Reports the paragraphs whose wrapping changed. */
void pd_text_layouts_evaluate(pd_text_layouts *layouts, pd_ctx *ctx, pd_measure measure);
/* A text node that reports span presses, when `id` is one. */
bool pd_text_layouts_listens(const pd_ctx *ctx, pd_node_id id);
/* The button went down on a paragraph at `index`. Returns whether a pressable
 * run took the press. */
bool pd_text_layouts_press_down(pd_text_layouts *layouts, const pd_ctx *ctx, pd_node_id id, uint32_t index);
/* The button went up (`released` is `Option<(NodeId, u32)>`). A release on
 * the run that was pressed reports it. */
bool pd_text_layouts_press_up(pd_text_layouts *layouts, pd_ctx *ctx, bool has_released, pd_node_id released_id,
                              uint32_t released_index);
static inline bool pd_text_layouts_is_pressing(const pd_text_layouts *layouts) { return layouts->has_pressed; }

#ifdef __cplusplus
}
#endif

#endif

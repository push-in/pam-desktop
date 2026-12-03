/* Selecting text with the pointer (selection.rs): drag to select, double
 * click for a word, triple click for everything, shift-click to extend.
 *
 * Only `Text` marked selectable takes part, and only outside pressables (a
 * press wins over a selection). Offsets are UTF-16 code units, the unit
 * backends hit-test and paint in. */
#ifndef PD_SELECTION_H
#define PD_SELECTION_H

#include "pd_context.h"
#include "pd_geometry.h"
#include "pd_input_config.h"
#include "pd_scene.h"
#include "pd_text.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pd_granularity { PD_GRANULARITY_CHARACTER = 0, PD_GRANULARITY_WORD, PD_GRANULARITY_ALL } pd_granularity;

typedef struct pd_selected {
    pd_node_id id;
    pd_string text;      /* the text when the selection began */
    uint32_t anchor[2];  /* where the gesture started: a caret, or the word first clicked */
    uint32_t range[2];
    pd_granularity granularity;
} pd_selected;

typedef struct pd_text_selection {
    bool has_selected;
    pd_selected selected;
    bool dragging;
} pd_text_selection;

void pd_text_selection_init(pd_text_selection *selection);
void pd_text_selection_free(pd_text_selection *selection);

/* The word around a UTF-16 offset: a run of alphanumerics (and `_`, `'`), or
 * the single character there. Module-private in Rust, exposed for tests. */
void pd_word_at(pd_str text, uint32_t offset, uint32_t *start, uint32_t *end);

/* The selectable text under a window position, if a press there should
 * select instead of pressing (`TextSelection::target`). */
bool pd_text_selection_target(const pd_scene *scene, pd_node_id id, pd_node_id *out);
bool pd_text_selection_node(const pd_text_selection *selection, pd_node_id *out);
static inline bool pd_text_selection_is_dragging(const pd_text_selection *selection) { return selection->dragging; }
/* The selected text, when the selection is not empty (appended to `out`). */
bool pd_text_selection_text(const pd_text_selection *selection, pd_string *out);
void pd_text_selection_on_change(pd_text_selection *selection, pd_ctx *ctx, const pd_change *change);
/* A press on selectable text at `index`. */
void pd_text_selection_begin(pd_text_selection *selection, pd_ctx *ctx, pd_node_id id, uint32_t index,
                             uint8_t click_count, bool extend);
/* The pointer moved to `index` while selecting. */
void pd_text_selection_extend(pd_text_selection *selection, pd_ctx *ctx, uint32_t index);
void pd_text_selection_end(pd_text_selection *selection);
void pd_text_selection_select_all(pd_text_selection *selection, pd_ctx *ctx);
void pd_text_selection_clear(pd_text_selection *selection, pd_ctx *ctx);

#ifdef __cplusplus
}
#endif

#endif

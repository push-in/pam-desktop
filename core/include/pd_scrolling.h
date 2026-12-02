/* Scroll views and lists (scrolling.rs): scroll events, programmatic
 * scrolling, sticky headers, list windowing, sections, string rows and
 * refresh. The viewport itself is the backend's native scroll view. */
#ifndef PD_SCROLLING_H
#define PD_SCROLLING_H

#include "pd_context_assumed.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_scrolling pd_scrolling;

pd_scrolling *pd_scrolling_new(void);
void pd_scrolling_free(pd_scrolling *self);
/* Wheel input no native scroller used, resolved against the scene. */
bool pd_scrolling_on_wheel(pd_scrolling *self, pd_ctx *ctx, pd_point position, pd_point delta);
void pd_scrolling_on_change(pd_scrolling *self, pd_ctx *ctx, const pd_change *change);
void pd_scrolling_after_commit(pd_scrolling *self, pd_ctx *ctx);
/* Frame-clock sample of a gliding offset (`Owner::Scroll`). */
void pd_scrolling_on_sample(pd_scrolling *self, pd_ctx *ctx, pd_node_id id, float value);
/* The native viewport moved. */
void pd_scrolling_on_scroll(pd_scrolling *self, pd_ctx *ctx, pd_node_id id, pd_point offset);
void pd_scrolling_on_timer(pd_scrolling *self, pd_ctx *ctx, pd_timer timer);
/* Sends the scroll offsets coalesced during this drain. */
void pd_scrolling_flush(pd_scrolling *self, pd_ctx *ctx);
/* F5 or Ctrl/Cmd+R refreshes the visible refresh host. */
bool pd_scrolling_on_key(pd_scrolling *self, pd_ctx *ctx, const pam_desktop_key_event *key);

/* ---- for the unit tests -------------------------------------------------------------- */

/* `css_sticky_shift` */
pd_point pd_scrolling_css_sticky_shift(const pd_scene *scene, pd_node_id id, pd_rect viewport, pd_point offset,
                                       bool horizontal);

typedef struct pd_section_entry {
    pd_str text; /* points into the decoded buffer */
    bool header;
} pd_section_entry;

/* `decode_sections`: false (None) when malformed. Entries malloc'd. */
bool pd_scrolling_decode_sections(const uint8_t *bytes, size_t len, pd_section_entry **entries, size_t *count);

#ifdef __cplusplus
}
#endif

#endif

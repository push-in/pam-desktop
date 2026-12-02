/* ASSUMED interfaces of other render core stages, as the presenters (stage
 * 5c) use them. Written against the Rust semantics; to reconcile at merge
 * time with the real ports:
 *
 *   - `Ctx`, `OutEvent`, `event_kind` (context.rs): stage 5b. The names and
 *     the layout of `pd_ctx`, `pd_out_events` and `PD_EVENT_*` are those of
 *     5b's `pd_context.h`; at merge this part becomes `#include "pd_context.h"`.
 *   - `Animator`, `Owner`, `Curve`, `Easing`, `Spring`, `Sample`
 *     (animator.rs): stage 5d. `pd_owner` and the `struct pd_animator`
 *     functions follow 5b's `pd_controllers_assumed.h`; the rest is a port of
 *     animator.rs (start, cancel, forget, tick and the curves), needed here
 *     because the parity check runs the real Rust animator.
 *   - `i18n::text(Text::Search)` and `i18n::set_locale` (i18n.rs): stage 5h.
 *     Only the text the presenters show.
 *   - `TAB_BAR_*` (pam-desktop-engine layout.rs): stage 1 engine header.
 *
 * Implementation in core/src/presenter_assumed.c (same reconciliation note). */
#ifndef PD_PRESENTER_ASSUMED_H
#define PD_PRESENTER_ASSUMED_H

#include "pam_desktop_backend.h"
#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

struct pd_scene;
struct pd_animator;
struct pd_timers;
struct pd_host_commands;

/* ---- engine constants (pam_desktop_engine::TAB_BAR_*) ------------------------------- */

#define PD_TAB_BAR_BOTTOM_HEIGHT 64.0f
#define PD_TAB_BAR_TOP_HEIGHT 56.0f
#define PD_TAB_BAR_RAIL_WIDTH 104.0f

/* ---- event kinds (context.rs `event_kind`, the ones the presenters emit) ---------- */

enum {
    PD_EVENT_CHANGE = 2,
    PD_EVENT_NATIVE = 15,
    PD_EVENT_MODAL_REQUEST_CLOSE = 31,
    PD_EVENT_MODAL_SHOW = 32,
    PD_EVENT_MODAL_DISMISS = 33,
    PD_EVENT_BOTTOM_SHEET_CHANGE = 46,
    PD_EVENT_BOTTOM_SHEET_DISMISS = 47,
    PD_EVENT_ANIMATION_COMPLETE = 60,
    PD_EVENT_ROUTE_COVERED = 78,
    PD_EVENT_ROUTE_FOCUSED = 79
};

/* ---- events for PHP (context.rs `OutEvent`) ----------------------------------------- */

typedef struct pd_out_event {
    uint64_t node;
    uint16_t kind;
    uint8_t *payload; /* owned */
    size_t payload_len;
} pd_out_event;

typedef struct pd_out_events {
    pd_out_event *items;
    size_t len, cap;
} pd_out_events;

/* Copies `payload`. */
void pd_out_events_push(pd_out_events *events, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len);
void pd_out_events_clear(pd_out_events *events);
void pd_out_events_free(pd_out_events *events);

/* ---- the context (context.rs `Ctx`) ------------------------------------------------- */

typedef struct pd_ctx {
    struct pd_scene *scene;
    struct pd_animator *animator;
    struct pd_timers *timers;            /* not used by the presenters */
    pd_out_events *events;
    struct pd_host_commands *commands;   /* not used by the presenters */
    uint64_t now_ms;                     /* monotonic */
    pam_desktop_size viewport;           /* the window's content area */
    bool reduced_motion;
} pd_ctx;

void pd_ctx_emit(pd_ctx *ctx, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len);
/* Emits only when the node carries the handler marker property. */
bool pd_ctx_emit_if(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, const uint8_t *payload, size_t len);

/* ---- animator (animator.rs) ----------------------------------------------------------- */

typedef enum pd_easing_kind {
    PD_EASING_LINEAR = 0,
    PD_EASING_BEZIER,
    PD_EASING_IN_QUAD,
    PD_EASING_OUT_QUAD,
    PD_EASING_IN_OUT_QUAD,
    PD_EASING_IN_CUBIC,
    PD_EASING_OUT_CUBIC,
    PD_EASING_IN_OUT_CUBIC,
    PD_EASING_DECELERATE
} pd_easing_kind;

/* `Easing`: Bezier(x1, y1, x2, y2) in `p`, Decelerate(factor) in `p[0]`. */
typedef struct pd_easing {
    pd_easing_kind kind;
    float p[4];
} pd_easing;

pd_easing pd_easing_make(pd_easing_kind kind);
pd_easing pd_easing_bezier(float x1, float y1, float x2, float y2);
pd_easing pd_easing_decelerate(float factor);
#define PD_EASING_EASE pd_easing_bezier(0.25f, 0.1f, 0.25f, 1.0f)
#define PD_EASING_EASE_IN pd_easing_bezier(0.42f, 0.0f, 1.0f, 1.0f)
#define PD_EASING_EASE_OUT pd_easing_bezier(0.0f, 0.0f, 0.58f, 1.0f)
#define PD_EASING_EASE_IN_OUT pd_easing_bezier(0.42f, 0.0f, 0.58f, 1.0f)
#define PD_EASING_EASE_OUT_BACK pd_easing_bezier(0.34f, 1.56f, 0.64f, 1.0f)
bool pd_easing_eq(pd_easing a, pd_easing b);
float pd_easing_apply(pd_easing easing, float progress);

typedef struct pd_spring {
    float stiffness;
    float damping;
    float mass;
    float velocity; /* initial, units per second */
} pd_spring;

uint32_t pd_spring_duration_ms(const pd_spring *spring, float from, float to);
float pd_spring_position(const pd_spring *spring, float from, float to, float elapsed_ms);

typedef enum pd_curve_kind { PD_CURVE_TIMING = 0, PD_CURVE_SPRING } pd_curve_kind;

typedef struct pd_curve {
    pd_curve_kind kind;
    uint32_t duration_ms; /* the settling time of a spring */
    pd_easing easing;     /* timing */
    pd_spring spring;     /* spring */
} pd_curve;

pd_curve pd_curve_timing(uint32_t duration_ms, pd_easing easing);
pd_curve pd_curve_spring(pd_spring spring, float from, float to);
bool pd_curve_eq(const pd_curve *a, const pd_curve *b);

/* `Owner` (5b's pd_controllers_assumed.h order). */
typedef enum pd_owner_kind {
    PD_OWNER_NAVIGATION = 0,
    PD_OWNER_MODAL_BACKDROP,
    PD_OWNER_MODAL_CONTENT,
    PD_OWNER_PRESS,
    PD_OWNER_CONTROL,
    PD_OWNER_SCROLL,
    PD_OWNER_IMAGE,
    PD_OWNER_SHEET_DRAG,
    PD_OWNER_MEDIA_BAR,
    PD_OWNER_GESTURE,
    PD_OWNER_GESTURE_POSE,
    PD_OWNER_MARQUEE,
    PD_OWNER_SHARED_FLIGHT,
    PD_OWNER_TOAST,
    PD_OWNER_TRANSITION,
    PD_OWNER_MOTION,
    PD_OWNER_STYLE
} pd_owner_kind;

typedef struct pd_owner {
    pd_owner_kind kind;
    uint64_t node;
    uint32_t detail; /* the property of Transition/Motion/Style */
} pd_owner;

static inline pd_owner pd_owner_make(pd_owner_kind kind, uint64_t node) {
    pd_owner owner = {kind, node, 0};
    return owner;
}
bool pd_owner_eq(pd_owner a, pd_owner b);
/* `Owner::node` (0 for the toast and the shared flights). */
uint64_t pd_owner_node(pd_owner owner);

typedef struct pd_sample {
    pd_owner owner;
    float value;
    bool finished;
} pd_sample;

struct pd_animator *pd_animator_new(void);
void pd_animator_free(struct pd_animator *animator);
/* Starts (or retargets) the tween of `owner`. */
void pd_animator_start(struct pd_animator *animator, pd_owner owner, float from, float to, pd_curve curve,
                       uint32_t delay_ms, uint64_t now_ms);
/* Stops the tween of `owner`; its current value in `*value` (may be NULL). */
bool pd_animator_cancel(struct pd_animator *animator, pd_owner owner, uint64_t now_ms, float *value);
void pd_animator_forget(struct pd_animator *animator, uint64_t node);
bool pd_animator_is_running(const struct pd_animator *animator, pd_owner owner);
bool pd_animator_is_idle(const struct pd_animator *animator);
/* malloc'd samples (caller frees); finished tweens are reported once. */
pd_sample *pd_animator_tick(struct pd_animator *animator, uint64_t now_ms, size_t *count);

/* ---- i18n (i18n.rs) ------------------------------------------------------------------ */

/* Follows `tag` (BCP 47 or POSIX); empty goes back to the process locale. */
void pd_i18n_set_locale(pd_str tag);
/* `i18n::text(Text::Search)` in the chosen language. */
pd_str pd_i18n_search_text(void);

#ifdef __cplusplus
}
#endif

#endif

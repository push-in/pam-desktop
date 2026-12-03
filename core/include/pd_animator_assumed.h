/* ASSUMED: a verbatim copy of stage 5d's pd_animator.h (animator.rs: easing,
 * springs, curves, owners, the tween sampler and the timers), used by the
 * stage 5h controllers (toasts, marquees) and their parity check. Same
 * include guard as the original: at merge time delete this copy and include
 * pd_animator.h. Its timers duplicate 5b's pd_context.h, as 5d notes. */
/* Time-based animation shared by every feature (animator.rs): easing curves,
 * springs, the frame-clock tween sampler and the deadlines the core waits for.
 *
 * The animator only produces numbers. Each running tween belongs to an
 * owner; the runtime routes the sampled value to whoever owns it. Time is
 * always injected (`now_ms`), never read from a clock, so a recorded event
 * sequence replays exactly.
 *
 * Reconciliation note: stage 5b's pd_context.h also declares `pd_timer`,
 * `pd_timers` and their functions (same layout and names as here); animator.rs
 * is this stage's file, so the copy in pd_context.h goes at merge time. */
#ifndef PD_ANIMATOR_H
#define PD_ANIMATOR_H

#include "pd_base.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Easing ------------------------------------------------------------------ */

typedef enum pd_easing_kind {
    PD_EASING_LINEAR = 0,
    PD_EASING_BEZIER, /* CSS cubic-bezier control points x1 y1 x2 y2 */
    PD_EASING_IN_QUAD,
    PD_EASING_OUT_QUAD,
    PD_EASING_IN_OUT_QUAD,
    PD_EASING_IN_CUBIC,
    PD_EASING_OUT_CUBIC,
    PD_EASING_IN_OUT_CUBIC,
    PD_EASING_DECELERATE /* `1 - (1 - t)^(2 * factor)`, factor in x1 */
} pd_easing_kind;

typedef struct pd_easing {
    pd_easing_kind kind;
    float x1, y1, x2, y2;
} pd_easing;

#define PD_EASING_MAKE_LINEAR ((pd_easing){PD_EASING_LINEAR, 0.0f, 0.0f, 0.0f, 0.0f})
#define PD_EASING_EASE ((pd_easing){PD_EASING_BEZIER, 0.25f, 0.1f, 0.25f, 1.0f})
#define PD_EASING_EASE_IN ((pd_easing){PD_EASING_BEZIER, 0.42f, 0.0f, 1.0f, 1.0f})
#define PD_EASING_EASE_OUT ((pd_easing){PD_EASING_BEZIER, 0.0f, 0.0f, 0.58f, 1.0f})
#define PD_EASING_EASE_IN_OUT ((pd_easing){PD_EASING_BEZIER, 0.42f, 0.0f, 0.58f, 1.0f})
#define PD_EASING_EASE_OUT_BACK ((pd_easing){PD_EASING_BEZIER, 0.34f, 1.56f, 0.64f, 1.0f})

static inline pd_easing pd_easing_simple(pd_easing_kind kind) {
    pd_easing e = {kind, 0.0f, 0.0f, 0.0f, 0.0f};
    return e;
}
static inline pd_easing pd_easing_decelerate(float factor) {
    pd_easing e = {PD_EASING_DECELERATE, factor, 0.0f, 0.0f, 0.0f};
    return e;
}

/* PartialEq (f32 == on the parameters the variant has). */
bool pd_easing_eq(pd_easing a, pd_easing b);
/* Easing tokens of transition specs and motion programs; unknown tokens fall
 * back to `ease-in-out`. */
pd_easing pd_easing_from_token(pd_str token);
/* The `AnimationEasing` property: 1 linear, 2 ease-in, 3 ease-out,
 * 4 ease-in-out, 5 "spring" (an overshooting ease-out). */
pd_easing pd_easing_from_legacy(int64_t value);
float pd_easing_apply(pd_easing easing, float progress);

/* ---- Spring -------------------------------------------------------------------- */

typedef struct pd_spring {
    float stiffness;
    float damping;
    float mass;
    float velocity; /* initial velocity in units per second */
} pd_spring;

#define PD_SPRING_DEFAULT ((pd_spring){100.0f, 10.0f, 1.0f, 0.0f})

static inline bool pd_spring_eq(pd_spring a, pd_spring b) {
    return a.stiffness == b.stiffness && a.damping == b.damping && a.mass == b.mass && a.velocity == b.velocity;
}
/* `spring:<stiffness>:<damping>:<mass>` (missing fields keep defaults). */
bool pd_spring_from_token(pd_str token, pd_spring *out);
/* Milliseconds until the spring rests at `to` (capped at ten seconds). */
uint32_t pd_spring_duration_ms(pd_spring spring, float from, float to);
float pd_spring_position(pd_spring spring, float from, float to, float elapsed_ms);

/* ---- Curve -------------------------------------------------------------------------- */

typedef enum pd_curve_kind { PD_CURVE_TIMING = 0, PD_CURVE_SPRING } pd_curve_kind;

typedef struct pd_curve {
    pd_curve_kind kind;
    uint32_t duration_ms; /* for a spring: the precomputed settling time */
    pd_easing easing;
    pd_spring spring;
} pd_curve;

pd_curve pd_curve_timing(uint32_t duration_ms, pd_easing easing);
pd_curve pd_curve_spring(pd_spring spring, float from, float to);
static inline uint32_t pd_curve_duration_ms(const pd_curve *curve) { return curve->duration_ms; }
float pd_curve_sample(const pd_curve *curve, float from, float to, float elapsed_ms);

/* ---- Owner ------------------------------------------------------------------------- */

/* Who a running tween belongs to (Rust declaration order). */
typedef enum pd_owner_kind {
    PD_OWNER_NAVIGATION = 0,
    PD_OWNER_MODAL_BACKDROP,
    PD_OWNER_MODAL_CONTENT,
    PD_OWNER_PRESS,
    PD_OWNER_TRANSITION, /* detail: pd_motion_property */
    PD_OWNER_STYLE,      /* detail: index into PD_TRANSITION_STYLES */
    PD_OWNER_MOTION,     /* detail: slot */
    PD_OWNER_CONTROL,
    PD_OWNER_SCROLL,
    PD_OWNER_IMAGE,
    PD_OWNER_TOAST,
    PD_OWNER_SHARED_FLIGHT,
    PD_OWNER_MARQUEE,
    PD_OWNER_SHEET_DRAG,
    PD_OWNER_MEDIA_BAR,
    PD_OWNER_GESTURE,
    PD_OWNER_GESTURE_POSE
} pd_owner_kind;

typedef struct pd_owner {
    pd_owner_kind kind;
    uint64_t node;   /* 0 for Toast and SharedFlight */
    uint32_t detail; /* 0 unless Transition, Style or Motion */
} pd_owner;

static inline pd_owner pd_owner_make(pd_owner_kind kind, uint64_t node, uint32_t detail) {
    pd_owner owner = {kind, node, detail};
    return owner;
}
static inline bool pd_owner_eq(pd_owner a, pd_owner b) {
    return a.kind == b.kind && a.node == b.node && a.detail == b.detail;
}
static inline uint64_t pd_owner_node(pd_owner owner) { return owner.node; }

/* ---- Animator ------------------------------------------------------------------------ */

typedef struct pd_sample {
    pd_owner owner;
    float value;
    bool finished;
} pd_sample;

typedef struct pd_tween {
    pd_owner owner;
    float from, to;
    uint64_t start_ms;
    pd_curve curve;
} pd_tween;

typedef struct pd_animator {
    pd_tween *tweens;
    size_t len, cap;
} pd_animator;

pd_animator *pd_animator_new(void);
void pd_animator_free(pd_animator *animator);
void pd_animator_init(pd_animator *animator);
void pd_animator_release(pd_animator *animator);
/* Starts (or retargets) the tween of `owner`. The first sample is `from`. */
void pd_animator_start(pd_animator *animator, pd_owner owner, float from, float to, pd_curve curve,
                       uint32_t delay_ms, uint64_t now_ms);
/* Stops the tween of `owner`; true with its current value when one ran. */
bool pd_animator_cancel(pd_animator *animator, pd_owner owner, uint64_t now_ms, float *value);
/* Forgets every tween of a node that left the scene. */
void pd_animator_forget(pd_animator *animator, uint64_t node);
bool pd_animator_is_running(const pd_animator *animator, pd_owner owner);
bool pd_animator_is_idle(const pd_animator *animator);
/* Samples every tween; finished ones are reported once and removed.
 * malloc'd (NULL when empty), caller frees. */
pd_sample *pd_animator_tick(pd_animator *animator, uint64_t now_ms, size_t *count);

/* ---- Timers ---------------------------------------------------------------------------- */

/* Deadlines the core waits for (Rust declaration order). */
typedef enum pd_timer_kind {
    PD_TIMER_DRAG_SCROLL = 0,
    PD_TIMER_LONG_PRESS,       /* node */
    PD_TIMER_DEFERRED_PRESS,   /* node */
    PD_TIMER_PRESS_IN,         /* node */
    PD_TIMER_INPUT_DEBOUNCE,   /* node */
    PD_TIMER_LIST_WINDOW,      /* node */
    PD_TIMER_SCROLL_REST,      /* node */
    PD_TIMER_REFRESH_FALLBACK, /* node */
    PD_TIMER_MEDIA_PROGRESS,   /* node */
    PD_TIMER_MEDIA_RELEASE,    /* node */
    PD_TIMER_WEB_VIEW_TIMEOUT, /* node */
    PD_TIMER_ERROR_RECOVERY,
    PD_TIMER_TOAST_DISMISS,
    PD_TIMER_GESTURE_HOLD,
    PD_TIMER_GESTURE_IDLE,
    PD_TIMER_MARQUEE, /* node */
    PD_TIMER_SCRIPT,
    PD_TIMER_TERMINAL_FRAME, /* node */
    PD_TIMER_TERMINAL_RESIZE /* node */
} pd_timer_kind;

typedef struct pd_timer {
    pd_timer_kind kind;
    uint64_t node; /* 0 for the timers without one */
} pd_timer;

static inline pd_timer pd_timer_make(pd_timer_kind kind, uint64_t node) {
    pd_timer timer = {kind, node};
    return timer;
}
static inline bool pd_timer_eq(pd_timer a, pd_timer b) { return a.kind == b.kind && a.node == b.node; }

typedef struct pd_timers {
    uint64_t *at;
    pd_timer *timers;
    size_t len, cap;
} pd_timers;

void pd_timers_free(pd_timers *timers);
/* Arms `timer` (replacing an earlier deadline of the same timer). */
void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms);
bool pd_timers_cancel(pd_timers *timers, pd_timer timer);
bool pd_timers_is_pending(const pd_timers *timers, pd_timer timer);
/* Timers due at `now_ms`, earliest first (stable). malloc'd, caller frees. */
pd_timer *pd_timers_take_due(pd_timers *timers, uint64_t now_ms, size_t *count);
/* The earliest deadline still pending. */
bool pd_timers_next_deadline(const pd_timers *timers, uint64_t *out);

#ifdef __cplusplus
}
#endif

#endif

/* Gesture detectors (gestures.rs): tap, pan, swipe and long press with the
 * pointer; pinch and rotation with the trackpad (or Control + wheel); the
 * `Drag` contract (a target that follows the pointer on one axis, drives
 * other properties and settles on a snap point); and native transforms. */
#ifndef PD_GESTURES_H
#define PD_GESTURES_H

#include "pd_context_assumed.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a pointer event meant to the detectors (`Outcome`). */
typedef enum pd_gesture_outcome {
    PD_GESTURE_IGNORED = 0,   /* the event goes on to presses */
    PD_GESTURE_RECOGNISED,    /* the press in progress must be cancelled */
    PD_GESTURE_CONSUMED       /* a recognised gesture owns the pointer */
} pd_gesture_outcome;

typedef struct pd_gestures pd_gestures;

pd_gestures *pd_gestures_new(void);
void pd_gestures_free(pd_gestures *self);
void pd_gestures_on_change(pd_gestures *self, pd_ctx *ctx, const pd_change *change);
void pd_gestures_after_commit(pd_gestures *self, pd_ctx *ctx);
pd_gesture_outcome pd_gestures_on_pointer(pd_gestures *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
/* The long press was held long enough; true: cancel the press in progress. */
bool pd_gestures_on_hold(pd_gestures *self, pd_ctx *ctx);
/* Sends the coalesced update of the gesture in progress. */
void pd_gestures_flush(pd_gestures *self, pd_ctx *ctx);
/* A trackpad pinch: `scale` is relative to the gesture start. */
void pd_gestures_on_magnify(pd_gestures *self, pd_ctx *ctx, pd_point position, pam_desktop_gesture_phase phase,
                            float scale);
/* Control + wheel zooms like a pinch; true when a pinch detector took it. */
bool pd_gestures_on_wheel_zoom(pd_gestures *self, pd_ctx *ctx, pd_point position, float delta_y);
/* The wheel stopped: the pinch it was driving ends. */
void pd_gestures_on_idle(pd_gestures *self, pd_ctx *ctx);
/* A two-finger rotation, in radians since its start. */
void pd_gestures_on_rotate(pd_gestures *self, pd_ctx *ctx, pd_point position, pam_desktop_gesture_phase phase,
                           float radians);
/* A frame of a settle animation (`Owner::Gesture`). */
void pd_gestures_on_sample(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float value, bool finished);
/* A frame of a release or reset animation of the content (`Owner::GesturePose`). */
void pd_gestures_on_pose_sample(pd_gestures *self, pd_ctx *ctx, pd_node_id surface, float progress, bool finished);

/* ---- the parsed `GestureDrag` contract (exposed for the unit tests) ----------------- */

typedef struct pd_gesture_length {
    bool percent; /* false: logical units */
    float value;
} pd_gesture_length;

typedef struct pd_gesture_settle {
    bool spring; /* else timing */
    pd_spring spring_value;
    uint32_t duration;
    pd_easing easing;
} pd_gesture_settle;

typedef enum pd_gesture_driven_kind {
    PD_DRIVEN_PROPERTY = 0,
    PD_DRIVEN_SCALE,
    PD_DRIVEN_BORDER_RADIUS,
    PD_DRIVEN_TEXT /* format (1 number, 2 clock, 3 clock with total), decimals */
} pd_gesture_driven_kind;

typedef struct pd_gesture_driven {
    pd_gesture_driven_kind kind;
    pd_motion_property property;
    uint8_t format, decimals;
} pd_gesture_driven;

typedef struct pd_gesture_driver {
    pd_string reference; /* `nativeRef` of the driven node; empty = the drag target */
    pd_gesture_driven driven;
    bool raw;
    pd_gesture_length *input;
    size_t input_len;
    pd_gesture_length *output;
    size_t output_len;
} pd_gesture_driver;

typedef struct pd_gesture_snap_settle {
    size_t index;
    pd_gesture_settle settle;
} pd_gesture_snap_settle;

typedef struct pd_gesture_drag {
    bool horizontal;
    bool has_min, has_max;
    float min, max;
    float rubber;
    pd_string target;
    bool has_touch;
    float touch;
    bool snap_on_release;
    pd_gesture_length *snaps;
    size_t snap_len;
    pd_gesture_settle settle;
    pd_gesture_snap_settle *settles;
    size_t settle_len;
    uint64_t *holds;
    size_t hold_len;
    float threshold;
    float velocity;
    pd_string group;
    pd_gesture_driver *drivers;
    size_t driver_len;
} pd_gesture_drag;

/* `Drag::parse`: false (None) for blank text. */
bool pd_gesture_drag_parse(pd_str text, pd_gesture_drag *out);
void pd_gesture_drag_free(pd_gesture_drag *drag);
bool pd_gesture_drag_eq(const pd_gesture_drag *a, const pd_gesture_drag *b);
float pd_gesture_drag_clamp(const pd_gesture_drag *drag, float raw);
pd_gesture_settle pd_gesture_drag_settle_for(const pd_gesture_drag *drag, size_t index);
/* Piecewise-linear interpolation; `extrapolate` continues the outer segments. */
float pd_gesture_interpolate(const float *input, const float *output, size_t len, float value, bool extrapolate);
bool pd_gesture_direction_ok(int64_t direction, float dx, float dy);

#ifdef __cplusplus
}
#endif

#endif

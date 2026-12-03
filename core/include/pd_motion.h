/* Declarative motion (motion.rs): implicit transitions, presets, keyframes,
 * motion programs, worklets and shimmer. Sampled by the frame clock and
 * written to the scene as presentation values; only completion reaches PHP. */
#ifndef PD_MOTION_H
#define PD_MOTION_H

#include "pd_context_assumed.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pd_motion pd_motion;

pd_motion *pd_motion_new(void);
void pd_motion_free(pd_motion *self);
void pd_motion_on_change(pd_motion *self, pd_ctx *ctx, const pd_change *change);
void pd_motion_after_commit(pd_motion *self, pd_ctx *ctx);
/* Frame-clock sample of a transition, a style transition, a runner or a shimmer. */
void pd_motion_on_sample(pd_motion *self, pd_ctx *ctx, pd_owner owner, float value, bool finished);

/* ---- for the unit tests -------------------------------------------------------------- */

/* One sampled frame: the six presentation properties plus a corner radius. */
typedef struct pd_motion_frame {
    bool has[6];
    float values[6];
    bool has_radius;
    float border_radius;
} pd_motion_frame;

typedef struct pd_transition_rule {
    pd_string property;
    uint32_t duration_ms;
    uint32_t delay_ms;
    pd_string timing;
} pd_transition_rule;

typedef struct pd_transition_rules {
    pd_transition_rule *items;
    size_t len, cap;
} pd_transition_rules;

pd_transition_rules pd_motion_parse_transition_spec(pd_str spec);
void pd_transition_rules_free(pd_transition_rules *rules);
const pd_transition_rule *pd_motion_rule_for(const pd_transition_rules *rules, pd_motion_property property);
const pd_transition_rule *pd_motion_style_rule_for(const pd_transition_rules *rules, uint16_t key);

typedef struct pd_keyframe {
    float offset;
    bool has[6];
    float values[6];
    pd_easing easing;
} pd_keyframe;

/* NULL (None) when invalid; `*count` frames, malloc'd. */
pd_keyframe *pd_motion_parse_keyframes(const uint8_t *json, size_t len, float parent_width, size_t *count);
pd_motion_frame pd_motion_sample_keyframes(const pd_keyframe *frames, size_t count, pd_easing timeline,
                                           float fraction);

typedef struct pd_motion_program pd_motion_program;
typedef struct pd_parsed_program pd_parsed_program;

pd_parsed_program *pd_motion_parse_program(pd_str text);
void pd_parsed_program_free(pd_parsed_program *parsed);
int64_t pd_parsed_program_id(const pd_parsed_program *parsed);
int64_t pd_parsed_program_iterations(const pd_parsed_program *parsed);
/* Consumes `parsed`. `initial` gives the value a track shows before its
 * first segment: index 0..5 a property, 6 scale, 7 border radius. */
pd_motion_program *pd_motion_program_build(pd_parsed_program *parsed, pd_size size, const float initial[8]);
void pd_motion_program_free(pd_motion_program *program);
float pd_motion_program_duration(const pd_motion_program *program);
pd_motion_frame pd_motion_program_sample(const pd_motion_program *program, float milliseconds);

typedef struct pd_worklet_instruction {
    uint8_t op; /* 1 input, 2 constant, 3 add, 4 subtract, 5 multiply, 6 divide, 7 clamp, 8 interpolate */
    double a, b, c, d;
} pd_worklet_instruction;

/* NULL (None) when malformed. */
pd_worklet_instruction *pd_motion_parse_worklet(const uint8_t *bytes, size_t len, size_t *count);
bool pd_motion_run_worklet(const pd_worklet_instruction *instructions, size_t count, double input, double *out);

#ifdef __cplusplus
}
#endif

#endif

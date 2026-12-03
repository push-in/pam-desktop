/* ASSUMED: a verbatim copy of stage 5d's animator.c (see
 * pd_animator_assumed.h); delete at merge time. */
/* Easing, springs, the tween sampler and the timers (animator.rs). */
#include "pd_animator_assumed.h"

#include <float.h>
#include <stdlib.h>

#include "str_ops_assumed.h"

/* ---- Easing ---------------------------------------------------------------------------- */

bool pd_easing_eq(pd_easing a, pd_easing b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case PD_EASING_BEZIER:
        return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2;
    case PD_EASING_DECELERATE:
        return a.x1 == b.x1;
    default:
        return true;
    }
}

pd_easing pd_easing_from_token(pd_str token) {
    static const struct {
        const char *name;
        pd_easing easing;
    } named[] = {
        {"linear", {PD_EASING_LINEAR, 0, 0, 0, 0}},
        {"ease", {PD_EASING_BEZIER, 0.25f, 0.1f, 0.25f, 1.0f}},
        {"ease-in", {PD_EASING_BEZIER, 0.42f, 0.0f, 1.0f, 1.0f}},
        {"ease-out", {PD_EASING_BEZIER, 0.0f, 0.0f, 0.58f, 1.0f}},
        {"ease-in-out", {PD_EASING_BEZIER, 0.42f, 0.0f, 0.58f, 1.0f}},
        {"ease-out-back", {PD_EASING_BEZIER, 0.34f, 1.56f, 0.64f, 1.0f}},
        {"ease-in-quad", {PD_EASING_IN_QUAD, 0, 0, 0, 0}},
        {"ease-out-quad", {PD_EASING_OUT_QUAD, 0, 0, 0, 0}},
        {"ease-in-out-quad", {PD_EASING_IN_OUT_QUAD, 0, 0, 0, 0}},
        {"ease-in-cubic", {PD_EASING_IN_CUBIC, 0, 0, 0, 0}},
        {"ease-out-cubic", {PD_EASING_OUT_CUBIC, 0, 0, 0, 0}},
        {"ease-in-out-cubic", {PD_EASING_IN_OUT_CUBIC, 0, 0, 0, 0}},
    };
    pd_str t = pdx_trim(token);
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++) {
        if (pd_str_eq_c(t, named[i].name)) {
            return named[i].easing;
        }
    }
    pd_str values;
    if (pdx_strip_prefix(t, "bezier:", &values)) {
        float numbers[4];
        size_t count = 0;
        bool finite = true;
        pdx_split it = pdx_split_new(values, ':', 0);
        pd_str part;
        while (pdx_split_next(&it, &part)) {
            float number;
            if (pd_parse_f32(part, &number)) {
                if (count < 4) {
                    numbers[count] = number;
                }
                if (!isfinite(number)) {
                    finite = false;
                }
                count++;
            }
        }
        if (count == 4 && finite) {
            pd_easing e = {PD_EASING_BEZIER, pd_clampf(numbers[0], 0.0f, 1.0f), numbers[1],
                           pd_clampf(numbers[2], 0.0f, 1.0f), numbers[3]};
            return e;
        }
    }
    return PD_EASING_EASE_IN_OUT;
}

pd_easing pd_easing_from_legacy(int64_t value) {
    switch (value) {
    case 1:
        return PD_EASING_MAKE_LINEAR;
    case 2:
        return PD_EASING_EASE_IN;
    case 3:
        return PD_EASING_EASE_OUT;
    case 5:
        return PD_EASING_EASE_OUT_BACK;
    default:
        return PD_EASING_EASE_IN_OUT;
    }
}

static float bezier_curve(float a, float b, float t) {
    float inverse = 1.0f - t;
    return 3.0f * inverse * inverse * t * a + 3.0f * inverse * t * t * b + t * t * t;
}

static float bezier_slope(float a, float b, float t) {
    float inverse = 1.0f - t;
    return 3.0f * inverse * inverse * a + 6.0f * inverse * t * (b - a) + 3.0f * t * t * (1.0f - b);
}

/* CSS cubic-bezier: Newton iterations on x(t), then bisection. */
static float bezier(float x1, float y1, float x2, float y2, float p) {
    if (p <= 0.0f) {
        return 0.0f;
    }
    if (p >= 1.0f) {
        return 1.0f;
    }
    float t = p;
    bool solved = false;
    for (int i = 0; i < 8; i++) {
        float error = bezier_curve(x1, x2, t) - p;
        if (fabsf(error) < 1e-5f) {
            solved = true;
            break;
        }
        float derivative = bezier_slope(x1, x2, t);
        if (fabsf(derivative) < 1e-6f) {
            break;
        }
        t -= error / derivative;
    }
    if (!solved) {
        float low = 0.0f, high = 1.0f;
        t = p;
        for (int i = 0; i < 24; i++) {
            float x = bezier_curve(x1, x2, t);
            if (fabsf(x - p) < 1e-5f) {
                break;
            }
            if (x < p) {
                low = t;
            } else {
                high = t;
            }
            t = (low + high) / 2.0f;
        }
    }
    return bezier_curve(y1, y2, pd_clampf(t, 0.0f, 1.0f));
}

float pd_easing_apply(pd_easing easing, float progress) {
    float p = pd_clampf(progress, 0.0f, 1.0f);
    switch (easing.kind) {
    case PD_EASING_LINEAR:
        return p;
    case PD_EASING_BEZIER:
        return bezier(easing.x1, easing.y1, easing.x2, easing.y2, p);
    case PD_EASING_IN_QUAD:
        return p * p;
    case PD_EASING_OUT_QUAD:
        return p * (2.0f - p);
    case PD_EASING_IN_OUT_QUAD:
        if (p < 0.5f) {
            return 2.0f * p * p;
        }
        return -1.0f + (4.0f - 2.0f * p) * p;
    case PD_EASING_IN_CUBIC:
        return p * p * p;
    case PD_EASING_OUT_CUBIC: {
        /* `powi(3)`: LLVM expands a constant exponent into multiplications. */
        float q = p - 1.0f;
        return q * q * q + 1.0f;
    }
    case PD_EASING_IN_OUT_CUBIC: {
        if (p < 0.5f) {
            return 4.0f * p * p * p;
        }
        float q = 2.0f * p - 2.0f;
        return (p - 1.0f) * (q * q) + 1.0f;
    }
    case PD_EASING_DECELERATE:
        return 1.0f - powf(1.0f - p, 2.0f * easing.x1);
    }
    return p;
}

/* ---- Spring ------------------------------------------------------------------------------- */

bool pd_spring_from_token(pd_str token, pd_spring *out) {
    pd_str values;
    if (!pdx_strip_prefix(pdx_trim(token), "spring", &values)) {
        return false;
    }
    pd_spring spring = PD_SPRING_DEFAULT;
    pdx_split it = pdx_split_new(pdx_trim_start_char(values, ':'), ':', 0);
    pd_str field;
    float number;
    if (pdx_split_next(&it, &field) && pd_parse_f32(field, &number)) {
        spring.stiffness = number;
    }
    if (pdx_split_next(&it, &field) && pd_parse_f32(field, &number)) {
        spring.damping = number;
    }
    if (pdx_split_next(&it, &field) && pd_parse_f32(field, &number)) {
        spring.mass = number;
    }
    if (spring.stiffness > 0.0f && spring.damping >= 0.0f && spring.mass > 0.0f) {
        *out = spring;
        return true;
    }
    return false;
}

#define PD_F32_EPSILON FLT_EPSILON

/* Displacement from the target `seconds` after the start. */
static float spring_displacement(const pd_spring *s, float start, float seconds) {
    float omega = sqrtf(s->stiffness / s->mass);
    float zeta = s->damping / (2.0f * sqrtf(s->stiffness * s->mass));
    float velocity = s->velocity;
    if (zeta < 1.0f) {
        float damped = omega * sqrtf(1.0f - zeta * zeta);
        return expf(-zeta * omega * seconds) *
               (start * cosf(damped * seconds) + (velocity + zeta * omega * start) / damped * sinf(damped * seconds));
    }
    if (fabsf(zeta - 1.0f) < PD_F32_EPSILON) {
        return (start + (velocity + omega * start) * seconds) * expf(-omega * seconds);
    }
    float root = sqrtf(zeta * zeta - 1.0f);
    float r1 = -omega * (zeta - root);
    float r2 = -omega * (zeta + root);
    float a = (velocity - r2 * start) / (r1 - r2);
    return a * expf(r1 * seconds) + (start - a) * expf(r2 * seconds);
}

uint32_t pd_spring_duration_ms(pd_spring spring, float from, float to) {
    float start = from - to;
    float scale = pd_maxf(pd_maxf(fabsf(to - from), fabsf(spring.velocity) * 0.05f), 1e-3f);
    float rest_displacement = 0.002f * scale, rest_velocity = 0.02f * scale;
    if (fabsf(start) < rest_displacement && fabsf(spring.velocity) < rest_velocity) {
        return 0;
    }
    const float step = 5e-4f;
    for (uint32_t millisecond = 1; millisecond < 10000; millisecond++) {
        float seconds = (float)millisecond / 1000.0f;
        float position = spring_displacement(&spring, start, seconds);
        float speed = (spring_displacement(&spring, start, seconds + step) -
                       spring_displacement(&spring, start, seconds - step)) /
                      (2.0f * step);
        if (fabsf(position) < rest_displacement && fabsf(speed) < rest_velocity) {
            return millisecond;
        }
    }
    return 10000;
}

float pd_spring_position(pd_spring spring, float from, float to, float elapsed_ms) {
    return to + spring_displacement(&spring, from - to, elapsed_ms / 1000.0f);
}

/* ---- Curve ----------------------------------------------------------------------------------- */

pd_curve pd_curve_timing(uint32_t duration_ms, pd_easing easing) {
    pd_curve curve;
    memset(&curve, 0, sizeof curve);
    curve.kind = PD_CURVE_TIMING;
    curve.duration_ms = duration_ms;
    curve.easing = easing;
    return curve;
}

pd_curve pd_curve_spring(pd_spring spring, float from, float to) {
    pd_curve curve;
    memset(&curve, 0, sizeof curve);
    curve.kind = PD_CURVE_SPRING;
    curve.spring = spring;
    curve.duration_ms = pd_spring_duration_ms(spring, from, to);
    return curve;
}

float pd_curve_sample(const pd_curve *curve, float from, float to, float elapsed_ms) {
    float duration = (float)curve->duration_ms;
    if (elapsed_ms >= duration) {
        return to;
    }
    if (curve->kind == PD_CURVE_TIMING) {
        return from + (to - from) * pd_easing_apply(curve->easing, elapsed_ms / duration);
    }
    return pd_spring_position(curve->spring, from, to, elapsed_ms);
}

/* ---- Animator --------------------------------------------------------------------------------- */

static float tween_sample(const pd_tween *tween, uint64_t now_ms, bool *finished) {
    if (now_ms <= tween->start_ms) {
        *finished = false;
        return tween->from;
    }
    float elapsed = (float)(now_ms - tween->start_ms);
    *finished = elapsed >= (float)tween->curve.duration_ms;
    return pd_curve_sample(&tween->curve, tween->from, tween->to, elapsed);
}

void pd_animator_init(pd_animator *animator) { memset(animator, 0, sizeof *animator); }

void pd_animator_release(pd_animator *animator) {
    free(animator->tweens);
    memset(animator, 0, sizeof *animator);
}

pd_animator *pd_animator_new(void) { return pd_xcalloc(1, sizeof(pd_animator)); }

void pd_animator_free(pd_animator *animator) {
    if (animator) {
        pd_animator_release(animator);
        free(animator);
    }
}

void pd_animator_start(pd_animator *animator, pd_owner owner, float from, float to, pd_curve curve,
                       uint32_t delay_ms, uint64_t now_ms) {
    size_t kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        if (!pd_owner_eq(animator->tweens[i].owner, owner)) {
            animator->tweens[kept++] = animator->tweens[i];
        }
    }
    animator->len = kept;
    pd_tween tween = {owner, from, to, now_ms + (uint64_t)delay_ms, curve};
    PD_VEC_PUSH(animator->tweens, animator->len, animator->cap, tween);
}

bool pd_animator_cancel(pd_animator *animator, pd_owner owner, uint64_t now_ms, float *value) {
    for (size_t i = 0; i < animator->len; i++) {
        if (pd_owner_eq(animator->tweens[i].owner, owner)) {
            pd_tween tween = animator->tweens[i];
            /* `Vec::swap_remove` */
            animator->tweens[i] = animator->tweens[animator->len - 1];
            animator->len--;
            bool finished;
            float sampled = tween_sample(&tween, now_ms, &finished);
            if (value) {
                *value = sampled;
            }
            return true;
        }
    }
    return false;
}

void pd_animator_forget(pd_animator *animator, uint64_t node) {
    size_t kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        if (pd_owner_node(animator->tweens[i].owner) != node) {
            animator->tweens[kept++] = animator->tweens[i];
        }
    }
    animator->len = kept;
}

bool pd_animator_is_running(const pd_animator *animator, pd_owner owner) {
    for (size_t i = 0; i < animator->len; i++) {
        if (pd_owner_eq(animator->tweens[i].owner, owner)) {
            return true;
        }
    }
    return false;
}

bool pd_animator_is_idle(const pd_animator *animator) { return animator->len == 0; }

pd_sample *pd_animator_tick(pd_animator *animator, uint64_t now_ms, size_t *count) {
    *count = 0;
    if (animator->len == 0) {
        return NULL;
    }
    pd_sample *samples = pd_xmalloc(sizeof *samples * animator->len);
    size_t kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        pd_tween tween = animator->tweens[i];
        bool finished;
        float value = tween_sample(&tween, now_ms, &finished);
        pd_sample sample = {tween.owner, value, finished};
        samples[(*count)++] = sample;
        if (!finished) {
            animator->tweens[kept++] = tween;
        }
    }
    animator->len = kept;
    return samples;
}

/* ---- Timers ---------------------------------------------------------------------------------- */

void pd_timers_free(pd_timers *timers) {
    free(timers->at);
    free(timers->timers);
    memset(timers, 0, sizeof *timers);
}

bool pd_timers_cancel(pd_timers *timers, pd_timer timer) {
    size_t kept = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (!pd_timer_eq(timers->timers[i], timer)) {
            timers->timers[kept] = timers->timers[i];
            timers->at[kept] = timers->at[i];
            kept++;
        }
    }
    bool cancelled = kept != timers->len;
    timers->len = kept;
    return cancelled;
}

void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms) {
    pd_timers_cancel(timers, timer);
    if (timers->len == timers->cap) {
        timers->cap = timers->cap ? timers->cap * 2 : 8;
        timers->at = pd_xrealloc(timers->at, sizeof *timers->at * timers->cap);
        timers->timers = pd_xrealloc(timers->timers, sizeof *timers->timers * timers->cap);
    }
    timers->at[timers->len] = at_ms;
    timers->timers[timers->len] = timer;
    timers->len++;
}

bool pd_timers_is_pending(const pd_timers *timers, pd_timer timer) {
    for (size_t i = 0; i < timers->len; i++) {
        if (pd_timer_eq(timers->timers[i], timer)) {
            return true;
        }
    }
    return false;
}

pd_timer *pd_timers_take_due(pd_timers *timers, uint64_t now_ms, size_t *count) {
    size_t due_count = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (timers->at[i] <= now_ms) {
            due_count++;
        }
    }
    *count = due_count;
    if (due_count == 0) {
        return NULL;
    }
    pd_timer *due = pd_xmalloc(sizeof *due * due_count);
    uint64_t *due_at = pd_xmalloc(sizeof *due_at * due_count);
    size_t n = 0, kept = 0;
    for (size_t i = 0; i < timers->len; i++) {
        if (timers->at[i] <= now_ms) {
            due[n] = timers->timers[i];
            due_at[n] = timers->at[i];
            n++;
        } else {
            timers->timers[kept] = timers->timers[i];
            timers->at[kept] = timers->at[i];
            kept++;
        }
    }
    timers->len = kept;
    /* `sort_by_key` is stable: insertion sort keeps equal deadlines in order. */
    for (size_t i = 1; i < n; i++) {
        pd_timer timer = due[i];
        uint64_t at = due_at[i];
        size_t j = i;
        while (j > 0 && due_at[j - 1] > at) {
            due[j] = due[j - 1];
            due_at[j] = due_at[j - 1];
            j--;
        }
        due[j] = timer;
        due_at[j] = at;
    }
    free(due_at);
    return due;
}

bool pd_timers_next_deadline(const pd_timers *timers, uint64_t *out) {
    if (timers->len == 0) {
        return false;
    }
    uint64_t best = timers->at[0];
    for (size_t i = 1; i < timers->len; i++) {
        if (timers->at[i] < best) {
            best = timers->at[i];
        }
    }
    *out = best;
    return true;
}

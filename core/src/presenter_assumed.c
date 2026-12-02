/* ASSUMED parts of other stages the presenters use (see pd_presenter_assumed.h):
 * context.rs events (5b), animator.rs curves and tweens (5d), i18n.rs (5h).
 * To reconcile at merge time with the real ports. */
#include <float.h>
#include <stdlib.h>

#include "pd_presenter_assumed.h"
#include "pd_scene.h"
#include "pd_unicode.h"

/* ---- events ------------------------------------------------------------------------- */

void pd_out_events_push(pd_out_events *events, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len) {
    pd_out_event event;
    event.node = node;
    event.kind = kind;
    event.payload = NULL;
    event.payload_len = len;
    if (len > 0) {
        event.payload = pd_xmalloc(len);
        memcpy(event.payload, payload, len);
    }
    PD_VEC_PUSH(events->items, events->len, events->cap, event);
}

void pd_out_events_clear(pd_out_events *events) {
    for (size_t i = 0; i < events->len; i++) {
        free(events->items[i].payload);
    }
    events->len = 0;
}

void pd_out_events_free(pd_out_events *events) {
    pd_out_events_clear(events);
    free(events->items);
    events->items = NULL;
    events->cap = 0;
}

void pd_ctx_emit(pd_ctx *ctx, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len) {
    pd_out_events_push(ctx->events, node, kind, payload, len);
}

bool pd_ctx_emit_if(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, const uint8_t *payload, size_t len) {
    const pd_scene_node *found = pd_scene_node_get(ctx->scene, node);
    bool handled = found != NULL && pd_scene_node_handles(found, marker);
    if (handled) {
        pd_ctx_emit(ctx, node, kind, payload, len);
    }
    return handled;
}

/* ---- easing ------------------------------------------------------------------------- */

pd_easing pd_easing_make(pd_easing_kind kind) {
    pd_easing easing;
    memset(&easing, 0, sizeof easing);
    easing.kind = kind;
    return easing;
}

pd_easing pd_easing_bezier(float x1, float y1, float x2, float y2) {
    pd_easing easing = pd_easing_make(PD_EASING_BEZIER);
    easing.p[0] = x1;
    easing.p[1] = y1;
    easing.p[2] = x2;
    easing.p[3] = y2;
    return easing;
}

pd_easing pd_easing_decelerate(float factor) {
    pd_easing easing = pd_easing_make(PD_EASING_DECELERATE);
    easing.p[0] = factor;
    return easing;
}

bool pd_easing_eq(pd_easing a, pd_easing b) {
    if (a.kind != b.kind) {
        return false;
    }
    if (a.kind == PD_EASING_BEZIER) {
        return a.p[0] == b.p[0] && a.p[1] == b.p[1] && a.p[2] == b.p[2] && a.p[3] == b.p[3];
    }
    if (a.kind == PD_EASING_DECELERATE) {
        return a.p[0] == b.p[0];
    }
    return true;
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
        if (pd_absf(error) < 1e-5f) {
            solved = true;
            break;
        }
        float derivative = bezier_slope(x1, x2, t);
        if (pd_absf(derivative) < 1e-6f) {
            break;
        }
        t -= error / derivative;
    }
    if (!solved) {
        float low = 0.0f, high = 1.0f;
        t = p;
        for (int i = 0; i < 24; i++) {
            float x = bezier_curve(x1, x2, t);
            if (pd_absf(x - p) < 1e-5f) {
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
    case PD_EASING_LINEAR: return p;
    case PD_EASING_BEZIER: return bezier(easing.p[0], easing.p[1], easing.p[2], easing.p[3], p);
    case PD_EASING_IN_QUAD: return p * p;
    case PD_EASING_OUT_QUAD: return p * (2.0f - p);
    case PD_EASING_IN_OUT_QUAD: return p < 0.5f ? 2.0f * p * p : -1.0f + (4.0f - 2.0f * p) * p;
    case PD_EASING_IN_CUBIC: return p * p * p;
    case PD_EASING_OUT_CUBIC: {
        float q = p - 1.0f;
        return q * q * q + 1.0f; /* powi(3) */
    }
    case PD_EASING_IN_OUT_CUBIC: {
        if (p < 0.5f) {
            return 4.0f * p * p * p;
        }
        float q = 2.0f * p - 2.0f;
        return (p - 1.0f) * (q * q) + 1.0f; /* powi(2) */
    }
    case PD_EASING_DECELERATE: return 1.0f - powf(1.0f - p, 2.0f * easing.p[0]);
    }
    return p;
}

/* ---- spring ------------------------------------------------------------------------- */

static float spring_displacement(const pd_spring *spring, float start, float seconds) {
    float omega = sqrtf(spring->stiffness / spring->mass);
    float zeta = spring->damping / (2.0f * sqrtf(spring->stiffness * spring->mass));
    float velocity = spring->velocity;
    if (zeta < 1.0f) {
        float damped = omega * sqrtf(1.0f - zeta * zeta);
        return expf(-zeta * omega * seconds) *
               (start * cosf(damped * seconds) + (velocity + zeta * omega * start) / damped * sinf(damped * seconds));
    } else if (pd_absf(zeta - 1.0f) < FLT_EPSILON) {
        return (start + (velocity + omega * start) * seconds) * expf(-omega * seconds);
    } else {
        float root = sqrtf(zeta * zeta - 1.0f);
        float r1 = -omega * (zeta - root);
        float r2 = -omega * (zeta + root);
        float a = (velocity - r2 * start) / (r1 - r2);
        return a * expf(r1 * seconds) + (start - a) * expf(r2 * seconds);
    }
}

uint32_t pd_spring_duration_ms(const pd_spring *spring, float from, float to) {
    float start = from - to;
    float scale = pd_maxf(pd_maxf(pd_absf(to - from), pd_absf(spring->velocity) * 0.05f), 1e-3f);
    float rest_displacement = 0.002f * scale, rest_velocity = 0.02f * scale;
    if (pd_absf(start) < rest_displacement && pd_absf(spring->velocity) < rest_velocity) {
        return 0;
    }
    const float step = 5e-4f;
    for (uint32_t millisecond = 1; millisecond < 10000; millisecond++) {
        float seconds = (float)millisecond / 1000.0f;
        float position = spring_displacement(spring, start, seconds);
        float speed = (spring_displacement(spring, start, seconds + step) -
                       spring_displacement(spring, start, seconds - step)) /
                      (2.0f * step);
        if (pd_absf(position) < rest_displacement && pd_absf(speed) < rest_velocity) {
            return millisecond;
        }
    }
    return 10000;
}

float pd_spring_position(const pd_spring *spring, float from, float to, float elapsed_ms) {
    return to + spring_displacement(spring, from - to, elapsed_ms / 1000.0f);
}

/* ---- curves ------------------------------------------------------------------------- */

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
    curve.duration_ms = pd_spring_duration_ms(&spring, from, to);
    return curve;
}

bool pd_curve_eq(const pd_curve *a, const pd_curve *b) {
    if (a->kind != b->kind || a->duration_ms != b->duration_ms) {
        return false;
    }
    if (a->kind == PD_CURVE_TIMING) {
        return pd_easing_eq(a->easing, b->easing);
    }
    return a->spring.stiffness == b->spring.stiffness && a->spring.damping == b->spring.damping &&
           a->spring.mass == b->spring.mass && a->spring.velocity == b->spring.velocity;
}

static float curve_sample(const pd_curve *curve, float from, float to, float elapsed_ms) {
    float duration = (float)curve->duration_ms;
    if (elapsed_ms >= duration) {
        return to;
    }
    if (curve->kind == PD_CURVE_TIMING) {
        return from + (to - from) * pd_easing_apply(curve->easing, elapsed_ms / duration);
    }
    return pd_spring_position(&curve->spring, from, to, elapsed_ms);
}

/* ---- owners and the animator ------------------------------------------------------------ */

static bool owner_has_detail(pd_owner_kind kind) {
    return kind == PD_OWNER_TRANSITION || kind == PD_OWNER_MOTION || kind == PD_OWNER_STYLE;
}

bool pd_owner_eq(pd_owner a, pd_owner b) {
    if (a.kind != b.kind) {
        return false;
    }
    if (a.kind == PD_OWNER_SHARED_FLIGHT || a.kind == PD_OWNER_TOAST) {
        return true;
    }
    return a.node == b.node && (!owner_has_detail(a.kind) || a.detail == b.detail);
}

uint64_t pd_owner_node(pd_owner owner) {
    return owner.kind == PD_OWNER_SHARED_FLIGHT || owner.kind == PD_OWNER_TOAST ? 0 : owner.node;
}

typedef struct tween {
    pd_owner owner;
    float from, to;
    uint64_t start_ms;
    pd_curve curve;
} tween;

struct pd_animator {
    tween *tweens;
    size_t len, cap;
};

static void tween_sample(const tween *t, uint64_t now_ms, float *value, bool *finished) {
    if (now_ms <= t->start_ms) {
        *value = t->from;
        *finished = false;
        return;
    }
    float elapsed = (float)(now_ms - t->start_ms);
    *finished = elapsed >= (float)t->curve.duration_ms;
    *value = curve_sample(&t->curve, t->from, t->to, elapsed);
}

struct pd_animator *pd_animator_new(void) { return pd_xcalloc(1, sizeof(struct pd_animator)); }

void pd_animator_free(struct pd_animator *animator) {
    if (animator) {
        free(animator->tweens);
        free(animator);
    }
}

void pd_animator_start(struct pd_animator *animator, pd_owner owner, float from, float to, pd_curve curve,
                       uint32_t delay_ms, uint64_t now_ms) {
    size_t kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        if (!pd_owner_eq(animator->tweens[i].owner, owner)) {
            animator->tweens[kept++] = animator->tweens[i];
        }
    }
    animator->len = kept;
    tween t = {owner, from, to, now_ms + (uint64_t)delay_ms, curve};
    PD_VEC_PUSH(animator->tweens, animator->len, animator->cap, t);
}

bool pd_animator_cancel(struct pd_animator *animator, pd_owner owner, uint64_t now_ms, float *value) {
    for (size_t i = 0; i < animator->len; i++) {
        if (pd_owner_eq(animator->tweens[i].owner, owner)) {
            tween removed = animator->tweens[i];
            animator->tweens[i] = animator->tweens[animator->len - 1]; /* swap_remove */
            animator->len--;
            float sampled;
            bool finished;
            tween_sample(&removed, now_ms, &sampled, &finished);
            if (value) {
                *value = sampled;
            }
            return true;
        }
    }
    return false;
}

void pd_animator_forget(struct pd_animator *animator, uint64_t node) {
    size_t kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        if (pd_owner_node(animator->tweens[i].owner) != node) {
            animator->tweens[kept++] = animator->tweens[i];
        }
    }
    animator->len = kept;
}

bool pd_animator_is_running(const struct pd_animator *animator, pd_owner owner) {
    for (size_t i = 0; i < animator->len; i++) {
        if (pd_owner_eq(animator->tweens[i].owner, owner)) {
            return true;
        }
    }
    return false;
}

bool pd_animator_is_idle(const struct pd_animator *animator) { return animator->len == 0; }

pd_sample *pd_animator_tick(struct pd_animator *animator, uint64_t now_ms, size_t *count) {
    pd_sample *samples = pd_xmalloc(sizeof(pd_sample) * (animator->len ? animator->len : 1));
    size_t n = 0, kept = 0;
    for (size_t i = 0; i < animator->len; i++) {
        pd_sample sample;
        sample.owner = animator->tweens[i].owner;
        tween_sample(&animator->tweens[i], now_ms, &sample.value, &sample.finished);
        samples[n++] = sample;
        if (!sample.finished) {
            animator->tweens[kept++] = animator->tweens[i];
        }
    }
    animator->len = kept;
    *count = n;
    return samples;
}

/* ---- i18n ------------------------------------------------------------------------------ */

/* 0: not chosen yet; 1 English, 2 Portuguese, 3 Spanish. */
static uint8_t LANGUAGE;

static pd_str trim(pd_str text) {
    size_t start = 0, end = text.len;
    while (start < end) {
        size_t at = start;
        uint32_t c = pd_utf8_next(text.ptr, text.len, &at);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        start = at;
    }
    while (end > start) {
        size_t at = end;
        uint32_t c = pd_utf8_prev(text.ptr, &at);
        if (!pd_char_is_whitespace(c)) {
            break;
        }
        end = at;
    }
    return pd_str_make(text.ptr + start, end - start);
}

static uint8_t language_of(pd_str tag) {
    tag = trim(tag);
    size_t n = 0;
    while (n < tag.len && tag.ptr[n] != '-' && tag.ptr[n] != '_' && tag.ptr[n] != '.' && tag.ptr[n] != '@') {
        n++;
    }
    if (n == 2) {
        char a = tag.ptr[0], b = tag.ptr[1];
        a = (char)(a >= 'A' && a <= 'Z' ? a + 32 : a);
        b = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b);
        if (a == 'p' && b == 't') {
            return 2;
        }
        if (a == 'e' && b == 's') {
            return 3;
        }
    }
    return 1;
}

/* modules/system.rs `locale_tag` over input_format.rs `system_locale`. */
static uint8_t process_language(void) {
    static const char *names[] = {"LC_ALL", "LC_NUMERIC", "LANG"};
    const char *raw = "en-US";
    for (size_t i = 0; i < 3; i++) {
        const char *value = getenv(names[i]);
        if (value && *value && strcmp(value, "C") != 0 && strcmp(value, "POSIX") != 0) {
            raw = value;
            break;
        }
    }
    size_t n = 0;
    while (raw[n] && raw[n] != '.' && raw[n] != '@') {
        n++;
    }
    /* `replace('_', "-")` does not change the primary subtag. */
    return n == 0 ? 1 : language_of(pd_str_make(raw, n));
}

void pd_i18n_set_locale(pd_str tag) { LANGUAGE = trim(tag).len == 0 ? process_language() : language_of(tag); }

pd_str pd_i18n_search_text(void) {
    if (LANGUAGE == 0) {
        LANGUAGE = process_language();
    }
    return pd_str_c(LANGUAGE == 1 ? "Search" : "Buscar");
}

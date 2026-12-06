/* Gesture detectors, the drag contract and native transforms (gestures.rs). */
#include "pd_gestures.h"

#include <float.h>
#include <stdlib.h>

#include "ctl_util.h"
#include "pd_media.h"
#include "pd_rust_fmt.h"
#include "str_ops.h"

/* Travel that turns a press into something else when a detector gives no
 * distance of its own. */
#define TAP_SLOP 12.0f
/* A wheel pinch ends after this long without another notch. */
#define WHEEL_IDLE_MS 180u
#define NATIVE_RESET_MS 180u

typedef enum kind { KIND_TAP = 1, KIND_PAN = 2, KIND_PINCH = 3, KIND_ROTATION = 4, KIND_SWIPE = 5, KIND_LONG_PRESS = 6 } kind;

static bool kind_from_wire(int64_t value, kind *out) {
    if (value >= 1 && value <= 6) {
        *out = (kind)value;
        return true;
    }
    return false;
}

/* ---- lengths, settles, drags ------------------------------------------------------------- */

static bool length_parse(pd_str token, pd_gesture_length *out) {
    pd_str t = pdx_trim(token), percent;
    float value;
    if (pdx_strip_suffix(t, "%", &percent)) {
        if (!pdx_parse_finite_f32(pdx_trim(percent), &value)) {
            return false;
        }
        out->percent = true;
    } else {
        if (!pdx_parse_finite_f32(t, &value)) {
            return false;
        }
        out->percent = false;
    }
    out->value = value;
    return true;
}

static float length_resolve(pd_gesture_length length, float extent) {
    return length.percent ? length.value / 100.0f * extent : length.value;
}

static bool length_eq(pd_gesture_length a, pd_gesture_length b) { return a.percent == b.percent && a.value == b.value; }

/* `list.split(',').filter_map(Length::parse)` */
static pd_gesture_length *lengths(pd_str list, size_t *count) {
    pd_gesture_length *items = NULL;
    size_t len = 0, cap = 0;
    pdx_split it = pdx_split_new(list, ',', 0);
    pd_str part;
    while (pdx_split_next(&it, &part)) {
        pd_gesture_length length;
        if (length_parse(part, &length)) {
            PD_VEC_PUSH(items, len, cap, length);
        }
    }
    *count = len;
    return items;
}

static bool settle_parse(pd_str token, pd_gesture_settle *out) {
    pd_spring spring;
    if (pd_spring_from_token(token, &spring)) {
        memset(out, 0, sizeof *out);
        out->spring = true;
        out->spring_value = spring;
        return true;
    }
    pd_str rest;
    if (!pdx_strip_prefix(pdx_trim(token), "timing", &rest)) {
        return false;
    }
    rest = pdx_trim_start_char(rest, ':');
    /* `splitn(2, ':')` */
    pd_str first = rest, second = {NULL, 0};
    bool has_second = pdx_split_once(rest, ':', &first, &second);
    uint32_t duration;
    if (!pdx_parse_u32(first, &duration)) {
        duration = 200;
    }
    if (duration > 10000) {
        duration = 10000;
    }
    memset(out, 0, sizeof *out);
    out->spring = false;
    out->duration = duration;
    out->easing = has_second ? pd_easing_from_token(second) : pd_easing_simple(PD_EASING_OUT_CUBIC);
    return true;
}

static bool settle_eq(const pd_gesture_settle *a, const pd_gesture_settle *b) {
    if (a->spring != b->spring) {
        return false;
    }
    if (a->spring) {
        return pd_spring_eq(a->spring_value, b->spring_value);
    }
    return a->duration == b->duration && pd_easing_eq(a->easing, b->easing);
}

static void string_set(pd_string *s, pd_str value) {
    s->len = 0;
    pd_string_push_str(s, value);
}

static void driver_free(pd_gesture_driver *driver) {
    pd_string_free(&driver->reference);
    free(driver->input);
    free(driver->output);
}

void pd_gesture_drag_free(pd_gesture_drag *drag) {
    pd_string_free(&drag->target);
    pd_string_free(&drag->group);
    free(drag->snaps);
    free(drag->settles);
    free(drag->holds);
    for (size_t i = 0; i < drag->driver_len; i++) {
        driver_free(&drag->drivers[i]);
    }
    free(drag->drivers);
    memset(drag, 0, sizeof *drag);
}

static bool parse_number(pd_str value, bool *has, float *out) {
    float number;
    *has = pdx_parse_finite_f32(value, &number);
    if (*has) {
        *out = number;
    }
    return *has;
}

static bool property_name(pd_str name, pd_gesture_driven *out) {
    static const struct {
        const char *name;
        pd_gesture_driven_kind kind;
        pd_motion_property property;
    } table[] = {
        {"opacity", PD_DRIVEN_PROPERTY, PD_MOTION_OPACITY},
        {"translateX", PD_DRIVEN_PROPERTY, PD_MOTION_TRANSLATE_X},
        {"translateY", PD_DRIVEN_PROPERTY, PD_MOTION_TRANSLATE_Y},
        {"scaleX", PD_DRIVEN_PROPERTY, PD_MOTION_SCALE_X},
        {"scaleY", PD_DRIVEN_PROPERTY, PD_MOTION_SCALE_Y},
        {"rotate", PD_DRIVEN_PROPERTY, PD_MOTION_ROTATE},
        {"scale", PD_DRIVEN_SCALE, PD_MOTION_OPACITY},
        {"borderRadius", PD_DRIVEN_BORDER_RADIUS, PD_MOTION_OPACITY},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (pd_str_eq_c(name, table[i].name)) {
            memset(out, 0, sizeof *out);
            out->kind = table[i].kind;
            out->property = table[i].property;
            return true;
        }
    }
    return false;
}

/* Splits on '|' into at most `max` fields; returns the total field count. */
static size_t split_fields(pd_str value, pd_str *fields, size_t max) {
    size_t count = 0;
    pdx_split it = pdx_split_new(value, '|', 0);
    pd_str part;
    while (pdx_split_next(&it, &part)) {
        if (count < max) {
            fields[count] = part;
        }
        count++;
    }
    return count;
}

static void push_driver(pd_gesture_drag *drag, size_t *cap, pd_gesture_driver driver) {
    PD_VEC_PUSH(drag->drivers, drag->driver_len, *cap, driver);
}

bool pd_gesture_drag_parse(pd_str text, pd_gesture_drag *out) {
    memset(out, 0, sizeof *out);
    if (pdx_trim(text).len == 0) {
        return false;
    }
    pd_gesture_drag *drag = out;
    drag->horizontal = true;
    drag->snap_on_release = true;
    drag->snaps = pd_xmalloc(sizeof *drag->snaps);
    drag->snaps[0].percent = false;
    drag->snaps[0].value = 0.0f;
    drag->snap_len = 1;
    drag->settle.spring = true;
    drag->settle.spring_value = (pd_spring){260.0f, 22.0f, 1.0f, 0.0f};
    size_t settle_cap = 0, hold_cap = 0, driver_cap = 0;
    bool unbounded = false;
    pdx_split lines = pdx_split_new(text, '\n', ';');
    pd_str line;
    while (pdx_split_next(&lines, &line)) {
        pd_str key, value;
        if (!pdx_split_once(line, '=', &key, &value)) {
            continue;
        }
        key = pdx_trim(key);
        value = pdx_trim(value);
        float number = 0.0f;
        bool has = false;
        if (pd_str_eq_c(key, "axis")) {
            drag->horizontal = !pd_str_eq_c(value, "y");
        } else if (pd_str_eq_c(key, "min")) {
            parse_number(value, &drag->has_min, &drag->min);
        } else if (pd_str_eq_c(key, "max")) {
            parse_number(value, &drag->has_max, &drag->max);
        } else if (pd_str_eq_c(key, "rubber")) {
            parse_number(value, &has, &number);
            drag->rubber = pd_clampf(has ? number : 0.0f, 0.0f, 1.0f);
        } else if (pd_str_eq_c(key, "target")) {
            string_set(&drag->target, value);
        } else if (pd_str_eq_c(key, "touch")) {
            parse_number(value, &drag->has_touch, &drag->touch);
        } else if (pd_str_eq_c(key, "snapOnRelease")) {
            drag->snap_on_release = !pd_str_eq_c(value, "0");
        } else if (pd_str_eq_c(key, "snaps")) {
            size_t count;
            pd_gesture_length *snaps = lengths(value, &count);
            if (count > 0) {
                free(drag->snaps);
                drag->snaps = snaps;
                drag->snap_len = count > 16 ? 16 : count;
            } else {
                free(snaps);
            }
        } else if (pd_str_eq_c(key, "settle")) {
            pd_gesture_settle settle;
            if (settle_parse(value, &settle)) {
                drag->settle = settle;
            }
        } else if (pd_str_eq_c(key, "hold")) {
            drag->hold_len = 0;
            pdx_split it = pdx_split_new(value, ',', 0);
            pd_str part;
            while (pdx_split_next(&it, &part)) {
                uint64_t index;
                if (pd_parse_usize(pdx_trim(part), &index)) {
                    PD_VEC_PUSH(drag->holds, drag->hold_len, hold_cap, index);
                }
            }
        } else if (pd_str_eq_c(key, "threshold")) {
            parse_number(value, &has, &number);
            drag->threshold = pd_maxf(has ? number : 0.0f, 0.0f);
        } else if (pd_str_eq_c(key, "velocity")) {
            parse_number(value, &has, &number);
            drag->velocity = pd_maxf(has ? number : 0.0f, 0.0f);
        } else if (pd_str_eq_c(key, "group")) {
            string_set(&drag->group, value);
        } else if (pd_str_eq_c(key, "driveUnbounded")) {
            unbounded = pd_str_eq_c(value, "1");
        } else if ((pd_str_eq_c(key, "drive") || pd_str_eq_c(key, "driveRaw")) && drag->driver_len < 24) {
            pd_str fields[4];
            if (split_fields(value, fields, 4) != 4) {
                continue;
            }
            pd_gesture_driven driven;
            if (!property_name(fields[1], &driven)) {
                continue;
            }
            pd_gesture_driver driver;
            memset(&driver, 0, sizeof driver);
            driver.input = lengths(fields[2], &driver.input_len);
            driver.output = lengths(fields[3], &driver.output_len);
            if (driver.input_len >= 2 && driver.input_len == driver.output_len) {
                pd_string_push_str(&driver.reference, fields[0]);
                driver.driven = driven;
                driver.raw = pd_str_eq_c(key, "driveRaw");
                push_driver(drag, &driver_cap, driver);
            } else {
                driver_free(&driver);
            }
        } else if (pd_str_eq_c(key, "text") && drag->driver_len < 24) {
            pd_str fields[5];
            if (split_fields(value, fields, 5) != 5) {
                continue;
            }
            pd_gesture_driver driver;
            memset(&driver, 0, sizeof driver);
            driver.input = lengths(fields[3], &driver.input_len);
            driver.output = lengths(fields[4], &driver.output_len);
            if (driver.input_len >= 2 && driver.input_len == driver.output_len) {
                uint8_t format, decimals;
                if (!pdx_parse_u8(fields[1], &format)) {
                    format = 1;
                }
                if (!pdx_parse_u8(fields[2], &decimals)) {
                    decimals = 0;
                }
                pd_string_push_str(&driver.reference, fields[0]);
                driver.driven.kind = PD_DRIVEN_TEXT;
                driver.driven.property = PD_MOTION_OPACITY;
                driver.driven.format = format;
                driver.driven.decimals = decimals > 3 ? 3 : decimals;
                driver.raw = false;
                push_driver(drag, &driver_cap, driver);
            } else {
                driver_free(&driver);
            }
        } else if (!pd_str_eq_c(key, "drive") && !pd_str_eq_c(key, "driveRaw") && !pd_str_eq_c(key, "text")) {
            pd_str index_text;
            uint64_t index;
            pd_gesture_settle settle;
            if (pdx_strip_prefix(key, "settle.", &index_text) && pd_parse_usize(index_text, &index) &&
                settle_parse(value, &settle)) {
                pd_gesture_snap_settle entry = {(size_t)index, settle};
                PD_VEC_PUSH(drag->settles, drag->settle_len, settle_cap, entry);
            }
        }
    }
    if (unbounded) {
        for (size_t i = 0; i < drag->driver_len; i++) {
            drag->drivers[i].raw = true;
        }
    }
    return true;
}

static bool pd_string_eq(const pd_string *a, const pd_string *b) {
    return pd_str_eq(pd_string_view(a), pd_string_view(b));
}

static bool lengths_eq(const pd_gesture_length *a, size_t an, const pd_gesture_length *b, size_t bn) {
    if (an != bn) {
        return false;
    }
    for (size_t i = 0; i < an; i++) {
        if (!length_eq(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

static bool driver_eq(const pd_gesture_driver *a, const pd_gesture_driver *b) {
    if (!pd_string_eq(&a->reference, &b->reference) || a->driven.kind != b->driven.kind || a->raw != b->raw) {
        return false;
    }
    if (a->driven.kind == PD_DRIVEN_PROPERTY && a->driven.property != b->driven.property) {
        return false;
    }
    if (a->driven.kind == PD_DRIVEN_TEXT &&
        (a->driven.format != b->driven.format || a->driven.decimals != b->driven.decimals)) {
        return false;
    }
    return lengths_eq(a->input, a->input_len, b->input, b->input_len) &&
           lengths_eq(a->output, a->output_len, b->output, b->output_len);
}

bool pd_gesture_drag_eq(const pd_gesture_drag *a, const pd_gesture_drag *b) {
    if (a->horizontal != b->horizontal || a->has_min != b->has_min || (a->has_min && a->min != b->min) ||
        a->has_max != b->has_max || (a->has_max && a->max != b->max) || a->rubber != b->rubber ||
        !pd_string_eq(&a->target, &b->target) || a->has_touch != b->has_touch ||
        (a->has_touch && a->touch != b->touch) || a->snap_on_release != b->snap_on_release ||
        !lengths_eq(a->snaps, a->snap_len, b->snaps, b->snap_len) || !settle_eq(&a->settle, &b->settle) ||
        a->settle_len != b->settle_len || a->hold_len != b->hold_len || a->threshold != b->threshold ||
        a->velocity != b->velocity || !pd_string_eq(&a->group, &b->group) || a->driver_len != b->driver_len) {
        return false;
    }
    for (size_t i = 0; i < a->settle_len; i++) {
        if (a->settles[i].index != b->settles[i].index || !settle_eq(&a->settles[i].settle, &b->settles[i].settle)) {
            return false;
        }
    }
    for (size_t i = 0; i < a->hold_len; i++) {
        if (a->holds[i] != b->holds[i]) {
            return false;
        }
    }
    for (size_t i = 0; i < a->driver_len; i++) {
        if (!driver_eq(&a->drivers[i], &b->drivers[i])) {
            return false;
        }
    }
    return true;
}

float pd_gesture_drag_clamp(const pd_gesture_drag *drag, float raw) {
    float position = raw;
    if (drag->has_max && position > drag->max) {
        position = drag->max + (position - drag->max) * drag->rubber;
    }
    if (drag->has_min && position < drag->min) {
        position = drag->min + (position - drag->min) * drag->rubber;
    }
    return position;
}

pd_gesture_settle pd_gesture_drag_settle_for(const pd_gesture_drag *drag, size_t index) {
    for (size_t i = 0; i < drag->settle_len; i++) {
        if (drag->settles[i].index == index) {
            return drag->settles[i].settle;
        }
    }
    return drag->settle;
}

static float segment(const float *input, const float *output, size_t index, float value) {
    float span = input[index + 1] - input[index];
    if (fabsf(span) < FLT_EPSILON) {
        return output[index + 1];
    }
    return output[index] + (output[index + 1] - output[index]) * (value - input[index]) / span;
}

float pd_gesture_interpolate(const float *input, const float *output, size_t len, float value, bool extrapolate) {
    size_t last = len - 1;
    bool ascending = input[last] >= input[0];
    bool before = ascending ? value <= input[0] : value >= input[0];
    bool after = ascending ? value >= input[last] : value <= input[last];
    if (before) {
        return extrapolate ? segment(input, output, 0, value) : output[0];
    }
    if (after) {
        return extrapolate ? segment(input, output, last - 1, value) : output[last];
    }
    for (size_t index = 0; index < last; index++) {
        float low = ascending ? input[index] : input[index + 1];
        float high = ascending ? input[index + 1] : input[index];
        if (value >= low && value <= high) {
            return segment(input, output, index, value);
        }
    }
    return output[last];
}

bool pd_gesture_direction_ok(int64_t direction, float dx, float dy) {
    switch (direction) {
    case 2:
        return dx < 0.0f && fabsf(dx) >= fabsf(dy);
    case 3:
        return dx > 0.0f && fabsf(dx) >= fabsf(dy);
    case 4:
        return dy < 0.0f && fabsf(dy) >= fabsf(dx);
    case 5:
        return dy > 0.0f && fabsf(dy) >= fabsf(dx);
    case 6:
        return fabsf(dx) >= fabsf(dy);
    case 7:
        return fabsf(dy) >= fabsf(dx);
    default:
        return true;
    }
}

/* ---- poses ------------------------------------------------------------------------------- */

typedef struct pose {
    float x, y, scale;
    float rotation; /* degrees */
} pose;

static const pose POSE_IDENTITY = {0.0f, 0.0f, 1.0f, 0.0f};

static bool pose_eq(pose a, pose b) {
    return a.x == b.x && a.y == b.y && a.scale == b.scale && a.rotation == b.rotation;
}

static pose pose_lerp(pose from, pose to, float t) {
    pose p = {from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, from.scale + (to.scale - from.scale) * t,
              from.rotation + (to.rotation - from.rotation) * t};
    return p;
}

typedef struct native {
    float min_scale, max_scale, limit_x;
    bool reset_on_end, focal, bounds;
    float aspect;
} native;

typedef struct detector {
    kind kind;
    bool enabled;
    int64_t min_pointers;
    int64_t direction;
    float min_distance;
    uint64_t min_duration;
    bool has_drag;
    pd_gesture_drag drag;
    bool has_native;
    native native;
    /* drag state */
    float position;
    float raw;
    float start;
    size_t origin;
    bool threshold_reached;
    bool settling;
    int64_t settling_index;
    float settling_from, settling_to;
    int64_t snap_request;
    /* native transform state */
    pose pose;
    pose base;
    int64_t reset_key;
    bool returning;
    pose returning_from, returning_to;
    bool dirty;
} detector;

typedef struct active {
    pd_node_id id;
    pd_point start;
    uint64_t started_ms;
    pd_point last;
    uint64_t last_ms;
    pd_point velocity;
    bool recognised;
    bool has_pending;
    pdx_bytes pending;
} active;

typedef struct continuous {
    pd_node_id id;
    pd_point position;
    float value;
} continuous;

struct pd_gestures {
    pd_idmap detectors; /* detector * */
    bool has_active;
    active active;
    bool has_pinch;
    continuous pinch;
    bool has_rotation;
    continuous rotation;
    bool dirty;
};

typedef struct sample {
    kind kind;
    int64_t state;
    pd_point local, page, translation, velocity;
    float scale, rotation;
    int64_t snap_index;
    bool threshold;
    bool has_native;
    pose native;
} sample;

static pdx_bytes payload(const sample *s, uint64_t timestamp) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_integer(&map, "type", (int64_t)s->kind);
    pd_wiremap_insert_integer(&map, "state", s->state);
    pd_wiremap_insert_float(&map, "x", (double)s->local.x);
    pd_wiremap_insert_float(&map, "y", (double)s->local.y);
    pd_wiremap_insert_float(&map, "pageX", (double)s->page.x);
    pd_wiremap_insert_float(&map, "pageY", (double)s->page.y);
    pd_wiremap_insert_float(&map, "translationX", (double)s->translation.x);
    pd_wiremap_insert_float(&map, "translationY", (double)s->translation.y);
    pd_wiremap_insert_float(&map, "velocityX", (double)s->velocity.x);
    pd_wiremap_insert_float(&map, "velocityY", (double)s->velocity.y);
    pd_wiremap_insert_float(&map, "scale", (double)s->scale);
    pd_wiremap_insert_float(&map, "rotation", (double)s->rotation);
    pd_wiremap_insert_integer(&map, "pointerCount", 1);
    pd_wiremap_insert_integer(&map, "timestamp", timestamp > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)timestamp);
    pd_wiremap_insert_integer(&map, "snapIndex", s->snap_index);
    pd_wiremap_insert_boolean(&map, "thresholdReached", s->threshold);
    if (s->has_native) {
        pd_wiremap_insert_float(&map, "nativeScale", (double)s->native.scale);
        pd_wiremap_insert_float(&map, "nativeTranslationX", (double)s->native.x);
        pd_wiremap_insert_float(&map, "nativeTranslationY", (double)s->native.y);
    }
    return pdx_encode(&map);
}

static void emit_if(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t event, pdx_bytes bytes) {
    pd_ctx_emit_if(ctx, node, marker, event, bytes.ptr, bytes.len);
    pdx_bytes_free(&bytes);
}

/* ---- lifecycle --------------------------------------------------------------------------- */

static detector *detector_get(const pd_gestures *self, pd_node_id id) {
    detector **slot = pd_idmap_get(&self->detectors, id);
    return slot ? *slot : NULL;
}

static void detector_destroy(detector *d) {
    if (d->has_drag) {
        pd_gesture_drag_free(&d->drag);
    }
    free(d);
}

static void detector_remove(pd_gestures *self, pd_node_id id) {
    detector *old;
    if (pd_idmap_remove(&self->detectors, id, &old)) {
        detector_destroy(old);
    }
}

pd_gestures *pd_gestures_new(void) {
    pd_gestures *self = pd_xcalloc(1, sizeof *self);
    pd_idmap_init(&self->detectors, sizeof(detector *));
    return self;
}

void pd_gestures_free(pd_gestures *self) {
    if (!self) {
        return;
    }
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->detectors, &position, &key, &value)) {
        detector_destroy(*(detector **)value);
    }
    pd_idmap_free(&self->detectors);
    pdx_bytes_free(&self->active.pending);
    free(self);
}

static void clear_active(pd_gestures *self) {
    self->has_active = false;
    self->active.has_pending = false;
    pdx_bytes_free(&self->active.pending);
}

static void track(pd_gestures *self, pd_node_id id) {
    detector *d = pd_xcalloc(1, sizeof *d);
    d->kind = KIND_TAP;
    d->enabled = false;
    d->min_pointers = 1;
    d->direction = 1;
    d->min_distance = TAP_SLOP;
    d->snap_request = -1;
    d->pose = POSE_IDENTITY;
    d->base = POSE_IDENTITY;
    d->dirty = true;
    detector *old;
    if (pd_idmap_insert(&self->detectors, id, &d, &old)) {
        detector_destroy(old);
    }
    self->dirty = true;
}

void pd_gestures_on_change(pd_gestures *self, pd_ctx *ctx, const pd_change *change) {
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (pdx_node_handles(ctx->scene, id, PD_KEY_GESTURE_TYPE)) {
            track(self, id);
        }
        return;
    case PD_CHANGE_UPDATED: {
        detector *d = detector_get(self, id);
        if (change->key == PD_KEY_GESTURE_TYPE && !d) {
            track(self, id);
        } else if (d) {
            d->dirty = true;
            self->dirty = true;
        }
        return;
    }
    case PD_CHANGE_REMOVED:
        detector_remove(self, id);
        if (self->has_active && self->active.id == id) {
            clear_active(self);
        }
        if (self->has_pinch && self->pinch.id == id) {
            self->has_pinch = false;
        }
        if (self->has_rotation && self->rotation.id == id) {
            self->has_rotation = false;
        }
        return;
    default:
        return;
    }
}

static void sync(pd_gestures *self, pd_ctx *ctx, pd_node_id id);

void pd_gestures_after_commit(pd_gestures *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    pd_id_vec dirty = {NULL, 0, 0};
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&self->detectors, &position, &id, &value)) {
        if ((*(detector **)value)->dirty) {
            pdx_ids_push(&dirty, id);
        }
    }
    for (size_t i = 0; i < dirty.len; i++) {
        sync(self, ctx, dirty.items[i]);
    }
    pdx_ids_free(&dirty);
}

static pd_node_id surface_of(const pd_gestures *self, const pd_ctx *ctx, pd_node_id id);
static void return_pose(pd_gestures *self, pd_ctx *ctx, pd_node_id surface, pose rest);
static void settle_to(pd_gestures *self, pd_ctx *ctx, pd_node_id id, size_t index, float velocity);
static void write_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id);

/* Reads the detector's properties. */
static void sync(pd_gestures *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t wire;
    kind k;
    if (!pd_props_integer(props, PD_KEY_GESTURE_TYPE, &wire) || !kind_from_wire(wire, &k)) {
        detector_remove(self, id);
        return;
    }
    pd_gesture_drag drag;
    bool has_drag = k == KIND_PAN && pd_gesture_drag_parse(pd_props_text_or_empty(props, PD_KEY_GESTURE_DRAG), &drag);
    bool has_native = pd_props_flag_or(props, PD_KEY_GESTURE_NATIVE_TRANSFORM, false) && !has_drag;
    native n;
    memset(&n, 0, sizeof n);
    if (has_native) {
        n.min_scale = pd_maxf(pd_props_number_or(props, PD_KEY_GESTURE_NATIVE_MIN_SCALE, 1.0f), 0.01f);
        n.max_scale = pd_maxf(pd_props_number_or(props, PD_KEY_GESTURE_NATIVE_MAX_SCALE, 4.0f), n.min_scale);
        n.limit_x = pd_maxf(pd_props_number_or(props, PD_KEY_GESTURE_NATIVE_TRANSLATION_LIMIT_X, 0.0f), 0.0f);
        n.reset_on_end = pd_props_flag_or(props, PD_KEY_GESTURE_NATIVE_RESET_ON_END, false);
        n.focal = pd_props_flag_or(props, PD_KEY_GESTURE_NATIVE_FOCAL_ZOOM, false);
        n.bounds = pd_props_flag_or(props, PD_KEY_GESTURE_NATIVE_BOUNDS, false);
        n.aspect = pd_maxf(pd_props_number_or(props, PD_KEY_GESTURE_NATIVE_CONTENT_ASPECT, 0.0f), 0.0f);
    }
    float default_distance = k == KIND_SWIPE ? 48.0f : k == KIND_PAN ? 8.0f : TAP_SLOP;
    bool enabled = pd_props_flag_or(props, PD_KEY_GESTURE_ENABLED, true);
    int64_t min_pointers = pd_props_integer_or(props, PD_KEY_GESTURE_MIN_POINTERS, 1);
    int64_t direction = pd_props_integer_or(props, PD_KEY_GESTURE_DIRECTION, 1);
    float min_distance;
    if (!pd_props_number(props, PD_KEY_GESTURE_MIN_DISTANCE, &min_distance)) {
        min_distance = default_distance;
    }
    min_distance = pd_maxf(min_distance, 0.0f);
    uint64_t min_duration = (uint64_t)pdx_clamp_i64(
        pd_props_integer_or(props, PD_KEY_GESTURE_MIN_DURATION_MS, k == KIND_LONG_PRESS ? 500 : 0), 0, 60000);
    int64_t snap_request;
    if (!pd_props_integer(props, PD_KEY_GESTURE_DRAG_SNAP_INDEX, &snap_request)) {
        snap_request = -1;
    }
    int64_t reset_key = pd_props_integer_or(props, PD_KEY_GESTURE_NATIVE_RESET_KEY, 0);
    detector *d = detector_get(self, id);
    if (!d) {
        if (has_drag) {
            pd_gesture_drag_free(&drag);
        }
        return;
    }
    d->dirty = false;
    d->kind = k;
    d->enabled = enabled;
    d->min_pointers = min_pointers;
    d->direction = direction;
    d->min_distance = min_distance;
    d->min_duration = min_duration;
    bool drag_changed = d->has_drag != has_drag || (has_drag && !pd_gesture_drag_eq(&d->drag, &drag));
    if (d->has_drag) {
        pd_gesture_drag_free(&d->drag);
    }
    d->has_drag = has_drag;
    if (has_drag) {
        d->drag = drag;
    }
    d->has_native = has_native;
    d->native = n;
    if (d->reset_key != reset_key) {
        d->reset_key = reset_key;
        pd_node_id surface = surface_of(self, ctx, id);
        detector *owner = detector_get(self, surface);
        if (owner && !pose_eq(owner->pose, POSE_IDENTITY)) {
            return_pose(self, ctx, surface, POSE_IDENTITY);
        }
    }
    d = detector_get(self, id);
    if (!d) {
        return;
    }
    if (d->snap_request != snap_request) {
        d->snap_request = snap_request;
        if (snap_request >= 0 && d->has_drag) {
            settle_to(self, ctx, id, (size_t)(snap_request % 64), 0.0f);
            return;
        }
    }
    d = detector_get(self, id);
    if (drag_changed && d && d->has_drag) {
        /* A new contract keeps the target where it is and refreshes the drivers. */
        write_drag(self, ctx, id);
    }
}

/* ---- pointer gestures --------------------------------------------------------------------- */

typedef bool (*accepts_fn)(const detector *d);

static bool accepts_pointer(const detector *d) {
    return d->kind != KIND_PINCH && d->kind != KIND_ROTATION && d->min_pointers <= 1;
}
static bool accepts_pinch(const detector *d) { return d->kind == KIND_PINCH; }
static bool accepts_rotation(const detector *d) { return d->kind == KIND_ROTATION; }

static bool detector_at(const pd_gestures *self, const pd_ctx *ctx, pd_point position, accepts_fn accepts,
                        pd_node_id *out) {
    pd_node_id current;
    if (!pd_scene_hit_test(ctx->scene, position, &current)) {
        return false;
    }
    for (;;) {
        const detector *d = detector_get(self, current);
        if (d && d->enabled && accepts(d)) {
            *out = current;
            return true;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
        if (!node || node->parent == 0) {
            return false;
        }
        current = node->parent;
    }
}

static bool native_pose(const pd_gestures *self, const pd_ctx *ctx, pd_node_id id, pose *out);

static sample make_sample(const pd_gestures *self, const pd_ctx *ctx, const active *a, int64_t state,
                          pd_point position) {
    pd_point origin = pd_scene_window_origin(ctx->scene, a->id);
    const detector *d = detector_get(self, a->id);
    sample s;
    memset(&s, 0, sizeof s);
    s.kind = d ? d->kind : KIND_PAN;
    s.state = state;
    s.local = pd_point_new(position.x - origin.x, position.y - origin.y);
    s.page = position;
    s.translation = pd_point_new(position.x - a->start.x, position.y - a->start.y);
    s.velocity = a->velocity;
    s.scale = 1.0f;
    s.rotation = 0.0f;
    s.snap_index = -1;
    s.threshold = false;
    s.has_native = native_pose(self, ctx, a->id, &s.native);
    return s;
}

static void begin_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point local);
static void update_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point translation, pd_point local);
static int64_t release_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float velocity, bool cancelled);
static void begin_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id);
static void pan_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point delta);
static void zoom_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float scale, pd_point focal);
static void rotate_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float radians);
static void release_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id);

/* The gesture recognised: `Begin`, and the drag or transform starts. */
static void begin(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point position) {
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_GESTURE_HOLD, 0));
    pd_point origin = pd_scene_window_origin(ctx->scene, id);
    pd_point local = pd_point_new(position.x - origin.x, position.y - origin.y);
    begin_drag(self, ctx, id, local);
    begin_native(self, ctx, id);
    if (self->has_active) {
        /* `self.active.take()`: the sample sees no gesture in progress. */
        self->has_active = false;
        sample s = make_sample(self, ctx, &self->active, 1, position);
        emit_if(ctx, id, PD_KEY_ON_GESTURE_BEGIN, PD_EVENT_GESTURE_BEGIN, payload(&s, ctx->now_ms));
        self->has_active = true;
        self->active.recognised = true;
    }
}

static pd_gesture_outcome on_move(pd_gestures *self, pd_ctx *ctx, pd_point position) {
    if (!self->has_active) {
        return PD_GESTURE_IGNORED;
    }
    active *a = &self->active;
    uint64_t elapsed = ctx->now_ms > a->last_ms ? ctx->now_ms - a->last_ms : 0;
    if (elapsed > 0) {
        /* Smoothed, in logical units per second. */
        float e = (float)elapsed;
        pd_point instant = pd_point_new((position.x - a->last.x) * 1000.0f / e, (position.y - a->last.y) * 1000.0f / e);
        a->velocity = pd_point_new(a->velocity.x * 0.4f + instant.x * 0.6f, a->velocity.y * 0.4f + instant.y * 0.6f);
        a->last_ms = ctx->now_ms;
    }
    pd_point previous = a->last;
    a->last = position;
    pd_node_id id = a->id;
    float dx = position.x - a->start.x, dy = position.y - a->start.y;
    uint64_t held = ctx->now_ms > a->started_ms ? ctx->now_ms - a->started_ms : 0;
    bool recognised = a->recognised;
    const detector *d = detector_get(self, id);
    if (!d) {
        return PD_GESTURE_IGNORED;
    }
    if (!recognised) {
        switch (d->kind) {
        case KIND_PAN:
            if (held < d->min_duration || hypotf(dx, dy) < d->min_distance ||
                !pd_gesture_direction_ok(d->direction, dx, dy)) {
                return PD_GESTURE_IGNORED;
            }
            break;
        case KIND_LONG_PRESS:
            /* Moving away before the hold completes gives the press up. */
            if (hypotf(dx, dy) > TAP_SLOP) {
                pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_GESTURE_HOLD, 0));
                clear_active(self);
            }
            return PD_GESTURE_IGNORED;
        default:
            return PD_GESTURE_IGNORED;
        }
        begin(self, ctx, id, position);
        return PD_GESTURE_RECOGNISED;
    }
    /* Recognised: the target follows. */
    pd_point origin = pd_scene_window_origin(ctx->scene, id);
    pd_point local = pd_point_new(position.x - origin.x, position.y - origin.y);
    update_drag(self, ctx, id, pd_point_new(dx, dy), local);
    pan_native(self, ctx, id, pd_point_new(position.x - previous.x, position.y - previous.y));
    if (self->has_active) {
        self->has_active = false;
        sample s = make_sample(self, ctx, &self->active, 2, position);
        pdx_bytes bytes = payload(&s, ctx->now_ms);
        pdx_bytes_free(&self->active.pending);
        self->active.pending = bytes;
        self->active.has_pending = true;
        self->has_active = true;
    }
    return PD_GESTURE_CONSUMED;
}

static pd_gesture_outcome on_up(pd_gestures *self, pd_ctx *ctx, pd_point position) {
    if (!self->has_active) {
        return PD_GESTURE_IGNORED;
    }
    active a = self->active;
    self->has_active = false;
    self->active.has_pending = false;
    self->active.pending.ptr = NULL;
    self->active.pending.len = 0;
    pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_GESTURE_HOLD, 0));
    pd_node_id id = a.id;
    const detector *d = detector_get(self, id);
    if (!d) {
        pdx_bytes_free(&a.pending);
        return PD_GESTURE_IGNORED;
    }
    float dx = position.x - a.start.x, dy = position.y - a.start.y;
    uint64_t held = ctx->now_ms > a.started_ms ? ctx->now_ms - a.started_ms : 0;
    if (!a.recognised) {
        /* Discrete gestures are decided on release. */
        bool recognised = false;
        if (d->kind == KIND_TAP) {
            recognised = held >= d->min_duration && hypotf(dx, dy) <= pd_maxf(d->min_distance, TAP_SLOP) &&
                         pd_gesture_direction_ok(d->direction, dx, dy);
        } else if (d->kind == KIND_SWIPE) {
            recognised = hypotf(dx, dy) >= d->min_distance && pd_gesture_direction_ok(d->direction, dx, dy);
        }
        if (recognised) {
            sample s = make_sample(self, ctx, &a, 1, position);
            emit_if(ctx, id, PD_KEY_ON_GESTURE_BEGIN, PD_EVENT_GESTURE_BEGIN, payload(&s, ctx->now_ms));
            s.state = 3;
            emit_if(ctx, id, PD_KEY_ON_GESTURE_END, PD_EVENT_GESTURE_END, payload(&s, ctx->now_ms));
        }
        pdx_bytes_free(&a.pending);
        return PD_GESTURE_IGNORED;
    }
    if (a.has_pending) {
        emit_if(ctx, id, PD_KEY_ON_GESTURE_UPDATE, PD_EVENT_GESTURE_UPDATE, a.pending);
        a.pending.ptr = NULL;
        a.has_pending = false;
    }
    pdx_bytes_free(&a.pending);
    float axis_velocity = d->has_drag && d->drag.horizontal ? a.velocity.x : a.velocity.y;
    int64_t snap_index = release_drag(self, ctx, id, axis_velocity, false);
    release_native(self, ctx, id);
    sample s = make_sample(self, ctx, &a, 3, position);
    s.snap_index = snap_index;
    d = detector_get(self, id);
    s.threshold = d && d->threshold_reached;
    emit_if(ctx, id, PD_KEY_ON_GESTURE_END, PD_EVENT_GESTURE_END, payload(&s, ctx->now_ms));
    return PD_GESTURE_CONSUMED;
}

pd_gesture_outcome pd_gestures_on_pointer(pd_gestures *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    pd_point position = pd_point_new(pointer->position.x, pointer->position.y);
    switch (pointer->phase) {
    case PAM_DESKTOP_POINTER_DOWN: {
        if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY) {
            return PD_GESTURE_IGNORED;
        }
        /* A mouse is one pointer: detectors that need more never start. */
        pd_node_id id;
        bool found = detector_at(self, ctx, position, accepts_pointer, &id);
        clear_active(self);
        if (found) {
            active a;
            memset(&a, 0, sizeof a);
            a.id = id;
            a.start = position;
            a.started_ms = ctx->now_ms;
            a.last = position;
            a.last_ms = ctx->now_ms;
            a.velocity = PD_POINT_ZERO;
            self->active = a;
            self->has_active = true;
            const detector *d = detector_get(self, id);
            if (d && d->kind == KIND_LONG_PRESS) {
                uint64_t hold = d->min_duration > 1 ? d->min_duration : 1;
                pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_GESTURE_HOLD, 0), ctx->now_ms + hold);
            }
        }
        return PD_GESTURE_IGNORED;
    }
    case PAM_DESKTOP_POINTER_MOVE:
        return on_move(self, ctx, position);
    case PAM_DESKTOP_POINTER_UP:
        if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY) {
            return PD_GESTURE_IGNORED;
        }
        return on_up(self, ctx, position);
    case PAM_DESKTOP_POINTER_CANCEL: {
        if (!self->has_active) {
            return PD_GESTURE_IGNORED;
        }
        active a = self->active;
        self->has_active = false;
        self->active.has_pending = false;
        self->active.pending.ptr = NULL;
        self->active.pending.len = 0;
        pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_GESTURE_HOLD, 0));
        if (!a.recognised) {
            pdx_bytes_free(&a.pending);
            return PD_GESTURE_IGNORED;
        }
        sample s = make_sample(self, ctx, &a, 4, a.last);
        emit_if(ctx, a.id, PD_KEY_ON_GESTURE_CANCEL, PD_EVENT_GESTURE_CANCEL, payload(&s, ctx->now_ms));
        pdx_bytes_free(&a.pending);
        release_drag(self, ctx, a.id, 0.0f, true);
        release_native(self, ctx, a.id);
        return PD_GESTURE_CONSUMED;
    }
    default:
        return PD_GESTURE_IGNORED;
    }
}

bool pd_gestures_on_hold(pd_gestures *self, pd_ctx *ctx) {
    if (!self->has_active) {
        return false;
    }
    const detector *d = detector_get(self, self->active.id);
    if (self->active.recognised || !d || d->kind != KIND_LONG_PRESS) {
        return false;
    }
    begin(self, ctx, self->active.id, self->active.last);
    return true;
}

void pd_gestures_flush(pd_gestures *self, pd_ctx *ctx) {
    if (self->has_active && self->active.has_pending) {
        pdx_bytes bytes = self->active.pending;
        self->active.pending.ptr = NULL;
        self->active.pending.len = 0;
        self->active.has_pending = false;
        emit_if(ctx, self->active.id, PD_KEY_ON_GESTURE_UPDATE, PD_EVENT_GESTURE_UPDATE, bytes);
    }
}

/* ---- trackpad gestures ---------------------------------------------------------------------- */

static sample continuous_sample(const pd_gestures *self, const pd_ctx *ctx, pd_node_id id, kind k, int64_t state,
                                pd_point position, float scale, float rotation) {
    pd_point origin = pd_scene_window_origin(ctx->scene, id);
    sample s;
    memset(&s, 0, sizeof s);
    s.kind = k;
    s.state = state;
    s.local = pd_point_new(position.x - origin.x, position.y - origin.y);
    s.page = position;
    s.translation = PD_POINT_ZERO;
    s.velocity = PD_POINT_ZERO;
    s.scale = scale;
    s.rotation = rotation;
    s.snap_index = -1;
    s.threshold = false;
    s.has_native = native_pose(self, ctx, id, &s.native);
    return s;
}

void pd_gestures_on_magnify(pd_gestures *self, pd_ctx *ctx, pd_point position, pam_desktop_gesture_phase phase,
                            float scale) {
    if (!(isfinite(scale) && scale > 0.0f)) {
        scale = 1.0f;
    }
    switch (phase) {
    case PAM_DESKTOP_GESTURE_BEGIN: {
        pd_node_id id;
        if (!detector_at(self, ctx, position, accepts_pinch, &id)) {
            return;
        }
        begin_native(self, ctx, id);
        continuous c = {id, position, 1.0f};
        self->pinch = c;
        self->has_pinch = true;
        sample s = continuous_sample(self, ctx, id, KIND_PINCH, 1, position, 1.0f, 0.0f);
        emit_if(ctx, id, PD_KEY_ON_GESTURE_BEGIN, PD_EVENT_GESTURE_BEGIN, payload(&s, ctx->now_ms));
        return;
    }
    case PAM_DESKTOP_GESTURE_UPDATE: {
        if (!self->has_pinch) {
            return;
        }
        self->pinch.value = scale;
        self->pinch.position = position;
        pd_node_id id = self->pinch.id;
        zoom_native(self, ctx, id, scale, position);
        sample s = continuous_sample(self, ctx, id, KIND_PINCH, 2, position, scale, 0.0f);
        emit_if(ctx, id, PD_KEY_ON_GESTURE_UPDATE, PD_EVENT_GESTURE_UPDATE, payload(&s, ctx->now_ms));
        return;
    }
    case PAM_DESKTOP_GESTURE_END:
    case PAM_DESKTOP_GESTURE_CANCEL: {
        if (!self->has_pinch) {
            return;
        }
        continuous pinch = self->pinch;
        self->has_pinch = false;
        release_native(self, ctx, pinch.id);
        bool cancelled = phase == PAM_DESKTOP_GESTURE_CANCEL;
        sample s = continuous_sample(self, ctx, pinch.id, KIND_PINCH, cancelled ? 4 : 3, pinch.position, pinch.value,
                                     0.0f);
        emit_if(ctx, pinch.id, cancelled ? PD_KEY_ON_GESTURE_CANCEL : PD_KEY_ON_GESTURE_END,
                cancelled ? PD_EVENT_GESTURE_CANCEL : PD_EVENT_GESTURE_END, payload(&s, ctx->now_ms));
        return;
    }
    }
}

bool pd_gestures_on_wheel_zoom(pd_gestures *self, pd_ctx *ctx, pd_point position, float delta_y) {
    float factor = expf(-delta_y * 0.0025f);
    if (!self->has_pinch) {
        pd_gestures_on_magnify(self, ctx, position, PAM_DESKTOP_GESTURE_BEGIN, 1.0f);
    }
    if (!self->has_pinch) {
        return false;
    }
    float current = self->pinch.value;
    pd_gestures_on_magnify(self, ctx, position, PAM_DESKTOP_GESTURE_UPDATE, current * factor);
    pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_GESTURE_IDLE, 0), ctx->now_ms + WHEEL_IDLE_MS);
    return true;
}

void pd_gestures_on_idle(pd_gestures *self, pd_ctx *ctx) {
    if (self->has_pinch) {
        pd_gestures_on_magnify(self, ctx, self->pinch.position, PAM_DESKTOP_GESTURE_END, 1.0f);
    }
}

void pd_gestures_on_rotate(pd_gestures *self, pd_ctx *ctx, pd_point position, pam_desktop_gesture_phase phase,
                           float radians) {
    if (!isfinite(radians)) {
        radians = 0.0f;
    }
    switch (phase) {
    case PAM_DESKTOP_GESTURE_BEGIN: {
        pd_node_id id;
        if (!detector_at(self, ctx, position, accepts_rotation, &id)) {
            return;
        }
        begin_native(self, ctx, id);
        continuous c = {id, position, 0.0f};
        self->rotation = c;
        self->has_rotation = true;
        sample s = continuous_sample(self, ctx, id, KIND_ROTATION, 1, position, 1.0f, 0.0f);
        emit_if(ctx, id, PD_KEY_ON_GESTURE_BEGIN, PD_EVENT_GESTURE_BEGIN, payload(&s, ctx->now_ms));
        return;
    }
    case PAM_DESKTOP_GESTURE_UPDATE: {
        if (!self->has_rotation) {
            return;
        }
        self->rotation.value = radians;
        self->rotation.position = position;
        pd_node_id id = self->rotation.id;
        rotate_native(self, ctx, id, radians);
        sample s = continuous_sample(self, ctx, id, KIND_ROTATION, 2, position, 1.0f, radians);
        emit_if(ctx, id, PD_KEY_ON_GESTURE_UPDATE, PD_EVENT_GESTURE_UPDATE, payload(&s, ctx->now_ms));
        return;
    }
    case PAM_DESKTOP_GESTURE_END:
    case PAM_DESKTOP_GESTURE_CANCEL: {
        if (!self->has_rotation) {
            return;
        }
        continuous rotation = self->rotation;
        self->has_rotation = false;
        release_native(self, ctx, rotation.id);
        bool cancelled = phase == PAM_DESKTOP_GESTURE_CANCEL;
        sample s = continuous_sample(self, ctx, rotation.id, KIND_ROTATION, cancelled ? 4 : 3, rotation.position, 1.0f,
                                     rotation.value);
        emit_if(ctx, rotation.id, cancelled ? PD_KEY_ON_GESTURE_CANCEL : PD_KEY_ON_GESTURE_END,
                cancelled ? PD_EVENT_GESTURE_CANCEL : PD_EVENT_GESTURE_END, payload(&s, ctx->now_ms));
        return;
    }
    }
}

/* ---- drag ------------------------------------------------------------------------------------- */

/* The node a drag moves: the `target` reference, or the detector's first child. */
static bool drag_target(const pd_ctx *ctx, pd_node_id id, const pd_string *reference, pd_node_id *out) {
    if (reference->len == 0) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node || node->children.len == 0) {
            return false;
        }
        *out = node->children.items[0];
        return true;
    }
    return pd_scene_find_native_ref(ctx->scene, id, pd_string_view(reference), out);
}

static float extent_of(const pd_ctx *ctx, bool has_target, pd_node_id target, bool horizontal) {
    const pd_scene_node *node = has_target ? pd_scene_node_get(ctx->scene, target) : NULL;
    if (!node) {
        return 0.0f;
    }
    return horizontal ? node->frame.width : node->frame.height;
}

/* malloc'd, `drag->snap_len` entries (at least one). */
static float *snaps_of(const pd_ctx *ctx, pd_node_id id, const pd_gesture_drag *drag) {
    pd_node_id target;
    bool has_target = drag_target(ctx, id, &drag->target, &target);
    float extent = extent_of(ctx, has_target, target, drag->horizontal);
    float *snaps = pd_xmalloc(sizeof *snaps * (drag->snap_len ? drag->snap_len : 1));
    for (size_t i = 0; i < drag->snap_len; i++) {
        snaps[i] = length_resolve(drag->snaps[i], extent);
    }
    return snaps;
}

static void begin_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point local) {
    detector *d = detector_get(self, id);
    if (!d || !d->has_drag) {
        return;
    }
    const pd_gesture_drag *drag = &d->drag;
    float position;
    if (!pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_GESTURE, id, 0), ctx->now_ms, &position)) {
        position = d->position;
    }
    float *snaps = snaps_of(ctx, id, drag);
    float start = drag->has_touch ? (drag->horizontal ? local.x : local.y) - drag->touch : position;
    size_t origin = 0;
    for (size_t i = 1; i < drag->snap_len; i++) {
        /* `min_by` keeps the first of equal minima. */
        if (pd_f32_total_cmp(fabsf(snaps[i] - start), fabsf(snaps[origin] - start)) < 0) {
            origin = i;
        }
    }
    free(snaps);
    d->settling = false;
    d->start = start;
    d->position = position;
    d->origin = origin;
    d->threshold_reached = false;
    /* Only one member of a group rests away from its first snap. */
    if (drag->group.len > 0) {
        pd_id_vec others = {NULL, 0, 0};
        size_t cursor = 0;
        uint64_t other;
        void *value;
        while (pd_idmap_next(&self->detectors, &cursor, &other, &value)) {
            const detector *od = *(detector **)value;
            if (other != id && od->has_drag && pd_str_eq(pd_string_view(&od->drag.group), pd_string_view(&drag->group)) &&
                od->position != 0.0f) {
                pdx_ids_push(&others, other);
            }
        }
        for (size_t i = 0; i < others.len; i++) {
            settle_to(self, ctx, others.items[i], 0, 0.0f);
        }
        pdx_ids_free(&others);
    }
}

static void update_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point translation, pd_point local) {
    detector *d = detector_get(self, id);
    if (!d || !d->has_drag) {
        return;
    }
    const pd_gesture_drag *drag = &d->drag;
    float delta = drag->horizontal ? translation.x : translation.y;
    float raw = drag->has_touch ? (drag->horizontal ? local.x : local.y) - drag->touch : d->start + delta;
    d->raw = raw;
    d->position = pd_gesture_drag_clamp(drag, raw);
    if (drag->threshold > 0.0f) {
        float *snaps = snaps_of(ctx, id, drag);
        float snap = d->origin < drag->snap_len ? snaps[d->origin] : 0.0f;
        free(snaps);
        d->threshold_reached = fabsf(d->position - snap) >= drag->threshold;
    }
    write_drag(self, ctx, id);
}

static void emit_settle(pd_ctx *ctx, pd_node_id id, int64_t index, float position) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_integer(&map, "snapIndex", index);
    pd_wiremap_insert_float(&map, "position", (double)position);
    pdx_emit_map_if(ctx, id, PD_KEY_ON_GESTURE_SETTLE, PD_EVENT_GESTURE_SETTLE, &map);
}

/* Decides where a released drag rests and starts the settle animation.
 * Returns the snap index reported by `End` (-1 for a free drag). */
static int64_t release_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float velocity, bool cancelled) {
    detector *d = detector_get(self, id);
    if (!d || !d->has_drag) {
        return -1;
    }
    const pd_gesture_drag *drag = &d->drag;
    float position = d->position;
    size_t origin = d->origin;
    if (!drag->snap_on_release) {
        emit_settle(ctx, id, -1, position);
        return -1;
    }
    float *snaps = snaps_of(ctx, id, drag);
    float origin_snap = origin < drag->snap_len ? snaps[origin] : 0.0f;
    float displacement = position - origin_snap;
    bool fast = drag->velocity > 0.0f && fabsf(velocity) >= drag->velocity &&
                (displacement == 0.0f || pdx_signum(velocity) == pdx_signum(displacement));
    bool far = drag->threshold > 0.0f && fabsf(displacement) >= drag->threshold;
    size_t index = origin;
    if (!(cancelled || !(fast || far))) {
        /* The nearest snap strictly beyond the origin in the direction of travel. */
        float direction = fast ? pdx_signum(velocity) : pdx_signum(displacement);
        bool found = false;
        for (size_t i = 0; i < drag->snap_len; i++) {
            if (!((snaps[i] - origin_snap) * direction > 0.0f)) {
                continue;
            }
            if (!found || pd_f32_total_cmp(fabsf(snaps[i] - origin_snap), fabsf(snaps[index] - origin_snap)) < 0) {
                index = i;
                found = true;
            }
        }
        if (!found) {
            index = origin;
        }
    }
    free(snaps);
    for (size_t i = 0; i < drag->hold_len; i++) {
        if (drag->holds[i] == (uint64_t)index) {
            /* Stay where the pointer let go; the application takes over. */
            emit_settle(ctx, id, (int64_t)index, position);
            return (int64_t)index;
        }
    }
    settle_to(self, ctx, id, index, velocity);
    return (int64_t)index;
}

/* Animates the drag target to a snap point. */
static void settle_to(pd_gestures *self, pd_ctx *ctx, pd_node_id id, size_t index, float velocity) {
    detector *d = detector_get(self, id);
    if (!d || !d->has_drag) {
        return;
    }
    const pd_gesture_drag *drag = &d->drag;
    if (index >= drag->snap_len) {
        return;
    }
    float *snaps = snaps_of(ctx, id, drag);
    float target = snaps[index];
    free(snaps);
    float from;
    if (!pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_GESTURE, id, 0), ctx->now_ms, &from)) {
        from = d->position;
    }
    d->settling = true;
    d->settling_index = (int64_t)index;
    d->settling_from = from;
    d->settling_to = target;
    if (ctx->reduced_motion || fabsf(from - target) < 0.01f) {
        pd_gestures_on_sample(self, ctx, id, target, true);
        return;
    }
    pd_gesture_settle settle = pd_gesture_drag_settle_for(drag, index);
    pd_curve curve;
    if (settle.spring) {
        pd_spring spring = settle.spring_value;
        spring.velocity = velocity;
        curve = pd_curve_spring(spring, from, target);
    } else {
        curve = pd_curve_timing(settle.duration > 1 ? settle.duration : 1, settle.easing);
    }
    pd_animator_start(ctx->animator, pd_owner_make(PD_OWNER_GESTURE, id, 0), from, target, curve, 0, ctx->now_ms);
}

void pd_gestures_on_sample(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float value, bool finished) {
    detector *d = detector_get(self, id);
    if (!d) {
        return;
    }
    d->position = value;
    d->raw = value;
    bool settled = false;
    int64_t index = 0;
    float target = 0.0f;
    if (finished && d->settling) {
        settled = true;
        index = d->settling_index;
        target = d->settling_to;
        d->settling = false;
    }
    write_drag(self, ctx, id);
    if (settled) {
        emit_settle(ctx, id, index, target);
    }
}

static void set_motion(pd_ctx *ctx, pd_node_id id, pd_motion_property property, bool has, float value) {
    pd_motion_values values = pd_scene_motion(ctx->scene, id);
    pd_motion_values_set(&values, property, has, value);
    pd_scene_set_motion(ctx->scene, id, values);
}

/* Writes the drag position to the target and runs the drivers. */
static void write_drag(pd_gestures *self, pd_ctx *ctx, pd_node_id id) {
    detector *d = detector_get(self, id);
    if (!d || !d->has_drag) {
        return;
    }
    const pd_gesture_drag *drag = &d->drag;
    float position = d->position, raw = d->raw;
    pd_node_id target;
    if (!drag_target(ctx, id, &drag->target, &target)) {
        return;
    }
    set_motion(ctx, target, drag->horizontal ? PD_MOTION_TRANSLATE_X : PD_MOTION_TRANSLATE_Y, true, position);
    float extent = extent_of(ctx, true, target, drag->horizontal);
    for (size_t k = 0; k < drag->driver_len; k++) {
        const pd_gesture_driver *driver = &drag->drivers[k];
        pd_node_id driven = target;
        if (driver->reference.len > 0 &&
            !pd_scene_find_native_ref(ctx->scene, id, pd_string_view(&driver->reference), &driven)) {
            continue;
        }
        float *input = pd_xmalloc(sizeof *input * driver->input_len);
        for (size_t i = 0; i < driver->input_len; i++) {
            input[i] = length_resolve(driver->input[i], extent);
        }
        /* Outputs given in percent refer to the driven node itself. */
        const pd_scene_node *driven_node = pd_scene_node_get(ctx->scene, driven);
        pd_size driven_size = driven_node ? pd_rect_size(driven_node->frame) : PD_SIZE_ZERO;
        float output_extent =
            driver->driven.kind == PD_DRIVEN_PROPERTY && driver->driven.property == PD_MOTION_TRANSLATE_Y
                ? driven_size.height
                : driven_size.width;
        float *output = pd_xmalloc(sizeof *output * driver->output_len);
        for (size_t i = 0; i < driver->output_len; i++) {
            output[i] = length_resolve(driver->output[i], output_extent);
        }
        float value =
            pd_gesture_interpolate(input, output, driver->input_len, driver->raw ? raw : position, driver->raw);
        switch (driver->driven.kind) {
        case PD_DRIVEN_PROPERTY: {
            pd_motion_property property = driver->driven.property;
            set_motion(ctx, driven, property, true,
                       property == PD_MOTION_OPACITY ? pd_clampf(value, 0.0f, 1.0f) : value);
            break;
        }
        case PD_DRIVEN_SCALE: {
            pd_motion_values values = pd_scene_motion(ctx->scene, driven);
            pd_motion_values_set(&values, PD_MOTION_SCALE_X, true, value);
            pd_motion_values_set(&values, PD_MOTION_SCALE_Y, true, value);
            pd_scene_set_motion(ctx->scene, driven, values);
            break;
        }
        case PD_DRIVEN_BORDER_RADIUS: {
            pd_propmap overlay = {NULL, 0, 0};
            pd_propmap_insert_owned(&overlay, PD_KEY_BORDER_RADIUS, pd_value_float((double)pd_maxf(value, 0.0f)));
            pd_propmap_insert_owned(&overlay, PD_KEY_OVERFLOW, pd_value_integer(2));
            pd_scene_set_style_overlay(ctx->scene, driven, PD_STYLE_LAYER_PRESENTER, &overlay);
            pd_propmap_free(&overlay);
            break;
        }
        case PD_DRIVEN_TEXT: {
            pd_string text = {NULL, 0, 0};
            if (driver->driven.format == 2) {
                pd_media_format_clock((double)value, &text);
            } else if (driver->driven.format == 3) {
                pd_media_format_clock((double)value, &text);
                pd_string_push(&text, " / ", 3);
                pd_media_format_clock((double)(driver->output_len ? output[driver->output_len - 1] : 0.0f), &text);
            } else {
                pd_rust_fmt_f32_precision(&text, value, driver->driven.decimals);
            }
            pd_string shown = {NULL, 0, 0};
            bool has_shown = pd_scene_plain_text(ctx->scene, driven, &shown);
            if (!has_shown || !pd_str_eq(pd_string_view(&shown), pd_string_view(&text))) {
                pd_propmap overlay = {NULL, 0, 0};
                pam_value v = pd_value_string(pd_string_view(&text));
                pd_propmap_insert(&overlay, PD_KEY_TEXT, &v);
                pd_scene_set_style_overlay(ctx->scene, driven, PD_STYLE_LAYER_PRESENTER, &overlay);
                pd_propmap_free(&overlay);
            }
            pd_string_free(&shown);
            pd_string_free(&text);
            break;
        }
        }
        free(input);
        free(output);
    }
}

/* ---- native transform ---------------------------------------------------------------------------- */

static bool first_child(const pd_ctx *ctx, pd_node_id id, pd_node_id *out) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node || node->children.len == 0) {
        return false;
    }
    *out = node->children.items[0];
    return true;
}

/* The detector that holds the pose of the surface `id` transforms: nested
 * native-transform detectors share the innermost one. */
static pd_node_id surface_of(const pd_gestures *self, const pd_ctx *ctx, pd_node_id id) {
    pd_node_id current = id;
    for (int i = 0; i < 4; i++) {
        pd_node_id inner;
        if (!first_child(ctx, current, &inner)) {
            break;
        }
        const detector *d = detector_get(self, inner);
        if (!d || !d->has_native) {
            break;
        }
        current = inner;
    }
    return current;
}

static bool native_of(const pd_gestures *self, pd_node_id id, native *out) {
    const detector *d = detector_get(self, id);
    if (!d || !d->has_native) {
        return false;
    }
    if (out) {
        *out = d->native;
    }
    return true;
}

static bool native_pose(const pd_gestures *self, const pd_ctx *ctx, pd_node_id id, pose *out) {
    if (!native_of(self, id, NULL)) {
        return false;
    }
    const detector *owner = detector_get(self, surface_of(self, ctx, id));
    if (!owner) {
        return false;
    }
    *out = owner->pose;
    return true;
}

static void begin_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id) {
    if (!native_of(self, id, NULL)) {
        return;
    }
    pd_node_id surface = surface_of(self, ctx, id);
    detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    if (owner->returning) {
        owner->returning = false;
        /* Take over a release animation where it is. */
        pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_GESTURE_POSE, surface, 0), ctx->now_ms, NULL);
    }
    owner->base = owner->pose;
}

static void bound(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_node_id surface, native n);
static void write_pose(pd_gestures *self, pd_ctx *ctx, pd_node_id surface);

static void pan_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_point delta) {
    native n;
    if (!native_of(self, id, &n)) {
        return;
    }
    pd_node_id surface = surface_of(self, ctx, id);
    detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    owner->pose.x += delta.x;
    owner->pose.y += delta.y;
    if (n.limit_x > 0.0f) {
        owner->pose.x = pd_clampf(owner->pose.x, -n.limit_x, n.limit_x);
    }
    if (n.bounds) {
        bound(self, ctx, id, surface, n);
    }
    write_pose(self, ctx, surface);
}

static void zoom_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float scale, pd_point focal) {
    native n;
    if (!native_of(self, id, &n)) {
        return;
    }
    pd_node_id surface = surface_of(self, ctx, id);
    pd_node_id target;
    if (!first_child(ctx, surface, &target)) {
        return;
    }
    /* The pivot of the content: its untranslated centre, in window coordinates. */
    pd_point pivot = PD_POINT_ZERO;
    const pd_scene_node *target_node = pd_scene_node_get(ctx->scene, target);
    if (target_node) {
        pd_point own = pd_scene_window_origin(ctx->scene, target);
        pivot = pd_point_new(own.x + target_node->frame.width / 2.0f, own.y + target_node->frame.height / 2.0f);
    }
    detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    pose base = owner->base, previous = owner->pose;
    float next = pd_clampf(base.scale * scale, n.min_scale, n.max_scale);
    if (n.focal && previous.scale > 0.0f) {
        /* The content point under the pointer stays under it. */
        float fx = focal.x - pivot.x, fy = focal.y - pivot.y;
        float ratio = next / previous.scale;
        owner->pose.x = fx - (fx - previous.x) * ratio;
        owner->pose.y = fy - (fy - previous.y) * ratio;
    }
    owner->pose.scale = next;
    if (n.bounds) {
        bound(self, ctx, id, surface, n);
    }
    write_pose(self, ctx, surface);
}

/* `f32::to_degrees` */
static float to_degrees(float radians) { return radians * 57.2957795130823208767981548141051703f; }

static void rotate_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id, float radians) {
    if (!native_of(self, id, NULL)) {
        return;
    }
    pd_node_id surface = surface_of(self, ctx, id);
    detector *owner = detector_get(self, surface);
    if (owner) {
        owner->pose.rotation = owner->base.rotation + to_degrees(radians);
        write_pose(self, ctx, surface);
    }
}

static float bound_axis(float viewport, float content, float translation, float scale) {
    float scaled = content * scale;
    if (scaled <= viewport) {
        return 0.0f;
    }
    float slack = (scaled - viewport) / 2.0f;
    return pd_clampf(translation, -slack, slack);
}

/* Keeps the scaled content covering the viewport of detector `id` (or
 * centred when smaller). */
static void bound(pd_gestures *self, pd_ctx *ctx, pd_node_id id, pd_node_id surface, native n) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_size viewport = pd_rect_size(node->frame);
    pd_node_id target;
    if (!first_child(ctx, surface, &target)) {
        return;
    }
    const pd_scene_node *child_node = pd_scene_node_get(ctx->scene, target);
    if (!child_node) {
        return;
    }
    pd_size child = pd_rect_size(child_node->frame);
    detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    /* The picture inside the child, contain-fit to the given aspect ratio. */
    pd_size content = child;
    if (n.aspect > 0.0f && child.height > 0.0f) {
        if (child.width / child.height > n.aspect) {
            content = pd_size_new(child.height * n.aspect, child.height);
        } else {
            content = pd_size_new(child.width, child.width / n.aspect);
        }
    }
    float scale = owner->pose.scale;
    owner->pose.x = bound_axis(viewport.width, content.width, owner->pose.x, scale);
    owner->pose.y = bound_axis(viewport.height, content.height, owner->pose.y, scale);
}

/* Applies the pose held by `surface` to its content. */
static void write_pose(pd_gestures *self, pd_ctx *ctx, pd_node_id surface) {
    const detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    pose p = owner->pose;
    pd_node_id target;
    if (!first_child(ctx, surface, &target)) {
        return;
    }
    pd_motion_values values = pd_scene_motion(ctx->scene, target);
    bool identity = pose_eq(p, POSE_IDENTITY);
    pd_motion_values_set(&values, PD_MOTION_TRANSLATE_X, !identity, p.x);
    pd_motion_values_set(&values, PD_MOTION_TRANSLATE_Y, !identity, p.y);
    pd_motion_values_set(&values, PD_MOTION_SCALE_X, !identity, p.scale);
    pd_motion_values_set(&values, PD_MOTION_SCALE_Y, !identity, p.scale);
    pd_motion_values_set(&values, PD_MOTION_ROTATE, !identity, p.rotation);
    pd_scene_set_motion(ctx->scene, target, values);
}

/* The gesture ended: the content goes back, or settles inside its bounds. */
static void release_native(pd_gestures *self, pd_ctx *ctx, pd_node_id id) {
    native n;
    if (!native_of(self, id, &n)) {
        return;
    }
    pd_node_id surface = surface_of(self, ctx, id);
    detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    if (n.reset_on_end) {
        return_pose(self, ctx, surface, owner->base);
        return;
    }
    if (n.bounds) {
        pose current = owner->pose;
        pose rest = current;
        rest.scale = pd_clampf(current.scale, 1.0f, pd_maxf(n.max_scale, 1.0f));
        if (rest.scale <= 1.02f) {
            rest.scale = 1.0f;
        }
        owner->pose = rest;
        bound(self, ctx, id, surface, n);
        owner = detector_get(self, surface);
        if (!owner) {
            return;
        }
        rest = owner->pose;
        owner->pose = current;
        if (!pose_eq(rest, current)) {
            return_pose(self, ctx, surface, rest);
        }
    }
}

/* Animates the content of `surface` to `rest`. */
static void return_pose(pd_gestures *self, pd_ctx *ctx, pd_node_id surface, pose rest) {
    detector *owner = detector_get(self, surface);
    if (!owner) {
        return;
    }
    if (ctx->reduced_motion) {
        owner->pose = rest;
        owner->returning = false;
        write_pose(self, ctx, surface);
        return;
    }
    owner->returning = true;
    owner->returning_from = owner->pose;
    owner->returning_to = rest;
    pd_animator_start(ctx->animator, pd_owner_make(PD_OWNER_GESTURE_POSE, surface, 0), 0.0f, 1.0f,
                      pd_curve_timing(NATIVE_RESET_MS, pd_easing_simple(PD_EASING_OUT_CUBIC)), 0, ctx->now_ms);
}

void pd_gestures_on_pose_sample(pd_gestures *self, pd_ctx *ctx, pd_node_id surface, float progress, bool finished) {
    detector *owner = detector_get(self, surface);
    if (!owner || !owner->returning) {
        return;
    }
    pose from = owner->returning_from, to = owner->returning_to;
    owner->pose = finished ? to : pose_lerp(from, to, progress);
    if (finished) {
        owner->returning = false;
    }
    write_pose(self, ctx, surface);
}

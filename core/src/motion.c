/* Declarative motion (motion.rs). */
#include "pd_motion.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "ctl_util.h"
#include "pd_json.h"
#include "str_ops.h"

#define SLOT_PRESET 0u
#define SLOT_KEYFRAMES 1u
#define SLOT_PROGRAM 2u
#define SLOT_WORKLET 3u
#define SLOT_SHIMMER 4u
#define SLOTS 4

/* Program tracks: 0..5 a motion property, then these. */
#define TRACK_SCALE 6
#define TRACK_BORDER_RADIUS 7

/* ---- implicit transitions ---------------------------------------------------------------- */

void pd_transition_rules_free(pd_transition_rules *rules) {
    for (size_t i = 0; i < rules->len; i++) {
        pd_string_free(&rules->items[i].property);
        pd_string_free(&rules->items[i].timing);
    }
    free(rules->items);
    memset(rules, 0, sizeof *rules);
}

typedef struct str_list {
    pd_str *items;
    size_t len, cap;
} str_list;

static void str_list_set1(str_list *list, const char *value) {
    list->len = 0;
    pd_str s = pd_str_c(value);
    PD_VEC_PUSH(list->items, list->len, list->cap, s);
}

static uint32_t spec_milliseconds(pd_str value) {
    int64_t parsed;
    if (!pd_parse_i64(value, &parsed)) {
        parsed = 0;
    }
    return (uint32_t)pdx_clamp_i64(parsed, 0, 60000);
}

pd_transition_rules pd_motion_parse_transition_spec(pd_str spec) {
    str_list properties = {NULL, 0, 0}, durations = {NULL, 0, 0}, timings = {NULL, 0, 0}, delays = {NULL, 0, 0};
    str_list_set1(&properties, "all");
    str_list_set1(&durations, "0");
    str_list_set1(&timings, "ease");
    str_list_set1(&delays, "0");
    pdx_lines lines = {spec};
    pd_str line;
    while (pdx_lines_next(&lines, &line)) {
        pd_str rest, list, values;
        if (!pdx_strip_prefix(line, "@", &rest) || !pdx_split_once(rest, ' ', &list, &values)) {
            continue;
        }
        str_list parsed = {NULL, 0, 0};
        pdx_split it = pdx_split_new(values, ',', 0);
        pd_str part;
        while (pdx_split_next(&it, &part)) {
            part = pdx_trim(part);
            if (part.len > 0) {
                PD_VEC_PUSH(parsed.items, parsed.len, parsed.cap, part);
            }
        }
        if (parsed.len == 0) {
            free(parsed.items);
            continue;
        }
        str_list *target = NULL;
        if (pd_str_eq_c(list, "property")) {
            target = &properties;
        } else if (pd_str_eq_c(list, "duration")) {
            target = &durations;
        } else if (pd_str_eq_c(list, "timing")) {
            target = &timings;
        } else if (pd_str_eq_c(list, "delay")) {
            target = &delays;
        }
        if (target) {
            free(target->items);
            *target = parsed;
        } else {
            free(parsed.items);
        }
    }
    pd_transition_rules rules = {NULL, 0, 0};
    for (size_t position = 0; position < properties.len; position++) {
        pd_str property = properties.items[position];
        if (pd_str_eq_c(property, "none")) {
            continue;
        }
        pd_transition_rule rule;
        memset(&rule, 0, sizeof rule);
        pd_string_push_str(&rule.property, property);
        rule.duration_ms = spec_milliseconds(durations.items[position % durations.len]);
        rule.delay_ms = spec_milliseconds(delays.items[position % delays.len]);
        pd_string_push_str(&rule.timing, timings.items[position % timings.len]);
        /* A repeated property name: the last one wins. */
        size_t kept = 0;
        for (size_t i = 0; i < rules.len; i++) {
            if (pd_str_eq(pd_string_view(&rules.items[i].property), property)) {
                pd_string_free(&rules.items[i].property);
                pd_string_free(&rules.items[i].timing);
            } else {
                rules.items[kept++] = rules.items[i];
            }
        }
        rules.len = kept;
        PD_VEC_PUSH(rules.items, rules.len, rules.cap, rule);
    }
    free(properties.items);
    free(durations.items);
    free(timings.items);
    free(delays.items);
    return rules;
}

static const pd_transition_rule *find_rule(const pd_transition_rules *rules, const char *const *names, size_t count) {
    for (size_t n = 0; n < count; n++) {
        for (size_t i = 0; i < rules->len; i++) {
            if (pd_str_eq_c(pd_string_view(&rules->items[i].property), names[n])) {
                return &rules->items[i];
            }
        }
    }
    return NULL;
}

const pd_transition_rule *pd_motion_style_rule_for(const pd_transition_rules *rules, uint16_t key) {
    const char *names[2] = {"border-radius", "all"};
    if (key == PD_KEY_BACKGROUND_COLOR) {
        names[0] = "background-color";
    } else if (key == PD_KEY_TEXT_COLOR) {
        names[0] = "color";
    } else if (key == PD_KEY_BORDER_COLOR) {
        names[0] = "border-color";
    }
    return find_rule(rules, names, 2);
}

const pd_transition_rule *pd_motion_rule_for(const pd_transition_rules *rules, pd_motion_property property) {
    static const char *const opacity[] = {"opacity", "all"};
    static const char *const translate[] = {"translate", "transform", "all"};
    static const char *const scale[] = {"scale", "transform", "all"};
    static const char *const rotate[] = {"rotate", "transform", "all"};
    switch (property) {
    case PD_MOTION_OPACITY:
        return find_rule(rules, opacity, 2);
    case PD_MOTION_TRANSLATE_X:
    case PD_MOTION_TRANSLATE_Y:
        return find_rule(rules, translate, 3);
    case PD_MOTION_SCALE_X:
    case PD_MOTION_SCALE_Y:
        return find_rule(rules, scale, 3);
    case PD_MOTION_ROTATE:
    default:
        return find_rule(rules, rotate, 3);
    }
}

/* ---- keyframes ------------------------------------------------------------------------------- */

static bool json_number(const pd_json *entry, const char *key, float *out) {
    double value;
    const pd_json *member = pd_json_get(entry, key);
    if (!member || !pd_json_as_f64(member, &value)) {
        return false;
    }
    *out = (float)value;
    return true;
}

pd_keyframe *pd_motion_parse_keyframes(const uint8_t *json, size_t len, float parent_width, size_t *count) {
    *count = 0;
    if (!pd_utf8_valid((const char *)json, len)) {
        return NULL;
    }
    pd_json root;
    if (!pd_json_parse(pd_str_make((const char *)json, len), &root)) {
        return NULL;
    }
    if (!pd_json_is_array(&root) || root.u.array.len < 2 || root.u.array.len > 64) {
        pd_json_free(&root);
        return NULL;
    }
    size_t n = root.u.array.len;
    pd_keyframe *frames = pd_xcalloc(n, sizeof *frames);
    float previous_offset = -1.0f;
    for (size_t i = 0; i < n; i++) {
        const pd_json *entry = &root.u.array.items[i];
        float offset;
        if (!json_number(entry, "offset", &offset) || !(offset >= 0.0f && offset <= 1.0f) ||
            offset <= previous_offset) {
            free(frames);
            pd_json_free(&root);
            return NULL;
        }
        previous_offset = offset;
        pd_keyframe *frame = &frames[i];
        frame->offset = offset;
        float percent;
        if (json_number(entry, "translationXPercent", &percent)) {
            frame->has[PD_MOTION_TRANSLATE_X] = true;
            frame->values[PD_MOTION_TRANSLATE_X] = percent / 100.0f * parent_width;
        } else {
            frame->has[PD_MOTION_TRANSLATE_X] = json_number(entry, "translationX", &frame->values[PD_MOTION_TRANSLATE_X]);
        }
        frame->has[PD_MOTION_OPACITY] = json_number(entry, "opacity", &frame->values[PD_MOTION_OPACITY]);
        frame->has[PD_MOTION_TRANSLATE_Y] = json_number(entry, "translationY", &frame->values[PD_MOTION_TRANSLATE_Y]);
        frame->has[PD_MOTION_SCALE_X] = json_number(entry, "scaleX", &frame->values[PD_MOTION_SCALE_X]);
        frame->has[PD_MOTION_SCALE_Y] = json_number(entry, "scaleY", &frame->values[PD_MOTION_SCALE_Y]);
        frame->has[PD_MOTION_ROTATE] = json_number(entry, "rotation", &frame->values[PD_MOTION_ROTATE]);
        pd_str easing;
        const pd_json *member = pd_json_get(entry, "easing");
        if (member && pd_json_as_str(member, &easing)) {
            frame->easing = pd_easing_from_token(easing);
        } else {
            frame->easing = PD_EASING_MAKE_LINEAR;
        }
    }
    pd_json_free(&root);
    for (int property = 0; property < 6; property++) {
        bool found = false;
        float carried = 0.0f;
        for (size_t i = 0; i < n; i++) {
            if (frames[i].has[property]) {
                carried = frames[i].values[property];
                found = true;
                break;
            }
        }
        if (!found) {
            continue;
        }
        for (size_t i = 0; i < n; i++) {
            if (frames[i].has[property]) {
                carried = frames[i].values[property];
            } else {
                frames[i].has[property] = true;
                frames[i].values[property] = carried;
            }
        }
    }
    *count = n;
    return frames;
}

pd_motion_frame pd_motion_sample_keyframes(const pd_keyframe *frames, size_t count, pd_easing timeline,
                                           float fraction) {
    float eased = pd_easing_apply(timeline, fraction);
    size_t right = count - 1;
    for (size_t position = 0; position < count; position++) {
        if (frames[position].offset >= eased) {
            right = position;
            break;
        }
    }
    size_t left = right > 0 ? right - 1 : 0;
    const pd_keyframe *from = &frames[left], *to = &frames[right];
    float span = to->offset - from->offset;
    float local = left == right || span <= 0.0f
                      ? 1.0f
                      : pd_easing_apply(from->easing, pd_clampf((eased - from->offset) / span, 0.0f, 1.0f));
    pd_motion_frame frame;
    memset(&frame, 0, sizeof frame);
    for (int property = 0; property < 6; property++) {
        if (from->has[property] && to->has[property]) {
            float start = from->values[property], end = to->values[property];
            frame.has[property] = true;
            frame.values[property] = start + (end - start) * local;
        }
    }
    return frame;
}

/* ---- motion programs ------------------------------------------------------------------------- */

typedef enum segment_kind { SEGMENT_SET, SEGMENT_TIMING, SEGMENT_SPRING } segment_kind;

typedef struct segment {
    float start, length, from, to;
    segment_kind kind;
    pd_easing easing;
    pd_spring spring;
} segment;

typedef struct track {
    int track;
    float initial;
    segment *segments;
    size_t len, cap;
} track;

struct pd_motion_program {
    int64_t id;
    int64_t iterations; /* -1 is infinite */
    track *tracks;
    size_t len, cap;
    float duration;
};

typedef enum step_kind { STEP_SET, STEP_WAIT, STEP_TIMING, STEP_SPRING } step_kind;

typedef struct step_value {
    bool percent;
    float value;
} step_value;

typedef struct step {
    step_kind kind;
    step_value value;
    float duration; /* timing; wait milliseconds */
    pd_easing easing;
    float delay;
    pd_spring spring;
} step;

typedef struct parsed_track {
    uint32_t phase;
    int track;
    step *steps;
    size_t len, cap;
} parsed_track;

struct pd_parsed_program {
    int64_t id, iterations;
    parsed_track *tracks;
    size_t len, cap;
};

static bool track_parse(pd_str name, int *out) {
    static const char *const names[8] = {"opacity", "translateX", "translateY", "scaleX",
                                         "scaleY",  "rotate",     "scale",      "borderRadius"};
    for (int i = 0; i < 8; i++) {
        if (pd_str_eq_c(name, names[i])) {
            *out = i;
            return true;
        }
    }
    return false;
}

static bool step_value_parse(pd_str text, step_value *out) {
    pd_str t = pdx_trim(text), percent;
    if (pdx_strip_suffix(t, "%", &percent)) {
        out->percent = true;
        return pdx_parse_finite_f32(percent, &out->value);
    }
    out->percent = false;
    return pdx_parse_finite_f32(t, &out->value);
}

static float step_value_resolve(step_value v, int track_id, pd_size size) {
    if (!v.percent) {
        return v.value;
    }
    switch (track_id) {
    case PD_MOTION_TRANSLATE_X:
        return v.value / 100.0f * size.width;
    case PD_MOTION_TRANSLATE_Y:
        return v.value / 100.0f * size.height;
    case TRACK_BORDER_RADIUS:
        return v.value / 100.0f * pd_minf(size.width, size.height);
    default:
        return v.value / 100.0f;
    }
}

typedef struct step_args {
    pd_str items[8];
    size_t len; /* may exceed 8: only the first 8 are kept (no step reads past 5) */
} step_args;

static bool arg_number(const step_args *args, size_t position, float fallback, float *out) {
    if (position >= args->len || position >= 8) {
        *out = fallback;
        return true;
    }
    pd_str value = pdx_trim(args->items[position]);
    if (value.len == 0) {
        *out = fallback;
        return true;
    }
    return pdx_parse_finite_f32(value, out);
}

static bool arg_milliseconds(const step_args *args, size_t position, float fallback, float *out) {
    if (!arg_number(args, position, fallback, out)) {
        return false;
    }
    *out = pd_clampf(*out, 0.0f, 60000.0f);
    return true;
}

static bool parse_step(pd_str text, step *out) {
    pd_str inner, name, arguments;
    if (!pdx_strip_suffix(text, ")", &inner) || !pdx_split_once(inner, '(', &name, &arguments)) {
        return false;
    }
    step_args args;
    memset(&args, 0, sizeof args);
    if (arguments.len > 0) {
        pdx_split it = pdx_split_new(arguments, ',', 0);
        pd_str part;
        while (pdx_split_next(&it, &part)) {
            if (args.len < 8) {
                args.items[args.len] = part;
            }
            args.len++;
        }
    }
    memset(out, 0, sizeof *out);
    if (pd_str_eq_c(name, "set")) {
        out->kind = STEP_SET;
        return args.len > 0 && step_value_parse(args.items[0], &out->value);
    }
    if (pd_str_eq_c(name, "wait")) {
        out->kind = STEP_WAIT;
        return arg_milliseconds(&args, 0, 0.0f, &out->duration);
    }
    if (pd_str_eq_c(name, "timing")) {
        out->kind = STEP_TIMING;
        if (args.len == 0 || !step_value_parse(args.items[0], &out->value) ||
            !arg_milliseconds(&args, 1, 300.0f, &out->duration)) {
            return false;
        }
        pd_str token = args.len > 2 ? pdx_trim(args.items[2]) : pd_str_make("", 0);
        out->easing = token.len > 0 ? pd_easing_from_token(token) : PD_EASING_EASE_IN_OUT;
        return arg_milliseconds(&args, 3, 0.0f, &out->delay);
    }
    if (pd_str_eq_c(name, "spring")) {
        out->kind = STEP_SPRING;
        pd_spring spring;
        if (!arg_number(&args, 1, 100.0f, &spring.stiffness) || !arg_number(&args, 2, 10.0f, &spring.damping) ||
            !arg_number(&args, 3, 1.0f, &spring.mass) || !arg_number(&args, 4, 0.0f, &spring.velocity)) {
            return false;
        }
        if (spring.stiffness <= 0.0f || spring.damping < 0.0f || spring.mass <= 0.0f) {
            return false;
        }
        out->spring = spring;
        return args.len > 0 && step_value_parse(args.items[0], &out->value) &&
               arg_milliseconds(&args, 5, 0.0f, &out->delay);
    }
    return false;
}

void pd_parsed_program_free(pd_parsed_program *parsed) {
    if (!parsed) {
        return;
    }
    for (size_t i = 0; i < parsed->len; i++) {
        free(parsed->tracks[i].steps);
    }
    free(parsed->tracks);
    free(parsed);
}

int64_t pd_parsed_program_id(const pd_parsed_program *parsed) { return parsed->id; }
int64_t pd_parsed_program_iterations(const pd_parsed_program *parsed) { return parsed->iterations; }

pd_parsed_program *pd_motion_parse_program(pd_str text) {
    pdx_lines lines = {text};
    pd_str header;
    if (!pdx_lines_next(&lines, &header)) {
        return NULL;
    }
    pdx_split tokens = pdx_split_new(header, ' ', 0);
    pd_str token;
    if (!pdx_split_next(&tokens, &token) || !pd_str_eq_c(token, "pam-motion") || !pdx_split_next(&tokens, &token) ||
        !pd_str_eq_c(token, "1")) {
        return NULL;
    }
    pd_parsed_program *parsed = pd_xcalloc(1, sizeof *parsed);
    parsed->id = 0;
    parsed->iterations = 1;
    while (pdx_split_next(&tokens, &token)) {
        pd_str key, value;
        if (!pdx_split_once(token, '=', &key, &value)) {
            pd_parsed_program_free(parsed);
            return NULL;
        }
        if (pd_str_eq_c(key, "id")) {
            if (!pd_parse_i64(value, &parsed->id)) {
                pd_parsed_program_free(parsed);
                return NULL;
            }
        } else if (pd_str_eq_c(key, "iterations")) {
            int64_t iterations;
            if (!pd_parse_i64(value, &iterations)) {
                pd_parsed_program_free(parsed);
                return NULL;
            }
            parsed->iterations = pdx_clamp_i64(iterations, -1, 10000);
        }
    }
    pd_str line;
    while (pdx_lines_next(&lines, &line)) {
        if (line.len == 0) {
            continue;
        }
        pdx_split parts = pdx_split_new(line, ' ', 0);
        pd_str part;
        uint32_t phase;
        int track_id;
        if (!pdx_split_next(&parts, &part) || !pdx_parse_u32(part, &phase) || phase > 63 ||
            !pdx_split_next(&parts, &part) || !track_parse(part, &track_id)) {
            pd_parsed_program_free(parsed);
            return NULL;
        }
        step *steps = NULL;
        size_t len = 0, cap = 0;
        bool ok = true;
        while (pdx_split_next(&parts, &part)) {
            step s;
            if (!parse_step(part, &s)) {
                ok = false;
                break;
            }
            PD_VEC_PUSH(steps, len, cap, s);
        }
        if (!ok || len == 0) {
            free(steps);
            pd_parsed_program_free(parsed);
            return NULL;
        }
        parsed_track *existing = NULL;
        for (size_t i = 0; i < parsed->len; i++) {
            if (parsed->tracks[i].phase == phase && parsed->tracks[i].track == track_id) {
                existing = &parsed->tracks[i];
                break;
            }
        }
        if (existing) {
            for (size_t i = 0; i < len; i++) {
                PD_VEC_PUSH(existing->steps, existing->len, existing->cap, steps[i]);
            }
            free(steps);
        } else {
            parsed_track entry = {phase, track_id, steps, len, cap};
            PD_VEC_PUSH(parsed->tracks, parsed->len, parsed->cap, entry);
        }
        for (size_t i = 0; i < parsed->len; i++) {
            if (parsed->tracks[i].len > 64) {
                pd_parsed_program_free(parsed);
                return NULL;
            }
        }
    }
    return parsed;
}

void pd_motion_program_free(pd_motion_program *program) {
    if (!program) {
        return;
    }
    for (size_t i = 0; i < program->len; i++) {
        free(program->tracks[i].segments);
    }
    free(program->tracks);
    free(program);
}

float pd_motion_program_duration(const pd_motion_program *program) { return program->duration; }

static void push_segment(track *t, segment s) { PD_VEC_PUSH(t->segments, t->len, t->cap, s); }

pd_motion_program *pd_motion_program_build(pd_parsed_program *parsed, pd_size size, const float initial[8]) {
    /* `sort_by_key(phase)` is stable. */
    for (size_t i = 1; i < parsed->len; i++) {
        parsed_track entry = parsed->tracks[i];
        size_t j = i;
        while (j > 0 && parsed->tracks[j - 1].phase > entry.phase) {
            parsed->tracks[j] = parsed->tracks[j - 1];
            j--;
        }
        parsed->tracks[j] = entry;
    }
    pd_motion_program *program = pd_xcalloc(1, sizeof *program);
    program->id = parsed->id;
    program->iterations = parsed->iterations;
    float phase_start = 0.0f;
    size_t position = 0;
    while (position < parsed->len) {
        uint32_t phase = parsed->tracks[position].phase;
        float phase_end = phase_start;
        while (position < parsed->len && parsed->tracks[position].phase == phase) {
            const parsed_track *entry = &parsed->tracks[position];
            size_t slot = program->len;
            for (size_t i = 0; i < program->len; i++) {
                if (program->tracks[i].track == entry->track) {
                    slot = i;
                    break;
                }
            }
            if (slot == program->len) {
                track t = {entry->track, initial[entry->track], NULL, 0, 0};
                PD_VEC_PUSH(program->tracks, program->len, program->cap, t);
            }
            track *t = &program->tracks[slot];
            float value = t->len > 0 ? t->segments[t->len - 1].to : t->initial;
            float cursor = phase_start;
            for (size_t k = 0; k < entry->len; k++) {
                const step *s = &entry->steps[k];
                segment seg;
                memset(&seg, 0, sizeof seg);
                switch (s->kind) {
                case STEP_SET: {
                    float to = step_value_resolve(s->value, entry->track, size);
                    seg.start = cursor;
                    seg.length = 0.0f;
                    seg.from = value;
                    seg.to = to;
                    seg.kind = SEGMENT_SET;
                    push_segment(t, seg);
                    value = to;
                    break;
                }
                case STEP_WAIT:
                    cursor += s->duration;
                    break;
                case STEP_TIMING: {
                    cursor += s->delay;
                    float to = step_value_resolve(s->value, entry->track, size);
                    seg.start = cursor;
                    seg.length = s->duration;
                    seg.from = value;
                    seg.to = to;
                    seg.kind = SEGMENT_TIMING;
                    seg.easing = s->easing;
                    push_segment(t, seg);
                    cursor += s->duration;
                    value = to;
                    break;
                }
                case STEP_SPRING: {
                    cursor += s->delay;
                    float to = step_value_resolve(s->value, entry->track, size);
                    float length = (float)pd_spring_duration_ms(s->spring, value, to);
                    seg.start = cursor;
                    seg.length = length;
                    seg.from = value;
                    seg.to = to;
                    seg.kind = SEGMENT_SPRING;
                    seg.spring = s->spring;
                    push_segment(t, seg);
                    cursor += length;
                    value = to;
                    break;
                }
                }
            }
            phase_end = pd_maxf(phase_end, cursor);
            position++;
        }
        phase_start = phase_end;
    }
    program->duration = phase_start;
    pd_parsed_program_free(parsed);
    return program;
}

pd_motion_frame pd_motion_program_sample(const pd_motion_program *program, float milliseconds) {
    pd_motion_frame frame;
    memset(&frame, 0, sizeof frame);
    for (size_t i = 0; i < program->len; i++) {
        const track *t = &program->tracks[i];
        float value = t->initial;
        for (size_t k = 0; k < t->len; k++) {
            const segment *seg = &t->segments[k];
            if (milliseconds < seg->start) {
                break;
            }
            float elapsed = pd_clampf(milliseconds - seg->start, 0.0f, seg->length);
            switch (seg->kind) {
            case SEGMENT_SET:
                value = seg->to;
                break;
            case SEGMENT_TIMING:
                value = seg->length <= 0.0f
                            ? seg->to
                            : seg->from + (seg->to - seg->from) * pd_easing_apply(seg->easing, elapsed / seg->length);
                break;
            case SEGMENT_SPRING:
                value = elapsed >= seg->length ? seg->to : pd_spring_position(seg->spring, seg->from, seg->to, elapsed);
                break;
            }
        }
        if (t->track < 6) {
            frame.has[t->track] = true;
            frame.values[t->track] = value;
        } else if (t->track == TRACK_SCALE) {
            frame.has[PD_MOTION_SCALE_X] = frame.has[PD_MOTION_SCALE_Y] = true;
            frame.values[PD_MOTION_SCALE_X] = frame.values[PD_MOTION_SCALE_Y] = value;
        } else {
            frame.has_radius = true;
            frame.border_radius = pd_maxf(value, 0.0f);
        }
    }
    return frame;
}

/* ---- worklets ---------------------------------------------------------------------------------- */

static double read_f64(const uint8_t *p) {
    uint64_t bits = 0;
    for (int i = 7; i >= 0; i--) {
        bits = (bits << 8) | p[i];
    }
    double value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

pd_worklet_instruction *pd_motion_parse_worklet(const uint8_t *bytes, size_t len, size_t *count) {
    *count = 0;
    if (len < 4 || memcmp(bytes, "PNW1", 4) != 0) {
        return NULL;
    }
    const uint8_t *body = bytes + 4;
    size_t body_len = len - 4;
    if (body_len < 2) {
        return NULL;
    }
    size_t n = (size_t)body[0] | ((size_t)body[1] << 8);
    if (n < 1 || n > 256) {
        return NULL;
    }
    size_t offset = 2;
    pd_worklet_instruction *instructions = pd_xcalloc(n, sizeof *instructions);
    for (size_t i = 0; i < n; i++) {
        if (offset + 1 >= body_len) {
            free(instructions);
            return NULL;
        }
        uint8_t opcode = body[offset];
        size_t operand_count = body[offset + 1];
        offset += 2;
        double operands[4] = {0.0, 0.0, 0.0, 0.0};
        if (operand_count > 4) {
            free(instructions);
            return NULL;
        }
        for (size_t k = 0; k < operand_count; k++) {
            if (body_len < offset + 8) {
                free(instructions);
                return NULL;
            }
            operands[k] = read_f64(body + offset);
            if (!isfinite(operands[k])) {
                free(instructions);
                return NULL;
            }
            offset += 8;
        }
        double a = operands[0], b = operands[1], c = operands[2], d = operands[3];
        bool valid = (opcode == 1 && operand_count == 0) || (opcode == 2 && operand_count == 1) ||
                     (opcode == 3 && operand_count == 1) || (opcode == 4 && operand_count == 1) ||
                     (opcode == 5 && operand_count == 1) || (opcode == 6 && operand_count == 1 && a != 0.0) ||
                     (opcode == 7 && operand_count == 2 && a <= b) || (opcode == 8 && operand_count == 4 && a != b);
        if (!valid) {
            free(instructions);
            return NULL;
        }
        pd_worklet_instruction instruction = {opcode, a, b, c, d};
        instructions[i] = instruction;
    }
    if (offset != body_len) {
        free(instructions);
        return NULL;
    }
    *count = n;
    return instructions;
}

bool pd_motion_run_worklet(const pd_worklet_instruction *instructions, size_t count, double input, double *out) {
    double value = 0.0;
    for (size_t i = 0; i < count; i++) {
        const pd_worklet_instruction *in = &instructions[i];
        switch (in->op) {
        case 1:
            value = input;
            break;
        case 2:
            value = in->a;
            break;
        case 3:
            value = value + in->a;
            break;
        case 4:
            value = value - in->a;
            break;
        case 5:
            value = value * in->a;
            break;
        case 6:
            value = value / in->a;
            break;
        case 7:
            value = pdx_min64(pdx_max64(value, in->a), in->b);
            break;
        default:
            value = in->c + (value - in->a) / (in->b - in->a) * (in->d - in->c);
            break;
        }
        if (!isfinite(value)) {
            return false;
        }
    }
    *out = value;
    return true;
}

/* ---- runners ----------------------------------------------------------------------------------- */

typedef enum clip_kind { CLIP_PRESET, CLIP_KEYFRAMES, CLIP_PROGRAM, CLIP_WORKLET } clip_kind;

typedef struct preset_track {
    pd_motion_property property;
    float from, to;
} preset_track;

typedef struct runner {
    clip_kind kind;
    /* preset */
    preset_track tracks[3];
    size_t track_len;
    pd_easing easing;
    /* keyframes */
    pd_keyframe *frames;
    size_t frame_len;
    pd_easing timeline;
    /* program */
    pd_motion_program *program;
    /* worklet */
    pd_worklet_instruction *instructions;
    size_t instruction_len;
    int64_t target;

    float duration;
    bool has_iterations;
    uint32_t iterations;
    bool alternate;
    bool holds;
    uint32_t completed;
    bool has_completion;
    pd_string completion;
    bool wrote[6];
    bool wrote_radius;
} runner;

static void runner_free(runner *r) {
    if (!r) {
        return;
    }
    free(r->frames);
    pd_motion_program_free(r->program);
    free(r->instructions);
    pd_string_free(&r->completion);
    free(r);
}

static pd_motion_frame runner_sample(const runner *r, float milliseconds) {
    milliseconds = pd_clampf(milliseconds, 0.0f, r->duration);
    pd_motion_frame frame;
    memset(&frame, 0, sizeof frame);
    switch (r->kind) {
    case CLIP_PRESET: {
        float progress = r->duration > 0.0f ? pd_easing_apply(r->easing, milliseconds / r->duration) : 1.0f;
        for (size_t i = 0; i < r->track_len; i++) {
            const preset_track *t = &r->tracks[i];
            frame.has[t->property] = true;
            frame.values[t->property] = t->from + (t->to - t->from) * progress;
        }
        return frame;
    }
    case CLIP_KEYFRAMES:
        return pd_motion_sample_keyframes(r->frames, r->frame_len, r->timeline,
                                          r->duration > 0.0f ? milliseconds / r->duration : 1.0f);
    case CLIP_PROGRAM:
        return pd_motion_program_sample(r->program, milliseconds);
    case CLIP_WORKLET: {
        double result;
        if (!pd_motion_run_worklet(r->instructions, r->instruction_len, (double)milliseconds, &result)) {
            return frame;
        }
        float value = (float)result;
        switch (r->target) {
        case 1:
            frame.has[PD_MOTION_OPACITY] = true;
            frame.values[PD_MOTION_OPACITY] = pd_clampf(value, 0.0f, 1.0f);
            break;
        case 2:
            frame.has[PD_MOTION_TRANSLATE_X] = true;
            frame.values[PD_MOTION_TRANSLATE_X] = pd_clampf(value, -1e6f, 1e6f);
            break;
        case 3:
            frame.has[PD_MOTION_TRANSLATE_Y] = true;
            frame.values[PD_MOTION_TRANSLATE_Y] = pd_clampf(value, -1e6f, 1e6f);
            break;
        case 4: {
            float scale = pd_clampf(value, -100.0f, 100.0f);
            frame.has[PD_MOTION_SCALE_X] = frame.has[PD_MOTION_SCALE_Y] = true;
            frame.values[PD_MOTION_SCALE_X] = frame.values[PD_MOTION_SCALE_Y] = scale;
            break;
        }
        case 5:
            frame.has[PD_MOTION_ROTATE] = true;
            frame.values[PD_MOTION_ROTATE] = pd_clampf(value, -36000.0f, 36000.0f);
            break;
        default:
            break;
        }
        return frame;
    }
    }
    return frame;
}

typedef struct node_motion {
    runner *runners[SLOTS];
    bool has_program_id;
    int64_t program_id;
    bool has_restart_key;
    int64_t restart_key;
    bool has_shimmer;
    pd_node_id holder, strip;
    uint32_t shimmer_duration;
    bool preset, keyframes, program, worklet, shimmers, restart;
} node_motion;

typedef struct style_entry {
    pd_node_id id;
    uint8_t slot;
    pd_style_value from, to;
} style_entry;

struct pd_motion {
    pd_idmap nodes; /* node_motion * */
    style_entry *styles;
    size_t style_len, style_cap;
    pd_id_vec fresh;
    bool dirty;
};

static void node_motion_free(node_motion *state) {
    if (!state) {
        return;
    }
    for (int i = 0; i < SLOTS; i++) {
        runner_free(state->runners[i]);
    }
    free(state);
}

pd_motion *pd_motion_new(void) {
    pd_motion *self = pd_xcalloc(1, sizeof *self);
    pd_idmap_init(&self->nodes, sizeof(node_motion *));
    return self;
}

void pd_motion_free(pd_motion *self) {
    if (!self) {
        return;
    }
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->nodes, &position, &key, &value)) {
        node_motion_free(*(node_motion **)value);
    }
    pd_idmap_free(&self->nodes);
    free(self->styles);
    pdx_ids_free(&self->fresh);
    free(self);
}

static node_motion *node_get(const pd_motion *self, pd_node_id id) {
    node_motion **slot = pd_idmap_get(&self->nodes, id);
    return slot ? *slot : NULL;
}

/* `nodes.entry(id).or_default()` */
static node_motion *node_entry(pd_motion *self, pd_node_id id) {
    bool inserted;
    node_motion **slot = pd_idmap_entry(&self->nodes, id, &inserted);
    if (inserted || !*slot) {
        *slot = pd_xcalloc(1, sizeof **slot);
    }
    return *slot;
}

static style_entry *style_find(pd_motion *self, pd_node_id id, uint8_t slot) {
    for (size_t i = 0; i < self->style_len; i++) {
        if (self->styles[i].id == id && self->styles[i].slot == slot) {
            return &self->styles[i];
        }
    }
    return NULL;
}

static bool style_remove(pd_motion *self, pd_node_id id, uint8_t slot, style_entry *out) {
    for (size_t i = 0; i < self->style_len; i++) {
        if (self->styles[i].id == id && self->styles[i].slot == slot) {
            if (out) {
                *out = self->styles[i];
            }
            self->styles[i] = self->styles[--self->style_len];
            return true;
        }
    }
    return false;
}

static bool has_motion_props(pd_props props) {
    return pd_props_has(props, PD_KEY_ANIMATION_KIND) || pd_props_has(props, PD_KEY_ANIMATION_KEYFRAMES) ||
           pd_props_has(props, PD_KEY_ANIMATION_PROGRAM) || pd_props_has(props, PD_KEY_WORKLET_PROGRAM) ||
           pd_props_has(props, PD_KEY_SHIMMER_ENABLED) || pd_props_has(props, PD_KEY_ANIMATION_RESTART_KEY);
}

static void transition(pd_motion *self, pd_ctx *ctx, pd_node_id id, pd_motion_property property, bool has_previous,
                       float previous);
static void style_transition(pd_motion *self, pd_ctx *ctx, pd_node_id id, uint16_t key, pd_opt_style_value previous);

void pd_motion_on_change(pd_motion *self, pd_ctx *ctx, const pd_change *change) {
    pd_node_id id = change->id;
    switch (change->kind) {
    case PD_CHANGE_CREATED: {
        pdx_ids_push(&self->fresh, id);
        self->dirty = true;
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            return;
        }
        pd_props props = pd_scene_node_props(node);
        if (pd_scene_node_is_synthetic(node) || !has_motion_props(props)) {
            return;
        }
        node_motion *state = pd_xcalloc(1, sizeof *state);
        state->preset = pd_props_has(props, PD_KEY_ANIMATION_KIND);
        state->keyframes = pd_props_has(props, PD_KEY_ANIMATION_KEYFRAMES);
        state->program = pd_props_has(props, PD_KEY_ANIMATION_PROGRAM);
        state->worklet = pd_props_has(props, PD_KEY_WORKLET_PROGRAM);
        state->shimmers = pd_props_has(props, PD_KEY_SHIMMER_ENABLED);
        state->has_restart_key = pd_props_integer(props, PD_KEY_ANIMATION_RESTART_KEY, &state->restart_key);
        node_motion *old;
        if (pd_idmap_insert(&self->nodes, id, &state, &old)) {
            node_motion_free(old);
        }
        return;
    }
    case PD_CHANGE_REMOVED: {
        node_motion *old;
        if (pd_idmap_remove(&self->nodes, id, &old)) {
            node_motion_free(old);
        }
        size_t kept = 0;
        for (size_t i = 0; i < self->style_len; i++) {
            if (self->styles[i].id != id) {
                self->styles[kept++] = self->styles[i];
            }
        }
        self->style_len = kept;
        return;
    }
    case PD_CHANGE_STYLE:
        style_transition(self, ctx, id, change->key, change->style_previous);
        return;
    case PD_CHANGE_UPDATED: {
        bool *flag;
        node_motion *state;
        switch (change->key) {
        case PD_KEY_ANIMATION_KIND:
            state = node_entry(self, id);
            flag = &state->preset;
            break;
        case PD_KEY_ANIMATION_KEYFRAMES:
        case PD_KEY_ANIMATION_ITERATIONS:
        case PD_KEY_ANIMATION_DELAY_MS:
        case PD_KEY_ANIMATION_FILL_MODE:
        case PD_KEY_ANIMATION_PLAY_STATE:
        case PD_KEY_ANIMATION_AUTO_REVERSE:
            state = node_entry(self, id);
            flag = &state->keyframes;
            break;
        case PD_KEY_ANIMATION_PROGRAM:
            state = node_entry(self, id);
            flag = &state->program;
            break;
        case PD_KEY_ANIMATION_RESTART_KEY:
            state = node_entry(self, id);
            flag = &state->restart;
            break;
        case PD_KEY_WORKLET_PROGRAM:
        case PD_KEY_WORKLET_TARGET:
        case PD_KEY_WORKLET_DURATION_MS:
        case PD_KEY_WORKLET_ITERATIONS:
            state = node_entry(self, id);
            flag = &state->worklet;
            break;
        case PD_KEY_SHIMMER_ENABLED:
        case PD_KEY_SHIMMER_GRADIENT_COLOR:
        case PD_KEY_SHIMMER_DURATION_MS:
            state = node_entry(self, id);
            flag = &state->shimmers;
            break;
        default:
            return;
        }
        *flag = true;
        self->dirty = true;
        return;
    }
    case PD_CHANGE_MOTION:
        transition(self, ctx, id, change->property, change->has_previous, change->previous);
        return;
    case PD_CHANGE_FRAME: {
        node_motion *state = node_get(self, id);
        if (state && state->has_shimmer) {
            state->shimmers = true;
            self->dirty = true;
        }
        return;
    }
    case PD_CHANGE_CHILDREN:
    default:
        return;
    }
}

/* A presentation property changed: animate towards it when a transition
 * applies, starting from what is on screen right now. */
static void transition(pd_motion *self, pd_ctx *ctx, pd_node_id id, pd_motion_property property, bool has_previous,
                       float previous) {
    pd_owner owner = pd_owner_make(PD_OWNER_TRANSITION, id, (uint32_t)property);
    float running;
    bool has_running = pd_animator_cancel(ctx->animator, owner, ctx->now_ms, &running);
    pd_props props;
    if (!pd_scene_effective_props(ctx->scene, id, &props)) {
        return;
    }
    float target;
    if (!pd_props_number(props, pd_motion_prop_key(property), &target)) {
        target = pd_motion_default(property);
    }
    bool has_curve = false, has_spring = false, has_choice = false;
    pd_curve curve;
    pd_spring spring = PD_SPRING_DEFAULT;
    uint32_t delay = 0;
    pd_str spec;
    bool has_rules = pd_props_text(props, PD_KEY_TRANSITION_SPEC, &spec);
    pd_transition_rules rules = {NULL, 0, 0};
    const pd_transition_rule *rule = NULL;
    if (has_rules) {
        rules = pd_motion_parse_transition_spec(spec);
        rule = pd_motion_rule_for(&rules, property);
    }
    if (rule) {
        pd_spring parsed;
        if (pd_spring_from_token(pd_string_view(&rule->timing), &parsed)) {
            has_choice = true;
            has_spring = true;
            spring = parsed;
            delay = rule->delay_ms;
        } else if (!(rule->duration_ms == 0 && rule->delay_ms == 0)) {
            has_choice = true;
            has_curve = true;
            curve = pd_curve_timing(rule->duration_ms, pd_easing_from_token(pd_string_view(&rule->timing)));
            delay = rule->delay_ms;
        }
    } else if (pd_props_flag_or(props, PD_KEY_ANIMATE_CHANGES, false)) {
        uint32_t duration = (uint32_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_ANIMATION_DURATION_MS, 180), 1, 10000);
        has_choice = true;
        has_curve = true;
        curve = pd_curve_timing(duration, pd_easing_from_legacy(pd_props_integer_or(props, PD_KEY_ANIMATION_EASING, 4)));
        delay = 0;
    }
    pd_transition_rules_free(&rules);
    pd_motion_values values = pd_scene_motion(ctx->scene, id);
    float from, current;
    if (has_running) {
        from = running;
    } else if (pd_motion_values_get(&values, property, &current)) {
        from = current;
    } else if (has_previous) {
        from = previous;
    } else {
        from = pd_motion_default(property);
    }
    bool mounting = pdx_ids_contains(&self->fresh, id);
    if (has_choice && !mounting && !ctx->reduced_motion && from != target) {
        if (!has_curve) {
            curve = pd_curve_spring(has_spring ? spring : PD_SPRING_DEFAULT, from, target);
        }
        pd_motion_values_set(&values, property, true, from);
        pd_scene_set_motion(ctx->scene, id, values);
        pd_animator_start(ctx->animator, owner, from, target, curve, delay, ctx->now_ms);
    } else if (has_running) {
        /* No transition: the node's own value shows at once. */
        pd_motion_values_set(&values, property, false, 0.0f);
        pd_scene_set_motion(ctx->scene, id, values);
    }
}

/* Puts one style on (or takes it off) the node's transition layer. */
static void write_style(pd_ctx *ctx, pd_node_id id, uint16_t key, bool has_value, pd_style_value value) {
    const pd_propmap *existing = pd_scene_style_overlay(ctx->scene, id, PD_STYLE_LAYER_TRANSITION);
    pd_propmap layer = existing ? pd_propmap_clone(existing) : (pd_propmap){NULL, 0, 0};
    if (has_value) {
        pd_propmap_insert_owned(&layer, key, pd_style_value_to_prop(value));
        /* An animated corner radius also clips the node. */
        if (key == PD_KEY_BORDER_RADIUS) {
            pd_propmap_insert_owned(&layer, PD_KEY_OVERFLOW, pd_value_integer(2));
        }
    } else {
        if (!pd_propmap_remove(&layer, key)) {
            pd_propmap_free(&layer);
            return;
        }
        if (key == PD_KEY_BORDER_RADIUS) {
            pd_propmap_remove(&layer, PD_KEY_OVERFLOW);
        }
    }
    pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_TRANSITION, &layer);
    pd_propmap_free(&layer);
}

/* A colour or corner radius changed: move towards it when a transition
 * names it, starting from what is on screen. */
static void style_transition(pd_motion *self, pd_ctx *ctx, pd_node_id id, uint16_t key, pd_opt_style_value previous) {
    int slot = -1;
    for (int i = 0; i < 4; i++) {
        if (PD_TRANSITION_STYLES[i] == key) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return;
    }
    pd_owner owner = pd_owner_make(PD_OWNER_STYLE, id, (uint32_t)slot);
    float t;
    bool has_running = pd_animator_cancel(ctx->animator, owner, ctx->now_ms, &t);
    style_entry removed;
    bool had_style = style_remove(self, id, (uint8_t)slot, &removed);
    pd_opt_style_value shown = previous;
    if (has_running && had_style) {
        shown.some = true;
        shown.value = pd_style_value_mix(removed.from, removed.to, t);
    }
    pd_opt_style_value target = pd_scene_styled_value(ctx->scene, id, key);
    bool has_curve = false;
    pd_curve curve;
    uint32_t delay = 0;
    pd_props props;
    pd_str spec;
    if (pd_scene_effective_props(ctx->scene, id, &props) && pd_props_text(props, PD_KEY_TRANSITION_SPEC, &spec)) {
        pd_transition_rules rules = pd_motion_parse_transition_spec(spec);
        const pd_transition_rule *rule = pd_motion_style_rule_for(&rules, key);
        if (rule) {
            pd_spring spring;
            if (pd_spring_from_token(pd_string_view(&rule->timing), &spring)) {
                has_curve = true;
                curve = pd_curve_spring(spring, 0.0f, 1.0f);
                delay = rule->delay_ms;
            } else if (!(rule->duration_ms == 0 && rule->delay_ms == 0)) {
                has_curve = true;
                curve = pd_curve_timing(rule->duration_ms, pd_easing_from_token(pd_string_view(&rule->timing)));
                delay = rule->delay_ms;
            }
        }
        pd_transition_rules_free(&rules);
    }
    if (shown.some && target.some && has_curve && !pd_style_value_eq(shown.value, target.value) &&
        !ctx->reduced_motion && !pdx_ids_contains(&self->fresh, id)) {
        style_entry entry = {id, (uint8_t)slot, shown.value, target.value};
        PD_VEC_PUSH(self->styles, self->style_len, self->style_cap, entry);
        write_style(ctx, id, key, true, shown.value);
        pd_animator_start(ctx->animator, owner, 0.0f, 1.0f, curve, delay, ctx->now_ms);
    } else {
        pd_style_value none;
        memset(&none, 0, sizeof none);
        write_style(ctx, id, key, false, none);
    }
}

static void start_preset(pd_motion *self, pd_ctx *ctx, pd_node_id id);
static void start_keyframes(pd_motion *self, pd_ctx *ctx, pd_node_id id);
static void start_program(pd_motion *self, pd_ctx *ctx, pd_node_id id, bool replay);
static void start_worklet(pd_motion *self, pd_ctx *ctx, pd_node_id id);
static void sync_shimmer(pd_motion *self, pd_ctx *ctx, pd_node_id id);

void pd_motion_after_commit(pd_motion *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    pd_id_vec ids = {NULL, 0, 0};
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->nodes, &position, &key, &value)) {
        const node_motion *state = *(node_motion **)value;
        if (state->preset || state->keyframes || state->program || state->worklet || state->shimmers ||
            state->restart) {
            pdx_ids_push(&ids, key);
        }
    }
    for (size_t i = 0; i < ids.len; i++) {
        pd_node_id id = ids.items[i];
        node_motion *state = node_get(self, id);
        if (!state) {
            continue;
        }
        bool preset = state->preset, keyframes = state->keyframes, program = state->program,
             worklet = state->worklet, shimmers = state->shimmers, restart = state->restart;
        state->preset = state->keyframes = state->program = state->worklet = state->shimmers = state->restart =
            false;
        /* The first restart key seen never triggers; later changes replay. */
        bool replay = false;
        if (restart) {
            int64_t restart_key = 0;
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
            bool has_key = node && pd_props_integer(pd_scene_node_props(node), PD_KEY_ANIMATION_RESTART_KEY, &restart_key);
            bool differs = has_key != state->has_restart_key || (has_key && restart_key != state->restart_key);
            replay = state->has_restart_key && differs;
            state->has_restart_key = has_key;
            state->restart_key = restart_key;
        }
        if (preset) {
            start_preset(self, ctx, id);
        }
        if (keyframes || replay) {
            start_keyframes(self, ctx, id);
        }
        if (program || replay) {
            start_program(self, ctx, id, replay);
        }
        if (worklet) {
            start_worklet(self, ctx, id);
        }
        if (shimmers) {
            sync_shimmer(self, ctx, id);
        }
    }
    pdx_ids_free(&ids);
    self->fresh.len = 0;
}

static void clear_written(pd_ctx *ctx, pd_node_id id, const runner *r) {
    pd_motion_values values = pd_scene_motion(ctx->scene, id);
    for (int position = 0; position < 6; position++) {
        if (r->wrote[position]) {
            pd_motion_values_set(&values, (pd_motion_property)position, false, 0.0f);
        }
    }
    pd_scene_set_motion(ctx->scene, id, values);
    if (r->wrote_radius) {
        pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, NULL);
    }
}

static pd_owner motion_owner(pd_node_id id, uint32_t slot) { return pd_owner_make(PD_OWNER_MOTION, id, slot); }

static void stop(pd_motion *self, pd_ctx *ctx, pd_node_id id, uint32_t slot, bool keep_values) {
    pd_animator_cancel(ctx->animator, motion_owner(id, slot), ctx->now_ms, NULL);
    node_motion *state = node_get(self, id);
    if (!state || !state->runners[slot]) {
        return;
    }
    runner *r = state->runners[slot];
    state->runners[slot] = NULL;
    if (!keep_values) {
        clear_written(ctx, id, r);
    }
    runner_free(r);
}

static void apply(pd_ctx *ctx, pd_node_id id, runner *r, pd_motion_frame frame) {
    pd_motion_values values = pd_scene_motion(ctx->scene, id);
    for (int position = 0; position < 6; position++) {
        if (frame.has[position]) {
            float value = frame.values[position];
            if (position == PD_MOTION_OPACITY) {
                value = pd_clampf(value, 0.0f, 1.0f);
            }
            pd_motion_values_set(&values, (pd_motion_property)position, true, value);
            r->wrote[position] = true;
        }
    }
    pd_scene_set_motion(ctx->scene, id, values);
    if (frame.has_radius) {
        /* An animated corner radius also clips the node. */
        pd_propmap overlay = {NULL, 0, 0};
        pd_propmap_insert_owned(&overlay, PD_KEY_BORDER_RADIUS, pd_value_float((double)frame.border_radius));
        pd_propmap_insert_owned(&overlay, PD_KEY_OVERFLOW, pd_value_integer(2));
        pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, &overlay);
        pd_propmap_free(&overlay);
        r->wrote_radius = true;
    }
}

/* Consumes `r`. */
static void finish(pd_ctx *ctx, pd_node_id id, runner *r) {
    if (!r->holds) {
        clear_written(ctx, id, r);
    }
    if (r->has_completion) {
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_ANIMATION_COMPLETE, PD_EVENT_ANIMATION_COMPLETE,
                       (const uint8_t *)r->completion.ptr, r->completion.len);
    }
    runner_free(r);
}

/* Starts a runner (consumed): the first frame applies at once, the clock follows. */
static void start(pd_motion *self, pd_ctx *ctx, pd_node_id id, uint32_t slot, runner *r, uint32_t delay) {
    stop(self, ctx, id, slot, true);
    bool instant = ctx->reduced_motion || r->duration <= 0.0f || (r->has_iterations && r->iterations == 0);
    if (instant) {
        pd_motion_frame last = runner_sample(r, r->duration);
        apply(ctx, id, r, last);
        finish(ctx, id, r);
        return;
    }
    pd_motion_frame first = runner_sample(r, 0.0f);
    if (delay == 0) {
        apply(ctx, id, r, first);
    }
    float total = r->has_iterations ? r->duration * (float)r->iterations : r->duration;
    pd_animator_start(ctx->animator, motion_owner(id, slot), 0.0f, total,
                      pd_curve_timing(pd_f32_as_u32(pd_maxf(roundf(total), 1.0f)), PD_EASING_MAKE_LINEAR), delay,
                      ctx->now_ms);
    node_motion *state = node_entry(self, id);
    runner_free(state->runners[slot]);
    state->runners[slot] = r;
}

static void sample_shimmer(pd_motion *self, pd_ctx *ctx, pd_node_id id, float progress, bool finished);

void pd_motion_on_sample(pd_motion *self, pd_ctx *ctx, pd_owner owner, float value, bool finished) {
    pd_node_id id = owner.node;
    switch (owner.kind) {
    case PD_OWNER_TRANSITION: {
        pd_motion_values values = pd_scene_motion(ctx->scene, id);
        pd_motion_values_set(&values, (pd_motion_property)owner.detail, !finished, finished ? 0.0f : value);
        pd_scene_set_motion(ctx->scene, id, values);
        return;
    }
    case PD_OWNER_STYLE: {
        uint8_t slot = (uint8_t)owner.detail;
        uint16_t key = PD_TRANSITION_STYLES[slot];
        if (finished) {
            style_remove(self, id, slot, NULL);
            pd_style_value none;
            memset(&none, 0, sizeof none);
            write_style(ctx, id, key, false, none);
        } else {
            style_entry *entry = style_find(self, id, slot);
            if (entry) {
                write_style(ctx, id, key, true, pd_style_value_mix(entry->from, entry->to, value));
            }
        }
        return;
    }
    case PD_OWNER_MOTION: {
        uint32_t slot = owner.detail;
        if (slot == SLOT_SHIMMER) {
            sample_shimmer(self, ctx, id, value, finished);
            return;
        }
        node_motion *state = node_get(self, id);
        if (!state || slot >= SLOTS || !state->runners[slot]) {
            return;
        }
        runner *r = state->runners[slot];
        state->runners[slot] = NULL;
        uint32_t iteration = r->duration > 0.0f ? pd_f32_as_u32(floorf(value / r->duration)) : 0;
        bool done = finished && r->has_iterations;
        float local = done ? r->duration : value - (float)iteration * r->duration;
        uint32_t extra = done ? (r->iterations > 0 ? r->iterations - 1 : 0) : iteration;
        uint32_t played = r->completed + extra;
        bool backwards = r->alternate && played % 2 == 1;
        pd_motion_frame frame = runner_sample(r, backwards ? r->duration - local : local);
        apply(ctx, id, r, frame);
        if (done) {
            finish(ctx, id, r);
        } else if (finished) {
            /* An endless runner: the next iteration restarts the clock. */
            r->completed += 1;
            uint32_t duration = pd_f32_as_u32(pd_maxf(roundf(r->duration), 1.0f));
            pd_animator_start(ctx->animator, owner, 0.0f, r->duration, pd_curve_timing(duration, PD_EASING_MAKE_LINEAR),
                              0, ctx->now_ms);
            state = node_entry(self, id);
            runner_free(state->runners[slot]);
            state->runners[slot] = r;
        } else {
            state = node_entry(self, id);
            runner_free(state->runners[slot]);
            state->runners[slot] = r;
        }
        return;
    }
    default:
        return;
    }
}

static runner *runner_new(clip_kind kind) {
    runner *r = pd_xcalloc(1, sizeof *r);
    r->kind = kind;
    return r;
}

/* ---- presets ----------------------------------------------------------------------------------- */

static void start_preset(pd_motion *self, pd_ctx *ctx, pd_node_id id) {
    stop(self, ctx, id, SLOT_PRESET, false);
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t kind = pd_props_integer_or(props, PD_KEY_ANIMATION_KIND, 1);
    float opacity = pd_props_number_or(props, PD_KEY_OPACITY, 1.0f);
    float scale_x = pd_props_number_or(props, PD_KEY_SCALE_X, 1.0f);
    float scale_y = pd_props_number_or(props, PD_KEY_SCALE_Y, 1.0f);
    float translate_x = pd_props_number_or(props, PD_KEY_TRANSLATION_X, 0.0f);
    float translate_y = pd_props_number_or(props, PD_KEY_TRANSLATION_Y, 0.0f);
    bool pulse = kind == 2;
    float duration =
        (float)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_ANIMATION_DURATION_MS, 240), 100, pulse ? 60000 : 2000);
    pd_easing easing = pd_easing_from_legacy(pd_props_integer_or(props, PD_KEY_ANIMATION_EASING, 3));
    preset_track fade = {PD_MOTION_OPACITY, 0.0f, opacity};
    preset_track tracks[3];
    size_t count = 0;
    switch (kind) {
    case 2:
        tracks[count++] = (preset_track){PD_MOTION_OPACITY, opacity, 0.55f * opacity};
        break;
    case 3:
        tracks[count++] = fade;
        break;
    case 4:
        tracks[count++] = fade;
        tracks[count++] = (preset_track){PD_MOTION_SCALE_X, scale_x * 0.94f, scale_x};
        tracks[count++] = (preset_track){PD_MOTION_SCALE_Y, scale_y * 0.94f, scale_y};
        break;
    case 5:
        tracks[count++] = fade;
        tracks[count++] = (preset_track){PD_MOTION_TRANSLATE_Y, translate_y + 18.0f, translate_y};
        break;
    case 6:
        tracks[count++] = fade;
        tracks[count++] = (preset_track){PD_MOTION_TRANSLATE_Y, translate_y - 18.0f, translate_y};
        break;
    case 7:
        tracks[count++] = (preset_track){PD_MOTION_SCALE_X, scale_x * 0.9f, scale_x};
        tracks[count++] = (preset_track){PD_MOTION_SCALE_Y, scale_y * 0.9f, scale_y};
        break;
    case 8:
        tracks[count++] = (preset_track){PD_MOTION_TRANSLATE_X, translate_x - 8.0f, translate_x};
        break;
    default:
        return;
    }
    /* Reduced motion never pulses. */
    if (pulse && ctx->reduced_motion) {
        return;
    }
    runner *r = runner_new(CLIP_PRESET);
    memcpy(r->tracks, tracks, sizeof tracks[0] * count);
    r->track_len = count;
    r->easing = easing;
    r->duration = duration;
    r->has_iterations = !pulse;
    r->iterations = 1;
    r->alternate = pulse;
    /* Presets end on the node's own values. */
    r->holds = false;
    start(self, ctx, id, SLOT_PRESET, r, 0);
}

/* ---- keyframes --------------------------------------------------------------------------------- */

static void start_keyframes(pd_motion *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t state = pd_props_integer_or(props, PD_KEY_ANIMATION_PLAY_STATE, 1);
    const pd_scene_node *parent = pd_scene_node_get(ctx->scene, node->parent);
    float parent_width = parent ? parent->frame.width : ctx->viewport.width;
    const uint8_t *json;
    size_t json_len;
    pd_keyframe *frames = NULL;
    size_t frame_len = 0;
    if (pd_props_bytes(props, PD_KEY_ANIMATION_KEYFRAMES, &json, &json_len)) {
        frames = pd_motion_parse_keyframes(json, json_len, parent_width, &frame_len);
    }
    if (!frames) {
        stop(self, ctx, id, SLOT_KEYFRAMES, false);
        return;
    }
    if (state == 2) {
        /* Paused freezes on the current frame. */
        pd_animator_cancel(ctx->animator, motion_owner(id, SLOT_KEYFRAMES), ctx->now_ms, NULL);
        free(frames);
        return;
    }
    if (state == 3) {
        /* Stopped returns to the node's own values. */
        free(frames);
        stop(self, ctx, id, SLOT_KEYFRAMES, false);
        return;
    }
    uint32_t iterations = (uint32_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_ANIMATION_ITERATIONS, 1), 0, 10000);
    int64_t fill = pd_props_integer_or(props, PD_KEY_ANIMATION_FILL_MODE, 2);
    runner *r = runner_new(CLIP_KEYFRAMES);
    r->frames = frames;
    r->frame_len = frame_len;
    r->timeline = pd_easing_from_legacy(pd_props_integer_or(props, PD_KEY_ANIMATION_EASING, 4));
    r->duration = (float)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_ANIMATION_DURATION_MS, 300), 1, 60000);
    r->has_iterations = iterations > 0;
    r->iterations = iterations;
    r->alternate = pd_props_flag_or(props, PD_KEY_ANIMATION_AUTO_REVERSE, false);
    r->holds = fill == 2 || fill == 4;
    r->has_completion = true;
    uint32_t delay = (uint32_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_ANIMATION_DELAY_MS, 0), 0, 60000);
    /* Keyframes and worklets exclude each other. */
    stop(self, ctx, id, SLOT_WORKLET, false);
    start(self, ctx, id, SLOT_KEYFRAMES, r, delay);
}

/* ---- programs ---------------------------------------------------------------------------------- */

static void start_program(pd_motion *self, pd_ctx *ctx, pd_node_id id, bool replay) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_str text;
    pd_parsed_program *parsed = NULL;
    if (pd_props_text(pd_scene_node_props(node), PD_KEY_ANIMATION_PROGRAM, &text)) {
        parsed = pd_motion_parse_program(text);
    }
    pd_size size = pd_rect_size(node->frame);
    if (!parsed) {
        /* Removed or malformed: the runner stops, values stay where they are. */
        stop(self, ctx, id, SLOT_PROGRAM, true);
        node_motion *state = node_get(self, id);
        if (state) {
            state->has_program_id = false;
        }
        return;
    }
    node_motion *state = node_entry(self, id);
    int64_t program_id = parsed->id;
    /* The same program applied again is not a restart. */
    if (state->has_program_id && state->program_id == program_id && !replay) {
        pd_parsed_program_free(parsed);
        return;
    }
    state->has_program_id = true;
    state->program_id = program_id;
    float radius = node->decoration.radii.top_left;
    float initial[8];
    for (int property = 0; property < 6; property++) {
        initial[property] = 0.0f;
    }
    /* `initial` is evaluated per new track, in build order; it is pure. */
    for (int property = 0; property < 6; property++) {
        bool used = false;
        for (size_t i = 0; i < parsed->len; i++) {
            used = used || parsed->tracks[i].track == property;
        }
        if (used) {
            initial[property] = pd_scene_displayed(ctx->scene, id, (pd_motion_property)property);
        }
    }
    initial[TRACK_SCALE] = pd_scene_displayed(ctx->scene, id, PD_MOTION_SCALE_X);
    initial[TRACK_BORDER_RADIUS] = radius;
    int64_t iterations = parsed->iterations;
    pd_motion_program *program = pd_motion_program_build(parsed, size, initial);
    runner *r = runner_new(CLIP_PROGRAM);
    r->duration = program->duration;
    r->has_iterations = iterations >= 0 && iterations <= (int64_t)UINT32_MAX;
    r->iterations = r->has_iterations ? (uint32_t)iterations : 0;
    r->program = program;
    r->alternate = false;
    r->holds = true;
    r->has_completion = true;
    char buffer[32];
    int n = snprintf(buffer, sizeof buffer, "%" PRId64, program_id);
    pd_string_push(&r->completion, buffer, (size_t)n);
    start(self, ctx, id, SLOT_PROGRAM, r, 0);
}

/* ---- worklets ---------------------------------------------------------------------------------- */

static void start_worklet(pd_motion *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    const uint8_t *bytes;
    size_t len;
    pd_worklet_instruction *instructions = NULL;
    size_t count = 0;
    if (pd_props_bytes(props, PD_KEY_WORKLET_PROGRAM, &bytes, &len)) {
        instructions = pd_motion_parse_worklet(bytes, len, &count);
    }
    if (!instructions) {
        stop(self, ctx, id, SLOT_WORKLET, false);
        return;
    }
    uint32_t iterations = (uint32_t)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_WORKLET_ITERATIONS, 1), 0, 10000);
    runner *r = runner_new(CLIP_WORKLET);
    r->instructions = instructions;
    r->instruction_len = count;
    r->target = pd_props_integer_or(props, PD_KEY_WORKLET_TARGET, 1);
    r->duration = (float)pdx_clamp_i64(pd_props_integer_or(props, PD_KEY_WORKLET_DURATION_MS, 300), 1, 60000);
    r->has_iterations = iterations > 0;
    r->iterations = iterations;
    r->alternate = false;
    r->holds = true;
    r->has_completion = true;
    stop(self, ctx, id, SLOT_KEYFRAMES, false);
    start(self, ctx, id, SLOT_WORKLET, r, 0);
}

/* ---- shimmer ----------------------------------------------------------------------------------- */

static int64_t tint(int64_t color, int64_t alpha, double factor) {
    return (pd_f64_as_i64(round((double)alpha * factor)) << 24) | (color & 0x00FFFFFF);
}

/* The sweep is two host nodes below the node's children: a holder that
 * clips to the node's corners and a gradient strip that crosses it. */
static void sync_shimmer(pd_motion *self, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    bool enabled = pd_props_flag_or(props, PD_KEY_SHIMMER_ENABLED, false) && !ctx->reduced_motion &&
                   !pd_rect_is_empty(node->frame);
    int64_t color = pd_props_integer_or(props, PD_KEY_SHIMMER_GRADIENT_COLOR, 0x59FFFFFF);
    int64_t duration_value = pd_props_integer_or(props, PD_KEY_SHIMMER_DURATION_MS, 1200);
    uint32_t duration = (uint32_t)(duration_value > 1 ? duration_value : 1);
    pd_rect frame = node->frame;
    pd_radii radii = node->decoration.radii;
    node_motion *state = node_entry(self, id);
    if (!enabled) {
        if (state->has_shimmer) {
            state->has_shimmer = false;
            pd_animator_cancel(ctx->animator, motion_owner(id, SLOT_SHIMMER), ctx->now_ms, NULL);
            pd_scene_remove_synthetic(ctx->scene, state->holder);
        }
        return;
    }
    float strip_width = pd_maxf(1.25f * frame.width, 1.0f);
    int64_t alpha = (color >> 24) & 0xFF;
    char gradient[256];
    int n = snprintf(gradient, sizeof gradient,
                     "[{\"t\":1,\"m\":1,\"a\":90,\"s\":[[%" PRId64 ",0,1],[%" PRId64 ",0.35,1],[%" PRId64
                     ",0.5,1],[%" PRId64 ",0.65,1],[%" PRId64 ",1,1]]}]",
                     tint(color, alpha, 0.0), tint(color, alpha, 0.24), tint(color, alpha, 1.0),
                     tint(color, alpha, 0.24), tint(color, alpha, 0.0));
    pam_value gradient_value = pd_value_string(pd_str_make(gradient, (size_t)n));
    pd_rect strip_frame = pd_rect_new(frame.x, frame.y, strip_width, frame.height);
    if (state->has_shimmer) {
        state->shimmer_duration = duration;
        pd_scene_set_synthetic_frame(ctx->scene, state->holder, frame);
        pd_scene_set_synthetic_frame(ctx->scene, state->strip, strip_frame);
        pd_scene_set_prop(ctx->scene, state->strip, PD_KEY_BACKGROUND_GRADIENT, &gradient_value);
    } else {
        pd_propmap holder_props = {NULL, 0, 0};
        pd_propmap_insert_owned(&holder_props, PD_KEY_Z_INDEX, pd_value_integer(-1));
        pd_propmap_insert_owned(&holder_props, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
        pd_propmap_insert_owned(&holder_props, PD_KEY_OVERFLOW, pd_value_integer(2));
        pd_node_id holder = pd_scene_add_synthetic(ctx->scene, id, PD_KIND_VIEW, &holder_props, frame, 0, NULL);
        pd_propmap_free(&holder_props);
        pd_propmap strip_props = {NULL, 0, 0};
        pd_propmap_insert(&strip_props, PD_KEY_BACKGROUND_GRADIENT, &gradient_value);
        pd_node_id strip = pd_scene_add_synthetic(ctx->scene, holder, PD_KIND_VIEW, &strip_props, strip_frame, 0, NULL);
        pd_propmap_free(&strip_props);
        state = node_entry(self, id);
        state->has_shimmer = true;
        state->holder = holder;
        state->strip = strip;
        state->shimmer_duration = duration;
        pd_animator_start(ctx->animator, motion_owner(id, SLOT_SHIMMER), 0.0f, 1.0f,
                          pd_curve_timing(duration, PD_EASING_MAKE_LINEAR), 0, ctx->now_ms);
    }

    state = node_get(self, id);
    if (state && state->has_shimmer) {
        const uint16_t keys[4] = {PD_KEY_BORDER_TOP_LEFT_RADIUS, PD_KEY_BORDER_TOP_RIGHT_RADIUS,
                                  PD_KEY_BORDER_BOTTOM_RIGHT_RADIUS, PD_KEY_BORDER_BOTTOM_LEFT_RADIUS};
        const float values[4] = {radii.top_left, radii.top_right, radii.bottom_right, radii.bottom_left};
        for (int i = 0; i < 4; i++) {
            if (values[i] > 0.0f) {
                pam_value v = pd_value_float((double)values[i]);
                pd_scene_set_prop(ctx->scene, state->holder, keys[i], &v);
            } else {
                pd_scene_set_prop(ctx->scene, state->holder, keys[i], NULL);
            }
        }
    }
}

static void sample_shimmer(pd_motion *self, pd_ctx *ctx, pd_node_id id, float progress, bool finished) {
    node_motion *state = node_get(self, id);
    if (!state || !state->has_shimmer) {
        return;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    float width = node->frame.width;
    float strip_width = pd_maxf(1.25f * width, 1.0f);
    /* The strip's left edge travels from fully off the left to fully off the right. */
    float offset = -strip_width + (width + strip_width) * progress;
    pd_layer_override layer = PD_LAYER_OVERRIDE_NONE;
    layer.transform = pd_affine_translation(offset, 0.0f);
    pd_scene_set_layer_override(ctx->scene, state->strip, PD_LAYER_SLOT_PRESENTER, layer);
    if (finished) {
        pd_animator_start(ctx->animator, motion_owner(id, SLOT_SHIMMER), 0.0f, 1.0f,
                          pd_curve_timing(state->shimmer_duration, PD_EASING_MAKE_LINEAR), 0, ctx->now_ms);
    }
}

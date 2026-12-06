/* C ports of the #[cfg(test)] tests of animator.rs, interaction.rs,
 * gestures.rs, scrolling.rs and motion.rs. */
#include <float.h>

#include "pd_animator.h"
#include "pd_gestures.h"
#include "pd_interaction.h"
#include "pd_keys.h"
#include "pd_motion.h"
#include "pd_scene.h"
#include "pd_scrolling.h"
#include "test.h"

/* ---- animator.rs -------------------------------------------------------------------- */

static float ease(const char *token, float t) { return pd_easing_apply(pd_easing_from_token(pd_str_c(token)), t); }

static void easing_tokens_match_their_definitions(void) {
    CHECK(ease("linear", 0.3f) == 0.3f);
    CHECK(fabsf(ease("ease-out-quad", 0.5f) - 0.75f) < 1e-6f);
    CHECK(fabsf(ease("ease-in-cubic", 0.5f) - 0.125f) < 1e-6f);
    CHECK(pd_easing_eq(pd_easing_from_token(pd_str_c("nonsense")), PD_EASING_EASE_IN_OUT));
    pd_easing bezier = {PD_EASING_BEZIER, 0.1f, 0.2f, 0.3f, 0.4f};
    CHECK(pd_easing_eq(pd_easing_from_token(pd_str_c("bezier:0.1:0.2:0.3:0.4")), bezier));
    CHECK(fabsf(pd_easing_apply(PD_EASING_EASE_IN_OUT, 0.5f) - 0.5f) < 1e-3f);
    CHECK(pd_easing_apply(PD_EASING_EASE_OUT, 0.25f) > 0.25f && pd_easing_apply(PD_EASING_EASE_IN, 0.25f) < 0.25f);
    CHECK(pd_easing_apply(PD_EASING_EASE_OUT_BACK, 0.7f) > 1.0f);
    pd_easing easings[4] = {PD_EASING_EASE, PD_EASING_EASE_OUT_BACK, pd_easing_simple(PD_EASING_IN_OUT_CUBIC),
                            pd_easing_decelerate(1.75f)};
    for (int i = 0; i < 4; i++) {
        CHECK(pd_easing_apply(easings[i], 0.0f) == 0.0f);
        CHECK(fabsf(pd_easing_apply(easings[i], 1.0f) - 1.0f) < 1e-6f);
    }
}

static void spring_settles_on_the_target(void) {
    pd_spring spring = PD_SPRING_DEFAULT;
    uint32_t duration = pd_spring_duration_ms(spring, 0.0f, 100.0f);
    CHECK(duration > 200 && duration < 3000);
    CHECK(fabsf(pd_spring_position(spring, 0.0f, 100.0f, (float)duration) - 100.0f) < 0.3f);
    float peak = 0.0f;
    for (uint32_t ms = 0; ms < duration; ms++) {
        peak = pd_maxf(peak, pd_spring_position(spring, 0.0f, 100.0f, (float)ms));
    }
    CHECK(peak > 100.0f);
    CHECK(pd_spring_duration_ms(spring, 5.0f, 5.0f) == 0);
    pd_spring parsed;
    CHECK(pd_spring_from_token(pd_str_c("spring:260:18:1"), &parsed));
    CHECK(parsed.stiffness == 260.0f && parsed.damping == 18.0f && parsed.mass == 1.0f);
    CHECK(!pd_spring_from_token(pd_str_c("spring:0:1:1"), &parsed));
}

static void tweens_sample_delay_progress_and_finish_once(void) {
    pd_animator *animator = pd_animator_new();
    pd_owner owner = pd_owner_make(PD_OWNER_NAVIGATION, 7, 0);
    pd_animator_start(animator, owner, 0.0f, 1.0f, pd_curve_timing(100, PD_EASING_MAKE_LINEAR), 50, 1000);
    size_t count;
    pd_sample *samples = pd_animator_tick(animator, 1020, &count);
    CHECK(count == 1 && pd_owner_eq(samples[0].owner, owner) && samples[0].value == 0.0f && !samples[0].finished);
    free(samples);
    samples = pd_animator_tick(animator, 1100, &count);
    CHECK(count == 1 && fabsf(samples[0].value - 0.5f) < 1e-6f && !samples[0].finished);
    free(samples);
    samples = pd_animator_tick(animator, 1200, &count);
    CHECK(count == 1 && samples[0].value == 1.0f && samples[0].finished);
    free(samples);
    CHECK(pd_animator_is_idle(animator));
    pd_animator_free(animator);
}

static void starting_again_replaces_and_cancel_reports_the_current_value(void) {
    pd_animator *animator = pd_animator_new();
    pd_owner owner = pd_owner_make(PD_OWNER_PRESS, 1, 0);
    pd_animator_start(animator, owner, 0.0f, 1.0f, pd_curve_timing(100, PD_EASING_MAKE_LINEAR), 0, 0);
    pd_animator_start(animator, owner, 0.5f, 0.0f, pd_curve_timing(100, PD_EASING_MAKE_LINEAR), 0, 50);
    size_t count;
    free(pd_animator_tick(animator, 50, &count));
    CHECK(count == 1);
    float value;
    CHECK(pd_animator_cancel(animator, owner, 100, &value) && fabsf(value - 0.25f) < 1e-6f);
    CHECK(!pd_animator_cancel(animator, owner, 100, &value));
    pd_animator_start(animator, pd_owner_make(PD_OWNER_TRANSITION, 9, PD_MOTION_OPACITY), 0.0f, 1.0f,
                      pd_curve_timing(10, PD_EASING_MAKE_LINEAR), 0, 0);
    pd_animator_forget(animator, 9);
    CHECK(pd_animator_is_idle(animator));
    pd_animator_free(animator);
}

static void timers_fire_in_order_and_can_be_replaced(void) {
    pd_timers timers;
    memset(&timers, 0, sizeof timers);
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_LONG_PRESS, 1), 500);
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_DEFERRED_PRESS, 2), 250);
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_LONG_PRESS, 1), 400);
    uint64_t deadline;
    CHECK(pd_timers_next_deadline(&timers, &deadline) && deadline == 250);
    size_t count;
    free(pd_timers_take_due(&timers, 100, &count));
    CHECK(count == 0);
    pd_timer *due = pd_timers_take_due(&timers, 450, &count);
    CHECK(count == 2 && pd_timer_eq(due[0], pd_timer_make(PD_TIMER_DEFERRED_PRESS, 2)) &&
          pd_timer_eq(due[1], pd_timer_make(PD_TIMER_LONG_PRESS, 1)));
    free(due);
    CHECK(!pd_timers_next_deadline(&timers, &deadline));
    pd_timers_schedule(&timers, pd_timer_make(PD_TIMER_PRESS_IN, 3), 10);
    CHECK(pd_timers_cancel(&timers, pd_timer_make(PD_TIMER_PRESS_IN, 3)) &&
          !pd_timers_cancel(&timers, pd_timer_make(PD_TIMER_PRESS_IN, 3)));
    pd_timers_free(&timers);
}

/* ---- interaction.rs ------------------------------------------------------------------ */

static bool prop_is(const pd_propmap *map, uint16_t key, pam_value expected) {
    const pam_value *value = map ? pd_propmap_get(map, key) : NULL;
    return value && pd_value_equal(value, &expected);
}

static void state_styles_keep_only_host_states_and_known_properties(void) {
    pd_state_styles styles =
        pd_state_styles_parse(pd_str_c("{\"1\":{\"38\":0.5,\"10\":4278190335},\"3\":{\"11\":-1,\"999\":1},\"5\":{\"38\":0.1}}"));
    CHECK(styles.len == 2);
    const pd_propmap *pressed = pd_state_styles_get(&styles, 1);
    CHECK(pressed != NULL);
    CHECK(prop_is(pressed, PD_KEY_OPACITY, pd_value_float(0.5)));
    CHECK(prop_is(pressed, PD_KEY_BACKGROUND_COLOR, pd_value_integer(4278190335LL)));
    const pd_propmap *hover = pd_state_styles_get(&styles, 3);
    CHECK(hover && hover->len == 1);
    CHECK(pd_state_styles_get(&styles, 5) == NULL);
    pd_state_styles invalid = pd_state_styles_parse(pd_str_c("not json"));
    CHECK(invalid.len == 0);
    pd_state_styles_free(&invalid);
    pd_state_styles grouped = pd_state_styles_parse(pd_str_c("{\"g\":1,\"12\":{\"38\":1.0}}"));
    CHECK(grouped.group);
    CHECK(pd_state_styles_get(&grouped, 12) != NULL);
    CHECK(!styles.group);
    pd_state_styles_free(&grouped);
    pd_state_styles visible = pd_state_styles_parse(pd_str_c("{\"11\":{\"37\":4294967295}}"));
    CHECK(prop_is(pd_state_styles_get(&visible, 11), PD_KEY_BORDER_COLOR, pd_value_integer(4294967295LL)));
    pd_state_styles_free(&visible);
    pd_state_styles_free(&styles);
}

/* ---- gestures.rs -------------------------------------------------------------------- */

static void drags_parse_their_contract(void) {
    pd_gesture_drag drag;
    bool parsed = pd_gesture_drag_parse(
        pd_str_c("axis=y\nmin=0\nrubber=0.5\nsnaps=0,100%\nsettle=spring:230:22:0.72\nsettle.1=timing:190:ease-out\n"
                 "hold=1\nthreshold=120\nvelocity=900\ndrive=|scale|0,50%|1,0.955\ndriveRaw=card|opacity|0,100|1,0\n"
                 "text=label|2|0|0,100|0,60"),
        &drag);
    CHECK(parsed);
    if (!parsed) {
        return;
    }
    CHECK(!drag.horizontal);
    CHECK(drag.has_min && drag.min == 0.0f && !drag.has_max && drag.rubber == 0.5f);
    CHECK(drag.snap_len == 2 && !drag.snaps[0].percent && drag.snaps[0].value == 0.0f && drag.snaps[1].percent &&
          drag.snaps[1].value == 100.0f);
    pd_gesture_settle first = pd_gesture_drag_settle_for(&drag, 0);
    CHECK(first.spring && first.spring_value.stiffness == 230.0f && first.spring_value.mass == 0.72f);
    pd_gesture_settle second = pd_gesture_drag_settle_for(&drag, 1);
    CHECK(!second.spring && second.duration == 190);
    CHECK(drag.hold_len == 1 && drag.holds[0] == 1 && drag.threshold == 120.0f && drag.velocity == 900.0f);
    CHECK(drag.driver_len == 3);
    if (drag.driver_len == 3) {
        CHECK(drag.drivers[1].raw && pd_str_eq_c(pd_string_view(&drag.drivers[1].reference), "card"));
        CHECK(drag.drivers[2].driven.kind == PD_DRIVEN_TEXT && drag.drivers[2].driven.format == 2 &&
              drag.drivers[2].driven.decimals == 0);
    }
    CHECK(pd_gesture_drag_clamp(&drag, -40.0f) == -20.0f);
    CHECK(pd_gesture_drag_clamp(&drag, 30.0f) == 30.0f);
    pd_gesture_drag_free(&drag);
    pd_gesture_drag blank;
    CHECK(!pd_gesture_drag_parse(pd_str_c("  "), &blank));
}

static void drivers_interpolate_and_extrapolate(void) {
    const float input[3] = {0.0f, 100.0f, 200.0f}, output[3] = {1.0f, 0.5f, 0.0f};
    CHECK(pd_gesture_interpolate(input, output, 3, 50.0f, false) == 0.75f);
    CHECK(pd_gesture_interpolate(input, output, 3, 150.0f, false) == 0.25f);
    CHECK(pd_gesture_interpolate(input, output, 3, -50.0f, false) == 1.0f);
    CHECK(pd_gesture_interpolate(input, output, 3, 300.0f, false) == 0.0f);
    CHECK(pd_gesture_interpolate(input, output, 3, -100.0f, true) == 1.5f);
    CHECK(pd_gesture_interpolate(input, output, 3, 300.0f, true) == -0.5f);
    const float down_in[2] = {0.0f, -100.0f}, down_out[2] = {0.0f, 1.0f};
    CHECK(pd_gesture_interpolate(down_in, down_out, 2, -25.0f, false) == 0.25f);
}

static void directions_follow_the_dominant_axis(void) {
    CHECK(pd_gesture_direction_ok(2, -10.0f, 3.0f) && !pd_gesture_direction_ok(2, 10.0f, 3.0f));
    CHECK(pd_gesture_direction_ok(5, 2.0f, 9.0f) && !pd_gesture_direction_ok(5, 9.0f, 2.0f));
    CHECK(pd_gesture_direction_ok(6, 9.0f, -2.0f) && pd_gesture_direction_ok(7, 1.0f, -8.0f));
    CHECK(pd_gesture_direction_ok(1, 0.0f, 0.0f));
}

/* ---- scrolling.rs ------------------------------------------------------------------- */

static void css_sticky_boxes_hold_their_inset_inside_their_containing_block(void) {
    pam_mutation m[9];
    pam_node nodes[4];
    pam_property top[2] = {{PD_KEY_POSITION_TYPE, pd_value_integer(4)}, {PD_KEY_TOP, pd_value_float(0.0)}};
    pam_property bottom[2] = {{PD_KEY_POSITION_TYPE, pd_value_integer(4)}, {PD_KEY_BOTTOM, pd_value_float(10.0)}};
    memset(m, 0, sizeof m);
    memset(nodes, 0, sizeof nodes);
    const uint64_t ids[4] = {1, 2, 3, 4}, parents[4] = {0, 1, 2, 2};
    const uint8_t kinds[4] = {PD_KIND_SCROLL, PD_KIND_COLUMN, PD_KIND_ROW, PD_KIND_ROW};
    m[0].kind = PAM_MUTATION_SET_ROOT;
    m[0].id = 1;
    for (int i = 0; i < 4; i++) {
        nodes[i].id = ids[i];
        nodes[i].parent = parents[i];
        nodes[i].index = 0;
        nodes[i].kind = kinds[i];
        m[1 + i].kind = PAM_MUTATION_CREATE;
        m[1 + i].u.node = &nodes[i];
    }
    nodes[2].properties = top;
    nodes[2].property_count = 2;
    nodes[3].properties = bottom;
    nodes[3].property_count = 2;
    const float ys[4] = {50.0f, 50.0f, 50.0f, 950.0f}, heights[4] = {300.0f, 1000.0f, 37.0f, 40.0f};
    for (int i = 0; i < 4; i++) {
        pam_mutation *layout = &m[5 + i];
        layout->kind = PAM_MUTATION_LAYOUT;
        layout->id = ids[i];
        layout->u.frame.x = 0.0f;
        layout->u.frame.y = ys[i];
        layout->u.frame.width = 400.0f;
        layout->u.frame.height = heights[i];
    }
    pd_scene scene_value;
    pd_scene_init(&scene_value);
    pd_scene *scene = &scene_value;
    pd_scene_apply(scene, m, 9);
    pd_rect viewport = pd_rect_new(0.0f, 50.0f, 400.0f, 300.0f);
#define SHIFT(node, scrolled) pd_scrolling_css_sticky_shift(scene, node, viewport, pd_point_new(0.0f, scrolled), false).y
    CHECK(SHIFT(3, 0.0f) == 0.0f);
    CHECK(SHIFT(3, 200.0f) == 200.0f);
    CHECK(SHIFT(3, 990.0f) == 963.0f);
    CHECK(SHIFT(4, 0.0f) == 50.0f + 300.0f - 10.0f - 990.0f);
    CHECK(SHIFT(4, 700.0f) == 0.0f);
#undef SHIFT
    pd_scene_free(scene);
}

static void put_u32(uint8_t *bytes, size_t *len, uint32_t value) {
    for (int i = 0; i < 4; i++) {
        bytes[(*len)++] = (uint8_t)(value >> (8 * i));
    }
}

static void put_text(uint8_t *bytes, size_t *len, const char *text) {
    size_t n = strlen(text);
    put_u32(bytes, len, (uint32_t)n);
    memcpy(bytes + *len, text, n);
    *len += n;
}

static void sections_flatten_to_headers_and_items(void) {
    uint8_t bytes[128];
    size_t len = 0;
    put_u32(bytes, &len, 2);
    put_text(bytes, &len, "Fruits");
    put_u32(bytes, &len, 2);
    put_text(bytes, &len, "Apple");
    put_text(bytes, &len, "Pear");
    put_text(bytes, &len, "Empty");
    put_u32(bytes, &len, 0);
    pd_section_entry *entries;
    size_t count;
    CHECK(pd_scrolling_decode_sections(bytes, len, &entries, &count));
    CHECK(count == 4);
    if (count == 4) {
        CHECK(pd_str_eq_c(entries[0].text, "Fruits") && entries[0].header);
        CHECK(pd_str_eq_c(entries[1].text, "Apple") && !entries[1].header);
        CHECK(pd_str_eq_c(entries[2].text, "Pear") && !entries[2].header);
        CHECK(pd_str_eq_c(entries[3].text, "Empty") && entries[3].header);
    }
    free(entries);
    bytes[len++] = 0;
    CHECK(!pd_scrolling_decode_sections(bytes, len, &entries, &count));
}

/* ---- motion.rs ---------------------------------------------------------------------- */

static void transition_spec_cycles_lists_and_resolves_rules(void) {
    pd_transition_rules rules = pd_motion_parse_transition_spec(
        pd_str_c("@property opacity,transform\n@duration 120,280\n@timing ease-out,spring:260:18:1\n@delay 40"));
    CHECK(rules.len == 2);
    const pd_transition_rule *opacity = pd_motion_rule_for(&rules, PD_MOTION_OPACITY);
    CHECK(opacity && opacity->duration_ms == 120 && opacity->delay_ms == 40 &&
          pd_str_eq_c(pd_string_view(&opacity->timing), "ease-out"));
    const pd_transition_rule *scale = pd_motion_rule_for(&rules, PD_MOTION_SCALE_X);
    CHECK(scale && scale->duration_ms == 280 && pd_str_eq_c(pd_string_view(&scale->timing), "spring:260:18:1"));
    pd_transition_rules_free(&rules);
    rules = pd_motion_parse_transition_spec(pd_str_c("@property opacity"));
    CHECK(pd_motion_rule_for(&rules, PD_MOTION_ROTATE) == NULL);
    pd_transition_rules_free(&rules);
    rules = pd_motion_parse_transition_spec(pd_str_c(""));
    const pd_transition_rule *all = pd_motion_rule_for(&rules, PD_MOTION_ROTATE);
    CHECK(all && all->duration_ms == 0);
    pd_transition_rules_free(&rules);
    rules = pd_motion_parse_transition_spec(pd_str_c("@property none"));
    CHECK(rules.len == 0);
    pd_transition_rules_free(&rules);
}

static const uint8_t *u8s(const char *text) { return (const uint8_t *)text; }

static void keyframes_carry_values_forward_and_ease_per_segment(void) {
    const char *json = "[{\"offset\":0.0,\"opacity\":0.0,\"translationY\":20.0},{\"offset\":0.5,\"opacity\":1.0},"
                       "{\"offset\":1.0,\"translationY\":0.0}]";
    size_t count;
    pd_keyframe *frames = pd_motion_parse_keyframes(u8s(json), strlen(json), 400.0f, &count);
    CHECK(frames != NULL);
    if (!frames) {
        return;
    }
    CHECK(frames[1].has[PD_MOTION_TRANSLATE_Y] && frames[1].values[PD_MOTION_TRANSLATE_Y] == 20.0f);
    CHECK(frames[2].has[PD_MOTION_OPACITY] && frames[2].values[PD_MOTION_OPACITY] == 1.0f);
    pd_motion_frame middle = pd_motion_sample_keyframes(frames, count, PD_EASING_MAKE_LINEAR, 0.25f);
    CHECK(middle.has[PD_MOTION_OPACITY] && middle.values[PD_MOTION_OPACITY] == 0.5f);
    CHECK(middle.has[PD_MOTION_TRANSLATE_Y] && middle.values[PD_MOTION_TRANSLATE_Y] == 20.0f);
    pd_motion_frame late = pd_motion_sample_keyframes(frames, count, PD_EASING_MAKE_LINEAR, 0.75f);
    CHECK(late.has[PD_MOTION_TRANSLATE_Y] && late.values[PD_MOTION_TRANSLATE_Y] == 10.0f);
    CHECK(!late.has[PD_MOTION_ROTATE]);
    free(frames);
    const char *same = "[{\"offset\":0.5},{\"offset\":0.5}]";
    CHECK(pd_motion_parse_keyframes(u8s(same), strlen(same), 0.0f, &count) == NULL);
    const char *one = "[{\"offset\":0.0}]";
    CHECK(pd_motion_parse_keyframes(u8s(one), strlen(one), 0.0f, &count) == NULL);
    const char *percent = "[{\"offset\":0,\"translationXPercent\":50},{\"offset\":1,\"translationXPercent\":0}]";
    frames = pd_motion_parse_keyframes(u8s(percent), strlen(percent), 400.0f, &count);
    CHECK(frames && frames[0].values[PD_MOTION_TRANSLATE_X] == 200.0f);
    free(frames);
}

static void programs_run_phases_in_sequence_and_tracks_in_parallel(void) {
    const char *text = "pam-motion 1 id=42 iterations=-1\n0 opacity set(0) timing(1,200,linear,0)\n"
                       "0 translateY timing(50%,100,linear,0)\n1 scale timing(2,100,linear,50)";
    pd_parsed_program *parsed = pd_motion_parse_program(pd_str_c(text));
    CHECK(parsed != NULL);
    if (!parsed) {
        return;
    }
    CHECK(pd_parsed_program_id(parsed) == 42 && pd_parsed_program_iterations(parsed) == -1);
    const float initial[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    pd_motion_program *program = pd_motion_program_build(parsed, pd_size_new(100.0f, 80.0f), initial);
    CHECK(pd_motion_program_duration(program) == 350.0f);
    pd_motion_frame early = pd_motion_program_sample(program, 100.0f);
    CHECK(early.has[PD_MOTION_OPACITY] && early.values[PD_MOTION_OPACITY] == 0.5f);
    CHECK(early.has[PD_MOTION_TRANSLATE_Y] && early.values[PD_MOTION_TRANSLATE_Y] == 40.0f);
    CHECK(early.has[PD_MOTION_SCALE_X] && early.values[PD_MOTION_SCALE_X] == 1.0f);
    pd_motion_frame late = pd_motion_program_sample(program, 300.0f);
    CHECK(late.values[PD_MOTION_SCALE_X] == 1.5f && late.values[PD_MOTION_SCALE_Y] == 1.5f);
    CHECK(pd_motion_program_sample(program, 350.0f).values[PD_MOTION_OPACITY] == 1.0f);
    pd_motion_program_free(program);
    CHECK(pd_motion_parse_program(pd_str_c("pam-motion 2 id=1")) == NULL);
    CHECK(pd_motion_parse_program(pd_str_c("pam-motion 1 id=1\n0 opacity jump(1)")) == NULL);
    CHECK(pd_motion_parse_program(pd_str_c("pam-motion 1 id=1\n0 unknown set(1)")) == NULL);
}

static void put_f64(uint8_t *bytes, size_t *len, double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    for (int i = 0; i < 8; i++) {
        bytes[(*len)++] = (uint8_t)(bits >> (8 * i));
    }
}

static void worklets_evaluate_bytecode_and_reject_bad_programs(void) {
    uint8_t bytes[128];
    size_t len = 0;
    memcpy(bytes, "PNW1", 4);
    len = 4;
    bytes[len++] = 3;
    bytes[len++] = 0;
    bytes[len++] = 1;
    bytes[len++] = 0;
    bytes[len++] = 8;
    bytes[len++] = 4;
    const double interpolate[4] = {0.0, 300.0, 0.0, 1.0};
    for (int i = 0; i < 4; i++) {
        put_f64(bytes, &len, interpolate[i]);
    }
    bytes[len++] = 7;
    bytes[len++] = 2;
    put_f64(bytes, &len, 0.0);
    put_f64(bytes, &len, 1.0);
    size_t count;
    pd_worklet_instruction *instructions = pd_motion_parse_worklet(bytes, len, &count);
    CHECK(instructions != NULL);
    double out;
    CHECK(instructions && pd_motion_run_worklet(instructions, count, 150.0, &out) && out == 0.5);
    CHECK(instructions && pd_motion_run_worklet(instructions, count, 900.0, &out) && out == 1.0);
    free(instructions);
    bytes[len] = 0;
    CHECK(pd_motion_parse_worklet(bytes, len + 1, &count) == NULL);
    const uint8_t divide[] = {'P', 'N', 'W', '1', 1, 0, 6, 1, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(pd_motion_parse_worklet(divide, sizeof divide, &count) == NULL);
    CHECK(pd_motion_parse_worklet(u8s("nope"), 4, &count) == NULL);
}

#define T(name) {#name, name}
const pd_test pd_render_tests[] = {
    T(easing_tokens_match_their_definitions),
    T(spring_settles_on_the_target),
    T(tweens_sample_delay_progress_and_finish_once),
    T(starting_again_replaces_and_cancel_reports_the_current_value),
    T(timers_fire_in_order_and_can_be_replaced),
    T(state_styles_keep_only_host_states_and_known_properties),
    T(drags_parse_their_contract),
    T(drivers_interpolate_and_extrapolate),
    T(directions_follow_the_dominant_axis),
    T(css_sticky_boxes_hold_their_inset_inside_their_containing_block),
    T(sections_flatten_to_headers_and_items),
    T(transition_spec_cycles_lists_and_resolves_rules),
    T(keyframes_carry_values_forward_and_ease_per_segment),
    T(programs_run_phases_in_sequence_and_tracks_in_parallel),
    T(worklets_evaluate_bytecode_and_reject_bad_programs),
};
const size_t pd_render_test_count = sizeof pd_render_tests / sizeof pd_render_tests[0];

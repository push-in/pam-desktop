/* presenter/shared.rs: shared element transitions. When a navigation moves
 * between two routes that each hold an element with the same
 * `SharedTransitionTag`, the element flies from one to the other above both
 * routes.
 *
 * The flight is a copy drawn as host chrome, so it is not affected by the
 * transition of the routes themselves. Both tagged elements are hidden while
 * it flies. Between two images the copy is one picture, resized as it flies.
 * For any other pair both elements are copied with what they contain: the
 * copies are scaled to the frame in flight, and the one that leaves fades out
 * over the one that arrives. */
#include <stdlib.h>

#include "pd_json.h"
#include "pd_presenter.h"

#define MAX_FLIGHTS 16
/* The largest element that is copied to fly; a larger one appears with its route. */
#define MAX_COPIED_NODES 96

void pd_shared_elements_init(pd_shared_elements *self) { memset(self, 0, sizeof *self); }

void pd_shared_elements_free(pd_shared_elements *self) {
    free(self->flights);
    free(self->roots.items);
    memset(self, 0, sizeof *self);
}

const pd_node_id *pd_shared_elements_roots(const pd_shared_elements *self, size_t *count) {
    *count = self->roots.len;
    return self->roots.items;
}

size_t pd_flight_roots(const pd_flight *flight, pd_node_id out[2]) {
    if (flight->kind == PD_FLIGHT_PICTURE) {
        out[0] = flight->picture;
        return 1;
    }
    size_t n = 0;
    if (flight->has_leaving) {
        out[n++] = flight->leaving;
    }
    out[n++] = flight->arriving;
    return n;
}

static float mix(float from, float to, float progress) { return from + (to - from) * progress; }

/* A copy keeps the layout it has at `rest`; the transform, in its own
 * coordinates, takes it to the frame in flight. */
static pd_affine copy_transform(bool scale, pd_rect frame, pd_rect rest) {
    pd_affine stretch =
        scale ? pd_affine_scaling(frame.width / rest.width, frame.height / rest.height) : PD_AFFINE_IDENTITY;
    pd_affine move = pd_affine_translation(frame.x - rest.x, frame.y - rest.y);
    return pd_affine_then(&stretch, &move);
}

void pd_flight_place(const pd_flight *flight, pd_scene *scene, float progress) {
    pd_rect frame = pd_rect_new(mix(flight->from.x, flight->to.x, progress), mix(flight->from.y, flight->to.y, progress),
                                mix(flight->from.width, flight->to.width, progress),
                                mix(flight->from.height, flight->to.height, progress));
    if (flight->kind == PD_FLIGHT_PICTURE) {
        pd_scene_set_synthetic_frame(scene, flight->picture, frame);
        if (flight->from_radius != flight->to_radius) {
            pam_value radius = pd_value_float((double)mix(flight->from_radius, flight->to_radius, progress));
            pd_scene_set_prop(scene, flight->picture, PD_KEY_BORDER_RADIUS, &radius);
        }
        return;
    }
    /* The arriving copy is opaque by the middle of the flight and the leaving
     * one only fades after that: faded against each other, the two would let
     * the routes show through. */
    pd_layer_override arriving;
    arriving.opacity = flight->has_leaving ? pd_minf(progress * 2.0f, 1.0f) : 1.0f;
    arriving.transform = copy_transform(flight->scale, frame, flight->to);
    arriving.hidden = false;
    pd_scene_set_layer_override(scene, flight->arriving, PD_LAYER_SLOT_PRESENTER, arriving);
    if (flight->has_leaving) {
        pd_layer_override leaving;
        leaving.opacity = pd_minf(2.0f - progress * 2.0f, 1.0f);
        leaving.transform = copy_transform(flight->scale, frame, flight->from);
        leaving.hidden = false;
        pd_scene_set_layer_override(scene, flight->leaving, PD_LAYER_SLOT_PRESENTER, leaving);
    }
}

/* The number of nodes under `id`, itself included, counted up to `limit`. */
static size_t subtree_size(const pd_scene *scene, pd_node_id id, size_t limit) {
    size_t count = 0;
    pd_id_vec stack = {NULL, 0, 0};
    PD_VEC_PUSH(stack.items, stack.len, stack.cap, id);
    while (stack.len > 0) {
        pd_node_id current = stack.items[--stack.len];
        count++;
        if (count > limit) {
            break;
        }
        const pd_scene_node *node = pd_scene_node_get(scene, current);
        if (node) {
            for (size_t i = 0; i < node->children.len; i++) {
                PD_VEC_PUSH(stack.items, stack.len, stack.cap, node->children.items[i]);
            }
        }
    }
    free(stack.items);
    return count;
}

/* Copies `id` and what it contains as host chrome under `parent`, moved by
 * `(dx, dy)`. Text fields, players, web pages and scrolling content hold state
 * of their own that a copy would not have: they fly as their box. */
static bool copy_subtree(pd_scene *scene, pd_node_id id, pd_node_id parent, uint32_t order, float dx, float dy,
                         pd_node_id *out) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return false;
    }
    bool plain = node->view_class == PAM_DESKTOP_VIEW_BOX || node->view_class == PAM_DESKTOP_VIEW_SURFACE;
    uint8_t kind = plain ? node->kind : PD_KIND_VIEW;
    pd_rect frame = pd_rect_translate(node->frame, dx, dy);
    pd_propmap props = pd_propmap_clone(&node->props);
    pd_propmap_remove(&props, PD_KEY_SHARED_TRANSITION_TAG);
    pd_propmap_remove(&props, PD_KEY_SHARED_TRANSITION_CONFIG);
    if (parent == 0) {
        /* Nothing to press and nothing to read out: the elements are there. */
        pd_propmap_insert_owned(&props, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
        pd_propmap_insert_owned(&props, PD_KEY_ACCESSIBILITY_IMPORTANCE, pd_value_integer(4));
    }
    size_t child_count = 0;
    pd_node_id *children = plain ? pd_scene_ordered_children(scene, id, &child_count) : NULL;
    pd_node_id copy = pd_scene_add_synthetic(scene, parent, kind, &props, frame, order, NULL);
    pd_propmap_free(&props);
    for (size_t index = 0; index < child_count; index++) {
        pd_node_id ignored;
        copy_subtree(scene, children[index], copy, (uint32_t)index, dx, dy, &ignored);
    }
    free(children);
    *out = copy;
    return true;
}

void pd_shared_element_style(pd_str config, bool *scale, bool *cross_fade) {
    pd_json value;
    bool parsed = pd_json_parse(config, &value);
    int64_t mode;
    *scale = !(parsed && pd_json_as_i64(pd_json_get(&value, "resizeMode"), &mode)) || mode == 1;
    const pd_json *fade = parsed ? pd_json_get(&value, "crossFade") : NULL;
    *cross_fade = fade && fade->kind == PD_JSON_BOOL ? fade->u.boolean : true;
    if (parsed) {
        pd_json_free(&value);
    }
}

typedef struct tagged_node {
    const char *tag; /* borrowed from the node's properties */
    size_t tag_len;
    pd_node_id id;
} tagged_node;

typedef struct tagged_list {
    tagged_node *items;
    size_t len, cap;
} tagged_list;

/* Every tagged element under `route`: tag and node. */
static void tagged(const pd_scene *scene, pd_node_id route, tagged_list *found) {
    pd_id_vec stack = {NULL, 0, 0};
    PD_VEC_PUSH(stack.items, stack.len, stack.cap, route);
    while (stack.len > 0) {
        pd_node_id current = stack.items[--stack.len];
        const pd_scene_node *node = pd_scene_node_get(scene, current);
        if (!node) {
            continue;
        }
        pd_str tag;
        if (pd_props_text(pd_scene_node_props(node), PD_KEY_SHARED_TRANSITION_TAG, &tag) && tag.len > 0) {
            tagged_node entry = {tag.ptr, tag.len, current};
            PD_VEC_PUSH(found->items, found->len, found->cap, entry);
        }
        for (size_t i = node->children.len; i > 0; i--) {
            PD_VEC_PUSH(stack.items, stack.len, stack.cap, node->children.items[i - 1]);
        }
    }
    free(stack.items);
}

/* The frame of a node as it sits in the window, ignoring presentation
 * transforms (the incoming route is still off screen). */
static bool window_frame(const pd_scene *scene, pd_node_id id, pd_rect *out) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return false;
    }
    pd_point origin = pd_scene_window_origin(scene, id);
    *out = pd_rect_new(origin.x, origin.y, node->frame.width, node->frame.height);
    return true;
}

static float clamp64_to_f32(double value, double low, double high) {
    if (value < low) {
        value = low;
    }
    if (value > high) {
        value = high;
    }
    return (float)value;
}

static uint32_t clamp_duration(double duration) {
    if (duration < 0.0) {
        duration = 0.0;
    }
    if (duration > 2000.0) {
        duration = 2000.0;
    }
    return (uint32_t)duration;
}

uint32_t pd_shared_timing(pd_str config, bool pop, uint32_t fallback_ms, pd_curve *curve) {
    pd_json value;
    bool parsed = pd_json_parse(config, &value);
    const pd_json *root = parsed ? &value : NULL;
#define NUMBER(key, out) pd_json_as_f64(pd_json_get(root, key), out)
    double number;
    uint32_t duration = NUMBER("durationMs", &number) ? clamp_duration(number) : config.len == 0 ? fallback_ms : 500;
    int64_t easing = NUMBER("easing", &number) ? pd_f64_as_i64(number) : 2;
    if (pop) {
        /* The way back may have a curve of its own. */
        if (NUMBER("returnDurationMs", &number)) {
            duration = clamp_duration(number);
        }
        if (NUMBER("returnEasing", &number)) {
            easing = pd_f64_as_i64(number);
        }
    }
    switch (easing) {
    case 1: *curve = pd_curve_timing(duration, pd_easing_simple(PD_EASING_LINEAR)); break;
    case 3: {
        float stiffness = clamp64_to_f32(NUMBER("stiffness", &number) ? number : 220.0, 1.0, 1000.0);
        float mass = clamp64_to_f32(NUMBER("mass", &number) ? number : 1.0, 0.1, 10.0);
        float ratio = clamp64_to_f32(NUMBER("damping", &number) ? number : 0.82, 0.01, 1.0);
        pd_spring spring = {stiffness, ratio * 2.0f * sqrtf(stiffness * mass), mass, 0.0f};
        *curve = pd_curve_spring(spring, 0.0f, 1.0f);
        break;
    }
    case 4: *curve = pd_curve_timing(duration, pd_easing_simple(PD_EASING_IN_CUBIC)); break;
    default: *curve = pd_curve_timing(duration, PD_EASING_EASE_IN_OUT); break;
    }
#undef NUMBER
    if (parsed) {
        pd_json_free(&value);
    }
    return duration;
}

static bool is_picture(uint8_t kind) { return kind == PD_KIND_IMAGE || kind == PD_KIND_IMAGE_BACKGROUND; }

bool pd_shared_elements_finish(pd_shared_elements *self, pd_ctx *ctx) {
    if (self->flight_count == 0) {
        return false;
    }
    pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_SHARED_FLIGHT, 0, 0), ctx->now_ms, NULL);
    for (size_t i = 0; i < self->flight_count; i++) {
        const pd_flight *flight = &self->flights[i];
        pd_node_id roots[2];
        size_t n = pd_flight_roots(flight, roots);
        for (size_t k = 0; k < n; k++) {
            pd_scene_remove_synthetic(ctx->scene, roots[k]);
        }
        pd_scene_set_layer_override(ctx->scene, flight->source, PD_LAYER_SLOT_INTERACTION, PD_LAYER_OVERRIDE_NONE);
        pd_scene_set_layer_override(ctx->scene, flight->destination, PD_LAYER_SLOT_INTERACTION,
                                    PD_LAYER_OVERRIDE_NONE);
    }
    self->flight_count = 0;
    self->roots.len = 0;
    return true;
}

/* Frames are laid out before scrolling: the copies start from where the
 * elements show. */
static void shown_offset(const pd_scene *scene, pd_node_id id, pd_rect shown, float *dx, float *dy) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    pd_rect laid_out = node ? node->frame : shown;
    *dx = shown.x - laid_out.x;
    *dy = shown.y - laid_out.y;
}

bool pd_shared_elements_start(pd_shared_elements *self, pd_ctx *ctx, pd_node_id outgoing, pd_node_id incoming,
                              bool pop, uint32_t navigation_ms) {
    bool had_flights = pd_shared_elements_finish(self, ctx);
    if (ctx->reduced_motion || navigation_ms == 0) {
        return had_flights;
    }
    tagged_list sources = {NULL, 0, 0}, destinations = {NULL, 0, 0};
    tagged(ctx->scene, outgoing, &sources);
    if (sources.len == 0) {
        free(sources.items);
        return had_flights;
    }
    tagged(ctx->scene, incoming, &destinations);
    pd_size viewport = pd_size_new(ctx->viewport.width, ctx->viewport.height);
    bool has_longest = false;
    uint32_t longest_duration = 0;
    pd_curve longest_curve;
    memset(&longest_curve, 0, sizeof longest_curve);
    for (size_t s = 0; s < sources.len; s++) {
        if (self->flight_count == MAX_FLIGHTS) {
            break;
        }
        pd_node_id source = sources.items[s].id;
        pd_str tag = pd_str_make(sources.items[s].tag, sources.items[s].tag_len);
        bool matched = false;
        pd_node_id destination = 0;
        for (size_t d = 0; d < destinations.len; d++) {
            if (pd_str_eq(pd_str_make(destinations.items[d].tag, destinations.items[d].tag_len), tag)) {
                matched = true;
                destination = destinations.items[d].id;
                break;
            }
        }
        if (!matched) {
            continue;
        }
        /* Only what the user can see leaves from where it is. */
        if (pd_scene_visible_fraction(ctx->scene, source, viewport) < 0.5f) {
            continue;
        }
        pd_rect from, to;
        if (!window_frame(ctx->scene, source, &from) || !window_frame(ctx->scene, destination, &to)) {
            continue;
        }
        if (pd_rect_is_empty(from) || pd_rect_is_empty(to)) {
            continue;
        }
        const pd_scene_node *source_node = pd_scene_node_get(ctx->scene, source);
        const pd_scene_node *destination_node = pd_scene_node_get(ctx->scene, destination);
        if (!source_node || !destination_node) {
            continue;
        }
        /* The route on top decides how the flight moves. */
        const pd_scene_node *top = pop ? source_node : destination_node;
        const pd_scene_node *other = pop ? destination_node : source_node;
        pd_str config;
        if (!pd_props_text(pd_scene_node_props(top), PD_KEY_SHARED_TRANSITION_CONFIG, &config) &&
            !pd_props_text(pd_scene_node_props(other), PD_KEY_SHARED_TRANSITION_CONFIG, &config)) {
            config = pd_str_c("");
        }
        pd_curve flight_curve;
        uint32_t flight_duration = pd_shared_timing(config, pop, navigation_ms, &flight_curve);
        if (!has_longest || flight_duration > longest_duration) {
            has_longest = true;
            longest_duration = flight_duration;
            longest_curve = flight_curve;
        }
        pd_flight flight;
        memset(&flight, 0, sizeof flight);
        if (is_picture(source_node->kind) && is_picture(destination_node->kind)) {
            pd_props source_props = pd_scene_node_props(source_node);
            pd_props destination_props = pd_scene_node_props(destination_node);
            float from_radius = pd_props_number_or(source_props, PD_KEY_BORDER_RADIUS, 0.0f);
            float to_radius = pd_props_number_or(destination_props, PD_KEY_BORDER_RADIUS, 0.0f);
            /* The picture that will be on screen at the end is the one that flies. */
            static const uint16_t keys[] = {PD_KEY_SOURCE,     PD_KEY_IMAGE_SOURCE_SET,      PD_KEY_IMAGE_FIT,
                                            PD_KEY_TINT_COLOR, PD_KEY_IMAGE_REQUEST_HEADERS, PD_KEY_IMAGE_CACHE_POLICY};
            pd_propmap props = {NULL, 0, 0};
            for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
                const pam_value *raw = pd_props_raw(destination_props, keys[k]);
                if (!raw) {
                    raw = pd_props_raw(source_props, keys[k]);
                }
                if (raw) {
                    pd_propmap_insert(&props, keys[k], raw);
                }
            }
            pd_propmap_insert_owned(&props, PD_KEY_IMAGE_FADE_DURATION_MS, pd_value_integer(0));
            pd_propmap_insert_owned(&props, PD_KEY_BORDER_RADIUS, pd_value_float((double)from_radius));
            pd_propmap_insert_owned(&props, PD_KEY_OVERFLOW, pd_value_integer(2));
            pd_propmap_insert_owned(&props, PD_KEY_POINTER_EVENTS, pd_value_integer(2));
            flight.kind = PD_FLIGHT_PICTURE;
            flight.picture = pd_scene_add_synthetic(ctx->scene, 0, PD_KIND_IMAGE, &props, from,
                                                    (uint32_t)self->flight_count * 2, NULL);
            pd_propmap_free(&props);
            flight.from_radius = from_radius;
            flight.to_radius = to_radius;
        } else {
            if (subtree_size(ctx->scene, source, MAX_COPIED_NODES) > MAX_COPIED_NODES ||
                subtree_size(ctx->scene, destination, MAX_COPIED_NODES) > MAX_COPIED_NODES) {
                continue;
            }
            bool scale, cross_fade;
            pd_shared_element_style(config, &scale, &cross_fade);
            uint32_t order = (uint32_t)self->flight_count * 2;
            bool has_leaving = false;
            pd_node_id leaving = 0;
            float dx, dy;
            if (cross_fade) {
                shown_offset(ctx->scene, source, from, &dx, &dy);
                has_leaving = copy_subtree(ctx->scene, source, 0, order, dx, dy, &leaving);
            }
            shown_offset(ctx->scene, destination, to, &dx, &dy);
            pd_node_id arriving;
            if (!copy_subtree(ctx->scene, destination, 0, order + 1, dx, dy, &arriving)) {
                if (has_leaving) {
                    pd_scene_remove_synthetic(ctx->scene, leaving);
                }
                continue;
            }
            flight.kind = PD_FLIGHT_ELEMENTS;
            flight.arriving = arriving;
            flight.has_leaving = has_leaving;
            flight.leaving = leaving;
            flight.scale = scale;
        }
        pd_scene_set_layer_override(ctx->scene, source, PD_LAYER_SLOT_INTERACTION, PD_LAYER_OVERRIDE_HIDDEN);
        pd_scene_set_layer_override(ctx->scene, destination, PD_LAYER_SLOT_INTERACTION, PD_LAYER_OVERRIDE_HIDDEN);
        flight.source = source;
        flight.destination = destination;
        flight.from = from;
        flight.to = to;
        pd_flight_place(&flight, ctx->scene, 0.0f);
        PD_VEC_PUSH(self->flights, self->flight_count, self->flight_cap, flight);
    }
    free(sources.items);
    free(destinations.items);
    if (!has_longest) {
        return had_flights;
    }
    self->roots.len = 0;
    for (size_t i = 0; i < self->flight_count; i++) {
        pd_node_id roots[2];
        size_t n = pd_flight_roots(&self->flights[i], roots);
        for (size_t k = 0; k < n; k++) {
            PD_VEC_PUSH(self->roots.items, self->roots.len, self->roots.cap, roots[k]);
        }
    }
    /* Every flight of a transition shares the longest duration and its curve. */
    if (longest_duration == 0) {
        return pd_shared_elements_finish(self, ctx) || had_flights;
    }
    pd_animator_start(ctx->animator, pd_owner_make(PD_OWNER_SHARED_FLIGHT, 0, 0), 0.0f, 1.0f, longest_curve, 0,
                      ctx->now_ms);
    return true;
}

bool pd_shared_elements_on_sample(pd_shared_elements *self, pd_ctx *ctx, float progress, bool finished) {
    if (finished) {
        return pd_shared_elements_finish(self, ctx);
    }
    progress = pd_clampf(progress, 0.0f, 1.0f);
    for (size_t i = 0; i < self->flight_count; i++) {
        pd_flight_place(&self->flights[i], ctx->scene, progress);
    }
    return false;
}

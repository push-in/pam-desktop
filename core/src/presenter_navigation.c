/* presenter/navigation.rs: `NavigationHost`, stack transitions between route
 * screens.
 *
 * The children of a host are the mounted routes (only the top two entries of
 * the stack, plus kept-alive ones). The host shows one route, animates a
 * transition whenever `NavigationRevision` changes and must report
 * `AnimationComplete` afterwards: PHP only releases the outgoing route then. */
#include <stdlib.h>

#include "pd_presenter.h"

#define OPERATION_PUSH 2
#define OPERATION_POP 3
#define OPERATION_REPLACE 4

#define TRANSITION_NONE 8

typedef struct run {
    int64_t operation;
    int64_t transition;
    int64_t presentation;
    pd_node_id incoming;
    bool has_outgoing;
    pd_node_id outgoing;
} run;

typedef struct pd_navigation_host {
    int64_t revision;
    /* The route on screen when no transition runs. */
    bool has_active;
    pd_node_id active;
    /* The previous route, kept visible under a modal presentation. */
    bool has_underlay;
    pd_node_id underlay;
    /* The route presented as a form sheet and the fraction of the host it covers. */
    bool has_sheet;
    pd_node_id sheet;
    float detent;
    bool has_run;
    run run;
    /* `NavigationRevision` changed in the commit being applied. */
    bool navigate;
    /* Children changed in the commit being applied. */
    bool sync;
} pd_navigation_host;

typedef pd_navigation_host host_t;

static pd_owner owner_of(pd_node_id id) { return pd_owner_make(PD_OWNER_NAVIGATION, id, 0); }

void pd_navigation_init(pd_navigation *self) {
    memset(self, 0, sizeof *self);
    pd_idmap_init(&self->hosts, sizeof(host_t));
}

void pd_navigation_free(pd_navigation *self) { pd_idmap_free(&self->hosts); }

/* Where a form sheet rests: pushed down so only its detent shows. */
static pd_affine sheet_offset(const pd_ctx *ctx, pd_node_id host, bool has_sheet, pd_node_id sheet, float detent,
                              pd_node_id route) {
    if (has_sheet && sheet == route) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, host);
        float height = node ? node->frame.height : 0.0f;
        return pd_affine_translation(0.0f, pd_maxf(pd_minf(height * (1.0f - detent), height - 48.0f), 0.0f));
    }
    return PD_AFFINE_IDENTITY;
}

/* A route at rest: in place, or at its sheet position. */
static pd_layer_override resting(const pd_ctx *ctx, pd_node_id host, bool has_sheet, pd_node_id sheet, float detent,
                                 pd_node_id route) {
    pd_layer_override value = PD_LAYER_OVERRIDE_NONE;
    value.transform = sheet_offset(ctx, host, has_sheet, sheet, detent, route);
    return value;
}

/* Engine children of a host, bottom to top (chrome excluded). */
static pd_node_id *routes_of(const pd_ctx *ctx, pd_node_id host, size_t *count) {
    size_t n;
    pd_node_id *children = pd_scene_ordered_children(ctx->scene, host, &n);
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, children[i]);
        if (node && !pd_scene_node_is_synthetic(node)) {
            children[kept++] = children[i];
        }
    }
    *count = kept;
    return children;
}

static bool contains(const pd_node_id *ids, size_t count, pd_node_id id) {
    for (size_t i = 0; i < count; i++) {
        if (ids[i] == id) {
            return true;
        }
    }
    return false;
}

void pd_navigation_on_change(pd_navigation *self, pd_ctx *ctx, const pd_change *change) {
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (change->node_kind == PD_KIND_NAVIGATION_HOST) {
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, change->id);
            host_t host;
            memset(&host, 0, sizeof host);
            host.revision = node ? pd_props_integer_or(pd_scene_node_props(node), PD_KEY_NAVIGATION_REVISION, 0) : 0;
            host.sync = true;
            pd_idmap_insert(&self->hosts, change->id, &host, NULL);
            self->dirty = true;
        }
        break;
    case PD_CHANGE_REMOVED:
        if (change->node_kind == PD_KIND_NAVIGATION_HOST) {
            pd_idmap_remove(&self->hosts, change->id, NULL);
            pd_animator_cancel(ctx->animator, owner_of(change->id), ctx->now_ms, NULL);
        }
        break;
    case PD_CHANGE_UPDATED:
        if (change->key == PD_KEY_NAVIGATION_REVISION) {
            host_t *host = pd_idmap_get(&self->hosts, change->id);
            if (host) {
                host->navigate = true;
                self->dirty = true;
            }
        }
        break;
    case PD_CHANGE_CHILDREN:
    case PD_CHANGE_FRAME: {
        /* A resized host moves its sheet. */
        host_t *host = pd_idmap_get(&self->hosts, change->id);
        if (host) {
            host->sync = true;
            self->dirty = true;
        }
        break;
    }
    default: break;
    }
}

/* Children changed without a navigation: keep exactly one route visible. */
static void sync(pd_navigation *self, pd_ctx *ctx, pd_node_id id) {
    size_t count;
    pd_node_id *routes = routes_of(ctx, id, &count);
    host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host) {
        free(routes);
        return;
    }
    if (host->has_run) {
        /* A route of the running transition left: settle it now. */
        run r = host->run;
        bool gone = !contains(routes, count, r.incoming) || (r.has_outgoing && !contains(routes, count, r.outgoing));
        if (!gone) {
            /* New siblings stay hidden until their own navigation runs. */
            for (size_t i = 0; i < count; i++) {
                if (routes[i] != r.incoming && !(r.has_outgoing && routes[i] == r.outgoing)) {
                    pd_scene_set_layer_override(ctx->scene, routes[i], PD_LAYER_SLOT_PRESENTER,
                                                PD_LAYER_OVERRIDE_HIDDEN);
                }
            }
            free(routes);
            return;
        }
        pd_animator_cancel(ctx->animator, owner_of(id), ctx->now_ms, NULL);
        host->has_run = false;
    }
    if (!(host->has_active && contains(routes, count, host->active))) {
        host->has_active = count > 0;
        host->active = count > 0 ? routes[count - 1] : 0;
    }
    if (!(host->has_underlay && contains(routes, count, host->underlay))) {
        host->has_underlay = false;
    }
    if (!(host->has_sheet && contains(routes, count, host->sheet))) {
        host->has_sheet = false;
    }
    host_t copy = *host;
    for (size_t i = 0; i < count; i++) {
        pd_node_id route = routes[i];
        /* A route under a modal presentation stays visible below the active one. */
        bool shown = (copy.has_active && route == copy.active) || (copy.has_underlay && route == copy.underlay);
        pd_layer_override value = shown ? resting(ctx, id, copy.has_sheet, copy.sheet, copy.detent, route)
                                        : PD_LAYER_OVERRIDE_HIDDEN;
        pd_scene_set_layer_override(ctx->scene, route, PD_LAYER_SLOT_PRESENTER, value);
    }
    free(routes);
}

/* Places both routes for eased progress `p` (0 = start, 1 = end). */
static void apply(const pd_navigation *self, pd_ctx *ctx, pd_node_id id, float p) {
    const host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host || !host->has_run) {
        return;
    }
    run r = host->run;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    float width = node->frame.width, height = node->frame.height;
    bool pop = r.operation == OPERATION_POP;
    int64_t direction_value;
    bool rtl = pd_props_integer(pd_scene_node_props(node), PD_KEY_LAYOUT_DIRECTION, &direction_value) &&
               direction_value == 2;
    float side = rtl ? -1.0f : 1.0f;
    float direction = r.transition == 3 ? -1.0f : side;
    pd_point center = pd_point_new(width / 2.0f, height / 2.0f);

    pd_layer_override incoming = PD_LAYER_OVERRIDE_NONE;
    pd_layer_override outgoing = PD_LAYER_OVERRIDE_NONE;
    switch (r.transition) {
    case 2:
    case 3:
        if (pop) {
            incoming.transform = pd_affine_translation(-direction * width * 0.28f * (1.0f - p), 0.0f);
            outgoing.transform = pd_affine_translation(direction * width * p, 0.0f);
        } else {
            incoming.transform = pd_affine_translation(direction * width * (1.0f - p), 0.0f);
            outgoing.transform = pd_affine_translation(-direction * width * 0.28f * p, 0.0f);
        }
        outgoing.opacity = 1.0f - 0.18f * p;
        break;
    case 4:
    case 9: {
        float sign = r.transition == 9 ? -1.0f : 1.0f;
        if (pop) {
            outgoing.transform = pd_affine_translation(0.0f, sign * height * p);
        } else {
            incoming.transform = pd_affine_translation(0.0f, sign * height * (1.0f - p));
        }
        outgoing.opacity = 1.0f - 0.12f * p;
        break;
    }
    case 5:
        /* A transparent modal route only fades itself; the route below stays. */
        if (r.presentation == 5 || r.presentation == 6) {
            if (pop) {
                outgoing.opacity = 1.0f - p;
            } else {
                incoming.opacity = p;
            }
        } else {
            incoming.opacity = p;
            outgoing.opacity = 1.0f - p;
        }
        break;
    case 6:
        incoming.opacity = p;
        incoming.transform = pd_affine_translation(0.0f, 0.08f * height * (1.0f - p));
        break;
    case 7: {
        incoming.opacity = p;
        float scale = 0.94f + 0.06f * p;
        pd_affine scaling = pd_affine_scaling(scale, scale);
        incoming.transform = pd_affine_around(&scaling, center);
        break;
    }
    case 10: {
        float sign = pop ? -1.0f : 1.0f;
        incoming.opacity = p;
        incoming.transform = pd_affine_translation(sign * side * width * 0.12f * (1.0f - p), 0.0f);
        outgoing.opacity = 1.0f - p;
        outgoing.transform = pd_affine_translation(-sign * side * width * 0.08f * p, 0.0f);
        break;
    }
    case 11: {
        float sign = pop ? -1.0f : 1.0f;
        incoming.opacity = p;
        incoming.transform = pd_affine_translation(0.0f, sign * height * 0.08f * (1.0f - p));
        outgoing.opacity = 1.0f - p;
        outgoing.transform = pd_affine_translation(0.0f, -sign * height * 0.05f * p);
        break;
    }
    case 12: {
        /* A flip around the vertical axis, seen head on: each half of the
         * turn shows one route squeezed horizontally. */
        incoming.opacity = p;
        float turn_in = pd_maxf(sinf(1.57079637f * p), 0.001f);
        float turn_out = pd_maxf(cosf(1.57079637f * p), 0.001f);
        pd_affine in = pd_affine_scaling(turn_in, 1.0f), out = pd_affine_scaling(turn_out, 1.0f);
        incoming.transform = pd_affine_around(&in, center);
        outgoing.transform = pd_affine_around(&out, center);
        break;
    }
    case 13:
        if (pop) {
            outgoing.transform = pd_affine_translation(direction * width * p, 0.0f);
        } else {
            incoming.transform = pd_affine_translation(direction * width * (1.0f - p), 0.0f);
        }
        break;
    default: break;
    }
    /* A form sheet moves between below the host and its detent. */
    pd_affine offset = sheet_offset(ctx, id, host->has_sheet, host->sheet, host->detent, r.incoming);
    incoming.transform = pd_affine_then(&incoming.transform, &offset);
    pd_scene_set_layer_override(ctx->scene, r.incoming, PD_LAYER_SLOT_PRESENTER, incoming);
    if (r.has_outgoing) {
        offset = sheet_offset(ctx, id, host->has_sheet, host->sheet, host->detent, r.outgoing);
        outgoing.transform = pd_affine_then(&outgoing.transform, &offset);
        pd_scene_set_layer_override(ctx->scene, r.outgoing, PD_LAYER_SLOT_PRESENTER, outgoing);
    }
}

/* Settles the transition and tells PHP it is over. */
static void finish(pd_navigation *self, pd_ctx *ctx, pd_node_id id) {
    host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host || !host->has_run) {
        return;
    }
    run r = host->run;
    host->has_run = false;
    host->has_active = true;
    host->active = r.incoming;
    if ((host->has_underlay && host->underlay == r.incoming) || !r.has_outgoing) {
        host->has_underlay = false;
    }
    bool stays = r.operation != OPERATION_POP && r.presentation >= 3 && r.presentation <= 7;
    if (r.has_outgoing) {
        /* Modal presentations keep the previous route visible underneath. */
        host->has_underlay = stays;
        host->underlay = stays ? r.outgoing : 0;
        if (host->has_sheet && host->sheet == r.outgoing && !stays) {
            host->has_sheet = false;
        }
    }
    bool has_sheet = host->has_sheet;
    pd_node_id sheet = host->sheet;
    float detent = host->detent;
    pd_scene_set_layer_override(ctx->scene, r.incoming, PD_LAYER_SLOT_PRESENTER,
                                resting(ctx, id, has_sheet, sheet, detent, r.incoming));
    if (r.has_outgoing) {
        pd_layer_override value =
            stays ? resting(ctx, id, has_sheet, sheet, detent, r.outgoing) : PD_LAYER_OVERRIDE_HIDDEN;
        pd_scene_set_layer_override(ctx->scene, r.outgoing, PD_LAYER_SLOT_PRESENTER, value);
    }
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_ANIMATION_COMPLETE, PD_EVENT_ANIMATION_COMPLETE, NULL, 0);
}

/* `str::trim` + `f32::from_str` of one comma separated detent. */
static bool parse_detent(pd_str piece, float *out);

static float sheet_detent(pd_props props) {
    pd_str text = pd_props_text_or_empty(props, PD_KEY_NAVIGATION_SHEET_DETENTS);
    int64_t initial = pd_props_integer_or(props, PD_KEY_NAVIGATION_SHEET_INITIAL_DETENT_INDEX, 1);
    uint64_t wanted = (uint64_t)(initial < 1 ? 1 : initial) - 1;
    uint64_t seen = 0;
    float detent = 1.0f;
    size_t start = 0;
    for (size_t i = 0; i <= text.len; i++) {
        if (i == text.len || text.ptr[i] == ',') {
            float value;
            if (parse_detent(pd_str_make(text.ptr + start, i - start), &value)) {
                if (seen == wanted) {
                    detent = value;
                    break;
                }
                seen++;
            }
            start = i + 1;
        }
    }
    return pd_clampf(detent, 0.05f, 1.0f);
}

static void navigate(pd_navigation *self, pd_ctx *ctx, pd_node_id id) {
    /* A newer navigation first settles the running one. */
    host_t *running = pd_idmap_get(&self->hosts, id);
    if (running && running->has_run) {
        pd_animator_cancel(ctx->animator, owner_of(id), ctx->now_ms, NULL);
        finish(self, ctx, id);
    }
    size_t count;
    pd_node_id *routes = routes_of(ctx, id, &count);
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        free(routes);
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t revision = pd_props_integer_or(props, PD_KEY_NAVIGATION_REVISION, 0);
    int64_t operation = pd_props_integer_or(props, PD_KEY_NAVIGATION_OPERATION, 1);
    int64_t transition = pd_props_integer_or(props, PD_KEY_NAVIGATION_TRANSITION, 1);
    if (transition == 1) {
        transition = 2;
    }
    int64_t duration_value = pd_props_integer_or(props, PD_KEY_NAVIGATION_DURATION_MS, 240);
    uint32_t duration = (uint32_t)(duration_value < 0 ? 0 : duration_value > 2000 ? 2000 : duration_value);
    int64_t presentation = pd_props_integer_or(props, PD_KEY_NAVIGATION_PRESENTATION, 1);
    /* The detent a form sheet opens at, and its corner radius. */
    float detent = sheet_detent(props);
    float radius = pd_props_number_or(props, PD_KEY_NAVIGATION_SHEET_CORNER_RADIUS, 0.0f);
    float corner = radius > 0.0f ? radius : 20.0f;
    host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host) {
        free(routes);
        return;
    }
    if (host->revision == revision) {
        free(routes);
        sync(self, ctx, id);
        return;
    }
    host->revision = revision;

    bool has_previous = host->has_active && contains(routes, count, host->active);
    pd_node_id previous = host->active;
    bool has_incoming = false, has_outgoing = false;
    pd_node_id incoming = 0, outgoing = 0;
    if (operation == OPERATION_PUSH || operation == OPERATION_REPLACE) {
        has_incoming = count > 0;
        incoming = count > 0 ? routes[count - 1] : 0;
        has_outgoing = has_previous;
        outgoing = previous;
    } else if (operation == OPERATION_POP) {
        has_outgoing = count > 0;
        outgoing = count > 0 ? routes[count - 1] : 0;
        has_incoming = count >= 2;
        incoming = count >= 2 ? routes[count - 2] : 0;
    } else {
        /* Idle and Reset show the top route without a transition or an event. */
        host->has_active = count > 0;
        host->active = count > 0 ? routes[count - 1] : 0;
        free(routes);
        sync(self, ctx, id);
        return;
    }
    if (!has_incoming) {
        host->has_active = count > 0;
        host->active = count > 0 ? routes[count - 1] : 0;
        free(routes);
        sync(self, ctx, id);
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_ANIMATION_COMPLETE, PD_EVENT_ANIMATION_COMPLETE, NULL, 0);
        return;
    }
    if (has_outgoing && outgoing == incoming) {
        has_outgoing = false;
    }
    host->has_run = true;
    host->run.operation = operation;
    host->run.transition = transition;
    host->run.presentation = presentation;
    host->run.incoming = incoming;
    host->run.has_outgoing = has_outgoing;
    host->run.outgoing = has_outgoing ? outgoing : 0;
    if (presentation == 7 && operation != OPERATION_POP) {
        host->has_sheet = true;
        host->sheet = incoming;
        host->detent = detent;
        /* A sheet has rounded top corners and floats over the route below. */
        pd_propmap look = {NULL, 0, 0};
        pd_propmap_insert_owned(&look, PD_KEY_BORDER_TOP_LEFT_RADIUS, pd_value_float((double)corner));
        pd_propmap_insert_owned(&look, PD_KEY_BORDER_TOP_RIGHT_RADIUS, pd_value_float((double)corner));
        pd_propmap_insert_owned(&look, PD_KEY_OVERFLOW, pd_value_integer(2));
        pam_value shadows = pd_value_string(pd_str_c("[[0,-4,24,0,1023410176,0]]"));
        pd_propmap_insert(&look, PD_KEY_BOX_SHADOWS, &shadows);
        pd_scene_set_style_overlay(ctx->scene, incoming, PD_STYLE_LAYER_PRESENTER, &look);
        pd_propmap_free(&look);
    }

    /* Only the two routes of the transition are visible while it runs. */
    for (size_t i = 0; i < count; i++) {
        if (routes[i] != incoming && !(has_outgoing && routes[i] == outgoing)) {
            pd_scene_set_layer_override(ctx->scene, routes[i], PD_LAYER_SLOT_PRESENTER, PD_LAYER_OVERRIDE_HIDDEN);
        }
    }
    free(routes);
    bool instant = transition == TRANSITION_NONE || duration == 0 || ctx->reduced_motion || !has_outgoing;
    if (!instant && has_outgoing) {
        self->has_started = true;
        self->started.outgoing = outgoing;
        self->started.incoming = incoming;
        self->started.pop = operation == OPERATION_POP;
        self->started.duration = duration;
    }
    if (instant) {
        finish(self, ctx, id);
    } else {
        apply(self, ctx, id, 0.0f);
        /* The curve the Android host uses: 1 - (1 - t)^3.5. */
        pd_animator_start(ctx->animator, owner_of(id), 0.0f, 1.0f,
                          pd_curve_timing(duration, pd_easing_decelerate(1.75f)), 0, ctx->now_ms);
    }
}

void pd_navigation_after_commit(pd_navigation *self, pd_ctx *ctx) {
    if (!self->dirty) {
        return;
    }
    self->dirty = false;
    size_t total = pd_idmap_len(&self->hosts), n = 0, position = 0;
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (total + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&self->hosts, &position, &key, &value)) {
        const host_t *host = value;
        if (host->navigate || host->sync) {
            ids[n++] = key;
        }
    }
    for (size_t i = 0; i < n; i++) {
        host_t *host = pd_idmap_get(&self->hosts, ids[i]);
        if (!host) {
            continue;
        }
        bool navigate_now = host->navigate, sync_now = host->sync;
        host->navigate = false;
        host->sync = false;
        if (navigate_now) {
            navigate(self, ctx, ids[i]);
        } else if (sync_now) {
            sync(self, ctx, ids[i]);
        }
    }
    free(ids);
}

void pd_navigation_on_sample(pd_navigation *self, pd_ctx *ctx, pd_node_id id, float progress, bool finished) {
    if (finished) {
        finish(self, ctx, id);
    } else {
        apply(self, ctx, id, progress);
    }
}

bool pd_navigation_take_started(pd_navigation *self, pd_flight_start *out) {
    if (!self->has_started) {
        return false;
    }
    self->has_started = false;
    *out = self->started;
    return true;
}

bool pd_navigation_is_transitioning(const pd_navigation *self, pd_node_id id) {
    const host_t *host = pd_idmap_get(&self->hosts, id);
    return host && host->has_run;
}

bool pd_navigation_active_route(const pd_navigation *self, pd_node_id id, pd_node_id *out) {
    const host_t *host = pd_idmap_get(&self->hosts, id);
    if (!host || !host->has_active) {
        return false;
    }
    *out = host->active;
    return true;
}

#include "pd_unicode.h"

static bool parse_detent(pd_str piece, float *out) {
    size_t start = 0, end = piece.len;
    while (start < end) {
        size_t at = start;
        if (!pd_char_is_whitespace(pd_utf8_next(piece.ptr, piece.len, &at))) {
            break;
        }
        start = at;
    }
    while (end > start) {
        size_t at = end;
        if (!pd_char_is_whitespace(pd_utf8_prev(piece.ptr, &at))) {
            break;
        }
        end = at;
    }
    return pd_parse_f32(pd_str_make(piece.ptr + start, end - start), out);
}

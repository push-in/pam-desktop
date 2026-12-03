/* scroll.rs: scroll views, drawn by the backend: offsets snapped to device
 * pixels, wheel glides, timed scroll_to, overlay scroll bars that fade. */
#include "w32.h"

#define GLIDE_TAU_MS 70.0f
#define TIMED_MS 250.0f
#define BAR_FADE_MS 220.0f
#define BAR_THICKNESS 6.0f
#define BAR_MARGIN 2.0f
#define BAR_MIN_LENGTH 28.0f
#define BAR_GRAB_EXTENT 14.0f

void scroll_init(w32_scroll *s)
{
    memset(s, 0, sizeof *s);
    s->config.enabled = true;
    s->config.shows_indicators = true;
}

point scroll_max_offset(const w32_scroll *s, size2 viewport)
{
    return pt(maxf(s->content.width - viewport.width, 0.0f), maxf(s->content.height - viewport.height, 0.0f));
}

static point scroll_clamp(const w32_scroll *s, point offset, size2 viewport)
{
    point max = scroll_max_offset(s, viewport);
    return pt(clampf(offset.x, 0.0f, max.x), clampf(offset.y, 0.0f, max.y));
}

bool scroll_bar(const w32_scroll *s, size2 viewport, bool vertical, rect *track, rect *thumb_out)
{
    if (!s->config.shows_indicators || !s->config.enabled)
        return false;
    float thickness = s->config.has_scrollbar_thickness ? clampf(s->config.scrollbar_thickness, 0.0f, 64.0f)
                                                        : BAR_THICKNESS;
    if (thickness < 0.5f)
        return false;
    float edge = s->config.reserved_gutter && s->config.has_scrollbar_thickness ? 0.0f : BAR_MARGIN;
    float extent = vertical ? viewport.height : viewport.width;
    float content = vertical ? s->content.height : s->content.width;
    float offset = vertical ? s->offset.y : s->offset.x;
    if (content <= extent + 0.5f || extent <= BAR_MIN_LENGTH)
        return false;
    float track_length = extent - 2.0f * BAR_MARGIN;
    float thumb_length = minf(maxf(track_length * extent / content, BAR_MIN_LENGTH), track_length);
    float travel = track_length - thumb_length;
    float position = BAR_MARGIN + (content > extent ? travel * offset / (content - extent) : 0.0f);
    float inset = clampf(s->config.thumb_inset, 0.0f, thickness / 4.0f);
    float thumb = thickness - 2.0f * inset;
    if (vertical) {
        float x = viewport.width - thickness - edge;
        *track = rc(x, BAR_MARGIN, thickness, track_length);
        *thumb_out = rc(x + inset, position, thumb, thumb_length);
    } else {
        float y = viewport.height - thickness - edge;
        *track = rc(BAR_MARGIN, y, track_length, thickness);
        *thumb_out = rc(position, y + inset, thumb_length, thumb);
    }
    return true;
}

static bool grab_zone(const w32_scroll *s, size2 viewport, bool vertical, rect *out)
{
    rect track, thumb;
    if (!scroll_bar(s, viewport, vertical, &track, &thumb))
        return false;
    float extent = maxf(BAR_GRAB_EXTENT, vertical ? viewport.width - track.x : viewport.height - track.y);
    *out = vertical ? rc(viewport.width - extent, 0.0f, extent, viewport.height)
                    : rc(0.0f, viewport.height - extent, viewport.width, extent);
    return true;
}

/* ---- ScrollContext ------------------------------------------------------------ */

static float scale_of(w32_scroll_context *ctx, node_id id)
{
    window_id window;
    if (!scene_window_of(ctx->scene, id, &window))
        return 1.0f;
    w32_window *entry = scene_window(ctx->scene, window);
    return entry ? window_scale(entry) : 1.0f;
}

static w32_scroll *state_mut(w32_scroll_context *ctx, node_id id)
{
    w32_view *view = scene_view(ctx->scene, id);
    return view ? view->scroll : NULL;
}

static void activate(w32_scroll_context *ctx, node_id id)
{
    if (!node_vec_contains(&ctx->scene->active_scrolls, id))
        VEC_PUSH(ctx->scene->active_scrolls, id);
}

bool scroll_set_offset(w32_scroll_context *ctx, node_id id, point offset)
{
    float scale = scale_of(ctx, id);
    w32_view *view = scene_view(ctx->scene, id);
    if (!view || !view->scroll)
        return false;
    size2 viewport = view_size(view);
    w32_scroll *scroll = view->scroll;
    point clamped = scroll_clamp(scroll, offset, viewport);
    point max = scroll_max_offset(scroll, viewport);
    point snapped = pt(minf(roundf(clamped.x * scale) / scale, max.x), minf(roundf(clamped.y * scale) / scale, max.y));
    if (point_eq(snapped, scroll->offset))
        return false;
    scroll->offset = snapped;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_SCROLL_CHANGED};
    event.u.scroll_changed.id = id;
    event.u.scroll_changed.offset = snapped;
    app_outbox_push(ctx->app, &event);
    scroll_reveal_bars(ctx, id);
    scene_damage_view(ctx->scene, id);
    if (ctx->scene->natives.len) {
        window_id window;
        if (scene_window_of(ctx->scene, id, &window)) {
            w32_window *entry = scene_window(ctx->scene, window);
            if (entry)
                entry->natives_dirty = true;
        }
    }
    return true;
}

void scroll_reveal_bars(w32_scroll_context *ctx, node_id id)
{
    w32_scroll *scroll = state_mut(ctx, id);
    if (!scroll || !scroll->config.shows_indicators || !scroll->config.enabled)
        return;
    scroll->bar_deadline = ctx->now_ms + SCROLL_BAR_HOLD_MS;
    if (scroll->bar_opacity < 1.0f) {
        scroll->bar_opacity = 1.0f;
        scene_damage_view(ctx->scene, id);
    }
    activate(ctx, id);
}

void scroll_set_content(w32_scroll_context *ctx, node_id id, size2 size)
{
    w32_scroll *scroll = state_mut(ctx, id);
    if (!scroll || size_eq(scroll->content, size))
        return;
    scroll->content = size;
    scroll_settle(ctx, id);
}

void scroll_settle(w32_scroll_context *ctx, node_id id)
{
    w32_view *view = scene_view(ctx->scene, id);
    if (!view || !view->scroll)
        return;
    size2 viewport = view_size(view);
    w32_scroll *scroll = view->scroll;
    point wanted;
    if (scroll->has_pending) {
        point reachable = scroll_clamp(scroll, scroll->pending, viewport);
        if (point_distance(reachable, scroll->pending) < 0.5f)
            scroll->has_pending = false;
        scroll->animation.kind = ANIM_NONE;
        scroll->target = reachable;
        wanted = reachable;
    } else {
        scroll->target = scroll_clamp(scroll, scroll->target, viewport);
        wanted = scroll->offset;
    }
    if (!scroll_set_offset(ctx, id, wanted))
        scene_damage_view(ctx->scene, id);
}

void scroll_scroll_to(w32_scroll_context *ctx, node_id id, point offset, bool animated)
{
    w32_view *view = scene_view(ctx->scene, id);
    if (!view || !view->scroll)
        return;
    size2 viewport = view_size(view);
    w32_scroll *scroll = view->scroll;
    point target = scroll_clamp(scroll, offset, viewport);
    scroll->target = target;
    scroll->has_pending = point_distance(target, offset) >= 0.5f && offset.x >= 0.0f && offset.y >= 0.0f;
    if (scroll->has_pending)
        scroll->pending = offset;
    if (animated && !ctx->reduced_motion && point_distance(target, scroll->offset) > 0.5f) {
        scroll->animation = (w32_animation){ANIM_TIMED, scroll->offset, 0.0f};
        activate(ctx, id);
    } else {
        scroll->animation.kind = ANIM_NONE;
        scroll_set_offset(ctx, id, target);
    }
}

bool scroll_wheel(w32_scroll_context *ctx, const node_id *path, size_t count, point delta, bool smooth)
{
    for (size_t i = count; i-- > 0;) {
        node_id id = path[i];
        w32_view *view = scene_view(ctx->scene, id);
        if (!view || !view->scroll || !view->scroll->config.enabled)
            continue;
        size2 viewport = view_size(view);
        w32_scroll *scroll = view->scroll;
        point max = scroll_max_offset(scroll, viewport);
        point d = delta;
        if (max.y <= 0.0f && max.x > 0.0f && d.x == 0.0f)
            d = pt(d.y, 0.0f);
        point base = scroll->animation.kind == ANIM_GLIDE ? scroll->target : scroll->offset;
        point wanted = scroll_clamp(scroll, pt(base.x + d.x, base.y + d.y), viewport);
        if (point_distance(wanted, base) < 0.01f)
            continue;
        scroll->has_pending = false;
        scroll->target = wanted;
        if (smooth && !ctx->reduced_motion) {
            scroll->animation.kind = ANIM_GLIDE;
            activate(ctx, id);
        } else {
            scroll->animation.kind = ANIM_NONE;
            scroll_set_offset(ctx, id, wanted);
        }
        return true;
    }
    return false;
}

/* (keep, animating) */
static void tick_one(w32_scroll_context *ctx, node_id id, float elapsed_ms, bool *keep, bool *again)
{
    w32_scroll *scroll = state_mut(ctx, id);
    *keep = *again = false;
    if (!scroll)
        return;
    w32_animation animation = scroll->animation;
    point offset = scroll->offset, target = scroll->target;
    bool animating = false;
    switch (animation.kind) {
    case ANIM_NONE:
        break;
    case ANIM_GLIDE: {
        point remaining = pt(target.x - offset.x, target.y - offset.y);
        float factor = 1.0f - expf(-elapsed_ms / GLIDE_TAU_MS);
        point next = pt(offset.x + remaining.x * factor, offset.y + remaining.y * factor);
        bool close = fabsf(remaining.x) < 0.5f && fabsf(remaining.y) < 0.5f;
        if (close || !scroll_set_offset(ctx, id, next)) {
            scroll = state_mut(ctx, id);
            if (scroll)
                scroll->animation.kind = ANIM_NONE;
            scroll_set_offset(ctx, id, target);
        } else {
            animating = true;
        }
        break;
    }
    case ANIM_TIMED: {
        float elapsed = animation.elapsed_ms + elapsed_ms;
        if (elapsed >= TIMED_MS) {
            scroll->animation.kind = ANIM_NONE;
            scroll_set_offset(ctx, id, target);
        } else {
            scroll->animation = (w32_animation){ANIM_TIMED, animation.from, elapsed};
            float rest = 1.0f - elapsed / TIMED_MS;
            float progress = 1.0f - rest * rest * rest;
            point from = animation.from;
            scroll_set_offset(ctx, id,
                              pt(from.x + (target.x - from.x) * progress, from.y + (target.y - from.y) * progress));
            animating = true;
        }
        break;
    }
    }
    scroll = state_mut(ctx, id);
    if (!scroll)
        return;
    if (scroll->bar_opacity <= 0.0f) {
        *keep = *again = animating;
        return;
    }
    if (scroll->bar_held || animating) {
        scroll->bar_deadline = ctx->now_ms + SCROLL_BAR_HOLD_MS;
        *keep = true;
        *again = animating;
        return;
    }
    if (ctx->now_ms < scroll->bar_deadline) {
        *keep = true;
        return;
    }
    scroll->bar_opacity = maxf(scroll->bar_opacity - elapsed_ms / BAR_FADE_MS, 0.0f);
    bool fading = scroll->bar_opacity > 0.0f;
    scene_damage_view(ctx->scene, id);
    *keep = *again = fading;
}

bool scroll_tick(w32_scroll_context *ctx, float elapsed_ms)
{
    node_vec active = ctx->scene->active_scrolls;
    memset(&ctx->scene->active_scrolls, 0, sizeof ctx->scene->active_scrolls);
    bool needs_frame = false;
    size_t kept = 0;
    for (size_t i = 0; i < active.len; i++) {
        bool keep, again;
        tick_one(ctx, active.data[i], elapsed_ms, &keep, &again);
        needs_frame |= again;
        if (keep)
            active.data[kept++] = active.data[i];
    }
    active.len = kept;
    node_vec added = ctx->scene->active_scrolls;
    for (size_t i = 0; i < added.len; i++)
        if (!node_vec_contains(&active, added.data[i]))
            VEC_PUSH(active, added.data[i]);
    VEC_FREE(added);
    ctx->scene->active_scrolls = active;
    return needs_frame;
}

static bool local_point(w32_scroll_context *ctx, node_id id, point p, point *out)
{
    affine transform, inverse;
    if (!scene_world_transform(ctx->scene, id, NULL, &transform) || !affine_invert(&transform, &inverse))
        return false;
    *out = affine_apply(&inverse, p);
    return true;
}

void scroll_hover(w32_scroll_context *ctx, const node_id *path, size_t count, point p)
{
    bool has_hovered = false;
    node_id hovered = 0;
    for (size_t i = count; i-- > 0;) {
        w32_view *view = scene_view(ctx->scene, path[i]);
        if (!view || !view->scroll)
            continue;
        point local;
        if (!local_point(ctx, path[i], p, &local))
            continue;
        size2 viewport = view_size(view);
        bool over = false;
        for (int v = 0; v < 2 && !over; v++) {
            rect zone;
            over = grab_zone(view->scroll, viewport, v == 0, &zone) && rect_contains(zone, local);
        }
        if (over) {
            has_hovered = true;
            hovered = path[i];
        }
        break;
    }
    for (size_t i = 0; i < ctx->scene->active_scrolls.len; i++) {
        node_id id = ctx->scene->active_scrolls.data[i];
        if (has_hovered && id == hovered)
            continue;
        w32_scroll *scroll = state_mut(ctx, id);
        if (scroll)
            scroll->bar_held = false;
    }
    if (has_hovered) {
        scroll_reveal_bars(ctx, hovered);
        w32_scroll *scroll = state_mut(ctx, hovered);
        if (scroll)
            scroll->bar_held = true;
    }
}

bool scroll_press(w32_scroll_context *ctx, const node_id *path, size_t count, point p, w32_bar_drag *out)
{
    for (size_t i = count; i-- > 0;) {
        node_id id = path[i];
        w32_view *view = scene_view(ctx->scene, id);
        if (!view || !view->scroll)
            continue;
        w32_scroll *scroll = view->scroll;
        point local;
        if (!local_point(ctx, id, p, &local))
            return false;
        size2 viewport = view_size(view);
        for (int v = 0; v < 2; v++) {
            bool vertical = v == 0;
            rect zone;
            if (!grab_zone(scroll, viewport, vertical, &zone))
                continue;
            if (!rect_contains(zone, local) || scroll->bar_opacity <= 0.0f)
                continue;
            rect track, thumb;
            if (!scroll_bar(scroll, viewport, vertical, &track, &thumb))
                return false;
            float position = vertical ? local.y : local.x;
            float start = vertical ? thumb.y : thumb.x;
            float length = vertical ? thumb.height : thumb.width;
            if (position < start || position > start + length) {
                float page = (vertical ? viewport.height : viewport.width) * 0.9f;
                float step = position < start ? -page : page;
                point offset = scroll->offset;
                point wanted = vertical ? pt(offset.x, offset.y + step) : pt(offset.x + step, offset.y);
                scroll_scroll_to(ctx, id, wanted, true);
                *out = (w32_bar_drag){id, vertical, 0.0f, true};
                return true;
            }
            *out = (w32_bar_drag){id, vertical, position - start, false};
            return true;
        }
        return false;
    }
    return false;
}

void scroll_drag(w32_scroll_context *ctx, w32_bar_drag drag, point p)
{
    if (drag.paged)
        return;
    w32_view *view = scene_view(ctx->scene, drag.id);
    if (!view || !view->scroll)
        return;
    w32_scroll *scroll = view->scroll;
    point local;
    if (!local_point(ctx, drag.id, p, &local))
        return;
    size2 viewport = view_size(view);
    rect track, thumb;
    if (!scroll_bar(scroll, viewport, drag.vertical, &track, &thumb))
        return;
    point max = scroll_max_offset(scroll, viewport);
    float position = drag.vertical ? local.y : local.x;
    float track_start = drag.vertical ? track.y : track.x;
    float travel = drag.vertical ? track.height - thumb.height : track.width - thumb.width;
    float limit = drag.vertical ? max.y : max.x;
    if (travel <= 0.0f)
        return;
    float along = clampf((position - drag.grab - track_start) / travel, 0.0f, 1.0f) * limit;
    point offset = scroll->offset;
    point wanted = drag.vertical ? pt(offset.x, along) : pt(along, offset.y);
    scroll->animation.kind = ANIM_NONE;
    scroll->target = wanted;
    scroll->bar_held = true;
    scroll->has_pending = false;
    scroll_set_offset(ctx, drag.id, wanted);
}

bool scroll_key(w32_scroll_context *ctx, const char *key, bool control)
{
    if (!ctx->scene->has_focus)
        return false;
    bool has = true;
    node_id id = ctx->scene->focus;
    while (has) {
        w32_view *view = scene_view(ctx->scene, id);
        if (!view)
            return false;
        w32_scroll *scroll = view->scroll;
        if (scroll && scroll->config.enabled) {
            size2 viewport = view_size(view);
            point max = scroll_max_offset(scroll, viewport);
            bool horizontal = max.y <= 0.0f && max.x > 0.0f;
            float page = (horizontal ? viewport.width : viewport.height) * 0.9f;
            point base = scroll->animation.kind == ANIM_NONE ? scroll->offset : scroll->target;
            float amount;
            bool along = true;
            point wanted;
            if (strcmp(key, "PageDown") == 0 && !control)
                amount = page;
            else if (strcmp(key, "PageUp") == 0 && !control)
                amount = -page;
            else if (strcmp(key, "Home") == 0)
                amount = -FLT_MAX / 4.0f;
            else if (strcmp(key, "End") == 0)
                amount = FLT_MAX / 4.0f;
            else {
                along = false;
                amount = 0.0f;
                if (strcmp(key, "ArrowDown") == 0 && control)
                    wanted = pt(base.x, base.y + SCROLL_LINE_EXTENT);
                else if (strcmp(key, "ArrowUp") == 0 && control)
                    wanted = pt(base.x, base.y - SCROLL_LINE_EXTENT);
                else if (strcmp(key, "ArrowRight") == 0 && control)
                    wanted = pt(base.x + SCROLL_LINE_EXTENT, base.y);
                else if (strcmp(key, "ArrowLeft") == 0 && control)
                    wanted = pt(base.x - SCROLL_LINE_EXTENT, base.y);
                else
                    return false;
            }
            if (along)
                wanted = horizontal ? pt(base.x + amount, base.y) : pt(base.x, base.y + amount);
            wanted = scroll_clamp(scroll, wanted, viewport);
            if (point_distance(wanted, base) >= 0.5f) {
                scroll_scroll_to(ctx, id, wanted, true);
                return true;
            }
        }
        has = view->has_parent;
        id = view->parent;
    }
    return false;
}

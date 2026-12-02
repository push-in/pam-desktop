/* scene.rs: the retained view tree. Views are plain structs keyed by the
 * core's node ids; windows hold a root and overlay layers. Damage is
 * tracked per window in logical coordinates. */
#include "w32.h"

static const rect UNBOUNDED = {-1.0e6f, -1.0e6f, 2.0e6f, 2.0e6f};

/* ---- View ----------------------------------------------------------------- */

float view_text_width(const w32_view *view, size2 size, insets in)
{
    float width = view->has_text_wrap ? view->text_wrap : size.width - insets_horizontal(in);
    return maxf(width, 0.0f);
}

static w32_view *view_new(pam_desktop_view_class view_class)
{
    w32_view *v = calloc(1, sizeof *v);
    v->view_class = view_class;
    decoration_init(&v->decoration);
    v->layer.opacity = 1.0f;
    v->layer.transform = AFFINE_IDENTITY;
    v->layer.visible = true;
    if (view_class == PAM_DESKTOP_VIEW_SCROLL) {
        v->scroll = calloc(1, sizeof *v->scroll);
        scroll_init(v->scroll);
    }
    v->capture_keys = _strdup("");
    v->target_self = true;
    v->target_children = true;
    v->cursor = PAM_DESKTOP_CURSOR_DEFAULT;
    v->announced = _strdup("");
    return v;
}

void view_free(w32_view *v)
{
    if (!v)
        return;
    VEC_FREE(v->children);
    decoration_clear(&v->decoration);
    if (v->text) {
        text_content_clear(&v->text->content);
        layout_free(v->text->layout);
        free(v->text);
    }
    draw_commands_free(v->drawing, v->drawing_count);
    free(v->scroll);
    free(v->capture_keys);
    free(v->tooltip);
    accessibility_free(v->accessibility);
    free(v->announced);
    paint_cache_free(v->cache);
    /* input, media and web are released by their modules before. */
    free(v);
}

affine view_to_parent(const w32_view *v)
{
    affine translation = affine_translation(v->frame.x, v->frame.y);
    if (affine_is_identity(&v->layer.transform))
        return translation;
    return affine_then(&v->layer.transform, &translation);
}

point view_content_offset(const w32_view *v) { return v->scroll ? v->scroll->offset : pt(0.0f, 0.0f); }

bool view_clips(const w32_view *v) { return v->decoration.clip || v->view_class == PAM_DESKTOP_VIEW_SCROLL; }

char *view_plain_text(const w32_view *v) { return v->text ? text_block_plain(&v->text->content.block) : NULL; }

/* ---- WindowEntry ------------------------------------------------------------ */

void window_damage(w32_window *w, const rect *region)
{
    if (w->dirty.kind == DAMAGE_ALL || !region) {
        w->dirty.kind = DAMAGE_ALL;
    } else if (w->dirty.kind == DAMAGE_CLEAN) {
        w->dirty.kind = DAMAGE_REGION;
        w->dirty.region = *region;
    } else {
        w->dirty.region = rect_union(w->dirty.region, *region);
    }
    InvalidateRect(w->hwnd, NULL, FALSE);
}

/* ---- Scene ------------------------------------------------------------------- */

w32_window *scene_window(const w32_scene *s, window_id id)
{
    for (size_t i = 0; i < s->windows.len; i++)
        if (s->windows.data[i]->id == id)
            return s->windows.data[i];
    return NULL;
}

w32_window *scene_window_by_hwnd(const w32_scene *s, HWND hwnd)
{
    for (size_t i = 0; i < s->windows.len; i++)
        if (s->windows.data[i]->hwnd == hwnd)
            return s->windows.data[i];
    return NULL;
}

void scene_free(w32_scene *s)
{
    VEC_FREE(s->windows);
    VEC_FREE(s->natives);
    VEC_FREE(s->active_scrolls);
    VEC_FREE(s->players);
}

bool scene_captures_key(const w32_scene *s, node_id id, const char *key)
{
    const char *wanted = strcmp(key, " ") == 0 ? "Space" : key;
    size_t wanted_len = strlen(wanted);
    bool has = true;
    node_id current = id;
    while (has) {
        w32_view *view = scene_view(s, current);
        if (!view)
            return false;
        const char *at = view->capture_keys;
        for (;;) {
            const char *comma = strchr(at, ',');
            const char *end = comma ? comma : at + strlen(at);
            const char *a = at, *b = end;
            /* `str::trim`: Unicode white space; keys are ASCII here. */
            while (a < b && (*a == ' ' || (*a >= 9 && *a <= 13)))
                a++;
            while (b > a && (b[-1] == ' ' || (b[-1] >= 9 && b[-1] <= 13)))
                b--;
            if ((size_t)(b - a) == wanted_len && memcmp(a, wanted, wanted_len) == 0)
                return true;
            if (!comma)
                break;
            at = comma + 1;
        }
        has = view->has_parent;
        current = view->parent;
    }
    return false;
}

void scene_create(w32_scene *s, node_id id, pam_desktop_view_class view_class)
{
    if (scene_view(s, id))
        view_free(scene_destroy(s, id));
    map_put(&s->views, id, view_new(view_class));
}

static bool window_of_parent(const w32_scene *s, bool has_parent, node_id parent, bool has_layer_of,
                             window_id layer_of, window_id *out)
{
    if (has_parent)
        return scene_window_of(s, parent, out);
    if (has_layer_of)
        *out = layer_of;
    return has_layer_of;
}

w32_view *scene_destroy(w32_scene *s, node_id id)
{
    w32_view *view = map_remove(&s->views, id);
    if (!view)
        return NULL;
    window_id window;
    if (window_of_parent(s, view->has_parent, view->parent, view->has_layer_of, view->layer_of, &window))
        scene_damage_all(s, window);
    if (view->has_parent) {
        w32_view *parent = scene_view(s, view->parent);
        if (parent)
            node_vec_remove(&parent->children, id);
    }
    for (size_t i = 0; i < view->children.len; i++) {
        w32_view *child = scene_view(s, view->children.data[i]);
        if (child && child->has_parent && child->parent == id)
            child->has_parent = false;
    }
    for (size_t i = 0; i < s->windows.len; i++) {
        w32_window *w = s->windows.data[i];
        if (w->has_root && w->root == id)
            w->has_root = false;
        node_vec_remove(&w->overlays, id);
        if (w->has_hover && w->hover == id)
            w->has_hover = false;
    }
    if (s->has_focus && s->focus == id)
        s->has_focus = false;
    node_vec_remove(&s->natives, id);
    node_vec_remove(&s->active_scrolls, id);
    node_vec_remove(&s->players, id);
    return view;
}

static bool ids_contain(const node_id *ids, size_t count, node_id id)
{
    for (size_t i = 0; i < count; i++)
        if (ids[i] == id)
            return true;
    return false;
}

void scene_set_children(w32_scene *s, node_id parent, const node_id *children, size_t count)
{
    w32_view *view = scene_view(s, parent);
    if (!view)
        return;
    node_vec previous = view->children;
    memset(&view->children, 0, sizeof view->children);
    for (size_t i = 0; i < previous.len; i++) {
        if (ids_contain(children, count, previous.data[i]))
            continue;
        w32_view *child = scene_view(s, previous.data[i]);
        if (child && child->has_parent && child->parent == parent)
            child->has_parent = false;
    }
    node_vec kept = previous;
    kept.len = 0;
    for (size_t i = 0; i < count; i++) {
        node_id id = children[i];
        w32_view *child = scene_view(s, id);
        if (!child)
            continue;
        if (child->has_parent && child->parent != parent) {
            node_id old_id = child->parent;
            scene_damage_subtree(s, id);
            w32_view *old = scene_view(s, old_id);
            if (old)
                node_vec_remove(&old->children, id);
        }
        child = scene_view(s, id);
        if (child) {
            child->has_parent = true;
            child->parent = parent;
            child->has_layer_of = false;
        }
        VEC_PUSH(kept, id);
    }
    view = scene_view(s, parent);
    if (view) {
        VEC_FREE(view->children);
        view->children = kept;
    } else {
        VEC_FREE(kept);
    }
    scene_damage_subtree(s, parent);
}

void scene_set_layers(w32_scene *s, window_id window, const bool *has_root, node_id root,
                      const node_id *overlays, size_t overlay_count, bool set_overlays)
{
    w32_window *entry = scene_window(s, window);
    if (!entry)
        return;
    node_vec released = {0};
    if (has_root) {
        if (entry->has_root)
            VEC_PUSH(released, entry->root);
        entry->has_root = *has_root;
        entry->root = root;
    }
    if (set_overlays) {
        for (size_t i = 0; i < entry->overlays.len; i++)
            VEC_PUSH(released, entry->overlays.data[i]);
        entry->overlays.len = 0;
        for (size_t i = 0; i < overlay_count; i++)
            VEC_PUSH(entry->overlays, overlays[i]);
    }
    node_vec layers = {0};
    if (entry->has_root)
        VEC_PUSH(layers, entry->root);
    for (size_t i = 0; i < entry->overlays.len; i++)
        VEC_PUSH(layers, entry->overlays.data[i]);
    for (size_t i = 0; i < released.len; i++) {
        if (node_vec_contains(&layers, released.data[i]))
            continue;
        w32_view *view = scene_view(s, released.data[i]);
        if (view && view->has_layer_of && view->layer_of == window)
            view->has_layer_of = false;
    }
    for (size_t i = 0; i < layers.len; i++) {
        w32_view *view = scene_view(s, layers.data[i]);
        if (view) {
            view->has_layer_of = true;
            view->layer_of = window;
        }
    }
    VEC_FREE(released);
    VEC_FREE(layers);
    scene_damage_all(s, window);
}

bool scene_window_of(const w32_scene *s, node_id id, window_id *out)
{
    w32_view *current = scene_view(s, id);
    if (!current)
        return false;
    for (int i = 0; i < 4096; i++) {
        if (current->has_parent) {
            current = scene_view(s, current->parent);
            if (!current)
                return false;
        } else {
            if (current->has_layer_of)
                *out = current->layer_of;
            return current->has_layer_of;
        }
    }
    return false;
}

bool scene_world_transform(const w32_scene *s, node_id id, window_id *window, affine *out)
{
    w32_view *current = scene_view(s, id);
    if (!current)
        return false;
    affine transform = view_to_parent(current);
    for (int i = 0; i < 4096; i++) {
        if (current->has_parent) {
            current = scene_view(s, current->parent);
            if (!current)
                return false;
            point offset = view_content_offset(current);
            if (offset.x != 0.0f || offset.y != 0.0f) {
                affine shift = affine_translation(-offset.x, -offset.y);
                transform = affine_then(&transform, &shift);
            }
            affine up = view_to_parent(current);
            transform = affine_then(&transform, &up);
        } else {
            if (!current->has_layer_of)
                return false;
            if (window)
                *window = current->layer_of;
            *out = transform;
            return true;
        }
    }
    return false;
}

bool scene_is_shown(const w32_scene *s, node_id id)
{
    w32_view *view = scene_view(s, id);
    for (int i = 0; i < 4096; i++) {
        if (!view)
            return false;
        if (!view->layer.visible || view->layer.opacity <= 0.001f)
            return false;
        if (view->has_parent)
            view = scene_view(s, view->parent);
        else
            return view->has_layer_of;
    }
    return false;
}

void scene_damage_all(w32_scene *s, window_id window)
{
    bool natives = s->natives.len > 0;
    w32_window *entry = scene_window(s, window);
    if (entry) {
        window_damage(entry, NULL);
        entry->natives_dirty |= natives;
    }
}

static bool fully_damaged(const w32_scene *s, window_id window)
{
    w32_window *entry = scene_window(s, window);
    return !entry || (entry->dirty.kind == DAMAGE_ALL && (entry->natives_dirty || s->natives.len == 0));
}

void scene_damage_view(w32_scene *s, node_id id)
{
    window_id window;
    if (!scene_window_of(s, id, &window) || fully_damaged(s, window))
        return;
    affine transform;
    if (!scene_world_transform(s, id, &window, &transform))
        return;
    w32_view *view = scene_view(s, id);
    if (!view)
        return;
    bool filtered = view->decoration.blur > 0.0f;
    w32_view *current = view->has_parent ? scene_view(s, view->parent) : NULL;
    while (current) {
        filtered |= current->decoration.blur > 0.0f;
        current = current->has_parent ? scene_view(s, current->parent) : NULL;
    }
    rect bounds =
        affine_bounds(&transform, rect_outset(decoration_overflow_bounds(&view->decoration, view_bounds(view)), 6.0f));
    w32_window *entry = scene_window(s, window);
    if (entry)
        window_damage(entry, filtered ? NULL : &bounds);
}

void scene_touch_natives(w32_scene *s, node_id id)
{
    if (s->natives.len == 0)
        return;
    window_id window;
    if (!scene_window_of(s, id, &window))
        return;
    w32_window *entry = scene_window(s, window);
    if (entry)
        entry->natives_dirty = true;
}

void scene_damage_content(w32_scene *s, node_id id)
{
    w32_view *view = scene_view(s, id);
    if (view && view_clips(view))
        scene_damage_view(s, id);
    else
        scene_damage_subtree(s, id);
}

void scene_damage_subtree(w32_scene *s, node_id id)
{
    window_id window;
    if (!scene_window_of(s, id, &window) || fully_damaged(s, window))
        return;
    bool has_region = false;
    rect region = {0};
    w32_view *view = scene_view(s, id);
    bool has_ancestor = view && view->has_parent;
    node_id ancestor = view ? view->parent : 0;
    while (has_ancestor) {
        w32_view *current = scene_view(s, ancestor);
        if (!current)
            break;
        if (current->decoration.blur > 0.0f) {
            has_region = false;
            break;
        }
        if (!has_region && view_clips(current)) {
            affine transform;
            if (scene_world_transform(s, ancestor, NULL, &transform)) {
                region = rect_outset(affine_bounds(&transform, view_bounds(current)), 2.0f);
                has_region = true;
            }
        }
        has_ancestor = current->has_parent;
        ancestor = current->parent;
    }
    bool natives = s->natives.len > 0;
    w32_window *entry = scene_window(s, window);
    if (entry) {
        window_damage(entry, has_region ? &region : NULL);
        entry->natives_dirty |= natives;
    }
}

static bool hit_view(const w32_scene *s, node_id id, point p, node_vec *path, size_t depth)
{
    w32_view *view = scene_view(s, id);
    if (!view)
        return false;
    if (!view->layer.visible || (!view->target_self && !view->target_children) || depth > 512)
        return false;
    affine to_parent = view_to_parent(view), inverse;
    if (!affine_invert(&to_parent, &inverse))
        return false;
    point local = affine_apply(&inverse, p);
    bool inside = rect_contains(view_bounds(view), local);
    if (view_clips(view) && !inside)
        return false;
    VEC_PUSH(*path, id);
    point offset = view_content_offset(view);
    point content = pt(local.x + offset.x, local.y + offset.y);
    if (view->target_children) {
        for (size_t i = view->children.len; i-- > 0;) {
            if (hit_view(s, view->children.data[i], content, path, depth + 1))
                return true;
        }
    }
    if (inside && view->target_self)
        return true;
    path->len--;
    return false;
}

void scene_hit_path(const w32_scene *s, window_id window, point p, node_vec *path)
{
    path->len = 0;
    w32_window *entry = scene_window(s, window);
    if (!entry)
        return;
    for (size_t i = entry->overlays.len; i-- > 0;) {
        if (hit_view(s, entry->overlays.data[i], p, path, 0))
            return;
        path->len = 0;
    }
    if (entry->has_root) {
        if (hit_view(s, entry->root, p, path, 0))
            return;
        path->len = 0;
    }
}

rect scene_subtree_bounds(const w32_scene *s, node_id id, size_t depth, bool exact)
{
    w32_view *view = scene_view(s, id);
    if (!view)
        return rc(0, 0, 0, 0);
    if (depth > 64)
        return exact ? UNBOUNDED : view_bounds(view);
    rect own = decoration_overflow_bounds(&view->decoration, view_bounds(view));
    if (view_clips(view))
        return own;
    if (view->text) {
        if (view->text->layout) {
            w32_layout *layout = view->text->layout;
            insets in = view->text->content.insets;
            point origin = text_origin(view_size(view), in, view->text->content.vertical,
                                       view->text->content.is_inline, layout->height);
            float available = view_text_width(view, view_size(view), in);
            float overhang = maxf(layout->natural_width - available, 0.0f);
            own = rect_union(own, rc(origin.x - overhang, origin.y, available + 2.0f * overhang, layout->height));
        } else if (exact) {
            return UNBOUNDED;
        }
    }
    point offset = view_content_offset(view);
    rect bounds = own;
    for (size_t i = 0; i < view->children.len; i++) {
        w32_view *child = scene_view(s, view->children.data[i]);
        if (!child || !child->layer.visible)
            continue;
        rect inner = scene_subtree_bounds(s, view->children.data[i], depth + 1, exact);
        affine to_parent = view_to_parent(child);
        bounds = rect_union(bounds, rect_translate(affine_bounds(&to_parent, inner), -offset.x, -offset.y));
    }
    if (view->decoration.blur > 0.0f)
        return rect_outset(bounds, view->decoration.blur * 3.0f);
    return bounds;
}

bool scene_placement(const w32_scene *s, node_id id, w32_placement *out)
{
    window_id window;
    affine transform;
    if (!scene_world_transform(s, id, &window, &transform))
        return false;
    w32_window *entry = scene_window(s, window);
    w32_view *view = scene_view(s, id);
    if (!entry || !view)
        return false;
    rect r = affine_bounds(&transform, view_bounds(view));
    bool visible = scene_is_shown(s, id);
    bool has_clip = false;
    rect clip = {0};
    node_id layer = id;
    bool has_ancestor = view->has_parent;
    node_id ancestor = view->parent;
    while (has_ancestor) {
        w32_view *current = scene_view(s, ancestor);
        if (!current)
            break;
        affine world;
        if (view_clips(current) && scene_world_transform(s, ancestor, NULL, &world)) {
            rect bounds = affine_bounds(&world, view_bounds(current));
            if (has_clip) {
                if (!rect_intersect(clip, bounds, &clip))
                    clip = rc(0, 0, 0, 0);
            } else {
                clip = bounds;
                has_clip = true;
            }
        }
        layer = ancestor;
        has_ancestor = current->has_parent;
        ancestor = current->parent;
    }
    rect inter;
    if (has_clip && !rect_intersect(clip, r, NULL))
        visible = false;
    if (has_clip && rect_intersect(clip, r, &inter) && rect_eq(inter, r))
        has_clip = false;
    node_vec layers = {0};
    if (entry->has_root)
        VEC_PUSH(layers, entry->root);
    for (size_t i = 0; i < entry->overlays.len; i++)
        VEC_PUSH(layers, entry->overlays.data[i]);
    bool above = false;
    for (size_t i = 0; i < layers.len; i++) {
        if (layers.data[i] == layer) {
            above = true;
            continue;
        }
        w32_view *cover = scene_view(s, layers.data[i]);
        if (above && cover && cover->layer.visible && rect_intersects(cover->frame, r))
            visible = false;
    }
    VEC_FREE(layers);
    *out = (w32_placement){window, r, has_clip, clip, visible, window_scale(entry)};
    return true;
}

/* focus.rs: keyboard focus: which view has it, Tab traversal and the events
 * the core expects. A focused box keeps the Win32 focus on the top-level
 * window; a focused text input owns it with its child control. */
#include "w32.h"

static bool is_native(const w32_scene *s, node_id id)
{
    w32_view *view = scene_view(s, id);
    return view && (view->input || view->web);
}

static void cancel_pending(w32_app *app)
{
    for (size_t i = 0; i < app->scene.natives.len; i++) {
        w32_view *view = scene_view(&app->scene, app->scene.natives.data[i]);
        if (view && view->input)
            input_cancel_focus(view->input);
    }
}

static void focus_event(w32_app *app, node_id id, bool focused, bool later)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FOCUS_CHANGED};
    event.u.focus_changed.id = id;
    event.u.focus_changed.focused = focused;
    if (later)
        app_emit_later(app, &event);
    else
        app_emit(app, &event);
}

static void clear(w32_app *app)
{
    if (!app_borrow(app))
        return;
    cancel_pending(app);
    if (!app->scene.has_focus) {
        app_release(app);
        return;
    }
    node_id previous = app->scene.focus;
    bool native = is_native(&app->scene, previous);
    HWND hwnd = NULL;
    window_id window;
    if (scene_window_of(&app->scene, previous, &window)) {
        w32_window *entry = scene_window(&app->scene, window);
        if (entry)
            hwnd = entry->hwnd;
    }
    if (!native) {
        app->scene.has_focus = false;
        scene_damage_view(&app->scene, previous);
    }
    app_release(app);
    if (native) {
        /* Taking the Win32 focus back makes the control report the loss. */
        if (hwnd) {
            HWND focused = GetFocus();
            if (focused != hwnd && IsChild(hwnd, focused))
                SetFocus(hwnd);
        }
    } else {
        focus_event(app, previous, false, false);
    }
}

void focus_set(w32_app *app, bool has_id, node_id id)
{
    if (!has_id) {
        clear(app);
        return;
    }
    if (app_borrow(app)) {
        cancel_pending(app);
        app_release(app);
    }
    /* Inputs and web pages take the focus with their own window, which
       reports the change. */
    if (input_focus(app, id) || web_focus(app, id))
        return;
    if (!app_borrow(app))
        return;
    window_id window;
    w32_window *entry = scene_window_of(&app->scene, id, &window) ? scene_window(&app->scene, window) : NULL;
    if (!entry || (app->scene.has_focus && app->scene.focus == id)) {
        app_release(app);
        return;
    }
    HWND hwnd = entry->hwnd;
    bool had_previous = app->scene.has_focus;
    node_id previous = app->scene.focus;
    app->scene.has_focus = true;
    app->scene.focus = id;
    scene_damage_view(&app->scene, id);
    if (had_previous)
        scene_damage_view(&app->scene, previous);
    /* A previously focused native control reports its own loss when it
       loses the Win32 focus below. */
    bool previous_box = had_previous && !is_native(&app->scene, previous);
    app_release(app);
    if (GetFocus() != hwnd)
        SetFocus(hwnd);
    if (previous_box)
        focus_event(app, previous, false, false);
    focus_event(app, id, true, false);
    accessibility_focus_changed(app, id);
}

void focus_native_changed(w32_app *app, node_id id, bool focused)
{
    if (app_borrow(app)) {
        bool had_previous = app->scene.has_focus;
        node_id previous = app->scene.focus;
        if (focused) {
            app->scene.has_focus = true;
            app->scene.focus = id;
            if (had_previous && previous != id && !is_native(&app->scene, previous)) {
                /* A focused box loses the focus to the control. */
                pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FOCUS_CHANGED};
                event.u.focus_changed.id = previous;
                event.u.focus_changed.focused = false;
                app_outbox_push(app, &event);
                scene_damage_view(&app->scene, previous);
            }
        } else if (had_previous && previous == id) {
            app->scene.has_focus = false;
        }
        app_release(app);
    }
    focus_event(app, id, focused, true);
}

static void collect(const w32_scene *s, node_id id, node_vec *out, size_t depth)
{
    w32_view *view = scene_view(s, id);
    if (!view)
        return;
    if (!view->layer.visible || view->layer.opacity <= 0.001f || depth > 512)
        return;
    if (view->focusable || view->web || (view->input && input_is_enabled(view->input)))
        VEC_PUSH(*out, id);
    for (size_t i = 0; i < view->children.len; i++)
        collect(s, view->children.data[i], out, depth + 1);
}

static void candidates(const w32_scene *s, window_id window, node_vec *found)
{
    w32_window *entry = scene_window(s, window);
    if (!entry)
        return;
    node_vec layers = {0};
    if (entry->has_root)
        VEC_PUSH(layers, entry->root);
    for (size_t i = 0; i < entry->overlays.len; i++)
        VEC_PUSH(layers, entry->overlays.data[i]);
    rect bounds = rect_from_size(entry->size);
    size_t first = 0;
    for (size_t i = layers.len; i-- > 0;) {
        w32_view *view = scene_view(s, layers.data[i]);
        if (view && view->layer.visible && view->frame.x <= 0.5f && view->frame.y <= 0.5f &&
            rect_right(view->frame) >= rect_right(bounds) - 0.5f &&
            rect_bottom(view->frame) >= rect_bottom(bounds) - 0.5f) {
            first = i;
            break;
        }
    }
    for (size_t i = first; i < layers.len; i++)
        collect(s, layers.data[i], found, 0);
    VEC_FREE(layers);
}

static void reveal(w32_app *app, node_id id)
{
    w32_scene *s = &app->scene;
    w32_view *view = scene_view(s, id);
    if (!view)
        return;
    rect r = view->frame;
    bool has = view->has_parent;
    node_id current_id = view->parent;
    while (has) {
        w32_view *current = scene_view(s, current_id);
        if (!current)
            break;
        rect frame = current->frame;
        has = current->has_parent;
        node_id next = current->parent;
        if (current->scroll) {
            point offset = current->scroll->offset;
            size2 viewport = rect_size(frame);
            point wanted = offset;
            if (r.x < offset.x)
                wanted.x = r.x;
            else if (rect_right(r) > offset.x + viewport.width)
                wanted.x = rect_right(r) - viewport.width;
            if (r.y < offset.y)
                wanted.y = r.y;
            else if (rect_bottom(r) > offset.y + viewport.height)
                wanted.y = rect_bottom(r) - viewport.height;
            if (!point_eq(wanted, offset)) {
                w32_scroll_context ctx = app_scrolling(app);
                scroll_scroll_to(&ctx, current_id, wanted, true);
            }
            /* Continue with the scroll view's own box in its parent. */
            r = frame;
        } else {
            r = rect_translate(r, frame.x, frame.y);
        }
        current_id = next;
    }
    app_schedule_scroll_work(app);
}

bool focus_advance(w32_app *app, window_id window, bool forward)
{
    if (!app_borrow(app))
        return false;
    node_vec order = {0};
    candidates(&app->scene, window, &order);
    if (order.len == 0) {
        app_release(app);
        return false;
    }
    bool has_current = false;
    size_t current = 0;
    if (app->scene.has_focus) {
        for (size_t i = 0; i < order.len; i++) {
            if (order.data[i] == app->scene.focus) {
                has_current = true;
                current = i;
                break;
            }
        }
    }
    size_t index;
    if (has_current)
        index = forward ? (current + 1) % order.len : (current + order.len - 1) % order.len;
    else
        index = forward ? 0 : order.len - 1;
    node_id next = order.data[index];
    VEC_FREE(order);
    app->scene.focus_visible = true;
    reveal(app, next);
    app_release(app);
    focus_set(app, true, next);
    return true;
}

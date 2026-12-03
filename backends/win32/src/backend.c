/* backend.rs: the Win32 backend's vtable (`impl Backend for Win32Backend`),
 * process preparation and `run`; native.rs: placing native child controls. */
#include "w32.h"

#define APP(self) ((w32_app *)(self))

/* ---- native.rs ---------------------------------------------------------------- */

void native_sync(w32_app *app, window_id window)
{
    if (!app_borrow(app))
        return;
    w32_window *entry = scene_window(&app->scene, window);
    if (!entry) {
        app_release(app);
        return;
    }
    HWND parent = entry->hwnd;
    typedef struct planned {
        node_id id;
        bool placed;
        w32_placement placement;
    } planned;
    VEC(planned) plan = {0};
    for (size_t i = 0; i < app->scene.natives.len; i++) {
        node_id id = app->scene.natives.data[i];
        planned item = {id, false, {0}};
        item.placed = scene_placement(&app->scene, id, &item.placement);
        if (!item.placed || item.placement.window == window)
            VEC_PUSH(plan, item);
    }
    app_release(app);
    for (size_t i = 0; i < plan.len; i++) {
        if (plan.data[i].placed) {
            input_place(app, plan.data[i].id, &plan.data[i].placement);
            web_place(app, plan.data[i].id, &plan.data[i].placement);
        } else {
            input_detach(app, plan.data[i].id, parent);
            web_detach(app, plan.data[i].id, parent);
        }
    }
    VEC_FREE(plan);
}

void native_parent_destroyed(w32_app *app, HWND parent)
{
    for (size_t i = 0; i < app->scene.natives.len; i++) {
        w32_view *view = scene_view(&app->scene, app->scene.natives.data[i]);
        if (!view)
            continue;
        if (view->input)
            input_parent_destroyed(view->input, parent);
        if (view->web)
            web_parent_destroyed(view->web, parent);
    }
}

/* ---- Backend ------------------------------------------------------------------ */

static void set_asset_root(void *self, pam_desktop_str root)
{
    fonts_set_root(root.ptr);
    if (app_borrow(APP(self))) {
        text_engine_forget_families(&APP(self)->text);
        app_release(APP(self));
    }
}

static void open_window(void *self, window_id window, const pam_desktop_window_config *config)
{
    window_open(APP(self), window, config);
}

static void close_window(void *self, window_id window) { window_close(APP(self), window); }

static void metrics_of(void *self, window_id window, pam_desktop_window_metrics *out)
{
    window_metrics(APP(self), window, out);
}

static void set_window_root(void *self, window_id window, bool has_root, node_id root)
{
    if (app_borrow(APP(self))) {
        scene_set_layers(&APP(self)->scene, window, &has_root, root, NULL, 0, false);
        app_release(APP(self));
    }
    window_present(APP(self), window);
}

static void set_window_overlays(void *self, window_id window, const node_id *overlays, size_t count)
{
    if (app_borrow(APP(self))) {
        scene_set_layers(&APP(self)->scene, window, NULL, 0, overlays, count, true);
        app_release(APP(self));
    }
    if (count)
        window_present(APP(self), window);
}

static void destroy_view(void *self, node_id id);

static void create_view(void *self, node_id id, pam_desktop_view_class view_class)
{
    w32_app *app = APP(self);
    bool exists = false;
    if (app_borrow(app)) {
        exists = scene_view(&app->scene, id) != NULL;
        app_release(app);
    }
    if (exists)
        destroy_view(self, id);
    if (!app_borrow(app))
        return;
    scene_create(&app->scene, id, view_class);
    w32_view *view = scene_view(&app->scene, id);
    if (view) {
        switch (view_class) {
        case PAM_DESKTOP_VIEW_INPUT:
        case PAM_DESKTOP_VIEW_TEXT_AREA:
            view->input = input_host_new(view_class == PAM_DESKTOP_VIEW_TEXT_AREA);
            VEC_PUSH(app->scene.natives, id);
            break;
        case PAM_DESKTOP_VIEW_MEDIA:
            view->media = media_player_new();
            VEC_PUSH(app->scene.players, id);
            break;
        case PAM_DESKTOP_VIEW_WEB_VIEW:
            view->web = web_host_new(id);
            VEC_PUSH(app->scene.natives, id);
            break;
        default:
            break;
        }
    }
    app_release(app);
}

static void destroy_view(void *self, node_id id)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_destroy(&app->scene, id);
    app_release(app);
    if (!view)
        return;
    if (view->input) {
        w32_input *input = view->input;
        view->input = NULL;
        input_release(app, input);
    }
    if (view->media) {
        w32_media *media = view->media;
        view->media = NULL;
        media_release(app, media);
    }
    if (view->web) {
        w32_web *web = view->web;
        view->web = NULL;
        web_release(app, web);
    }
    accessibility_view_destroyed(app, id);
    view_free(view);
}

static void set_children(void *self, node_id parent, const node_id *children, size_t count)
{
    if (app_borrow(APP(self))) {
        scene_set_children(&APP(self)->scene, parent, children, count);
        app_release(APP(self));
    }
}

static void set_frame(void *self, node_id id, rect frame)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view && !rect_eq(view->frame, frame)) {
        bool resized = !size_eq(view_size(view), rect_size(frame));
        view->frame = frame;
        bool scrolls = view->scroll != NULL;
        scene_damage_subtree(&app->scene, id);
        if (resized && scrolls) {
            w32_scroll_context scrolling = app_scrolling(app);
            scroll_settle(&scrolling, id);
        }
    }
    app_release(app);
}

static void set_decoration(void *self, node_id id, const pam_desktop_decoration *decoration)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (!view) {
        app_release(app);
        return;
    }
    bool reach_changed = view->decoration.clip != decoration->clip || view->decoration.blur != decoration->blur ||
                         !color_matrix_eq(&view->decoration, decoration);
    scene_damage_view(&app->scene, id);
    view = scene_view(&app->scene, id);
    bool recolored = !color_eq(view->decoration.background, decoration->background);
    decoration_clear(&view->decoration);
    decoration_copy(&view->decoration, decoration);
    if (view->cache) {
        paint_cache_invalidate(view->cache);
        if (decoration->backdrop_blur <= 0.0f)
            paint_cache_forget_backdrop(view->cache);
    }
    if (recolored)
        scene_touch_natives(&app->scene, id);
    if (reach_changed) {
        scene_damage_subtree(&app->scene, id);
        window_id window;
        if (scene_window_of(&app->scene, id, &window))
            scene_damage_all(&app->scene, window);
    } else {
        scene_damage_view(&app->scene, id);
    }
    app_release(app);
}

static void set_layer(void *self, node_id id, const pam_desktop_layer_state *layer)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view && !layer_eq(&view->layer, layer)) {
        view->layer = *layer;
        scene_damage_subtree(&app->scene, id);
    }
    app_release(app);
}

static void set_text(void *self, node_id id, const pam_desktop_text_content *text)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (!view) {
        app_release(app);
        return;
    }
    if (view->text) {
        text_content_clear(&view->text->content);
        layout_free(view->text->layout);
        free(view->text);
        view->text = NULL;
    }
    if (text) {
        view->text = calloc(1, sizeof(w32_text_state));
        text_content_copy(&view->text->content, text);
        view->text->wrapped_to = NAN;
    }
    scene_damage_content(&app->scene, id);
    app_release(app);
    accessibility_content_changed(app, id);
}

static void set_text_geometry(void *self, node_id id, pam_desktop_text_geometry geometry)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view && !(view->has_text_wrap && view->text_wrap == geometry.wrap_width)) {
        view->has_text_wrap = true;
        view->text_wrap = geometry.wrap_width;
        scene_damage_content(&app->scene, id);
    }
    app_release(app);
}

static void set_text_input(void *self, node_id id, bool enabled)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view)
        view->text_input = enabled;
    app_release(app);
}

static void set_key_capture(void *self, node_id id, pam_desktop_str keys)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view) {
        free(view->capture_keys);
        view->capture_keys = malloc(keys.len + 1);
        memcpy(view->capture_keys, keys.ptr, keys.len);
        view->capture_keys[keys.len] = 0;
    }
    app_release(app);
}

static void set_pointer_events(void *self, node_id id, bool target_self, bool target_children)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view) {
        view->target_self = target_self;
        view->target_children = target_children;
    }
    app_release(app);
}

static void set_focusable(void *self, node_id id, bool focusable)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view)
        view->focusable = focusable;
    app_release(app);
}

static void set_accessibility(void *self, node_id id, const pam_desktop_accessibility *accessibility)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (!view) {
        app_release(app);
        return;
    }
    pam_desktop_accessibility *previous = view->accessibility;
    view->accessibility = accessibility ? accessibility_dup(accessibility) : NULL;
    app_release(app);
    accessibility_content_changed(app, id);
    accessibility_state_changed(app, id, previous);
    accessibility_free(previous);
}

static void focus(void *self, bool has_id, node_id id) { focus_set(APP(self), has_id, id); }

static void set_input_config(void *self, node_id id, const pam_desktop_input_config *config)
{
    input_configure(APP(self), id, config);
}

static void set_input_text(void *self, node_id id, pam_desktop_str text, bool has_selection, uint32_t start,
                           uint32_t end)
{
    input_set_text(APP(self), id, text, has_selection, start, end);
}

static void set_input_selection(void *self, node_id id, uint32_t start, uint32_t end)
{
    input_set_selection(APP(self), id, start, end);
}

static void load_image(void *self, pam_desktop_image_key key, const pam_desktop_image_source *source, bool has_max,
                       uint32_t max_dimension)
{
    w32_app *app = APP(self);
    bool started = false;
    if (app_borrow(app)) {
        started = images_load(app, app->images, key, source, has_max, max_dimension);
        app_release(app);
    } else if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES && source->bytes.release) {
        /* The source is dropped unused. */
        source->bytes.release(source->bytes.owner);
    }
    if (!started) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_IMAGE_FAILED};
        event.u.image_failed.key = key;
        event.u.image_failed.message = str_from("image decoder could not start");
        app_emit(app, &event);
    }
}

static void release_image(void *self, pam_desktop_image_key key)
{
    if (app_borrow(APP(self))) {
        images_release(APP(self)->images, key);
        app_release(APP(self));
    }
}

static void set_image(void *self, node_id id, const pam_desktop_image_content *image)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view) {
        view->has_image = image != NULL;
        if (image)
            view->image = *image;
        scene_damage_view(&app->scene, id);
    }
    app_release(app);
}

static bool text_index_at(void *self, node_id id, point p, uint32_t *out)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return false;
    bool found = false;
    w32_view *view = scene_view(&app->scene, id);
    if (view && view->text) {
        size2 size = view_size(view);
        w32_text_state *text = view->text;
        insets in = text->content.insets;
        float available = maxf(view->has_text_wrap ? view->text_wrap : size.width - insets_horizontal(in), 0.0f);
        if (!text->layout || text->wrapped_to != available) {
            layout_free(text->layout);
            text->layout = text_engine_build(&app->text, app->graphics.dwrite, &text->content.block, available);
            text->wrapped_to = available;
            text->colored_for = 0;
        }
        if (text->layout) {
            point origin =
                text_origin(size, in, text->content.vertical, text->content.is_inline, text->layout->height);
            *out = layout_index_at(text->layout, pt(p.x - origin.x, p.y - origin.y));
            found = true;
        }
    }
    app_release(app);
    return found;
}

static void set_text_selection(void *self, node_id id, bool has_range, uint32_t start, uint32_t end)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view && view->text) {
        w32_text_state *text = view->text;
        bool has = has_range && start < end;
        bool same = text->has_selection == has &&
                    (!has || (text->selection_start == start && text->selection_end == end));
        if (!same) {
            text->has_selection = has;
            text->selection_start = has ? start : 0;
            text->selection_end = has ? end : 0;
            text->colored_for = 0;
            scene_damage_content(&app->scene, id);
        }
    }
    app_release(app);
}

static void begin_text_drag(void *self, window_id window, node_id source, pam_desktop_str text)
{
    dragdrop_begin_text_drag(APP(self), window, source, text);
}

static bool announce(void *self, pam_desktop_str message, bool assertive)
{
    return accessibility_announce(APP(self), message, assertive);
}

static void print_document(void *self, window_id window, const pam_desktop_print_document *document,
                           pam_desktop_print_done done, void *context)
{
    w32_app *app = APP(self);
    HWND parent = NULL;
    if (app_borrow(app)) {
        w32_window *entry = scene_window(&app->scene, window);
        parent = entry ? entry->hwnd : NULL;
        app_release(app);
    }
    printing_print(parent, document, done, context);
}

static bool share(void *self, window_id window, const pam_desktop_share_request *request)
{
    return share_share(APP(self), window, request);
}

static bool set_content_protection(void *self, bool enabled)
{
    return window_set_content_protection(APP(self), enabled);
}

static bool screen_reader_active(void *self) { return accessibility_screen_reader_active(); }

/* Backend::composites_backdrop_boxes default: Direct2D blurs itself. */
static pam_desktop_backdrop_boxes composites_backdrop_boxes(void *self) { return PAM_DESKTOP_BACKDROP_BOXES_NONE; }

static void set_media(void *self, node_id id, const pam_desktop_media_state *state)
{
    media_apply(APP(self), id, state);
}

static bool media_position_of(void *self, node_id id, double *position, double *duration)
{
    return media_position(APP(self), id, position, duration);
}

static void set_web_view(void *self, node_id id, const pam_desktop_web_view_state *state)
{
    web_apply(APP(self), id, state);
}

static void set_drawing(void *self, node_id id, const pam_desktop_draw_command *commands, size_t count)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view) {
        draw_commands_free(view->drawing, view->drawing_count);
        view->drawing = draw_commands_copy(commands, count);
        view->drawing_count = count;
        if (view->cache)
            paint_cache_invalidate_drawing(view->cache);
        scene_damage_view(&app->scene, id);
    }
    app_release(app);
}

static void set_scroll_content(void *self, node_id id, size2 size)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_scroll_context scrolling = app_scrolling(app);
    scroll_set_content(&scrolling, id, size);
    app_schedule_scroll_work(app);
    app_release(app);
}

static void set_scroll_config(void *self, node_id id, const pam_desktop_scroll_config *config)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view && view->scroll && !scroll_config_eq(&view->scroll->config, config)) {
        view->scroll->config = *config;
        if (!config->enabled || !config->shows_indicators)
            view->scroll->bar_opacity = 0.0f;
        scene_damage_view(&app->scene, id);
    }
    app_release(app);
}

static void scroll_to(void *self, node_id id, point offset, bool animated)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_scroll_context scrolling = app_scrolling(app);
    scroll_scroll_to(&scrolling, id, offset, animated);
    app_schedule_scroll_work(app);
    app_release(app);
}

static void measure_text(void *self, const pam_desktop_text_block *block, float max_width,
                         pam_desktop_text_metrics *out)
{
    w32_app *app = APP(self);
    memset(out, 0, sizeof *out);
    if (!app_borrow(app))
        return;
    *out = text_engine_measure(&app->text, app->graphics.dwrite, block, max_width);
    app_release(app);
}

static bool text_control_metrics(void *self, const pam_desktop_text_block *block, pam_desktop_char_metrics *out)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return false;
    bool found = text_engine_control_metrics(&app->text, block, out);
    app_release(app);
    return found;
}

static void request_frame(void *self)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    app->core_frame_requested = true;
    app_request_tick(app);
    app_release(app);
}

static void schedule_wake(void *self, uint32_t delay_ms) { app_schedule_wake(APP(self), delay_ms); }

static void clipboard_set_text(void *self, pam_desktop_str text) { shell_clipboard_set_text(APP(self), text); }

static void clipboard_text(void *self, pam_desktop_clipboard_done done, void *context)
{
    shell_clipboard_text(APP(self), done, context);
}

static void show_alert(void *self, window_id window, const pam_desktop_alert_config *alert,
                       pam_desktop_alert_done done, void *context)
{
    shell_show_alert(APP(self), window, alert, done, context);
}

static void set_appearance(void *self, int8_t dark) { shell_set_appearance(APP(self), dark); }

static void set_menu_bar(void *self, pam_desktop_menu menu) { shell_set_menu_bar(APP(self), menu); }

static void popup_menu(void *self, window_id window, point position, pam_desktop_menu menu,
                       pam_desktop_menu_done done, void *context)
{
    shell_popup_menu(APP(self), window, position, menu, done, context);
}

static void set_tray(void *self, const pam_desktop_tray_config *tray) { shell_set_tray(APP(self), tray); }

static void pick_files(void *self, window_id window, const pam_desktop_file_dialog_config *config,
                       pam_desktop_files_done done, void *context)
{
    shell_pick_files(APP(self), window, config, done, context);
}

static void notify(void *self, const pam_desktop_notification_config *notification)
{
    shell_notify(APP(self), notification);
}

static void command_window(void *self, window_id window, const pam_desktop_window_command *command)
{
    window_command(APP(self), window, command);
}

static void state_of_window(void *self, window_id window, pam_desktop_window_state *out)
{
    *out = window_state_of(APP(self), window);
}

static void set_shortcuts(void *self, const pam_desktop_shortcut *shortcuts, size_t count)
{
    shell_set_shortcuts(APP(self), shortcuts, count);
}

static void set_cursor(void *self, node_id id, pam_desktop_cursor cursor)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view)
        view->cursor = cursor;
    app_release(app);
}

static void set_tooltip(void *self, node_id id, const pam_desktop_str *text)
{
    w32_app *app = APP(self);
    if (!app_borrow(app))
        return;
    w32_view *view = scene_view(&app->scene, id);
    if (view) {
        free(view->tooltip);
        view->tooltip = NULL;
        if (text) {
            view->tooltip = malloc(text->len + 1);
            memcpy(view->tooltip, text->ptr, text->len);
            view->tooltip[text->len] = 0;
        }
    }
    for (size_t i = 0; i < app->scene.windows.len; i++) {
        w32_window *entry = app->scene.windows.data[i];
        if (entry->has_tooltip_node && entry->tooltip_node == id)
            entry->has_tooltip_node = false;
    }
    app_release(app);
}

static void begin_window_drag(void *self, window_id window) { window_begin_drag(APP(self), window); }

static void quit(void *self)
{
    APP(self)->quitting = true;
    window_close_all(APP(self));
    PostQuitMessage(0);
}

const pam_desktop_backend_vtable W32_VTABLE = {
    PAM_DESKTOP_BACKEND_ABI_VERSION,
    sizeof(pam_desktop_backend_vtable),
    set_asset_root,
    open_window,
    close_window,
    metrics_of,
    set_window_root,
    set_window_overlays,
    create_view,
    destroy_view,
    set_children,
    set_frame,
    set_decoration,
    set_layer,
    set_text,
    set_text_geometry,
    set_focusable,
    set_key_capture,
    set_text_input,
    set_pointer_events,
    set_accessibility,
    focus,
    set_input_config,
    set_input_text,
    set_input_selection,
    load_image,
    release_image,
    set_image,
    text_index_at,
    set_text_selection,
    begin_text_drag,
    announce,
    print_document,
    share,
    set_content_protection,
    screen_reader_active,
    composites_backdrop_boxes,
    set_media,
    media_position_of,
    set_web_view,
    set_drawing,
    set_scroll_content,
    set_scroll_config,
    scroll_to,
    measure_text,
    text_control_metrics,
    request_frame,
    schedule_wake,
    clipboard_set_text,
    clipboard_text,
    show_alert,
    set_appearance,
    set_menu_bar,
    popup_menu,
    set_tray,
    pick_files,
    notify,
    command_window,
    state_of_window,
    set_shortcuts,
    set_cursor,
    set_tooltip,
    begin_window_drag,
    quit,
};

/* ---- prepare_process, run ---------------------------------------------------------- */

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

/* shobjidl.h needs the full windows.h; shell32 exports both. */
DECLSPEC_IMPORT HRESULT WINAPI GetCurrentProcessExplicitAppUserModelID(WCHAR **id);
DECLSPEC_IMPORT HRESULT WINAPI SetCurrentProcessExplicitAppUserModelID(const WCHAR *id);

void backend_prepare_process(const char *application_id)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(NULL);
    INITCOMMONCONTROLSEX controls = {sizeof controls, ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    WCHAR *existing = NULL;
    if (SUCCEEDED(GetCurrentProcessExplicitAppUserModelID(&existing))) {
        CoTaskMemFree(existing);
    } else {
        WCHAR *id = wide(application_id);
        SetCurrentProcessExplicitAppUserModelID(id);
        free(id);
    }
}

static void wake(void *context) { mailbox_wake(context); }

int pam_desktop_win32_run(const char *application_id, pam_desktop_runtime_config *config)
{
    w32_instance_lock *instance_lock = NULL;
    bool single_instance = pam_desktop_runtime_config_single_instance(config);
    if (single_instance &&
        instance_acquire(application_id, pam_desktop_runtime_config_launch_url(config), &instance_lock))
        return 0;
    backend_prepare_process(application_id);
    HINSTANCE instance = GetModuleHandleW(NULL);
    pam_desktop_event_queue *events = pam_desktop_event_queue_new();
    w32_app *app = NULL;
    HRESULT hr = app_install(instance, application_id, events, &app);
    if (FAILED(hr)) {
        char *message = hresult_message(hr);
        fprintf(stderr, "pam-desktop: could not start the Windows backend: %s\n", message);
        free(message);
        pam_desktop_event_queue_free(events);
        OleUninitialize();
        instance_release(instance_lock);
        return 1;
    }
    window_register_class(app);
    HWND instance_window = single_instance ? instance_listen(app) : NULL;
    bool failed = false;
    char error[512] = {0};
    pam_desktop_backend backend = {&W32_VTABLE, app};
    pam_desktop_runtime *runtime =
        pam_desktop_runtime_start(backend, events, config, wake, &app->mailbox, error, sizeof error);
    if (runtime) {
        app_mark_pending(app);
        app_pump(app);
    } else {
        fprintf(stderr, "pam-desktop: could not start the PHP worker: %s\n", error);
        failed = true;
        window_close_all(app);
    }
    if (!failed) {
        bool empty = true;
        if (app_borrow(app)) {
            empty = app->scene.windows.len == 0;
            app_release(app);
        }
        if (empty) {
            fprintf(stderr, "pam-desktop: could not create the application window\n");
            failed = true;
        }
    }
    int exit_code = 0;
    if (!failed) {
        MSG message;
        for (;;) {
            BOOL result = GetMessageW(&message, NULL, 0, 0);
            if (result == 0) {
                exit_code = (int)message.wParam;
                break;
            }
            if (result < 0) {
                failed = true;
                break;
            }
            if (!window_capture_message(app, &message) && !shell_translate_accelerator(app, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }
    pam_desktop_runtime_free(runtime);
    instance_stop(instance_window);
    shell_shutdown(app);
    media_shutdown(app);
    web_shutdown();
    share_shutdown();
    app_uninstall(app);
    app_free(app);
    pam_desktop_event_queue_free(events);
    OleUninitialize();
    instance_release(instance_lock);
    return failed || exit_code != 0 ? 1 : 0;
}

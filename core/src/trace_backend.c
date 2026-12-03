/* `TracingBackend` writes one `>` line per backend call (with its answer)
 * and forwards it; `ScriptedBackend` is the backend of a driven runtime
 * (trace/backend.rs). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_trace_types.h"

/* ---- tracing ------------------------------------------------------------------------ */

#define INNER(self) (((pd_tracing_backend *)(self))->inner)
#define HAS(self, method) (INNER(self).vtable->method != NULL)
#define CALL(self, method, ...) INNER(self).vtable->method(INNER(self).self, __VA_ARGS__)
#define CALL0(self, method) INNER(self).vtable->method(INNER(self).self)

static void emit(pdt_writer *w) {
    pd_trace_output(w->text.ptr, w->text.len);
    pdt_writer_free(w);
}

static void answer_open(pdt_writer *w) { pdt_atom(w, "=>"); }

static void put_ids(pdt_writer *w, const pam_desktop_node_id *ids, size_t count) {
    pdt_open(w, '[');
    for (size_t i = 0; i < count; i++) {
        pdt_u64(w, ids[i]);
    }
    pdt_close(w, ']');
}

static void t_set_asset_root(void *self, pam_desktop_str root) {
    if (HAS(self, set_asset_root)) {
        CALL(self, set_asset_root, root);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_asset_root");
    pdt_str(&w, root);
    emit(&w);
}

static void t_open_window(void *self, pam_desktop_window_id window, const pam_desktop_window_config *config) {
    CALL(self, open_window, window, config);
    pdt_writer w;
    pdt_writer_init(&w, "open_window");
    pdt_u64(&w, window);
    pdt_put_window_config(&w, config);
    emit(&w);
}

static void t_close_window(void *self, pam_desktop_window_id window) {
    CALL(self, close_window, window);
    pdt_writer w;
    pdt_writer_init(&w, "close_window");
    pdt_u64(&w, window);
    emit(&w);
}

static void t_window_metrics(void *self, pam_desktop_window_id window, pam_desktop_window_metrics *out) {
    CALL(self, window_metrics, window, out);
    pdt_writer w;
    pdt_writer_init(&w, "window_metrics");
    pdt_u64(&w, window);
    answer_open(&w);
    pdt_put_window_metrics(&w, out);
    emit(&w);
}

static void t_set_window_root(void *self, pam_desktop_window_id window, bool has_root, pam_desktop_node_id root) {
    CALL(self, set_window_root, window, has_root, root);
    pdt_writer w;
    pdt_writer_init(&w, "set_window_root");
    pdt_u64(&w, window);
    if (has_root) {
        pdt_u64(&w, root);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_set_window_overlays(void *self, pam_desktop_window_id window, const pam_desktop_node_id *overlays,
                                  size_t count) {
    CALL(self, set_window_overlays, window, overlays, count);
    pdt_writer w;
    pdt_writer_init(&w, "set_window_overlays");
    pdt_u64(&w, window);
    put_ids(&w, overlays, count);
    emit(&w);
}

static void t_create_view(void *self, pam_desktop_node_id id, pam_desktop_view_class view_class) {
    CALL(self, create_view, id, view_class);
    pdt_writer w;
    pdt_writer_init(&w, "create_view");
    pdt_u64(&w, id);
    pdt_put_view_class(&w, view_class);
    emit(&w);
}

static void t_destroy_view(void *self, pam_desktop_node_id id) {
    CALL(self, destroy_view, id);
    pdt_writer w;
    pdt_writer_init(&w, "destroy_view");
    pdt_u64(&w, id);
    emit(&w);
}

static void t_set_children(void *self, pam_desktop_node_id parent, const pam_desktop_node_id *children,
                           size_t count) {
    CALL(self, set_children, parent, children, count);
    pdt_writer w;
    pdt_writer_init(&w, "set_children");
    pdt_u64(&w, parent);
    put_ids(&w, children, count);
    emit(&w);
}

static void t_set_frame(void *self, pam_desktop_node_id id, pam_desktop_rect frame) {
    CALL(self, set_frame, id, frame);
    pdt_writer w;
    pdt_writer_init(&w, "set_frame");
    pdt_u64(&w, id);
    pdt_put_rect(&w, frame);
    emit(&w);
}

static void t_set_decoration(void *self, pam_desktop_node_id id, const pam_desktop_decoration *decoration) {
    CALL(self, set_decoration, id, decoration);
    pdt_writer w;
    pdt_writer_init(&w, "set_decoration");
    pdt_u64(&w, id);
    pdt_put_decoration(&w, decoration);
    emit(&w);
}

static void t_set_layer(void *self, pam_desktop_node_id id, const pam_desktop_layer_state *layer) {
    CALL(self, set_layer, id, layer);
    pdt_writer w;
    pdt_writer_init(&w, "set_layer");
    pdt_u64(&w, id);
    pdt_put_layer(&w, layer);
    emit(&w);
}

static void t_set_text(void *self, pam_desktop_node_id id, const pam_desktop_text_content *text) {
    CALL(self, set_text, id, text);
    pdt_writer w;
    pdt_writer_init(&w, "set_text");
    pdt_u64(&w, id);
    if (text) {
        pdt_put_text_content(&w, text);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_set_text_geometry(void *self, pam_desktop_node_id id, pam_desktop_text_geometry geometry) {
    if (HAS(self, set_text_geometry)) {
        CALL(self, set_text_geometry, id, geometry);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_text_geometry");
    pdt_u64(&w, id);
    pdt_put_text_geometry(&w, geometry);
    emit(&w);
}

static void t_set_focusable(void *self, pam_desktop_node_id id, bool focusable) {
    CALL(self, set_focusable, id, focusable);
    pdt_writer w;
    pdt_writer_init(&w, "set_focusable");
    pdt_u64(&w, id);
    pdt_bool(&w, focusable);
    emit(&w);
}

static void t_set_key_capture(void *self, pam_desktop_node_id id, pam_desktop_str keys) {
    if (HAS(self, set_key_capture)) {
        CALL(self, set_key_capture, id, keys);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_key_capture");
    pdt_u64(&w, id);
    pdt_str(&w, keys);
    emit(&w);
}

static void t_set_text_input(void *self, pam_desktop_node_id id, bool enabled) {
    if (HAS(self, set_text_input)) {
        CALL(self, set_text_input, id, enabled);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_text_input");
    pdt_u64(&w, id);
    pdt_bool(&w, enabled);
    emit(&w);
}

static void t_set_pointer_events(void *self, pam_desktop_node_id id, bool target_self, bool target_children) {
    if (HAS(self, set_pointer_events)) {
        CALL(self, set_pointer_events, id, target_self, target_children);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_pointer_events");
    pdt_u64(&w, id);
    pdt_bool(&w, target_self);
    pdt_bool(&w, target_children);
    emit(&w);
}

static void t_set_accessibility(void *self, pam_desktop_node_id id, const pam_desktop_accessibility *a) {
    CALL(self, set_accessibility, id, a);
    pdt_writer w;
    pdt_writer_init(&w, "set_accessibility");
    pdt_u64(&w, id);
    if (a) {
        pdt_put_accessibility(&w, a);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_focus(void *self, bool has_id, pam_desktop_node_id id) {
    CALL(self, focus, has_id, id);
    pdt_writer w;
    pdt_writer_init(&w, "focus");
    if (has_id) {
        pdt_u64(&w, id);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_set_input_config(void *self, pam_desktop_node_id id, const pam_desktop_input_config *config) {
    CALL(self, set_input_config, id, config);
    pdt_writer w;
    pdt_writer_init(&w, "set_input_config");
    pdt_u64(&w, id);
    pdt_put_input_config(&w, config);
    emit(&w);
}

static void t_set_input_text(void *self, pam_desktop_node_id id, pam_desktop_str text, bool has_selection,
                             uint32_t start, uint32_t end) {
    CALL(self, set_input_text, id, text, has_selection, start, end);
    pdt_writer w;
    pdt_writer_init(&w, "set_input_text");
    pdt_u64(&w, id);
    pdt_str(&w, text);
    if (has_selection) {
        pdt_open(&w, '{');
        pdt_u64(&w, start);
        pdt_u64(&w, end);
        pdt_close(&w, '}');
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_set_input_selection(void *self, pam_desktop_node_id id, uint32_t start, uint32_t end) {
    CALL(self, set_input_selection, id, start, end);
    pdt_writer w;
    pdt_writer_init(&w, "set_input_selection");
    pdt_u64(&w, id);
    pdt_u64(&w, start);
    pdt_u64(&w, end);
    emit(&w);
}

static void t_load_image(void *self, pam_desktop_image_key key, const pam_desktop_image_source *source,
                         bool has_max, uint32_t max_dimension) {
    /* The source moves into the backend: the line is built first. */
    pdt_writer w;
    pdt_writer_init(&w, "load_image");
    pdt_u64(&w, key);
    pdt_put_image_source(&w, source);
    if (has_max) {
        pdt_u64(&w, max_dimension);
    } else {
        pdt_none(&w);
    }
    CALL(self, load_image, key, source, has_max, max_dimension);
    emit(&w);
}

static void t_release_image(void *self, pam_desktop_image_key key) {
    CALL(self, release_image, key);
    pdt_writer w;
    pdt_writer_init(&w, "release_image");
    pdt_u64(&w, key);
    emit(&w);
}

static void t_set_image(void *self, pam_desktop_node_id id, const pam_desktop_image_content *image) {
    CALL(self, set_image, id, image);
    pdt_writer w;
    pdt_writer_init(&w, "set_image");
    pdt_u64(&w, id);
    if (image) {
        pdt_put_image_content(&w, image);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static bool t_text_index_at(void *self, pam_desktop_node_id id, pam_desktop_point point, uint32_t *out) {
    bool found = HAS(self, text_index_at) && CALL(self, text_index_at, id, point, out);
    pdt_writer w;
    pdt_writer_init(&w, "text_index_at");
    pdt_u64(&w, id);
    pdt_put_point(&w, point);
    answer_open(&w);
    if (found) {
        pdt_u64(&w, *out);
    } else {
        pdt_none(&w);
    }
    emit(&w);
    return found;
}

static void t_set_text_selection(void *self, pam_desktop_node_id id, bool has_range, uint32_t start,
                                 uint32_t end) {
    if (HAS(self, set_text_selection)) {
        CALL(self, set_text_selection, id, has_range, start, end);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_text_selection");
    pdt_u64(&w, id);
    if (has_range) {
        pdt_open(&w, '{');
        pdt_u64(&w, start);
        pdt_u64(&w, end);
        pdt_close(&w, '}');
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_begin_text_drag(void *self, pam_desktop_window_id window, pam_desktop_node_id source,
                              pam_desktop_str text) {
    if (HAS(self, begin_text_drag)) {
        CALL(self, begin_text_drag, window, source, text);
    }
    pdt_writer w;
    pdt_writer_init(&w, "begin_text_drag");
    pdt_u64(&w, window);
    pdt_u64(&w, source);
    pdt_str(&w, text);
    emit(&w);
}

static bool t_announce(void *self, pam_desktop_str message, bool assertive) {
    bool handed = HAS(self, announce) && CALL(self, announce, message, assertive);
    pdt_writer w;
    pdt_writer_init(&w, "announce");
    pdt_str(&w, message);
    pdt_bool(&w, assertive);
    answer_open(&w);
    pdt_bool(&w, handed);
    emit(&w);
    return handed;
}

static void t_print_document(void *self, pam_desktop_window_id window, const pam_desktop_print_document *document,
                             pam_desktop_print_done done, void *context) {
    pdt_writer w;
    pdt_writer_init(&w, "print_document");
    pdt_u64(&w, window);
    pdt_put_print_document(&w, document);
    if (HAS(self, print_document)) {
        CALL(self, print_document, window, document, done, context);
    } else {
        static const char message[] = "Native printing is unavailable on this backend";
        pam_desktop_str error = {message, sizeof message - 1};
        done(context, PAM_DESKTOP_PRINT_FAILED, error);
    }
    emit(&w);
}

static bool t_share(void *self, pam_desktop_window_id window, const pam_desktop_share_request *request) {
    bool opened = HAS(self, share) && CALL(self, share, window, request);
    pdt_writer w;
    pdt_writer_init(&w, "share");
    pdt_u64(&w, window);
    pdt_put_share(&w, request);
    answer_open(&w);
    pdt_bool(&w, opened);
    emit(&w);
    return opened;
}

static bool t_set_content_protection(void *self, bool enabled) {
    bool enforced = HAS(self, set_content_protection) && CALL(self, set_content_protection, enabled);
    pdt_writer w;
    pdt_writer_init(&w, "set_content_protection");
    pdt_bool(&w, enabled);
    answer_open(&w);
    pdt_bool(&w, enforced);
    emit(&w);
    return enforced;
}

static bool t_screen_reader_active(void *self) {
    bool active = HAS(self, screen_reader_active) && CALL0(self, screen_reader_active);
    pdt_writer w;
    pdt_writer_init(&w, "screen_reader_active");
    answer_open(&w);
    pdt_bool(&w, active);
    emit(&w);
    return active;
}

static pam_desktop_backdrop_boxes t_composites_backdrop_boxes(void *self) {
    pam_desktop_backdrop_boxes boxes =
        HAS(self, composites_backdrop_boxes) ? CALL0(self, composites_backdrop_boxes) : PAM_DESKTOP_BACKDROP_BOXES_NONE;
    pdt_writer w;
    pdt_writer_init(&w, "composites_backdrop_boxes");
    answer_open(&w);
    pdt_put_backdrop_boxes(&w, boxes);
    emit(&w);
    return boxes;
}

static void t_set_media(void *self, pam_desktop_node_id id, const pam_desktop_media_state *state) {
    if (HAS(self, set_media)) {
        CALL(self, set_media, id, state);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_media");
    pdt_u64(&w, id);
    pdt_put_media_state(&w, state);
    emit(&w);
}

static bool t_media_position(void *self, pam_desktop_node_id id, double *position, double *duration) {
    bool known = HAS(self, media_position) && CALL(self, media_position, id, position, duration);
    pdt_writer w;
    pdt_writer_init(&w, "media_position");
    pdt_u64(&w, id);
    answer_open(&w);
    if (known) {
        pdt_open(&w, '{');
        pdt_f64(&w, *position);
        pdt_f64(&w, *duration);
        pdt_close(&w, '}');
    } else {
        pdt_none(&w);
    }
    emit(&w);
    return known;
}

static void t_set_web_view(void *self, pam_desktop_node_id id, const pam_desktop_web_view_state *state) {
    if (HAS(self, set_web_view)) {
        CALL(self, set_web_view, id, state);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_web_view");
    pdt_u64(&w, id);
    pdt_put_web_view_state(&w, state);
    emit(&w);
}

static void t_set_drawing(void *self, pam_desktop_node_id id, const pam_desktop_draw_command *commands,
                          size_t count) {
    if (HAS(self, set_drawing)) {
        CALL(self, set_drawing, id, commands, count);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_drawing");
    pdt_u64(&w, id);
    pdt_open(&w, '[');
    for (size_t i = 0; i < count; i++) {
        pdt_put_draw_command(&w, &commands[i]);
    }
    pdt_close(&w, ']');
    emit(&w);
}

static void t_set_scroll_content(void *self, pam_desktop_node_id id, pam_desktop_size size) {
    if (HAS(self, set_scroll_content)) {
        CALL(self, set_scroll_content, id, size);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_scroll_content");
    pdt_u64(&w, id);
    pdt_put_size(&w, size);
    emit(&w);
}

static void t_set_scroll_config(void *self, pam_desktop_node_id id, const pam_desktop_scroll_config *config) {
    if (HAS(self, set_scroll_config)) {
        CALL(self, set_scroll_config, id, config);
    }
    pdt_writer w;
    pdt_writer_init(&w, "set_scroll_config");
    pdt_u64(&w, id);
    pdt_put_scroll_config(&w, config);
    emit(&w);
}

static void t_scroll_to(void *self, pam_desktop_node_id id, pam_desktop_point offset, bool animated) {
    if (HAS(self, scroll_to)) {
        CALL(self, scroll_to, id, offset, animated);
    }
    pdt_writer w;
    pdt_writer_init(&w, "scroll_to");
    pdt_u64(&w, id);
    pdt_put_point(&w, offset);
    pdt_bool(&w, animated);
    emit(&w);
}

static void t_measure_text(void *self, const pam_desktop_text_block *block, float max_width,
                           pam_desktop_text_metrics *out) {
    CALL(self, measure_text, block, max_width, out);
    pdt_writer w;
    pdt_writer_init(&w, "measure_text");
    pdt_put_text_block(&w, block);
    pdt_f32(&w, max_width);
    answer_open(&w);
    pdt_put_text_metrics(&w, out);
    emit(&w);
}

static bool t_text_control_metrics(void *self, const pam_desktop_text_block *block, pam_desktop_char_metrics *out) {
    bool known = HAS(self, text_control_metrics) && CALL(self, text_control_metrics, block, out);
    pdt_writer w;
    pdt_writer_init(&w, "text_control_metrics");
    pdt_put_text_block(&w, block);
    answer_open(&w);
    if (known) {
        pdt_put_char_metrics(&w, out);
    } else {
        pdt_none(&w);
    }
    emit(&w);
    return known;
}

static void t_request_frame(void *self) {
    CALL0(self, request_frame);
    pdt_writer w;
    pdt_writer_init(&w, "request_frame");
    emit(&w);
}

static void t_schedule_wake(void *self, uint32_t delay_ms) {
    CALL(self, schedule_wake, delay_ms);
    pdt_writer w;
    pdt_writer_init(&w, "schedule_wake");
    pdt_u64(&w, delay_ms);
    emit(&w);
}

static void t_clipboard_set_text(void *self, pam_desktop_str text) {
    CALL(self, clipboard_set_text, text);
    pdt_writer w;
    pdt_writer_init(&w, "clipboard_set_text");
    pdt_str(&w, text);
    emit(&w);
}

static void t_clipboard_text(void *self, pam_desktop_clipboard_done done, void *context) {
    CALL(self, clipboard_text, done, context);
    pdt_writer w;
    pdt_writer_init(&w, "clipboard_text");
    emit(&w);
}

static void t_show_alert(void *self, pam_desktop_window_id window, const pam_desktop_alert_config *alert,
                         pam_desktop_alert_done done, void *context) {
    pdt_writer w;
    pdt_writer_init(&w, "show_alert");
    pdt_u64(&w, window);
    pdt_put_alert(&w, alert);
    CALL(self, show_alert, window, alert, done, context);
    emit(&w);
}

static void t_set_appearance(void *self, int8_t dark) {
    CALL(self, set_appearance, dark);
    pdt_writer w;
    pdt_writer_init(&w, "set_appearance");
    if (dark == PAM_DESKTOP_UNSET) {
        pdt_none(&w);
    } else {
        pdt_bool(&w, dark != 0);
    }
    emit(&w);
}

static void t_set_menu_bar(void *self, pam_desktop_menu menu) {
    CALL(self, set_menu_bar, menu);
    pdt_writer w;
    pdt_writer_init(&w, "set_menu_bar");
    pdt_put_menu(&w, menu);
    emit(&w);
}

static void t_popup_menu(void *self, pam_desktop_window_id window, pam_desktop_point position, pam_desktop_menu menu,
                         pam_desktop_menu_done done, void *context) {
    pdt_writer w;
    pdt_writer_init(&w, "popup_menu");
    pdt_u64(&w, window);
    pdt_put_point(&w, position);
    pdt_put_menu(&w, menu);
    CALL(self, popup_menu, window, position, menu, done, context);
    emit(&w);
}

static void t_set_tray(void *self, const pam_desktop_tray_config *tray) {
    CALL(self, set_tray, tray);
    pdt_writer w;
    pdt_writer_init(&w, "set_tray");
    if (tray) {
        pdt_put_tray(&w, tray);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_pick_files(void *self, pam_desktop_window_id window, const pam_desktop_file_dialog_config *config,
                         pam_desktop_files_done done, void *context) {
    pdt_writer w;
    pdt_writer_init(&w, "pick_files");
    pdt_u64(&w, window);
    pdt_put_file_dialog(&w, config);
    CALL(self, pick_files, window, config, done, context);
    emit(&w);
}

static void t_notify(void *self, const pam_desktop_notification_config *notification) {
    CALL(self, notify, notification);
    pdt_writer w;
    pdt_writer_init(&w, "notify");
    pdt_put_notification(&w, notification);
    emit(&w);
}

static void t_window_command(void *self, pam_desktop_window_id window, const pam_desktop_window_command *command) {
    CALL(self, window_command, window, command);
    pdt_writer w;
    pdt_writer_init(&w, "window_command");
    pdt_u64(&w, window);
    pdt_put_window_command(&w, command);
    emit(&w);
}

static void t_window_state(void *self, pam_desktop_window_id window, pam_desktop_window_state *out) {
    CALL(self, window_state, window, out);
    pdt_writer w;
    pdt_writer_init(&w, "window_state");
    pdt_u64(&w, window);
    answer_open(&w);
    pdt_put_window_state(&w, out);
    emit(&w);
}

static void t_set_shortcuts(void *self, const pam_desktop_shortcut *shortcuts, size_t count) {
    CALL(self, set_shortcuts, shortcuts, count);
    pdt_writer w;
    pdt_writer_init(&w, "set_shortcuts");
    pdt_open(&w, '[');
    for (size_t i = 0; i < count; i++) {
        pdt_put_shortcut(&w, &shortcuts[i]);
    }
    pdt_close(&w, ']');
    emit(&w);
}

static void t_set_cursor(void *self, pam_desktop_node_id id, pam_desktop_cursor cursor) {
    CALL(self, set_cursor, id, cursor);
    pdt_writer w;
    pdt_writer_init(&w, "set_cursor");
    pdt_u64(&w, id);
    pdt_put_cursor(&w, cursor);
    emit(&w);
}

static void t_set_tooltip(void *self, pam_desktop_node_id id, const pam_desktop_str *text) {
    CALL(self, set_tooltip, id, text);
    pdt_writer w;
    pdt_writer_init(&w, "set_tooltip");
    pdt_u64(&w, id);
    if (text) {
        pdt_str(&w, *text);
    } else {
        pdt_none(&w);
    }
    emit(&w);
}

static void t_begin_window_drag(void *self, pam_desktop_window_id window) {
    CALL(self, begin_window_drag, window);
    pdt_writer w;
    pdt_writer_init(&w, "begin_window_drag");
    pdt_u64(&w, window);
    emit(&w);
}

static void t_quit(void *self) {
    CALL0(self, quit);
    pdt_writer w;
    pdt_writer_init(&w, "quit");
    emit(&w);
}

static const pam_desktop_backend_vtable TRACING_VTABLE = {
    PAM_DESKTOP_BACKEND_ABI_VERSION,
    sizeof(pam_desktop_backend_vtable),
    t_set_asset_root,
    t_open_window,
    t_close_window,
    t_window_metrics,
    t_set_window_root,
    t_set_window_overlays,
    t_create_view,
    t_destroy_view,
    t_set_children,
    t_set_frame,
    t_set_decoration,
    t_set_layer,
    t_set_text,
    t_set_text_geometry,
    t_set_focusable,
    t_set_key_capture,
    t_set_text_input,
    t_set_pointer_events,
    t_set_accessibility,
    t_focus,
    t_set_input_config,
    t_set_input_text,
    t_set_input_selection,
    t_load_image,
    t_release_image,
    t_set_image,
    t_text_index_at,
    t_set_text_selection,
    t_begin_text_drag,
    t_announce,
    t_print_document,
    t_share,
    t_set_content_protection,
    t_screen_reader_active,
    t_composites_backdrop_boxes,
    t_set_media,
    t_media_position,
    t_set_web_view,
    t_set_drawing,
    t_set_scroll_content,
    t_set_scroll_config,
    t_scroll_to,
    t_measure_text,
    t_text_control_metrics,
    t_request_frame,
    t_schedule_wake,
    t_clipboard_set_text,
    t_clipboard_text,
    t_show_alert,
    t_set_appearance,
    t_set_menu_bar,
    t_popup_menu,
    t_set_tray,
    t_pick_files,
    t_notify,
    t_window_command,
    t_window_state,
    t_set_shortcuts,
    t_set_cursor,
    t_set_tooltip,
    t_begin_window_drag,
    t_quit,
};

pam_desktop_backend pd_tracing_backend_make(pd_tracing_backend *tracing) {
    pam_desktop_backend backend = {&TRACING_VTABLE, tracing};
    return backend;
}

/* ---- scripted ------------------------------------------------------------------------ */

#define SCRIPTED(self) ((pd_scripted_backend *)(self))

void pd_scripted_backend_init(pd_scripted_backend *scripted) {
    memset(scripted, 0, sizeof *scripted);
    /* `WindowMetrics::default()` */
    scripted->metrics.size.width = 960.0f;
    scripted->metrics.size.height = 640.0f;
    scripted->metrics.scale = 1.0f;
    scripted->metrics.font_scale = 1.0f;
    scripted->metrics.dark = false;
    scripted->metrics.refresh_rate = 60.0f;
    scripted->metrics.reduced_motion = false;
    scripted->character_width = 8.0f;
}

/* `recorded_answer::<T>(method)`: parses the next recorded answer; false
 * when there is none or it does not parse. `parse` reads one value. */
typedef bool (*answer_parser)(pdt_reader *r, void *out);

static bool recorded(const char *method, answer_parser parse, void *out) {
    pdt_reader r;
    if (!pd_trace_recorded_answer(method, &r)) {
        return false;
    }
    bool ok = parse(&r, out);
    pdt_reader_free(&r);
    return ok;
}

static bool parse_window_metrics(pdt_reader *r, void *out) { return pdt_get_window_metrics(r, out); }
static bool parse_text_metrics(pdt_reader *r, void *out) { return pdt_get_text_metrics(r, out); }
static bool parse_window_state(pdt_reader *r, void *out) { return pdt_get_window_state(r, out); }
static bool parse_bool(pdt_reader *r, void *out) { return pdt_r_bool(r, out); }
static bool parse_backdrop(pdt_reader *r, void *out) { return pdt_get_backdrop_boxes(r, out); }

/* Option<T>: `{some, value}` */
typedef struct opt_u32 {
    bool some;
    uint32_t value;
} opt_u32;
typedef struct opt_char_metrics {
    bool some;
    pam_desktop_char_metrics value;
} opt_char_metrics;
typedef struct opt_position {
    bool some;
    double position, duration;
} opt_position;

static bool parse_opt_u32(pdt_reader *r, void *out) {
    opt_u32 *o = out;
    if (!pdt_r_none(r, &o->some)) {
        return false;
    }
    return !o->some || pdt_r_u32(r, &o->value);
}

static bool parse_opt_char_metrics(pdt_reader *r, void *out) {
    opt_char_metrics *o = out;
    if (!pdt_r_none(r, &o->some)) {
        return false;
    }
    return !o->some || pdt_get_char_metrics(r, &o->value);
}

static bool parse_opt_position(pdt_reader *r, void *out) {
    opt_position *o = out;
    if (!pdt_r_none(r, &o->some)) {
        return false;
    }
    if (!o->some) {
        return true;
    }
    return pdt_r_open(r, '{') && pdt_r_f64(r, &o->position) && pdt_r_f64(r, &o->duration) && pdt_r_close(r, '}');
}

static void s_open_window(void *self, pam_desktop_window_id window, const pam_desktop_window_config *config) {
    if (window == PAM_DESKTOP_MAIN_WINDOW) {
        SCRIPTED(self)->metrics.size = config->size;
    }
}

static void s_close_window(void *self, pam_desktop_window_id window) {}

static void s_window_metrics(void *self, pam_desktop_window_id window, pam_desktop_window_metrics *out) {
    if (!recorded("window_metrics", parse_window_metrics, out)) {
        *out = SCRIPTED(self)->metrics;
    }
}

static void s_set_window_root(void *self, pam_desktop_window_id window, bool has_root, pam_desktop_node_id root) {}
static void s_set_window_overlays(void *self, pam_desktop_window_id window, const pam_desktop_node_id *o, size_t n) {}
static void s_create_view(void *self, pam_desktop_node_id id, pam_desktop_view_class c) {}
static void s_destroy_view(void *self, pam_desktop_node_id id) {}
static void s_set_children(void *self, pam_desktop_node_id parent, const pam_desktop_node_id *c, size_t n) {}
static void s_set_frame(void *self, pam_desktop_node_id id, pam_desktop_rect frame) {}
static void s_set_decoration(void *self, pam_desktop_node_id id, const pam_desktop_decoration *d) {}
static void s_set_layer(void *self, pam_desktop_node_id id, const pam_desktop_layer_state *l) {}
static void s_set_text(void *self, pam_desktop_node_id id, const pam_desktop_text_content *t) {}
static void s_set_focusable(void *self, pam_desktop_node_id id, bool f) {}
static void s_set_accessibility(void *self, pam_desktop_node_id id, const pam_desktop_accessibility *a) {}
static void s_focus(void *self, bool has_id, pam_desktop_node_id id) {}
static void s_set_input_config(void *self, pam_desktop_node_id id, const pam_desktop_input_config *c) {}
static void s_set_input_text(void *self, pam_desktop_node_id id, pam_desktop_str t, bool h, uint32_t s, uint32_t e) {}
static void s_set_input_selection(void *self, pam_desktop_node_id id, uint32_t s, uint32_t e) {}

static void s_load_image(void *self, pam_desktop_image_key key, const pam_desktop_image_source *source, bool h,
                         uint32_t m) {
    /* The bytes moved in: dropped here. */
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES && source->bytes.release) {
        source->bytes.release(source->bytes.owner);
    }
}

static void s_release_image(void *self, pam_desktop_image_key key) {}
static void s_set_image(void *self, pam_desktop_node_id id, const pam_desktop_image_content *i) {}

static bool s_text_index_at(void *self, pam_desktop_node_id id, pam_desktop_point point, uint32_t *out) {
    opt_u32 answer = {false, 0};
    if (!recorded("text_index_at", parse_opt_u32, &answer)) {
        return false;
    }
    *out = answer.value;
    return answer.some;
}

static void s_set_text_selection(void *self, pam_desktop_node_id id, bool h, uint32_t s, uint32_t e) {}
static void s_begin_text_drag(void *self, pam_desktop_window_id w, pam_desktop_node_id s, pam_desktop_str t) {}

static bool s_answer_bool(const char *method) {
    bool answer = false;
    if (!recorded(method, parse_bool, &answer)) {
        return false;
    }
    return answer;
}

static bool s_announce(void *self, pam_desktop_str m, bool a) { return s_answer_bool("announce"); }
static void s_print_document(void *self, pam_desktop_window_id w, const pam_desktop_print_document *d,
                             pam_desktop_print_done done, void *context) {}
static bool s_share(void *self, pam_desktop_window_id w, const pam_desktop_share_request *r) {
    return s_answer_bool("share");
}
static bool s_set_content_protection(void *self, bool e) { return s_answer_bool("set_content_protection"); }
static bool s_screen_reader_active(void *self) { return s_answer_bool("screen_reader_active"); }

static pam_desktop_backdrop_boxes s_composites_backdrop_boxes(void *self) {
    pam_desktop_backdrop_boxes boxes = PAM_DESKTOP_BACKDROP_BOXES_NONE;
    if (!recorded("composites_backdrop_boxes", parse_backdrop, &boxes)) {
        return PAM_DESKTOP_BACKDROP_BOXES_NONE;
    }
    return boxes;
}

static void s_set_media(void *self, pam_desktop_node_id id, const pam_desktop_media_state *s) {}

static bool s_media_position(void *self, pam_desktop_node_id id, double *position, double *duration) {
    opt_position answer = {false, 0, 0};
    if (!recorded("media_position", parse_opt_position, &answer) || !answer.some) {
        return false;
    }
    *position = answer.position;
    *duration = answer.duration;
    return true;
}

static void s_set_web_view(void *self, pam_desktop_node_id id, const pam_desktop_web_view_state *s) {}
static void s_set_drawing(void *self, pam_desktop_node_id id, const pam_desktop_draw_command *c, size_t n) {}
static void s_set_scroll_content(void *self, pam_desktop_node_id id, pam_desktop_size s) {}
static void s_set_scroll_config(void *self, pam_desktop_node_id id, const pam_desktop_scroll_config *c) {}
static void s_scroll_to(void *self, pam_desktop_node_id id, pam_desktop_point o, bool a) {}

static void s_measure_text(void *self, const pam_desktop_text_block *block, float max_width,
                           pam_desktop_text_metrics *out) {
    if (recorded("measure_text", parse_text_metrics, out)) {
        return;
    }
    size_t characters = 0;
    for (size_t i = 0; i < block->run_count; i++) {
        characters += pd_utf8_char_count(pd_str_make(block->runs[i].text.ptr, block->runs[i].text.len));
    }
    float font_size = block->run_count ? block->runs[0].font.size : 14.0f;
    float line_height = block->line_height > 0.0f ? block->line_height : font_size * 1.25f;
    float natural = (float)characters * SCRIPTED(self)->character_width;
    float width;
    uint32_t lines;
    if (isfinite(max_width) && natural > max_width && max_width > 0.0f) {
        width = max_width;
        lines = pd_f32_as_u32(ceilf(natural / max_width));
    } else {
        width = natural;
        lines = 1;
    }
    if (block->max_lines > 0 && block->max_lines < lines) {
        lines = block->max_lines;
    }
    out->width = width;
    out->height = (float)lines * line_height;
    out->first_baseline = font_size;
    out->line_count = lines;
}

static bool s_text_control_metrics(void *self, const pam_desktop_text_block *block, pam_desktop_char_metrics *out) {
    opt_char_metrics answer = {false, {0, 0}};
    if (!recorded("text_control_metrics", parse_opt_char_metrics, &answer) || !answer.some) {
        return false;
    }
    *out = answer.value;
    return true;
}

static void s_request_frame(void *self) {}
static void s_schedule_wake(void *self, uint32_t d) {}
static void s_clipboard_set_text(void *self, pam_desktop_str t) {}
static void s_clipboard_text(void *self, pam_desktop_clipboard_done done, void *context) {}
static void s_show_alert(void *self, pam_desktop_window_id w, const pam_desktop_alert_config *a,
                         pam_desktop_alert_done done, void *context) {}
static void s_set_appearance(void *self, int8_t dark) {}
static void s_set_menu_bar(void *self, pam_desktop_menu menu) {}
static void s_popup_menu(void *self, pam_desktop_window_id w, pam_desktop_point p, pam_desktop_menu m,
                         pam_desktop_menu_done done, void *context) {}
static void s_set_tray(void *self, const pam_desktop_tray_config *t) {}
static void s_pick_files(void *self, pam_desktop_window_id w, const pam_desktop_file_dialog_config *c,
                         pam_desktop_files_done done, void *context) {}
static void s_notify(void *self, const pam_desktop_notification_config *n) {}
static void s_window_command(void *self, pam_desktop_window_id w, const pam_desktop_window_command *c) {}

static void s_window_state(void *self, pam_desktop_window_id window, pam_desktop_window_state *out) {
    if (!recorded("window_state", parse_window_state, out)) {
        memset(out, 0, sizeof *out);
    }
}

static void s_set_shortcuts(void *self, const pam_desktop_shortcut *s, size_t n) {}
static void s_set_cursor(void *self, pam_desktop_node_id id, pam_desktop_cursor c) {}
static void s_set_tooltip(void *self, pam_desktop_node_id id, const pam_desktop_str *t) {}
static void s_begin_window_drag(void *self, pam_desktop_window_id w) {}
static void s_quit(void *self) {}

static const pam_desktop_backend_vtable SCRIPTED_VTABLE = {
    PAM_DESKTOP_BACKEND_ABI_VERSION,
    sizeof(pam_desktop_backend_vtable),
    NULL, /* set_asset_root: the default */
    s_open_window,
    s_close_window,
    s_window_metrics,
    s_set_window_root,
    s_set_window_overlays,
    s_create_view,
    s_destroy_view,
    s_set_children,
    s_set_frame,
    s_set_decoration,
    s_set_layer,
    s_set_text,
    NULL, /* set_text_geometry */
    s_set_focusable,
    NULL, /* set_key_capture */
    NULL, /* set_text_input */
    NULL, /* set_pointer_events */
    s_set_accessibility,
    s_focus,
    s_set_input_config,
    s_set_input_text,
    s_set_input_selection,
    s_load_image,
    s_release_image,
    s_set_image,
    s_text_index_at,
    s_set_text_selection,
    s_begin_text_drag,
    s_announce,
    s_print_document,
    s_share,
    s_set_content_protection,
    s_screen_reader_active,
    s_composites_backdrop_boxes,
    s_set_media,
    s_media_position,
    s_set_web_view,
    s_set_drawing,
    s_set_scroll_content,
    s_set_scroll_config,
    s_scroll_to,
    s_measure_text,
    s_text_control_metrics,
    s_request_frame,
    s_schedule_wake,
    s_clipboard_set_text,
    s_clipboard_text,
    s_show_alert,
    s_set_appearance,
    s_set_menu_bar,
    s_popup_menu,
    s_set_tray,
    s_pick_files,
    s_notify,
    s_window_command,
    s_window_state,
    s_set_shortcuts,
    s_set_cursor,
    s_set_tooltip,
    s_begin_window_drag,
    s_quit,
};

pam_desktop_backend pd_scripted_backend_make(pd_scripted_backend *scripted) {
    pam_desktop_backend backend = {&SCRIPTED_VTABLE, scripted};
    return backend;
}

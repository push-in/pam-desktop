/* Plays the backend calls of a `.pdt` trace into the C GTK backend and
   captures the window: the C side of the backend parity proof
   (docs/trace-format.md, "Driving and replaying"). Mirrors
   crates/pam-desktop-gtk/src/trace.rs `replay` and
   crates/pam-desktop-ui/src/trace/replay.rs `apply`.

     pam-desktop-gtk-replay <trace.pdt> <capture.png> [settle-ms] [events.pdt]

   Run under xvfb-run -a with WAYLAND_DISPLAY unset. With `events.pdt`, every
   event the backend pushes is written there as an `< event …` line. */
#include "../include/pam_desktop_gtk.h"
#include "../src/gtk_backend.h"
#include "pdt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the core services the backend calls (no runtime here) ----------------- */

struct pam_desktop_event_queue {
    GHashTable *decoded; /* image keys loaded or failed */
    FILE *log;
};

pam_desktop_event_queue *pam_desktop_event_queue_new(void)
{
    pam_desktop_event_queue *queue = g_new0(pam_desktop_event_queue, 1);
    queue->decoded = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
    return queue;
}

void pam_desktop_event_queue_free(pam_desktop_event_queue *queue)
{
    if (!queue)
        return;
    g_hash_table_unref(queue->decoded);
    g_free(queue);
}

void pam_desktop_event_queue_push(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event)
{
    if (event->kind == PAM_DESKTOP_EVENT_IMAGE_LOADED || event->kind == PAM_DESKTOP_EVENT_IMAGE_FAILED) {
        uint64_t key = event->kind == PAM_DESKTOP_EVENT_IMAGE_LOADED ? event->u.image_loaded.key
                                                                     : event->u.image_failed.key;
        g_hash_table_add(queue->decoded, g_memdup2(&key, sizeof key));
    }
    if (queue->log) {
        char *line = pdt_event_line(event);
        fprintf(queue->log, "%s\n", line);
        g_free(line);
    }
}

void pam_desktop_event_queue_push_deferred(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event)
{
    pam_desktop_event_queue_push(queue, event);
}

void pam_desktop_pump(void) {}

const char *pam_desktop_runtime_config_launch_url(const pam_desktop_runtime_config *config) { return NULL; }
bool pam_desktop_runtime_config_single_instance(const pam_desktop_runtime_config *config) { return false; }

pam_desktop_runtime *pam_desktop_runtime_start(pam_desktop_backend backend, pam_desktop_event_queue *events,
                                               pam_desktop_runtime_config *config, pam_desktop_waker waker,
                                               void *waker_context, char *error, size_t error_capacity)
{
    snprintf(error, error_capacity, "no runtime in the replay");
    return NULL;
}

bool pam_desktop_runtime_finished(const pam_desktop_runtime *runtime) { return true; }
void pam_desktop_runtime_free(pam_desktop_runtime *runtime) {}

/* ---- applying one line ------------------------------------------------------- */

typedef enum { STEP_APPLIED, STEP_SKIPPED, STEP_CAPTURE, STEP_ERROR } Step;

#define GET(x)                                                                                                 \
    do {                                                                                                       \
        if (!(x))                                                                                              \
            goto bad;                                                                                          \
    } while (0)

/* Applies one line of a trace to the backend (trace/replay.rs `apply`). */
static Step apply(const pam_desktop_backend_vtable *v, void *b, const char *line, char **error)
{
    if (strcmp(line, "< capture") == 0)
        return STEP_CAPTURE;
    if (strncmp(line, "> ", 2) != 0)
        return STEP_SKIPPED;
    const char *call = line + 2;
    const char *answer = strstr(call, " => ");
    size_t call_len = answer ? (size_t)(answer - call) : strlen(call);
    const char *space = memchr(call, ' ', call_len);
    size_t method_len = space ? (size_t)(space - call) : call_len;
    char *method = g_strndup(call, method_len);
    const char *rest = space ? space + 1 : call + call_len;
    PdtReader *r = pdt_reader_new(rest, (size_t)(call + call_len - rest));
    Step step = STEP_APPLIED;
#define IS(name) (strcmp(method, name) == 0)
    if (IS("worker") || IS("request_frame") || IS("schedule_wake") || IS("clipboard_text") || IS("show_alert") ||
        IS("popup_menu") || IS("pick_files") || IS("quit")) {
        /* Frames and wakes only feed a runtime; dialogs would wait on a
           person; the replay decides when to quit. */
        step = STEP_SKIPPED;
        goto done;
    }
    if (IS("set_asset_root")) {
        pam_desktop_str root;
        GET(pdt_str(r, &root));
        v->set_asset_root(b, root);
    } else if (IS("open_window")) {
        uint32_t window;
        pam_desktop_window_config config;
        GET(pdt_u32(r, &window) && pdt_window_config(r, &config));
        v->open_window(b, window, &config);
    } else if (IS("close_window")) {
        uint32_t window;
        GET(pdt_u32(r, &window));
        v->close_window(b, window);
    } else if (IS("window_metrics")) {
        uint32_t window;
        pam_desktop_window_metrics metrics;
        GET(pdt_u32(r, &window));
        v->window_metrics(b, window, &metrics);
    } else if (IS("set_window_root")) {
        uint32_t window;
        bool has;
        uint64_t root = 0;
        GET(pdt_u32(r, &window) && pdt_option_u64(r, &has, &root));
        v->set_window_root(b, window, has, root);
    } else if (IS("set_window_overlays")) {
        uint32_t window;
        const pam_desktop_node_id *ids;
        size_t count;
        GET(pdt_u32(r, &window) && pdt_ids(r, &ids, &count));
        v->set_window_overlays(b, window, ids, count);
    } else if (IS("create_view")) {
        uint64_t id;
        pam_desktop_view_class view_class;
        GET(pdt_u64(r, &id) && pdt_view_class(r, &view_class));
        v->create_view(b, id, view_class);
    } else if (IS("destroy_view")) {
        uint64_t id;
        GET(pdt_u64(r, &id));
        v->destroy_view(b, id);
    } else if (IS("set_children")) {
        uint64_t parent;
        const pam_desktop_node_id *ids;
        size_t count;
        GET(pdt_u64(r, &parent) && pdt_ids(r, &ids, &count));
        v->set_children(b, parent, ids, count);
    } else if (IS("set_frame")) {
        uint64_t id;
        pam_desktop_rect frame;
        GET(pdt_u64(r, &id) && pdt_rect(r, &frame));
        v->set_frame(b, id, frame);
    } else if (IS("set_decoration")) {
        uint64_t id;
        pam_desktop_decoration decoration;
        GET(pdt_u64(r, &id) && pdt_decoration(r, &decoration));
        v->set_decoration(b, id, &decoration);
    } else if (IS("set_layer")) {
        uint64_t id;
        pam_desktop_layer_state layer;
        GET(pdt_u64(r, &id) && pdt_layer(r, &layer));
        v->set_layer(b, id, &layer);
    } else if (IS("set_text")) {
        uint64_t id;
        pam_desktop_text_content text;
        GET(pdt_u64(r, &id));
        bool none = pdt_take_none(r);
        if (!none)
            GET(pdt_text_content(r, &text));
        v->set_text(b, id, none ? NULL : &text);
    } else if (IS("set_text_geometry")) {
        uint64_t id;
        pam_desktop_text_geometry geometry;
        GET(pdt_u64(r, &id) && pdt_text_geometry(r, &geometry));
        v->set_text_geometry(b, id, geometry);
    } else if (IS("set_focusable")) {
        uint64_t id;
        bool focusable;
        GET(pdt_u64(r, &id) && pdt_bool(r, &focusable));
        v->set_focusable(b, id, focusable);
    } else if (IS("set_key_capture")) {
        uint64_t id;
        pam_desktop_str keys;
        GET(pdt_u64(r, &id) && pdt_str(r, &keys));
        v->set_key_capture(b, id, keys);
    } else if (IS("set_text_input")) {
        uint64_t id;
        bool enabled;
        GET(pdt_u64(r, &id) && pdt_bool(r, &enabled));
        v->set_text_input(b, id, enabled);
    } else if (IS("set_pointer_events")) {
        uint64_t id;
        bool target_self, target_children;
        GET(pdt_u64(r, &id) && pdt_bool(r, &target_self) && pdt_bool(r, &target_children));
        v->set_pointer_events(b, id, target_self, target_children);
    } else if (IS("set_accessibility")) {
        uint64_t id;
        pam_desktop_accessibility accessibility;
        GET(pdt_u64(r, &id));
        bool none = pdt_take_none(r);
        if (!none)
            GET(pdt_accessibility(r, &accessibility));
        v->set_accessibility(b, id, none ? NULL : &accessibility);
    } else if (IS("focus")) {
        bool has;
        uint64_t id = 0;
        GET(pdt_option_u64(r, &has, &id));
        v->focus(b, has, id);
    } else if (IS("set_input_config")) {
        uint64_t id;
        pam_desktop_input_config config;
        GET(pdt_u64(r, &id) && pdt_input_config(r, &config));
        v->set_input_config(b, id, &config);
    } else if (IS("set_input_text")) {
        uint64_t id;
        pam_desktop_str text;
        bool has;
        uint32_t start = 0, end = 0;
        GET(pdt_u64(r, &id) && pdt_str(r, &text) && pdt_option_pair_u32(r, &has, &start, &end));
        v->set_input_text(b, id, text, has, start, end);
    } else if (IS("set_input_selection")) {
        uint64_t id;
        uint32_t start, end;
        GET(pdt_u64(r, &id) && pdt_u32(r, &start) && pdt_u32(r, &end));
        v->set_input_selection(b, id, start, end);
    } else if (IS("load_image")) {
        uint64_t key;
        pam_desktop_image_source source;
        bool has;
        uint32_t max = 0;
        GET(pdt_u64(r, &key) && pdt_image_source(r, &source));
        if (!pdt_option_u32(r, &has, &max)) {
            if (source.kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES)
                source.bytes.release(source.bytes.owner);
            goto bad;
        }
        v->load_image(b, key, &source, has, max);
    } else if (IS("release_image")) {
        uint64_t key;
        GET(pdt_u64(r, &key));
        v->release_image(b, key);
    } else if (IS("set_image")) {
        uint64_t id;
        pam_desktop_image_content image;
        GET(pdt_u64(r, &id));
        bool none = pdt_take_none(r);
        if (!none)
            GET(pdt_image_content(r, &image));
        v->set_image(b, id, none ? NULL : &image);
    } else if (IS("text_index_at")) {
        uint64_t id;
        pam_desktop_point point;
        uint32_t index;
        GET(pdt_u64(r, &id) && pdt_point(r, &point));
        v->text_index_at(b, id, point, &index);
    } else if (IS("set_text_selection")) {
        uint64_t id;
        bool has;
        uint32_t start = 0, end = 0;
        GET(pdt_u64(r, &id) && pdt_option_pair_u32(r, &has, &start, &end));
        v->set_text_selection(b, id, has, start, end);
    } else if (IS("begin_text_drag")) {
        uint32_t window;
        uint64_t source;
        pam_desktop_str text;
        GET(pdt_u32(r, &window) && pdt_u64(r, &source) && pdt_str(r, &text));
        v->begin_text_drag(b, window, source, text);
    } else if (IS("announce")) {
        pam_desktop_str message;
        bool assertive;
        GET(pdt_str(r, &message) && pdt_bool(r, &assertive));
        v->announce(b, message, assertive);
    } else if (IS("screen_reader_active")) {
        v->screen_reader_active(b);
    } else if (IS("composites_backdrop_boxes")) {
        v->composites_backdrop_boxes(b);
    } else if (IS("set_content_protection")) {
        bool enabled;
        GET(pdt_bool(r, &enabled));
        if (v->set_content_protection)
            v->set_content_protection(b, enabled);
    } else if (IS("set_media")) {
        uint64_t id;
        pam_desktop_media_state state;
        GET(pdt_u64(r, &id) && pdt_media_state(r, &state));
        v->set_media(b, id, &state);
    } else if (IS("media_position")) {
        uint64_t id;
        double position, duration;
        GET(pdt_u64(r, &id));
        v->media_position(b, id, &position, &duration);
    } else if (IS("set_web_view")) {
        uint64_t id;
        pam_desktop_web_view_state state;
        GET(pdt_u64(r, &id) && pdt_web_view_state(r, &state));
        v->set_web_view(b, id, &state);
    } else if (IS("set_drawing")) {
        uint64_t id;
        const pam_desktop_draw_command *commands;
        size_t count;
        GET(pdt_u64(r, &id) && pdt_draw_commands(r, &commands, &count));
        v->set_drawing(b, id, commands, count);
    } else if (IS("set_scroll_content")) {
        uint64_t id;
        pam_desktop_size size;
        GET(pdt_u64(r, &id) && pdt_size(r, &size));
        v->set_scroll_content(b, id, size);
    } else if (IS("set_scroll_config")) {
        uint64_t id;
        pam_desktop_scroll_config config;
        GET(pdt_u64(r, &id) && pdt_scroll_config(r, &config));
        v->set_scroll_config(b, id, &config);
    } else if (IS("scroll_to")) {
        uint64_t id;
        pam_desktop_point offset;
        bool animated;
        GET(pdt_u64(r, &id) && pdt_point(r, &offset) && pdt_bool(r, &animated));
        v->scroll_to(b, id, offset, animated);
    } else if (IS("measure_text")) {
        pam_desktop_text_block block;
        float max_width;
        pam_desktop_text_metrics metrics;
        GET(pdt_text_block(r, &block) && pdt_f32(r, &max_width));
        v->measure_text(b, &block, max_width, &metrics);
    } else if (IS("text_control_metrics")) {
        pam_desktop_text_block block;
        pam_desktop_char_metrics metrics;
        GET(pdt_text_block(r, &block));
        v->text_control_metrics(b, &block, &metrics);
    } else if (IS("clipboard_set_text")) {
        pam_desktop_str text;
        GET(pdt_str(r, &text));
        v->clipboard_set_text(b, text);
    } else if (IS("set_appearance")) {
        int8_t dark;
        GET(pdt_option_bool(r, &dark));
        v->set_appearance(b, dark);
    } else if (IS("set_menu_bar")) {
        pam_desktop_menu menu;
        GET(pdt_menu(r, &menu));
        v->set_menu_bar(b, menu);
    } else if (IS("set_tray")) {
        pam_desktop_tray_config tray;
        bool none = pdt_take_none(r);
        if (!none)
            GET(pdt_tray(r, &tray));
        v->set_tray(b, none ? NULL : &tray);
    } else if (IS("window_command")) {
        uint32_t window;
        pam_desktop_window_command command;
        GET(pdt_u32(r, &window) && pdt_window_command(r, &command));
        v->window_command(b, window, &command);
    } else if (IS("window_state")) {
        uint32_t window;
        pam_desktop_window_state state;
        GET(pdt_u32(r, &window));
        v->window_state(b, window, &state);
    } else if (IS("set_shortcuts")) {
        const pam_desktop_shortcut *shortcuts;
        size_t count;
        GET(pdt_shortcuts(r, &shortcuts, &count));
        v->set_shortcuts(b, shortcuts, count);
    } else if (IS("set_cursor")) {
        uint64_t id;
        pam_desktop_cursor cursor;
        GET(pdt_u64(r, &id) && pdt_cursor(r, &cursor));
        v->set_cursor(b, id, cursor);
    } else if (IS("set_tooltip")) {
        uint64_t id;
        bool has;
        pam_desktop_str text;
        GET(pdt_u64(r, &id) && pdt_option_str(r, &has, &text));
        v->set_tooltip(b, id, has ? &text : NULL);
    } else if (IS("begin_window_drag")) {
        uint32_t window;
        GET(pdt_u32(r, &window));
        v->begin_window_drag(b, window);
    } else {
        /* print_document, share and notify open system UI: not in the
           traces, not replayed here. */
        *error = g_strdup_printf("backend call %s is not replayed by the C harness", method);
        step = STEP_ERROR;
        goto done;
    }
    if (!pdt_at_end(r)) {
        *error = g_strdup_printf("trailing values in: %s", line);
        step = STEP_ERROR;
    }
    goto done;
bad:
    *error = g_strdup_printf("%s: %s", method, pdt_error(r));
    step = STEP_ERROR;
done:
#undef IS
    pdt_reader_free(r);
    g_free(method);
    return step;
}

/* ---- the replay loop ------------------------------------------------------------ */

typedef struct {
    GtkApplication *application;
    PgtkBackend *backend;
    pam_desktop_event_queue *events;
    char **lines;
    size_t at;
    size_t applied;
    bool failed;
    bool done;
    const char *capture;
    guint settle;
} Replay;

/* The image key an `< event image-loaded|image-failed <key>` line waits for. */
static bool awaited_image(const char *line, uint64_t *key)
{
    const char *rest = NULL;
    if (g_str_has_prefix(line, "< event image-loaded "))
        rest = line + strlen("< event image-loaded ");
    else if (g_str_has_prefix(line, "< event image-failed "))
        rest = line + strlen("< event image-failed ");
    if (!rest)
        return false;
    char *end;
    *key = strtoull(rest, &end, 10);
    return end != rest;
}

/* Applies lines until the capture marker; false while an image the live run
   waited for is still decoding. */
static bool advance(Replay *replay)
{
    const pam_desktop_backend_vtable *v = &PAM_DESKTOP_GTK_VTABLE;
    for (; replay->lines[replay->at]; replay->at++) {
        const char *line = replay->lines[replay->at];
        uint64_t key;
        if (awaited_image(line, &key) && !g_hash_table_contains(replay->events->decoded, &key))
            return false;
        char *error = NULL;
        switch (apply(v, replay->backend, line, &error)) {
        case STEP_APPLIED: replay->applied++; break;
        case STEP_SKIPPED: break;
        case STEP_CAPTURE: return true;
        case STEP_ERROR:
            fprintf(stderr, "pam-desktop replay: line %zu: %s\n", replay->at + 1, error);
            g_free(error);
            replay->failed = true;
            return true;
        }
    }
    return true;
}

static void capture(gpointer data)
{
    Replay *replay = data;
    char *error = NULL;
    bool captured = pam_desktop_gtk_capture_window(replay->backend, PAM_DESKTOP_MAIN_WINDOW, replay->capture, &error);
    if (!captured) {
        fprintf(stderr, "pam-desktop replay: capture failed: %s\n", error);
        g_free(error);
    }
    fprintf(stderr, "pam-desktop replay: %zu backend calls applied\n", replay->applied);
    replay->done = captured && !replay->failed;
    g_application_quit(G_APPLICATION(replay->application));
}

static gboolean step(gpointer data)
{
    Replay *replay = data;
    if (!advance(replay))
        return G_SOURCE_CONTINUE; /* an image is still decoding: look again soon */
    pgtk_timeout_once(replay->settle, capture, replay);
    return G_SOURCE_REMOVE;
}

static void activate(GApplication *application, gpointer data)
{
    Replay *replay = data;
    if (replay->backend)
        return;
    pgtk_prepare_display();
    replay->backend = pam_desktop_gtk_backend_new(GTK_APPLICATION(application), replay->events);
    if (step(replay))
        g_timeout_add(5, step, replay);
}

/* Without a GPU device GTK still probes OpenGL; the same switches as `run`. */
static void skip_gl_and_a11y(void)
{
    const char *renderer = g_getenv("GSK_RENDERER");
    const char *debug = g_getenv("GDK_DEBUG");
    bool chosen = (renderer && strcmp(renderer, "cairo") != 0) || g_getenv("GDK_DISABLE") ||
                  (debug && strstr(debug, "gl"));
    bool gpu = g_file_test("/dev/nvidia0", G_FILE_TEST_EXISTS);
    GDir *dri = g_dir_open("/dev/dri", 0, NULL);
    if (dri) {
        const char *name;
        while (!gpu && (name = g_dir_read_name(dri)))
            gpu = g_str_has_prefix(name, "renderD") || g_str_has_prefix(name, "card");
        g_dir_close(dri);
    }
    if (!chosen && !gpu) {
        char *value = debug && *debug ? g_strdup_printf("%s,gl-disable", debug) : g_strdup("gl-disable");
        g_setenv("GDK_DEBUG", value, TRUE);
        g_setenv("GDK_DISABLE", "gl", TRUE);
        g_free(value);
    }
    const char *address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
    char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
    if (!g_getenv("GTK_A11Y") && !(address && *address) && !g_file_test(bus, G_FILE_TEST_EXISTS))
        g_setenv("GTK_A11Y", "none", TRUE);
    g_free(bus);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: pam-desktop-gtk-replay <trace.pdt> <capture.png> [settle-ms] [events.pdt]\n");
        return 64;
    }
    skip_gl_and_a11y();
    char *text;
    gsize len;
    GError *error = NULL;
    if (!g_file_get_contents(argv[1], &text, &len, &error)) {
        fprintf(stderr, "pam-desktop replay: %s\n", error->message);
        g_error_free(error);
        return 1;
    }
    Replay replay = {0};
    replay.lines = g_strsplit(text, "\n", -1);
    g_free(text);
    replay.capture = argv[2];
    replay.settle = argc > 3 ? (guint)strtoul(argv[3], NULL, 10) : 1000;
    replay.events = pam_desktop_event_queue_new();
    if (argc > 4) {
        replay.events->log = fopen(argv[4], "w");
        if (!replay.events->log) {
            fprintf(stderr, "pam-desktop replay: cannot write %s\n", argv[4]);
            return 1;
        }
    }
    replay.application = gtk_application_new("dev.pam.trace.replay", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(replay.application, "activate", G_CALLBACK(activate), &replay);
    char *arguments[1] = {NULL};
    g_application_run(G_APPLICATION(replay.application), 0, arguments);
    /* The log ends where the Rust trace_replay's does: what the backend
       pushed until the application stopped, not what freeing it pushes. */
    if (replay.events->log) {
        fclose(replay.events->log);
        replay.events->log = NULL;
    }
    pam_desktop_gtk_backend_free(replay.backend);
    g_object_unref(replay.application);
    pam_desktop_event_queue_free(replay.events);
    g_strfreev(replay.lines);
    return replay.done ? 0 : 1;
}

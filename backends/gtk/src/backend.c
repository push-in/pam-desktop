/* `Backend` implementation on GTK 4: pam_desktop_backend_vtable. Port of
   crates/pam-desktop-gtk/src/backend.rs. */
#include "gtk_backend.h"
#include "../include/pam_desktop_gtk.h"
#include "pd_trace.h"

#include <locale.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* ---- small shared cells (Rust Rc<Cell<…>>) --------------------------------- */

typedef struct {
    int refs;
    pam_desktop_size value;
} SizeCell;

static SizeCell *size_cell_new(pam_desktop_size value)
{
    SizeCell *cell = g_new0(SizeCell, 1);
    cell->refs = 1;
    cell->value = value;
    return cell;
}

static SizeCell *size_cell_ref(SizeCell *cell)
{
    cell->refs++;
    return cell;
}

static void size_cell_unref(gpointer data)
{
    SizeCell *cell = data;
    if (--cell->refs == 0)
        g_free(cell);
}

typedef struct {
    int refs;
    bool has;
    pam_desktop_point point;
} PendingScroll;

static PendingScroll *pending_ref(PendingScroll *pending)
{
    pending->refs++;
    return pending;
}

static void pending_unref(gpointer data)
{
    PendingScroll *pending = data;
    if (--pending->refs == 0)
        g_free(pending);
}

/* A button press: device, button, position and time. */
typedef struct {
    bool has;
    GdkDevice *device;
    int button;
    double x, y;
    uint32_t time;
} Press;

/* ---- entries ---------------------------------------------------------------- */

typedef struct {
    pam_desktop_node_id parent;
    bool target_self;
    bool target_children;
    /* The widget placed in the parent. */
    GtkWidget *widget;
    /* Where child node widgets are added. */
    PamView *container;
    pam_desktop_view_class view_class;
    /* The native text control of input classes. */
    PgtkInputHost *input;
    /* An offset asked for before the content was laid out that far. */
    PendingScroll *pending_scroll;
    PgtkMediaHost *media;
    PgtkWebHost *web;
    /* What assistive technology was told, when it is more than the defaults. */
    bool has_accessibility;
    pam_desktop_accessibility accessibility;
    /* The text the view shows and the accessible name last applied. */
    char *plain_text;
    char *announced;
    /* The input method of a view that takes text (a terminal). */
    GtkIMContext *text_input;
} ViewEntry;

typedef struct {
    pam_desktop_window_id id;
    GtkWindow *window;
    PamView *host;
    SizeCell *size;
    bool presented;
    bool has_root;
    pam_desktop_node_id root;
    GArray *overlays; /* pam_desktop_node_id */
} WindowEntry;

typedef struct {
    int refs;
    bool requested;
    /* A tick callback is installed on the main window's frame clock. */
    bool ticking;
} FrameState;

struct PgtkBackend {
    GtkApplication *application;
    pam_desktop_event_queue *events;
    GHashTable *views; /* node id -> ViewEntry* */
    GHashTable *key_captures; /* container -> keys */
    GPtrArray *windows; /* WindowEntry*, in creation order */
    PangoLayout *measure_layout;
    FrameState *frame;
    GHashTable *textures; /* image key -> GdkTexture* */
    /* The pending wake and its source; both cleared as it fires, before the
       core runs (which may schedule the next wake from inside it). */
    guint wake_source;
    struct Wake *wake_pending;
    PgtkShell *shell;
    PgtkSystemWatch *system;
    bool forced_appearance;
    /* The last button press, needed to start a window move. */
    Press last_press;
    PgtkTrayHost *tray;
    PgtkHotkeys *hotkeys;
};

static void accessibility_copy(pam_desktop_accessibility *dst, const pam_desktop_accessibility *src)
{
    *dst = *src;
    dst->label = pgtk_str_dup(src->label);
    dst->hint = pgtk_str_dup(src->hint);
    dst->identifier = pgtk_str_dup(src->identifier);
    dst->value_text = pgtk_str_dup(src->value_text);
    pam_desktop_accessibility_action *actions = g_new0(pam_desktop_accessibility_action, src->action_count + 1);
    for (size_t i = 0; i < src->action_count; i++) {
        actions[i] = src->actions[i];
        actions[i].name = pgtk_str_dup(src->actions[i].name);
        actions[i].label = pgtk_str_dup(src->actions[i].label);
    }
    dst->actions = actions;
}

static void accessibility_clear(pam_desktop_accessibility *accessibility)
{
    pgtk_str_clear(&accessibility->label);
    pgtk_str_clear(&accessibility->hint);
    pgtk_str_clear(&accessibility->identifier);
    pgtk_str_clear(&accessibility->value_text);
    pam_desktop_accessibility_action *actions = (pam_desktop_accessibility_action *)accessibility->actions;
    for (size_t i = 0; i < accessibility->action_count; i++) {
        pgtk_str_clear(&actions[i].name);
        pgtk_str_clear(&actions[i].label);
    }
    g_free(actions);
    memset(accessibility, 0, sizeof *accessibility);
}

static void view_entry_free(gpointer data)
{
    ViewEntry *entry = data;
    if (entry->input)
        pgtk_input_host_free(entry->input);
    if (entry->text_input)
        g_object_unref(entry->text_input);
    if (entry->has_accessibility)
        accessibility_clear(&entry->accessibility);
    g_free(entry->plain_text);
    g_free(entry->announced);
    pending_unref(entry->pending_scroll);
    g_object_unref(entry->widget);
    g_object_unref(entry->container);
    g_free(entry);
}

static void window_entry_free(WindowEntry *entry)
{
    g_object_unref(entry->host);
    g_object_unref(entry->window);
    size_cell_unref(entry->size);
    g_array_unref(entry->overlays);
    g_free(entry);
}

static ViewEntry *view_of(PgtkBackend *self, pam_desktop_node_id id)
{
    return g_hash_table_lookup(self->views, &id);
}

static WindowEntry *window_of(PgtkBackend *self, pam_desktop_window_id id)
{
    for (guint i = 0; i < self->windows->len; i++) {
        WindowEntry *entry = self->windows->pdata[i];
        if (entry->id == id)
            return entry;
    }
    return NULL;
}

static guint key_hash(gconstpointer key) { return g_int64_hash(key); }
static gboolean key_equal(gconstpointer a, gconstpointer b) { return g_int64_equal(a, b); }

PgtkBackend *pam_desktop_gtk_backend_new(GtkApplication *application, pam_desktop_event_queue *events)
{
    PgtkBackend *self = g_new0(PgtkBackend, 1);
    self->application = g_object_ref(application);
    self->events = events;
    self->views = g_hash_table_new_full(key_hash, key_equal, g_free, view_entry_free);
    self->key_captures = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    self->windows = g_ptr_array_new();
    self->frame = g_new0(FrameState, 1);
    self->frame->refs = 1;
    self->textures = g_hash_table_new_full(key_hash, key_equal, g_free, g_object_unref);
    self->shell = pgtk_shell_new(application, events);
    self->system = pgtk_system_watch_new(events);
    return self;
}

static void frame_unref(FrameState *frame)
{
    if (--frame->refs == 0)
        g_free(frame);
}

void pam_desktop_gtk_backend_free(PgtkBackend *self)
{
    if (!self)
        return;
    for (guint i = 0; i < self->windows->len; i++) {
        WindowEntry *entry = self->windows->pdata[i];
        gtk_window_destroy(entry->window);
        window_entry_free(entry);
    }
    g_ptr_array_unref(self->windows);
    g_hash_table_unref(self->views);
    g_hash_table_unref(self->key_captures);
    g_clear_object(&self->measure_layout);
    frame_unref(self->frame);
    g_hash_table_unref(self->textures);
    if (self->wake_pending)
        g_source_remove(self->wake_source);
    pgtk_shell_free(self->shell);
    pgtk_system_watch_free(self->system);
    g_clear_object(&self->last_press.device);
    pgtk_tray_free(self->tray);
    pgtk_hotkeys_free(self->hotkeys);
    g_object_unref(self->application);
    g_free(self);
}

static pam_desktop_modifiers modifiers_of(GdkModifierType state)
{
    return (pam_desktop_modifiers){(state & GDK_SHIFT_MASK) != 0, (state & GDK_CONTROL_MASK) != 0,
                                   (state & GDK_ALT_MASK) != 0,
                                   (state & GDK_META_MASK) != 0 || (state & GDK_SUPER_MASK) != 0};
}

/* ---- key names ---------------------------------------------------------------- */

/* GDK key symbol to the W3C UI Events `key` value (g_free). */
char *pgtk_key_name(guint key)
{
    const char *named = NULL;
    switch (key) {
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: case GDK_KEY_ISO_Enter: named = "Enter"; break;
    case GDK_KEY_Escape: named = "Escape"; break;
    case GDK_KEY_Tab: case GDK_KEY_ISO_Left_Tab: case GDK_KEY_KP_Tab: named = "Tab"; break;
    case GDK_KEY_BackSpace: named = "Backspace"; break;
    case GDK_KEY_Delete: case GDK_KEY_KP_Delete: named = "Delete"; break;
    case GDK_KEY_Insert: case GDK_KEY_KP_Insert: named = "Insert"; break;
    case GDK_KEY_Left: case GDK_KEY_KP_Left: named = "ArrowLeft"; break;
    case GDK_KEY_Right: case GDK_KEY_KP_Right: named = "ArrowRight"; break;
    case GDK_KEY_Up: case GDK_KEY_KP_Up: named = "ArrowUp"; break;
    case GDK_KEY_Down: case GDK_KEY_KP_Down: named = "ArrowDown"; break;
    case GDK_KEY_Home: case GDK_KEY_KP_Home: named = "Home"; break;
    case GDK_KEY_End: case GDK_KEY_KP_End: named = "End"; break;
    case GDK_KEY_Page_Up: case GDK_KEY_KP_Page_Up: named = "PageUp"; break;
    case GDK_KEY_Page_Down: case GDK_KEY_KP_Page_Down: named = "PageDown"; break;
    case GDK_KEY_space: case GDK_KEY_KP_Space: named = " "; break;
    case GDK_KEY_Shift_L: case GDK_KEY_Shift_R: named = "Shift"; break;
    case GDK_KEY_Control_L: case GDK_KEY_Control_R: named = "Control"; break;
    case GDK_KEY_Alt_L: case GDK_KEY_Alt_R: named = "Alt"; break;
    case GDK_KEY_Meta_L: case GDK_KEY_Meta_R: case GDK_KEY_Super_L: case GDK_KEY_Super_R: named = "Meta"; break;
    case GDK_KEY_Caps_Lock: named = "CapsLock"; break;
    case GDK_KEY_Menu: named = "ContextMenu"; break;
    case GDK_KEY_Print: named = "PrintScreen"; break;
    case GDK_KEY_Pause: named = "Pause"; break;
    default:
        if (key >= GDK_KEY_F1 && key <= GDK_KEY_F12)
            return g_strdup_printf("F%u", key - GDK_KEY_F1 + 1);
        break;
    }
    if (named)
        return g_strdup(named);
    gunichar character = gdk_keyval_to_unicode(key);
    if (character && !(character < 0x20 || (character >= 0x7F && character < 0xA0))) {
        char buffer[8] = {0};
        g_unichar_to_utf8(character, buffer);
        return g_strdup(buffer);
    }
    const char *name = gdk_keyval_name(key);
    return g_strdup(name ? name : "Unidentified");
}

static void closure_free(gpointer data, GClosure *closure) { g_free(data); }

/* ---- gestures ------------------------------------------------------------------ */

/* One notch of a wheel in logical units. */
#define NOTCH 100.0f

typedef struct {
    PgtkBackend *self;
    pam_desktop_window_id window;
    pam_desktop_point pointer;
    GtkPropagationPhase phase;
} Gestures;

static void track_pointer(GtkEventControllerMotion *motion, double x, double y, gpointer data)
{
    Gestures *gestures = data;
    gestures->pointer = (pam_desktop_point){(float)x, (float)y};
}

typedef struct {
    Gestures *gestures;
    GtkPropagationPhase phase;
} ScrollPhase;

static gboolean wheel(GtkEventControllerScroll *controller, double dx, double dy, gpointer data)
{
    ScrollPhase *scroll = data;
    Gestures *gestures = scroll->gestures;
    pam_desktop_modifiers modifiers =
        modifiers_of(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(controller)));
    /* Control + wheel zooms and never scrolls: taken before any scrolling
       view sees it. Plain wheel input is only reported when it bubbled up unused. */
    if ((scroll->phase == GTK_PHASE_CAPTURE) != modifiers.control)
        return GDK_EVENT_PROPAGATE;
    float scale = pgtk_scrolls_in_wheel_steps(controller) ? NOTCH : 1.0f;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WHEEL};
    event.u.wheel.window = gestures->window;
    event.u.wheel.position = gestures->pointer;
    event.u.wheel.delta = (pam_desktop_point){(float)dx * scale, (float)dy * scale};
    event.u.wheel.modifiers = modifiers;
    pam_desktop_event_queue_push(gestures->self->events, &event);
    return modifiers.control ? GDK_EVENT_STOP : GDK_EVENT_PROPAGATE;
}

static pam_desktop_point center(GtkGesture *gesture, pam_desktop_point fallback)
{
    double x, y;
    if (gtk_gesture_get_bounding_box_center(gesture, &x, &y))
        return (pam_desktop_point){(float)x, (float)y};
    return fallback;
}

static void push_gesture(Gestures *gestures, pam_desktop_backend_event_kind kind, GtkGesture *gesture,
                         pam_desktop_gesture_phase phase, float value)
{
    pam_desktop_backend_event event = {.kind = kind};
    event.u.magnify.window = gestures->window;
    event.u.magnify.position = center(gesture, gestures->pointer);
    event.u.magnify.phase = phase;
    event.u.magnify.value = value;
    pam_desktop_event_queue_push(gestures->self->events, &event);
}

static void zoom_begin(GtkGesture *gesture, GdkEventSequence *sequence, gpointer data)
{
    push_gesture(data, PAM_DESKTOP_EVENT_MAGNIFY, gesture, PAM_DESKTOP_GESTURE_BEGIN, 1.0f);
}

static void zoom_scale(GtkGestureZoom *gesture, double scale, gpointer data)
{
    push_gesture(data, PAM_DESKTOP_EVENT_MAGNIFY, GTK_GESTURE(gesture), PAM_DESKTOP_GESTURE_UPDATE, (float)scale);
}

static void zoom_end(GtkGesture *gesture, GdkEventSequence *sequence, gpointer data)
{
    push_gesture(data, PAM_DESKTOP_EVENT_MAGNIFY, gesture, PAM_DESKTOP_GESTURE_END, 1.0f);
}

static void rotate_begin(GtkGesture *gesture, GdkEventSequence *sequence, gpointer data)
{
    push_gesture(data, PAM_DESKTOP_EVENT_ROTATE, gesture, PAM_DESKTOP_GESTURE_BEGIN, 0.0f);
}

static void rotate_angle(GtkGestureRotate *gesture, double angle, double delta, gpointer data)
{
    push_gesture(data, PAM_DESKTOP_EVENT_ROTATE, GTK_GESTURE(gesture), PAM_DESKTOP_GESTURE_UPDATE, (float)delta);
}

static void rotate_end(GtkGesture *gesture, GdkEventSequence *sequence, gpointer data)
{
    push_gesture(data, PAM_DESKTOP_EVENT_ROTATE, gesture, PAM_DESKTOP_GESTURE_END, 0.0f);
}

/* Wheel input no scrolling view took, and the touchpad's pinch and rotation gestures. */
static void install_gesture_events(PgtkBackend *self, pam_desktop_window_id window, PamView *host)
{
    Gestures *gestures = g_new0(Gestures, 1);
    gestures->self = self;
    gestures->window = window;
    g_object_set_data_full(G_OBJECT(host), "pgtk-gestures", gestures, g_free);
    GtkEventController *motion = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(motion, GTK_PHASE_CAPTURE);
    g_signal_connect(motion, "motion", G_CALLBACK(track_pointer), gestures);
    gtk_widget_add_controller(GTK_WIDGET(host), motion);
    static const GtkPropagationPhase phases[2] = {GTK_PHASE_CAPTURE, GTK_PHASE_BUBBLE};
    for (int i = 0; i < 2; i++) {
        GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
        gtk_event_controller_set_propagation_phase(scroll, phases[i]);
        ScrollPhase *phase = g_new0(ScrollPhase, 1);
        phase->gestures = gestures;
        phase->phase = phases[i];
        g_signal_connect_data(scroll, "scroll", G_CALLBACK(wheel), phase, closure_free, 0);
        gtk_widget_add_controller(GTK_WIDGET(host), scroll);
    }
    GtkGesture *zoom = gtk_gesture_zoom_new();
    g_signal_connect(zoom, "begin", G_CALLBACK(zoom_begin), gestures);
    g_signal_connect(zoom, "scale-changed", G_CALLBACK(zoom_scale), gestures);
    g_signal_connect(zoom, "end", G_CALLBACK(zoom_end), gestures);
    gtk_widget_add_controller(GTK_WIDGET(host), GTK_EVENT_CONTROLLER(zoom));
    GtkGesture *rotate = gtk_gesture_rotate_new();
    g_signal_connect(rotate, "begin", G_CALLBACK(rotate_begin), gestures);
    g_signal_connect(rotate, "angle-changed", G_CALLBACK(rotate_angle), gestures);
    g_signal_connect(rotate, "end", G_CALLBACK(rotate_end), gestures);
    gtk_widget_add_controller(GTK_WIDGET(host), GTK_EVENT_CONTROLLER(rotate));
}

/* ---- keys ---------------------------------------------------------------------- */

typedef struct {
    PgtkBackend *self;
    pam_desktop_window_id window;
    GWeakRef host;
} KeyTarget;

static void key_target_free(gpointer data, GClosure *closure)
{
    KeyTarget *target = data;
    g_weak_ref_clear(&target->host);
    g_free(target);
}

static void push_key(PgtkBackend *self, pam_desktop_window_id window, bool pressed, const char *name,
                     pam_desktop_modifiers modifiers)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_KEY};
    event.u.key.window = window;
    event.u.key.pressed = pressed;
    event.u.key.key = pgtk_str_from(name);
    event.u.key.modifiers = modifiers;
    event.u.key.repeat = false;
    pam_desktop_event_queue_push(self->events, &event);
}

static bool keys_list(const char *keys, const char *wanted)
{
    bool found = false;
    char **candidates = g_strsplit(keys, ",", -1);
    for (char **candidate = candidates; *candidate && !found; candidate++) {
        char *trimmed = pgtk_trim_dup(*candidate);
        found = strcmp(trimmed, wanted) == 0;
        g_free(trimmed);
    }
    g_strfreev(candidates);
    return found;
}

static gboolean capture_key(GtkEventControllerKey *controller, guint key, guint code, GdkModifierType state,
                            gpointer data)
{
    KeyTarget *target = data;
    pam_desktop_modifiers modifiers = modifiers_of(state);
    if (modifiers.control || modifiers.alt || modifiers.meta)
        return GDK_EVENT_PROPAGATE;
    char *name = pgtk_key_name(key);
    const char *wanted = strcmp(name, " ") == 0 ? "Space" : name;
    GtkWindow *window = g_weak_ref_get(&target->host);
    GtkWidget *widget = window ? gtk_window_get_focus(window) : NULL;
    if (window)
        g_object_unref(window);
    for (; widget; widget = gtk_widget_get_parent(widget)) {
        const char *keys = g_hash_table_lookup(target->self->key_captures, widget);
        if (keys && keys_list(keys, wanted)) {
            push_key(target->self, target->window, true, name, modifiers);
            g_free(name);
            return GDK_EVENT_STOP;
        }
    }
    g_free(name);
    return GDK_EVENT_PROPAGATE;
}

static gboolean key_pressed(GtkEventControllerKey *controller, guint key, guint code, GdkModifierType state,
                            gpointer data)
{
    KeyTarget *target = data;
    char *name = pgtk_key_name(key);
    push_key(target->self, target->window, true, name, modifiers_of(state));
    g_free(name);
    return GDK_EVENT_PROPAGATE;
}

static void key_released(GtkEventControllerKey *controller, guint key, guint code, GdkModifierType state,
                         gpointer data)
{
    KeyTarget *target = data;
    char *name = pgtk_key_name(key);
    push_key(target->self, target->window, false, name, modifiers_of(state));
    g_free(name);
}

static KeyTarget *key_target(PgtkBackend *self, pam_desktop_window_id window, GtkWindow *native)
{
    KeyTarget *target = g_new0(KeyTarget, 1);
    target->self = self;
    target->window = window;
    g_weak_ref_init(&target->host, native);
    return target;
}

/* Keys nobody consumed (bubble phase), as W3C `key` values. */
static void install_key_events(PgtkBackend *self, pam_desktop_window_id window, GtkWindow *native)
{
    GtkEventController *capture = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(capture, GTK_PHASE_CAPTURE);
    g_signal_connect_data(capture, "key-pressed", G_CALLBACK(capture_key), key_target(self, window, native),
                          key_target_free, 0);
    gtk_widget_add_controller(GTK_WIDGET(native), capture);
    GtkEventController *controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(controller, GTK_PHASE_BUBBLE);
    g_signal_connect_data(controller, "key-pressed", G_CALLBACK(key_pressed), key_target(self, window, native),
                          key_target_free, 0);
    g_signal_connect_data(controller, "key-released", G_CALLBACK(key_released), key_target(self, window, native),
                          key_target_free, 0);
    gtk_widget_add_controller(GTK_WIDGET(native), controller);
}

/* The window host holds the root view and, above it, the overlays. */
static void arrange_window(PgtkBackend *self, WindowEntry *entry)
{
    GPtrArray *wanted = g_ptr_array_new();
    if (entry->has_root) {
        ViewEntry *view = view_of(self, entry->root);
        if (view)
            g_ptr_array_add(wanted, view->widget);
    }
    for (guint i = 0; i < entry->overlays->len; i++) {
        ViewEntry *view = view_of(self, g_array_index(entry->overlays, pam_desktop_node_id, i));
        if (view)
            g_ptr_array_add(wanted, view->widget);
    }
    GtkWidget *host = GTK_WIDGET(entry->host);
    /* Detach whatever is no longer presented in this window. */
    GtkWidget *child = gtk_widget_get_first_child(host);
    while (child) {
        GtkWidget *current = child;
        child = gtk_widget_get_next_sibling(current);
        bool kept = false;
        for (guint i = 0; i < wanted->len && !kept; i++)
            kept = wanted->pdata[i] == current;
        if (!kept)
            gtk_widget_unparent(current);
    }
    GtkWidget *previous = NULL;
    for (guint i = 0; i < wanted->len; i++) {
        GtkWidget *widget = wanted->pdata[i];
        bool owned = gtk_widget_get_parent(widget) == host;
        if (!owned) {
            if (gtk_widget_get_parent(widget))
                gtk_widget_unparent(widget);
            gtk_widget_insert_after(widget, host, previous);
        } else if (gtk_widget_get_prev_sibling(widget) != previous) {
            gtk_widget_insert_after(widget, host, previous);
        }
        previous = widget;
    }
    g_ptr_array_unref(wanted);
    gtk_widget_queue_allocate(host);
}

/* ---- pointer ------------------------------------------------------------------ */

typedef struct {
    PgtkBackend *self;
    pam_desktop_window_id window;
    GWeakRef host;
    /* Time, position, button and count of the last press. */
    uint32_t time;
    pam_desktop_point place;
    pam_desktop_pointer_button button;
    uint8_t count;
} Pointer;

static void pointer_free(gpointer data, GClosure *closure)
{
    Pointer *pointer = data;
    g_weak_ref_clear(&pointer->host);
    g_free(pointer);
}

static gboolean pointer_event(GtkEventControllerLegacy *controller, GdkEvent *event, gpointer data)
{
    Pointer *pointer = data;
    PgtkBackend *self = pointer->self;
    PamView *host = g_weak_ref_get(&pointer->host);
    if (!host)
        return GDK_EVENT_PROPAGATE;
    g_object_unref(host); /* the controller's widget keeps it alive */
    pam_desktop_pointer_phase phase;
    GdkEventType type = gdk_event_get_event_type(event);
    switch (type) {
    case GDK_BUTTON_PRESS: phase = PAM_DESKTOP_POINTER_DOWN; break;
    case GDK_BUTTON_RELEASE: phase = PAM_DESKTOP_POINTER_UP; break;
    case GDK_MOTION_NOTIFY: phase = PAM_DESKTOP_POINTER_MOVE; break;
    case GDK_LEAVE_NOTIFY: phase = PAM_DESKTOP_POINTER_LEAVE; break;
    case GDK_TOUCH_CANCEL: phase = PAM_DESKTOP_POINTER_CANCEL; break;
    default: return GDK_EVENT_PROPAGATE;
    }
    double event_x, event_y;
    bool has_position = gdk_event_get_position(event, &event_x, &event_y);
    pam_desktop_point position = {0, 0};
    bool found = false;
    if (has_position) {
        GtkNative *native = gtk_widget_get_native(GTK_WIDGET(host));
        if (native) {
            double offset_x, offset_y;
            gtk_native_get_surface_transform(native, &offset_x, &offset_y);
            graphene_point_t point = GRAPHENE_POINT_INIT((float)(event_x - offset_x), (float)(event_y - offset_y));
            graphene_point_t converted;
            if (gtk_widget_compute_point(GTK_WIDGET(native), GTK_WIDGET(host), &point, &converted)) {
                position = (pam_desktop_point){converted.x, converted.y};
                found = true;
            }
        }
    }
    if (!found && phase != PAM_DESKTOP_POINTER_LEAVE)
        return GDK_EVENT_PROPAGATE;
    bool is_button = type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE;
    guint number = is_button ? gdk_button_event_get_button(event) : 0;
    pam_desktop_pointer_button button = PAM_DESKTOP_POINTER_PRIMARY;
    if (is_button) {
        if (number == 2) {
            button = PAM_DESKTOP_POINTER_MIDDLE;
        } else if (number == 3) {
            button = PAM_DESKTOP_POINTER_SECONDARY;
        } else if (number == 8) {
            /* The "back" side button of a mouse. */
            if (phase == PAM_DESKTOP_POINTER_UP) {
                pam_desktop_backend_event back = {.kind = PAM_DESKTOP_EVENT_BACK_REQUESTED};
                back.u.back_requested.window = pointer->window;
                pam_desktop_event_queue_push(self->events, &back);
            }
            return GDK_EVENT_PROPAGATE;
        } else if (number > 3) {
            return GDK_EVENT_PROPAGATE;
        }
    }
    GdkDevice *device = gdk_event_get_device(event);
    if (phase == PAM_DESKTOP_POINTER_DOWN && device && has_position && is_button) {
        g_clear_object(&self->last_press.device);
        self->last_press = (Press){true, g_object_ref(device), (int)number, event_x, event_y, gdk_event_get_time(event)};
    }
    GdkModifierType state = gdk_event_get_modifier_state(event);
    uint32_t time = gdk_event_get_time(event);
    uint8_t click_count = 1;
    if (phase == PAM_DESKTOP_POINTER_DOWN) {
        GtkSettings *settings = gtk_settings_get_default();
        int interval = 400, distance = 5;
        if (settings) {
            g_object_get(settings, "gtk-double-click-time", &interval, "gtk-double-click-distance", &distance, NULL);
            interval = MAX(interval, 0);
            distance = MAX(distance, 0);
        }
        bool repeated = pointer->count > 0 && pointer->button == button && time - pointer->time <= (uint32_t)interval &&
                        fabsf(position.x - pointer->place.x) <= (float)distance &&
                        fabsf(position.y - pointer->place.y) <= (float)distance;
        uint8_t count = repeated ? (pointer->count == 255 ? 255 : pointer->count + 1) : 1;
        pointer->time = time;
        pointer->place = position;
        pointer->button = button;
        pointer->count = count;
        click_count = count;
    } else if (phase == PAM_DESKTOP_POINTER_UP) {
        click_count = MAX(pointer->count, 1);
    }
    pam_desktop_backend_event pushed = {.kind = PAM_DESKTOP_EVENT_POINTER};
    pushed.u.pointer = (pam_desktop_pointer_event){pointer->window, phase,      position, button, modifiers_of(state),
                                                   click_count,     (uint64_t)time};
    pam_desktop_event_queue_push(self->events, &pushed);
    return GDK_EVENT_PROPAGATE;
}

static void install_pointer_events(PgtkBackend *self, pam_desktop_window_id window, PamView *host)
{
    GtkEventController *controller = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(controller, GTK_PHASE_CAPTURE);
    Pointer *pointer = g_new0(Pointer, 1);
    pointer->self = self;
    pointer->window = window;
    g_weak_ref_init(&pointer->host, host);
    g_signal_connect_data(controller, "event", G_CALLBACK(pointer_event), pointer, pointer_free, 0);
    gtk_widget_add_controller(GTK_WIDGET(host), controller);
}

/* ---- windows ------------------------------------------------------------------ */

static void profile_paint(GdkFrameClock *clock, gpointer data)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    uint64_t millis = ((uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u) % 100000u;
    char *report = pgtk_prof_report();
    if (report) {
        fprintf(stderr, "[pam-desktop profile] @%" G_GUINT64_FORMAT " paint after %s\n", millis, report);
        g_free(report);
    }
}

static void timeline(const char *format, ...) G_GNUC_PRINTF(1, 2);

static void timeline_phase(GdkFrameClock *clock, gpointer phase) { timeline("frame %s", (const char *)phase); }

static void timeline_realize(GtkWidget *window, gpointer data)
{
    timeline("window realized");
    GdkFrameClock *clock = gtk_widget_get_frame_clock(window);
    if (!clock)
        return;
    static const char *const phases[] = {"before-paint", "update", "layout", "paint", "after-paint"};
    for (size_t i = 0; i < G_N_ELEMENTS(phases); i++)
        g_signal_connect(clock, phases[i], G_CALLBACK(timeline_phase), (gpointer)phases[i]);
    g_signal_connect_after(clock, "layout", G_CALLBACK(timeline_phase), (gpointer) "layout done");
    g_signal_connect_after(clock, "paint", G_CALLBACK(timeline_phase), (gpointer) "paint done");
}

static void profile_realize(GtkWidget *window, gpointer data)
{
    GdkFrameClock *clock = gtk_widget_get_frame_clock(window);
    if (clock)
        g_signal_connect_after(clock, "after-paint", G_CALLBACK(profile_paint), NULL);
}

typedef struct {
    PgtkBackend *self;
    pam_desktop_window_id window;
    SizeCell *size;
    GWeakRef host;
} Resize;

static void resize_free(void *data)
{
    Resize *resize = data;
    size_cell_unref(resize->size);
    g_weak_ref_clear(&resize->host);
    g_free(resize);
}

static void host_resized(void *data, float width, float height)
{
    Resize *resize = data;
    pam_desktop_size next = {width, height};
    if (resize->size->value.width == next.width && resize->size->value.height == next.height)
        return;
    resize->size->value = next;
    GtkWidget *host = g_weak_ref_get(&resize->host);
    float scale = host ? (float)gtk_widget_get_scale_factor(host) : 1.0f;
    if (host)
        g_object_unref(host);
    /* Allocation runs inside GTK's layout pass: apply the new viewport right
       after it instead of re-entering layout. */
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_RESIZED};
    event.u.window_resized.window = resize->window;
    event.u.window_resized.size = next;
    event.u.window_resized.scale = scale;
    pgtk_push_later(resize->self->events, &event, G_PRIORITY_HIGH);
}

typedef struct {
    PgtkBackend *self;
    pam_desktop_window_id window;
    SizeCell *size;
} WindowSignals;

static void window_signals_free(gpointer data, GClosure *closure)
{
    WindowSignals *signals = data;
    size_cell_unref(signals->size);
    g_free(signals);
}

static gboolean close_request(GtkWindow *window, gpointer data)
{
    WindowSignals *signals = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED};
    event.u.window_close_requested.window = signals->window;
    pam_desktop_event_queue_push(signals->self->events, &event);
    return GDK_EVENT_STOP;
}

static void active_changed(GObject *object, GParamSpec *pspec, gpointer data)
{
    WindowSignals *signals = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED};
    event.u.window_focus_changed.window = signals->window;
    event.u.window_focus_changed.focused = gtk_window_is_active(GTK_WINDOW(object));
    pam_desktop_event_queue_push(signals->self->events, &event);
}

static void scale_changed(GObject *object, GParamSpec *pspec, gpointer data)
{
    WindowSignals *signals = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_RESIZED};
    event.u.window_resized.window = signals->window;
    event.u.window_resized.size = signals->size->value;
    event.u.window_resized.scale = (float)gtk_widget_get_scale_factor(GTK_WIDGET(object));
    pam_desktop_event_queue_push(signals->self->events, &event);
}

static WindowSignals *window_signals(PgtkBackend *self, pam_desktop_window_id window, SizeCell *size)
{
    WindowSignals *signals = g_new0(WindowSignals, 1);
    signals->self = self;
    signals->window = window;
    signals->size = size_cell_ref(size);
    return signals;
}

static void open_window(void *data, pam_desktop_window_id window, const pam_desktop_window_config *config)
{
    PgtkBackend *self = data;
    WindowEntry *existing = window_of(self, window);
    if (existing) {
        gtk_window_set_title(existing->window, config->title.ptr);
        gtk_window_set_resizable(existing->window, config->resizable);
        gtk_window_set_modal(existing->window, config->modal);
        /* A new size from the application resizes a secondary window. */
        if (window != PAM_DESKTOP_MAIN_WINDOW && (existing->size->value.width != config->size.width ||
                                                  existing->size->value.height != config->size.height))
            gtk_window_set_default_size(existing->window, pgtk_f32_to_i32(roundf(config->size.width)),
                                        pgtk_f32_to_i32(roundf(config->size.height)));
        return;
    }
    GtkWindow *native = GTK_WINDOW(gtk_application_window_new(self->application));
    g_object_ref(native);
    gtk_window_set_title(native, config->title.ptr);
    gtk_window_set_default_size(native, pgtk_f32_to_i32(roundf(config->size.width)),
                                pgtk_f32_to_i32(roundf(config->size.height)));
    gtk_window_set_resizable(native, config->resizable);
    gtk_window_set_decorated(native, config->decorated);
    /* The menu bar belongs to the main window. */
    gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(native), window == PAM_DESKTOP_MAIN_WINDOW);
    WindowEntry *parent = config->has_parent ? window_of(self, config->parent) : NULL;
    if (parent) {
        gtk_window_set_transient_for(native, parent->window);
        gtk_window_set_destroy_with_parent(native, TRUE);
        gtk_window_set_modal(native, config->modal);
    }
    if (config->has_min_size)
        gtk_widget_set_size_request(GTK_WIDGET(native), pgtk_f32_to_i32(roundf(config->min_size.width)),
                                    pgtk_f32_to_i32(roundf(config->min_size.height)));
    PamView *host = g_object_ref_sink(pam_view_new());
    const char *profile = g_getenv("PAM_DESKTOP_PROFILE");
    if (profile && strcmp(profile, "1") == 0)
        g_signal_connect(native, "realize", G_CALLBACK(profile_realize), NULL);
    if (g_strcmp0(g_getenv("PAM_DESKTOP_TIMELINE"), "1") == 0)
        g_signal_connect(native, "realize", G_CALLBACK(timeline_realize), NULL);
    SizeCell *size = size_cell_new(config->size);
    Resize *resize = g_new0(Resize, 1);
    resize->self = self;
    resize->window = window;
    resize->size = size_cell_ref(size);
    g_weak_ref_init(&resize->host, host);
    pam_view_set_on_resize(host, host_resized, resize, resize_free);
    gtk_window_set_child(native, GTK_WIDGET(host));
    install_pointer_events(self, window, host);
    install_gesture_events(self, window, host);
    install_key_events(self, window, native);
    pgtk_trim_watch(GTK_WIDGET(native));
    pgtk_accept_file_drops(host, window, self->events);
    pgtk_accept_text_drops(host, window, self->events);
    pgtk_watch_window_state(native, window, self->events);
    g_signal_connect_data(native, "close-request", G_CALLBACK(close_request), window_signals(self, window, size),
                          window_signals_free, 0);
    g_signal_connect_data(native, "notify::is-active", G_CALLBACK(active_changed), window_signals(self, window, size),
                          window_signals_free, 0);
    g_signal_connect_data(native, "notify::scale-factor", G_CALLBACK(scale_changed),
                          window_signals(self, window, size), window_signals_free, 0);
    if (!self->measure_layout) {
        self->measure_layout = gtk_widget_create_pango_layout(GTK_WIDGET(host), NULL);
        pgtk_text_use_subpixel_positions(self->measure_layout);
    }
    WindowEntry *entry = g_new0(WindowEntry, 1);
    entry->id = window;
    entry->window = native;
    entry->host = host;
    entry->size = size;
    entry->overlays = g_array_new(FALSE, FALSE, sizeof(pam_desktop_node_id));
    g_ptr_array_add(self->windows, entry);
}

static void close_window(void *data, pam_desktop_window_id window)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (!entry)
        return;
    g_ptr_array_remove(self->windows, entry);
    gtk_window_destroy(entry->window);
    window_entry_free(entry);
}

static void window_metrics(void *data, pam_desktop_window_id window, pam_desktop_window_metrics *out)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (!entry) {
        *out = (pam_desktop_window_metrics){{960.0f, 640.0f}, 1.0f, 1.0f, false, 60.0f, false};
        return;
    }
    float refresh_rate = 60.0f;
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(entry->window));
    if (surface) {
        GdkMonitor *monitor =
            gdk_display_get_monitor_at_surface(gtk_widget_get_display(GTK_WIDGET(entry->window)), surface);
        if (monitor) {
            float rate = (float)gdk_monitor_get_refresh_rate(monitor) / 1000.0f;
            if (rate > 1.0f)
                refresh_rate = rate;
        }
    }
    *out = (pam_desktop_window_metrics){entry->size->value,
                                        (float)gtk_widget_get_scale_factor(GTK_WIDGET(entry->window)),
                                        pgtk_font_scale(),
                                        pgtk_prefers_dark(self->forced_appearance),
                                        refresh_rate,
                                        pgtk_reduced_motion()};
}

static void set_window_root(void *data, pam_desktop_window_id window, bool has_root, pam_desktop_node_id root)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (!entry)
        return;
    entry->has_root = has_root;
    entry->root = root;
    arrange_window(self, entry);
    if (has_root && !entry->presented) {
        entry->presented = true;
        gtk_window_present(entry->window);
    }
}

static void set_window_overlays(void *data, pam_desktop_window_id window, const pam_desktop_node_id *overlays,
                                size_t count)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (!entry)
        return;
    g_array_set_size(entry->overlays, 0);
    if (count)
        g_array_append_vals(entry->overlays, overlays, (guint)count);
    arrange_window(self, entry);
    /* A boot failure can produce host chrome before any application root. */
    if (count > 0 && !entry->presented) {
        entry->presented = true;
        gtk_window_present(entry->window);
    }
}

/* ---- views --------------------------------------------------------------------- */

typedef struct {
    PgtkBackend *self;
    pam_desktop_node_id id;
} NodeTarget;

static NodeTarget *node_target(PgtkBackend *self, pam_desktop_node_id id)
{
    NodeTarget *target = g_new0(NodeTarget, 1);
    target->self = self;
    target->id = id;
    return target;
}

static void node_target_free(gpointer data, GClosure *closure) { g_free(data); }

static void push_focus(NodeTarget *target, bool focused)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FOCUS_CHANGED};
    event.u.focus_changed.id = target->id;
    event.u.focus_changed.focused = focused;
    pam_desktop_event_queue_push(target->self->events, &event);
}

static void input_focus_enter(GtkEventControllerFocus *focus, gpointer data) { push_focus(data, true); }
static void input_focus_leave(GtkEventControllerFocus *focus, gpointer data) { push_focus(data, false); }

static void focus_changed(GObject *object, GParamSpec *pspec, gpointer data)
{
    push_focus(data, gtk_event_controller_focus_is_focus(GTK_EVENT_CONTROLLER_FOCUS(object)));
}

typedef struct {
    PendingScroll *pending;
    GWeakRef scrolled;
} PendingApply;

static void pending_apply_free(gpointer data)
{
    PendingApply *apply = data;
    pending_unref(apply->pending);
    g_weak_ref_clear(&apply->scrolled);
    g_free(apply);
}

static double reach(GtkAdjustment *adjustment)
{
    return fmax(gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment), 0.0);
}

static void apply_pending(gpointer data)
{
    PendingApply *apply = data;
    GtkScrolledWindow *scrolled = g_weak_ref_get(&apply->scrolled);
    if (!apply->pending->has || !scrolled) {
        if (scrolled)
            g_object_unref(scrolled);
        return;
    }
    pam_desktop_point target = apply->pending->point;
    GtkAdjustment *horizontal = gtk_scrolled_window_get_hadjustment(scrolled);
    GtkAdjustment *vertical = gtk_scrolled_window_get_vadjustment(scrolled);
    if ((double)target.x <= reach(horizontal) + 0.5 && (double)target.y <= reach(vertical) + 0.5) {
        apply->pending->has = false;
        gtk_adjustment_set_value(horizontal, (double)target.x);
        gtk_adjustment_set_value(vertical, (double)target.y);
    }
    g_object_unref(scrolled);
}

typedef struct {
    PendingScroll *pending;
    GWeakRef scrolled;
} AdjustmentWatch;

static void adjustment_watch_free(gpointer data, GClosure *closure)
{
    AdjustmentWatch *watch = data;
    pending_unref(watch->pending);
    g_weak_ref_clear(&watch->scrolled);
    g_free(watch);
}

/* An offset beyond what is laid out lands when the content grows. */
static void adjustment_changed(GtkAdjustment *adjustment, gpointer data)
{
    AdjustmentWatch *watch = data;
    if (!watch->pending->has)
        return;
    /* GTK is still configuring the adjustment here and would overwrite a
       value set now: apply it right after. */
    PendingApply *apply = g_new0(PendingApply, 1);
    apply->pending = pending_ref(watch->pending);
    GObject *scrolled = g_weak_ref_get(&watch->scrolled);
    g_weak_ref_init(&apply->scrolled, scrolled);
    if (scrolled)
        g_object_unref(scrolled);
    pgtk_idle_once_full(G_PRIORITY_HIGH, apply_pending, apply, pending_apply_free);
}

typedef struct {
    PgtkBackend *self;
    pam_desktop_node_id id;
    GWeakRef scrolled;
} ScrollReport;

static void scroll_report_free(gpointer data, GClosure *closure)
{
    ScrollReport *report = data;
    g_weak_ref_clear(&report->scrolled);
    g_free(report);
}

static void scroll_value_changed(GtkAdjustment *adjustment, gpointer data)
{
    ScrollReport *report = data;
    GtkScrolledWindow *scrolled = g_weak_ref_get(&report->scrolled);
    if (!scrolled)
        return;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_SCROLL_CHANGED};
    event.u.scroll_changed.id = report->id;
    event.u.scroll_changed.offset =
        (pam_desktop_point){(float)gtk_adjustment_get_value(gtk_scrolled_window_get_hadjustment(scrolled)),
                            (float)gtk_adjustment_get_value(gtk_scrolled_window_get_vadjustment(scrolled))};
    g_object_unref(scrolled);
    pam_desktop_event_queue_push(report->self->events, &event);
}

static void create_view(void *data, pam_desktop_node_id id, pam_desktop_view_class view_class)
{
    PgtkBackend *self = data;
    PGTK_SPAN("create_view");
    PamView *container = g_object_ref_sink(pam_view_new());
    GtkEventController *focus = gtk_event_controller_focus_new();
    if (view_class == PAM_DESKTOP_VIEW_INPUT || view_class == PAM_DESKTOP_VIEW_TEXT_AREA) {
        /* Text focus belongs to GTK's inner editor, represented by this input node. */
        g_signal_connect_data(focus, "enter", G_CALLBACK(input_focus_enter), node_target(self, id), node_target_free,
                              0);
        g_signal_connect_data(focus, "leave", G_CALLBACK(input_focus_leave), node_target(self, id), node_target_free,
                              0);
    } else {
        /* `enter` includes descendants: reporting every ancestor steals the
           focused node from pressables and sends keys to unrelated controls. */
        g_signal_connect_data(focus, "notify::is-focus", G_CALLBACK(focus_changed), node_target(self, id),
                              node_target_free, 0);
    }
    gtk_widget_add_controller(GTK_WIDGET(container), focus);
    PendingScroll *pending = g_new0(PendingScroll, 1);
    pending->refs = 1;
    GtkWidget *widget;
    if (view_class == PAM_DESKTOP_VIEW_SCROLL) {
        GtkWidget *scrolled = gtk_scrolled_window_new();
        GtkAdjustment *adjustments[2] = {gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrolled)),
                                         gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrolled))};
        for (int i = 0; i < 2; i++) {
            AdjustmentWatch *watch = g_new0(AdjustmentWatch, 1);
            watch->pending = pending_ref(pending);
            g_weak_ref_init(&watch->scrolled, scrolled);
            g_signal_connect_data(adjustments[i], "changed", G_CALLBACK(adjustment_changed), watch,
                                  adjustment_watch_free, 0);
        }
        /* The engine sizes the viewport; content never dictates it. */
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_EXTERNAL, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scrolled), FALSE);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), FALSE);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(container));
        pam_view_cache_rows(container, GTK_SCROLLED_WINDOW(scrolled));
        for (int i = 0; i < 2; i++) {
            ScrollReport *report = g_new0(ScrollReport, 1);
            report->self = self;
            report->id = id;
            g_weak_ref_init(&report->scrolled, scrolled);
            g_signal_connect_data(i == 0 ? gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scrolled))
                                         : gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scrolled)),
                                  "value-changed", G_CALLBACK(scroll_value_changed), report, scroll_report_free, 0);
        }
        widget = g_object_ref_sink(scrolled);
    } else {
        widget = g_object_ref(GTK_WIDGET(container));
    }
    ViewEntry *entry = g_new0(ViewEntry, 1);
    entry->target_self = true;
    entry->target_children = true;
    entry->widget = widget;
    entry->container = container;
    entry->view_class = view_class;
    entry->pending_scroll = pending;
    entry->announced = g_strdup("");
    if (view_class == PAM_DESKTOP_VIEW_INPUT)
        entry->input = pgtk_input_host_new(id, false, container, self->events);
    else if (view_class == PAM_DESKTOP_VIEW_TEXT_AREA)
        entry->input = pgtk_input_host_new(id, true, container, self->events);
    if (view_class == PAM_DESKTOP_VIEW_MEDIA)
        entry->media = pgtk_media_new(id, container, self->events);
    if (view_class == PAM_DESKTOP_VIEW_WEB_VIEW)
        entry->web = pgtk_web_new(id, container, self->events);
    g_hash_table_insert(self->views, g_memdup2(&id, sizeof id), entry);
}

static void destroy_view(void *data, pam_desktop_node_id id)
{
    PgtkBackend *self = data;
    PGTK_SPAN("destroy_view");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    g_hash_table_remove(self->key_captures, entry->container);
    if (entry->input)
        pgtk_input_host_destroy(entry->input);
    if (entry->media) {
        pgtk_media_destroy(entry->media);
        entry->media = NULL;
    }
    if (entry->web) {
        pgtk_web_destroy(entry->web);
        entry->web = NULL;
    }
    if (gtk_widget_get_parent(entry->widget))
        gtk_widget_unparent(entry->widget);
    pgtk_forget_layout(entry->widget);
    g_hash_table_remove(self->views, &id);
}

static void set_children(void *data, pam_desktop_node_id parent, const pam_desktop_node_id *children, size_t count)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_children");
    ViewEntry *parent_entry = view_of(self, parent);
    if (!parent_entry)
        return;
    GtkWidget *container = GTK_WIDGET(parent_entry->container);
    bool target_children = parent_entry->target_children;
    GtkWidget *previous = NULL;
    for (size_t i = 0; i < count; i++) {
        ViewEntry *entry = view_of(self, children[i]);
        if (!entry)
            continue;
        entry->parent = parent;
        gtk_widget_set_can_target(entry->widget,
                                  target_children && (entry->target_self || entry->target_children));
        GtkWidget *widget = entry->widget;
        bool owned = gtk_widget_get_parent(widget) == container;
        if (owned) {
            if (gtk_widget_get_prev_sibling(widget) != previous)
                gtk_widget_insert_after(widget, container, previous);
        } else {
            if (gtk_widget_get_parent(widget))
                gtk_widget_unparent(widget);
            gtk_widget_insert_after(widget, container, previous);
        }
        previous = widget;
    }
    gtk_widget_queue_allocate(container);
}

static void set_frame(void *data, pam_desktop_node_id id, pam_desktop_rect frame)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_frame");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    pgtk_layout_entry(entry->widget)->frame = frame;
    pam_desktop_size size = {frame.width, frame.height};
    if (entry->view_class != PAM_DESKTOP_VIEW_SCROLL)
        pam_view_set_size(entry->container, size);
    if (entry->input)
        pgtk_input_host_layout(entry->input, size, entry->container);
    GtkWidget *parent = gtk_widget_get_parent(entry->widget);
    if (parent)
        gtk_widget_queue_allocate(parent);
}

static void set_pointer_events(void *data, pam_desktop_node_id id, bool target_self, bool target_children)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_pointer_events");
    ViewEntry *entry = view_of(self, id);
    ViewEntry *parent = entry ? view_of(self, entry->parent) : NULL;
    bool parent_allows = !parent || parent->target_children;
    if (!entry)
        return;
    entry->target_self = target_self;
    entry->target_children = target_children;
    pgtk_layout_entry(entry->widget)->pointer_targetable = target_self || target_children;
    gtk_widget_set_can_target(entry->widget, parent_allows && (target_self || target_children));
    pam_view_state(entry->container)->pointer_passthrough = !target_self;
    /* Internal native input widgets also obey box-only/none. PAM children
       retain their own policy when re-enabled by a changed parent policy. */
    GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(entry->container));
    while (child) {
        GtkWidget *widget = child;
        child = gtk_widget_get_next_sibling(widget);
        PgtkChildLayout layout;
        bool own_allows = !pgtk_layout_of(widget, &layout) || layout.pointer_targetable;
        gtk_widget_set_can_target(widget, target_children && own_allows);
    }
}

static void set_decoration(void *data, pam_desktop_node_id id, const pam_desktop_decoration *decoration)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_decoration");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    pam_view_set_decoration(entry->container, decoration);
    if (GTK_IS_SCROLLED_WINDOW(entry->widget))
        pgtk_style_gutter(GTK_SCROLLED_WINDOW(entry->widget), decoration);
}

/* The widget opacity for a layer: CSS hit-testing ignores opacity, GTK
   picking skips widgets whose 8-bit alpha is 0, so 0 becomes the lowest
   alpha step. */
float pgtk_pickable_opacity(float opacity)
{
    if (opacity * 255.0f < 1.0f)
        return 1.0f / 255.0f;
    return fminf(opacity, 1.0f);
}

static void set_layer(void *data, pam_desktop_node_id id, const pam_desktop_layer_state *layer)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_layer");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    gtk_widget_set_opacity(entry->widget, (double)pgtk_pickable_opacity(layer->opacity));
    gtk_widget_set_visible(entry->widget, layer->visible);
    pgtk_layout_entry(entry->widget)->transform = layer->transform;
    GtkWidget *parent = gtk_widget_get_parent(entry->widget);
    if (parent)
        gtk_widget_queue_allocate(parent);
}

static void set_text_geometry(void *data, pam_desktop_node_id id, pam_desktop_text_geometry geometry)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_text_geometry");
    ViewEntry *entry = view_of(self, id);
    if (entry)
        pam_view_set_text_geometry(entry->container, geometry);
}

static void set_text(void *data, pam_desktop_node_id id, const pam_desktop_text_content *text)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_text");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    pam_view_set_text(entry->container, text);
    /* The text is the accessible name unless a label was given. */
    g_free(entry->plain_text);
    entry->plain_text = NULL;
    if (text) {
        GString *plain = g_string_new(NULL);
        for (size_t i = 0; i < text->block.run_count; i++)
            g_string_append_len(plain, text->block.runs[i].text.ptr, (gssize)text->block.runs[i].text.len);
        entry->plain_text = g_string_free(plain, FALSE);
    }
    pgtk_accessibility_apply(GTK_WIDGET(entry->container), entry->has_accessibility ? &entry->accessibility : NULL,
                             entry->plain_text, &entry->announced, false);
}

static void set_accessibility(void *data, pam_desktop_node_id id, const pam_desktop_accessibility *accessibility)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_accessibility");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    if (entry->has_accessibility)
        accessibility_clear(&entry->accessibility);
    entry->has_accessibility = accessibility != NULL;
    if (accessibility)
        accessibility_copy(&entry->accessibility, accessibility);
    /* Native text controls describe themselves; only the name and state are added. */
    GtkWidget *target = entry->input ? pgtk_input_host_focus_target(entry->input) : GTK_WIDGET(entry->container);
    pgtk_accessibility_apply(target, accessibility, entry->plain_text, &entry->announced, entry->input != NULL);
}

static void set_focusable(void *data, pam_desktop_node_id id, bool focusable)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_focusable");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    gtk_widget_set_focusable(GTK_WIDGET(entry->container), focusable);
    if (focusable)
        gtk_widget_add_css_class(GTK_WIDGET(entry->container), "pam-focusable");
    else
        gtk_widget_remove_css_class(GTK_WIDGET(entry->container), "pam-focusable");
}

static void text_committed(GtkIMContext *im, const char *text, gpointer data)
{
    NodeTarget *target = data;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_TEXT_COMMITTED};
    event.u.text_committed.id = target->id;
    event.u.text_committed.text = pgtk_str_from(text);
    pam_desktop_event_queue_push(target->self->events, &event);
}

static void im_focus_in(GtkEventControllerFocus *focus, gpointer data) { gtk_im_context_focus_in(data); }
static void im_focus_out(GtkEventControllerFocus *focus, gpointer data) { gtk_im_context_focus_out(data); }

static void unref_closure(gpointer data, GClosure *closure) { g_object_unref(data); }

static void set_text_input(void *data, pam_desktop_node_id id, bool enabled)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (!entry || !enabled || entry->text_input)
        return;
    /* Keys reach the input method first while the view has focus. */
    GtkIMContext *im = gtk_im_multicontext_new();
    gtk_im_context_set_client_widget(im, GTK_WIDGET(entry->container));
    g_signal_connect_data(im, "commit", G_CALLBACK(text_committed), node_target(self, id), node_target_free, 0);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_key_set_im_context(GTK_EVENT_CONTROLLER_KEY(keys), im);
    gtk_widget_add_controller(GTK_WIDGET(entry->container), keys);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect_data(focus, "enter", G_CALLBACK(im_focus_in), g_object_ref(im), unref_closure, 0);
    g_signal_connect_data(focus, "leave", G_CALLBACK(im_focus_out), g_object_ref(im), unref_closure, 0);
    gtk_widget_add_controller(GTK_WIDGET(entry->container), focus);
    entry->text_input = im;
}

static void set_key_capture(void *data, pam_desktop_node_id id, pam_desktop_str keys)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_key_capture");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    if (keys.len == 0)
        g_hash_table_remove(self->key_captures, entry->container);
    else
        g_hash_table_insert(self->key_captures, entry->container, g_strndup(keys.ptr, keys.len));
}

static void focus(void *data, bool has_id, pam_desktop_node_id id)
{
    PgtkBackend *self = data;
    ViewEntry *entry = has_id ? view_of(self, id) : NULL;
    if (entry) {
        if (entry->input)
            gtk_widget_grab_focus(pgtk_input_host_focus_target(entry->input));
        else
            gtk_widget_grab_focus(GTK_WIDGET(entry->container));
        return;
    }
    for (guint i = 0; i < self->windows->len; i++)
        gtk_window_set_focus(((WindowEntry *)self->windows->pdata[i])->window, NULL);
}

static void set_input_config(void *data, pam_desktop_node_id id, const pam_desktop_input_config *config)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_input_config");
    ViewEntry *entry = view_of(self, id);
    if (entry && entry->input)
        pgtk_input_host_configure(entry->input, config, entry->container);
}

static void set_input_text(void *data, pam_desktop_node_id id, pam_desktop_str text, bool has_selection,
                           uint32_t start, uint32_t end)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_input_text");
    ViewEntry *entry = view_of(self, id);
    if (entry && entry->input)
        pgtk_input_host_set_text(entry->input, text.ptr, has_selection, start, end);
}

static void set_input_selection(void *data, pam_desktop_node_id id, uint32_t start, uint32_t end)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (entry && entry->input)
        pgtk_input_host_set_selection(entry->input, start, end);
}

/* ---- images --------------------------------------------------------------------- */

/* The largest side a drawing (SVG) is rasterized at, in pixels. */
#define VECTOR_LIMIT 4096

/* The longest side to decode an image at (0: its own). A picture is only
   made smaller, to `limit`; a drawing is rasterized at the size it will be
   shown at, or twice its natural size when that is unknown. `limit` <= 0: none. */
int pgtk_decode_side(int longest, int limit, bool vector)
{
    int wanted;
    if (limit > 0 && vector)
        wanted = MIN(limit, VECTOR_LIMIT);
    else if (limit <= 0 && vector)
        /* i32::saturating_mul(2) */
        wanted = MIN(longest > INT32_MAX / 2 ? INT32_MAX : longest < INT32_MIN / 2 ? INT32_MIN : longest * 2,
                     VECTOR_LIMIT);
    else if (limit > 0 && longest > limit)
        wanted = limit;
    else
        return 0;
    return wanted != longest && longest > 0 ? wanted : 0;
}

typedef struct {
    int limit;
} Prepared;

static void size_prepared(GdkPixbufLoader *loader, int width, int height, gpointer data)
{
    Prepared *prepared = data;
    GdkPixbufFormat *format = gdk_pixbuf_loader_get_format(loader);
    char *name = format ? gdk_pixbuf_format_get_name(format) : NULL;
    bool vector = name && strcmp(name, "svg") == 0;
    g_free(name);
    int longest = MAX(width, height);
    int side = pgtk_decode_side(longest, prepared->limit, vector);
    if (side) {
        double ratio = (double)side / (double)longest;
        gdk_pixbuf_loader_set_size(loader, MAX(pgtk_f64_to_i32(round((double)width * ratio)), 1),
                                   MAX(pgtk_f64_to_i32(round((double)height * ratio)), 1));
    }
}

typedef struct {
    PgtkBackend *self;
    pam_desktop_image_key key;
    pam_desktop_image_source_kind kind;
    pam_desktop_bytes bytes;
    char *path;
    int limit;
    /* The result. */
    char *error;
    int width, height;
    size_t stride;
    bool alpha;
    GBytes *pixels;
} Decode;

static void decode_image(Decode *decode)
{
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    Prepared prepared = {decode->limit};
    g_signal_connect(loader, "size-prepared", G_CALLBACK(size_prepared), &prepared);
    GError *error = NULL;
    bool written;
    if (decode->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
        written = gdk_pixbuf_loader_write(loader, decode->bytes.data, decode->bytes.len, &error);
    } else {
        gchar *contents = NULL;
        gsize length = 0;
        FILE *file = fopen(decode->path, "rb");
        if (!file) {
            int code = errno;
            gdk_pixbuf_loader_close(loader, NULL);
            g_object_unref(loader);
            decode->error = g_strdup_printf("Image file could not be read: %s (os error %d)", g_strerror(code), code);
            return;
        }
        fclose(file);
        if (!g_file_get_contents(decode->path, &contents, &length, &error)) {
            gdk_pixbuf_loader_close(loader, NULL);
            g_object_unref(loader);
            decode->error = g_strdup_printf("Image file could not be read: %s", error->message);
            g_error_free(error);
            return;
        }
        written = gdk_pixbuf_loader_write(loader, (const guchar *)contents, length, &error);
        g_free(contents);
    }
    GError *close_error = NULL;
    bool closed = gdk_pixbuf_loader_close(loader, &close_error);
    if (!written || !closed) {
        GError *first = !written ? error : close_error;
        decode->error = g_strdup(first ? first->message : "Image could not be decoded");
        g_clear_error(&error);
        g_clear_error(&close_error);
        g_object_unref(loader);
        return;
    }
    GdkPixbuf *pixbuf = gdk_pixbuf_loader_get_pixbuf(loader);
    if (!pixbuf) {
        decode->error = g_strdup("Image could not be decoded");
    } else if (gdk_pixbuf_get_bits_per_sample(pixbuf) != 8 || gdk_pixbuf_get_width(pixbuf) <= 0 ||
               gdk_pixbuf_get_height(pixbuf) <= 0) {
        decode->error = g_strdup("Image format is not supported");
    } else {
        decode->width = gdk_pixbuf_get_width(pixbuf);
        decode->height = gdk_pixbuf_get_height(pixbuf);
        int stride = gdk_pixbuf_get_rowstride(pixbuf);
        decode->stride = stride > 0 ? (size_t)stride : 0;
        decode->alpha = gdk_pixbuf_get_has_alpha(pixbuf);
        /* The pixbuf's own pixels, not a copy: one decoded image in memory, not two. */
        decode->pixels = g_bytes_new_with_free_func(gdk_pixbuf_read_pixels(pixbuf), gdk_pixbuf_get_byte_length(pixbuf),
                                                    g_object_unref, g_object_ref(pixbuf));
    }
    g_object_unref(loader);
}

static void push_image_failed(PgtkBackend *self, pam_desktop_image_key key, const char *message)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_IMAGE_FAILED};
    event.u.image_failed.key = key;
    event.u.image_failed.message = pgtk_str_from(message);
    pam_desktop_event_queue_push(self->events, &event);
}

static void decode_free(Decode *decode)
{
    g_free(decode->path);
    g_free(decode->error);
    if (decode->pixels)
        g_bytes_unref(decode->pixels);
    g_free(decode);
}

/* Decoded images reach the UI thread through one queue, and a burst of them
   is applied at once. While decodes are under way (at most IMAGE_HOLD_US,
   120 ms, from the first of the burst) the window's redraws wait, as in the
   Rust host, but the main loop keeps turning: timers, input and the runtime
   run on time, and the wait is a 2 ms timed wait on the queue, not a spin.
   Then everything decoded is applied in one go and drawn in one frame. A
   picture that decodes after the hold is applied on the main window's next
   frame (the frame clock's update phase), with any others that arrived by
   then. Before the window has a frame clock pictures are applied as they
   come. */
static GAsyncQueue *DECODED;

/* `PAM_DESKTOP_TIMELINE=1` (diagnostics): images and frames on stderr, on
   the runtime's profile clock. */
static void timeline(const char *format, ...)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = g_strcmp0(g_getenv("PAM_DESKTOP_TIMELINE"), "1") == 0;
    if (!enabled)
        return;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    unsigned long long millis = ((unsigned long long)now.tv_sec * 1000u + (unsigned long long)now.tv_nsec / 1000000u) %
                                100000u;
    va_list args;
    va_start(args, format);
    char *text = g_strdup_vprintf(format, args);
    va_end(args);
    fprintf(stderr, "[pam-desktop timeline] @%llu %s\n", millis, text);
    g_free(text);
}
static GdkFrameClock *IMAGE_CLOCK;
static bool IMAGE_FRAME_REQUESTED;
/* Decodes started and not applied yet (UI thread). */
static unsigned DECODES_IN_FLIGHT;
/* Redraws wait for a burst of decodes, since HOLD_SINCE. */
static bool HOLDING;
static gint64 HOLD_SINCE;
#define IMAGE_HOLD_US 120000
#define HOLD_WAIT_US 2000

bool pam_desktop_runtime_busy(void);

static void deliver_image(Decode *decode)
{
    PgtkBackend *self = decode->self;
    if (decode->error) {
        push_image_failed(self, decode->key, decode->error);
    } else {
        GdkMemoryFormat format = decode->alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
        GdkTexture *texture = gdk_memory_texture_new(decode->width, decode->height, format, decode->pixels,
                                                     decode->stride);
        g_hash_table_insert(self->textures, g_memdup2(&decode->key, sizeof decode->key), texture);
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_IMAGE_LOADED};
        event.u.image_loaded.key = decode->key;
        event.u.image_loaded.size = (pam_desktop_size){(float)decode->width, (float)decode->height};
        pam_desktop_event_queue_push(self->events, &event);
    }
    decode_free(decode);
    DECODES_IN_FLIGHT--;
}

/* Every result there is; true when there was one. */
static bool deliver_images(void)
{
    int count = 0;
    Decode *decode;
    while ((decode = g_async_queue_try_pop(DECODED))) {
        deliver_image(decode);
        count++;
    }
    if (count)
        timeline("images applied: %d", count);
    return count > 0;
}

static void apply_images(void)
{
    if (deliver_images() && !pam_desktop_runtime_busy())
        pam_desktop_pump();
}

/* Ready at the default priority while it holds, so redraws (lower) wait
   and everything at the default priority or above keeps running. */
static gboolean hold_redraws(gpointer data)
{
    if (DECODES_IN_FLIGHT > (unsigned)g_async_queue_length(DECODED) &&
        g_get_monotonic_time() - HOLD_SINCE < IMAGE_HOLD_US) {
        /* Sleeps until a decode lands or 2 ms pass; nothing is taken. */
        Decode *decode = g_async_queue_timeout_pop(DECODED, HOLD_WAIT_US);
        if (decode)
            g_async_queue_push_front(DECODED, decode);
        return G_SOURCE_CONTINUE;
    }
    HOLDING = false;
    timeline("hold ended");
    apply_images();
    return G_SOURCE_REMOVE;
}

static void images_on_frame(GdkFrameClock *clock, gpointer data)
{
    if (!IMAGE_FRAME_REQUESTED)
        return;
    IMAGE_FRAME_REQUESTED = false;
    if (!HOLDING)
        apply_images();
}

static void image_clock_gone(gpointer data, GObject *clock)
{
    IMAGE_CLOCK = NULL;
    IMAGE_FRAME_REQUESTED = false;
}

static GdkFrameClock *main_frame_clock(PgtkBackend *self)
{
    WindowEntry *entry = window_of(self, PAM_DESKTOP_MAIN_WINDOW);
    if (!entry || !gtk_widget_get_realized(GTK_WIDGET(entry->window)))
        return NULL;
    return gtk_widget_get_frame_clock(GTK_WIDGET(entry->window));
}

static void watch_image_clock(GdkFrameClock *clock)
{
    if (IMAGE_CLOCK) {
        g_signal_handlers_disconnect_by_func(IMAGE_CLOCK, images_on_frame, NULL);
        g_object_weak_unref(G_OBJECT(IMAGE_CLOCK), image_clock_gone, NULL);
    }
    IMAGE_CLOCK = clock;
    IMAGE_FRAME_REQUESTED = false;
    g_signal_connect(clock, "update", G_CALLBACK(images_on_frame), NULL);
    g_object_weak_ref(G_OBJECT(clock), image_clock_gone, NULL);
}

/* UI thread, once per decoded image. */
static gboolean image_arrived(gpointer data)
{
    if (HOLDING)
        return G_SOURCE_REMOVE; /* hold_redraws applies it */
    PgtkBackend *self = data;
    GdkFrameClock *clock = main_frame_clock(self);
    if (!clock) {
        deliver_images();
        return G_SOURCE_REMOVE;
    }
    if (clock != IMAGE_CLOCK)
        watch_image_clock(clock);
    if (!IMAGE_FRAME_REQUESTED) {
        IMAGE_FRAME_REQUESTED = true;
        gdk_frame_clock_request_phase(clock, GDK_FRAME_CLOCK_PHASE_UPDATE);
    }
    return G_SOURCE_REMOVE;
}

static gpointer decode_worker(gpointer data)
{
    Decode *decode = data;
    PgtkBackend *self = decode->self;
    decode_image(decode);
    /* The source bytes are no longer needed. */
    if (decode->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES && decode->bytes.release)
        decode->bytes.release(decode->bytes.owner);
    g_async_queue_push(DECODED, decode);
    timeline("image decoded");
    g_idle_add_full(G_PRIORITY_DEFAULT, image_arrived, self, NULL);
    return NULL;
}

static void load_image(void *data, pam_desktop_image_key key, const pam_desktop_image_source *source,
                       bool has_max_dimension, uint32_t max_dimension)
{
    PgtkBackend *self = data;
    PGTK_SPAN("load_image");
    timeline("image requested");
    Decode *decode = g_new0(Decode, 1);
    decode->self = self;
    decode->key = key;
    decode->kind = source->kind;
    if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES)
        decode->bytes = source->bytes;
    else
        decode->path = g_strndup(source->path.ptr, source->path.len);
    decode->limit = has_max_dimension && max_dimension <= (uint32_t)INT32_MAX ? (int)max_dimension : 0;
    if (!DECODED)
        DECODED = g_async_queue_new();
    /* Decoding runs on a worker thread; only plain pixels cross back to the
       UI thread, where they become a texture without another copy. */
    GThread *thread = g_thread_try_new("pam-image-decode", decode_worker, decode, NULL);
    if (!thread) {
        if (source->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES && source->bytes.release)
            source->bytes.release(source->bytes.owner);
        decode_free(decode);
        push_image_failed(self, key, "image decoder could not start");
        return;
    }
    g_thread_unref(thread);
    DECODES_IN_FLIGHT++;
    if (!HOLDING) {
        HOLDING = true;
        HOLD_SINCE = g_get_monotonic_time();
        g_idle_add_full(G_PRIORITY_DEFAULT, hold_redraws, NULL, NULL);
    }
}

static void release_image(void *data, pam_desktop_image_key key)
{
    PgtkBackend *self = data;
    g_hash_table_remove(self->textures, &key);
}

static void set_image(void *data, pam_desktop_node_id id, const pam_desktop_image_content *image)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_image");
    ViewEntry *entry = view_of(self, id);
    if (!entry)
        return;
    GdkTexture *texture = image ? g_hash_table_lookup(self->textures, &image->key) : NULL;
    pam_view_set_image(entry->container, texture ? image : NULL, texture);
}

static bool text_index_at(void *data, pam_desktop_node_id id, pam_desktop_point point, uint32_t *out)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    return entry && pam_view_text_index_at(entry->container, point.x, point.y, out);
}

static void set_text_selection(void *data, pam_desktop_node_id id, bool has_range, uint32_t start, uint32_t end)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (entry)
        pam_view_set_text_selection(entry->container, has_range, start, end);
}

static void print_document(void *data, pam_desktop_window_id window, const pam_desktop_print_document *document,
                           pam_desktop_print_done done, void *context)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    pgtk_print(entry ? entry->window : NULL, document, done, context);
}

static bool announce(void *data, pam_desktop_str message, bool assertive)
{
    PgtkBackend *self = data;
    GtkWindow *active = gtk_application_get_active_window(self->application);
    WindowEntry *entry = NULL;
    for (guint i = 0; active && i < self->windows->len && !entry; i++)
        if (((WindowEntry *)self->windows->pdata[i])->window == active)
            entry = self->windows->pdata[i];
    if (!entry)
        entry = window_of(self, PAM_DESKTOP_MAIN_WINDOW);
    if (!entry || !gtk_widget_get_realized(GTK_WIDGET(entry->host)))
        return false;
    return pgtk_announce(GTK_WIDGET(entry->host), message.ptr, assertive) && pgtk_screen_reader_active();
}

static bool screen_reader_active(void *data) { return pgtk_screen_reader_active(); }

static pam_desktop_backdrop_boxes composites_backdrop_boxes(void *data)
{
    /* One window-sized texture: the topmost dialog's. */
    return PAM_DESKTOP_BACKDROP_BOXES_TOPMOST;
}

typedef struct {
    PgtkBackend *self;
    pam_desktop_node_id source;
    bool dropped;
} DragState;

static void drag_finished(PgtkBackend *self, pam_desktop_node_id source, bool dropped)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_DRAG_FINISHED};
    event.u.drag_finished.source = source;
    event.u.drag_finished.dropped = dropped;
    pam_desktop_event_queue_push(self->events, &event);
}

static void drop_performed(GdkDrag *drag, gpointer data) { ((DragState *)data)->dropped = true; }

static void dnd_finished(GdkDrag *drag, gpointer data)
{
    DragState *state = data;
    drag_finished(state->self, state->source, state->dropped);
}

static void drag_cancelled(GdkDrag *drag, GdkDragCancelReason reason, gpointer data)
{
    DragState *state = data;
    drag_finished(state->self, state->source, false);
}

static void begin_text_drag(void *data, pam_desktop_window_id window, pam_desktop_node_id source, pam_desktop_str text)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    GdkSurface *surface = entry ? gtk_native_get_surface(GTK_NATIVE(entry->window)) : NULL;
    if (!surface || !self->last_press.has)
        return drag_finished(self, source, false);
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_value_set_string(&value, text.ptr);
    GdkContentProvider *content = gdk_content_provider_new_for_value(&value);
    g_value_unset(&value);
    GdkDrag *drag = gdk_drag_begin(surface, self->last_press.device, content, GDK_ACTION_COPY, self->last_press.x,
                                   self->last_press.y);
    g_object_unref(content);
    if (!drag)
        return drag_finished(self, source, false);
    /* The dragged view follows the pointer. */
    ViewEntry *view = view_of(self, source);
    if (view) {
        GtkWidget *icon = gtk_drag_icon_get_for_drag(drag);
        GdkPaintable *paintable = gtk_widget_paintable_new(view->widget);
        GtkWidget *picture = gtk_picture_new_for_paintable(paintable);
        g_object_unref(paintable);
        gtk_widget_set_opacity(picture, 0.85);
        gtk_drag_icon_set_child(GTK_DRAG_ICON(icon), picture);
    }
    DragState *state = g_new0(DragState, 1);
    state->self = self;
    state->source = source;
    g_object_set_data_full(G_OBJECT(drag), "pgtk-drag", state, g_free);
    g_signal_connect(drag, "drop-performed", G_CALLBACK(drop_performed), state);
    g_signal_connect(drag, "dnd-finished", G_CALLBACK(dnd_finished), state);
    g_signal_connect(drag, "cancel", G_CALLBACK(drag_cancelled), state);
    g_object_unref(drag);
}

static void set_media(void *data, pam_desktop_node_id id, const pam_desktop_media_state *state)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (entry && entry->media)
        pgtk_media_apply(entry->media, state);
}

static void set_web_view(void *data, pam_desktop_node_id id, const pam_desktop_web_view_state *state)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (entry && entry->web) {
        pgtk_web_apply(entry->web, state);
    } else if (state->source_kind != PAM_DESKTOP_WEB_SOURCE_NONE) {
        /* WebKitGTK is not installed. */
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WEB_VIEW};
        event.u.web_view.id = id;
        event.u.web_view.event.kind = PAM_DESKTOP_WEB_VIEW_FAILED;
        event.u.web_view.event.message = pgtk_str_from(PGTK_WEBVIEW_UNAVAILABLE);
        event.u.web_view.event.url = pgtk_str_from("");
        pam_desktop_event_queue_push(self->events, &event);
    }
}

static bool media_position(void *data, pam_desktop_node_id id, double *position, double *duration)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    return entry && entry->media && pgtk_media_position(entry->media, position, duration);
}

static void set_drawing(void *data, pam_desktop_node_id id, const pam_desktop_draw_command *commands, size_t count)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (entry)
        pam_view_set_drawing(entry->container, commands, count);
}

static void set_scroll_content(void *data, pam_desktop_node_id id, pam_desktop_size size)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_scroll_content");
    ViewEntry *entry = view_of(self, id);
    if (entry)
        pam_view_set_content_size(entry->container, true, size);
}

static void set_scroll_config(void *data, pam_desktop_node_id id, const pam_desktop_scroll_config *config)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_scroll_config");
    ViewEntry *entry = view_of(self, id);
    if (!entry || !GTK_IS_SCROLLED_WINDOW(entry->widget))
        return;
    GtkScrolledWindow *scrolled = GTK_SCROLLED_WINDOW(entry->widget);
    /* Programmatic scrolling still works without a scrollbar. */
    GtkPolicyType scrolling = !config->enabled            ? GTK_POLICY_EXTERNAL
                              : config->shows_indicators ? GTK_POLICY_AUTOMATIC
                                                         : GTK_POLICY_EXTERNAL;
    if (config->both)
        gtk_scrolled_window_set_policy(scrolled, scrolling, scrolling);
    else if (config->horizontal)
        gtk_scrolled_window_set_policy(scrolled, scrolling, GTK_POLICY_EXTERNAL);
    else
        gtk_scrolled_window_set_policy(scrolled, GTK_POLICY_EXTERNAL, scrolling);
    pgtk_style_scrollbar(scrolled, config);
    gtk_scrolled_window_set_kinetic_scrolling(scrolled, config->enabled);
}

static void scroll_to(void *data, pam_desktop_node_id id, pam_desktop_point offset, bool animated)
{
    PgtkBackend *self = data;
    ViewEntry *entry = view_of(self, id);
    if (!entry || !GTK_IS_SCROLLED_WINDOW(entry->widget))
        return;
    GtkScrolledWindow *scrolled = GTK_SCROLLED_WINDOW(entry->widget);
    GtkAdjustment *horizontal = gtk_scrolled_window_get_hadjustment(scrolled);
    GtkAdjustment *vertical = gtk_scrolled_window_get_vadjustment(scrolled);
    /* Content that is not laid out yet cannot be scrolled to: remember the
       offset and apply it when the adjustments grow. */
    bool reachable = (double)offset.x <= reach(horizontal) + 0.5 && (double)offset.y <= reach(vertical) + 0.5;
    entry->pending_scroll->has = !reachable;
    entry->pending_scroll->point = reachable ? (pam_desktop_point){0, 0} : offset;
    gtk_adjustment_set_value(horizontal, (double)offset.x);
    gtk_adjustment_set_value(vertical, (double)offset.y);
}

static void measure_text(void *data, const pam_desktop_text_block *block, float max_width,
                         pam_desktop_text_metrics *out)
{
    PgtkBackend *self = data;
    PGTK_SPAN("measure_text");
    if (self->measure_layout)
        *out = pgtk_text_measure(self->measure_layout, block, max_width);
    else
        memset(out, 0, sizeof *out);
}

static bool text_control_metrics(void *data, const pam_desktop_text_block *block, pam_desktop_char_metrics *out)
{
    PgtkBackend *self = data;
    PGTK_SPAN("text_control_metrics");
    return self->measure_layout && pgtk_text_control_metrics(self->measure_layout, block, out);
}

typedef struct {
    PgtkBackend *self;
    FrameState *frame;
} Ticker;

static void ticker_free(gpointer data)
{
    Ticker *ticker = data;
    frame_unref(ticker->frame);
    g_free(ticker);
}

static gboolean frame_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    Ticker *ticker = data;
    if (!ticker->frame->requested) {
        ticker->frame->ticking = false;
        return G_SOURCE_REMOVE;
    }
    ticker->frame->requested = false;
    gint64 time = gdk_frame_clock_get_frame_time(clock) / 1000;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FRAME};
    event.u.frame.time_ms = time >= 0 ? (uint64_t)time : 0;
    pam_desktop_event_queue_push(ticker->self->events, &event);
    return G_SOURCE_CONTINUE;
}

static void request_frame(void *data)
{
    PgtkBackend *self = data;
    self->frame->requested = true;
    if (self->frame->ticking)
        return;
    if (self->windows->len == 0) {
        self->frame->requested = false;
        return;
    }
    WindowEntry *entry = self->windows->pdata[0];
    /* One tick callback stays installed while frames keep being asked for. */
    self->frame->ticking = true;
    Ticker *ticker = g_new0(Ticker, 1);
    ticker->self = self;
    ticker->frame = self->frame;
    self->frame->refs++;
    gtk_widget_add_tick_callback(GTK_WIDGET(entry->host), frame_tick, ticker, ticker_free);
}

static void clipboard_set_text(void *data, pam_desktop_str text)
{
    GdkDisplay *display = gdk_display_get_default();
    if (display)
        gdk_clipboard_set_text(gdk_display_get_clipboard(display), text.ptr);
}

typedef struct {
    pam_desktop_clipboard_done done;
    void *context;
} ClipboardRead;

static void clipboard_read(GObject *source, GAsyncResult *result, gpointer data)
{
    ClipboardRead *read = data;
    char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);
    if (text) {
        pam_desktop_str value = pgtk_str_from(text);
        read->done(read->context, &value);
        g_free(text);
    } else {
        read->done(read->context, NULL);
    }
    g_free(read);
}

static void clipboard_text(void *data, pam_desktop_clipboard_done done, void *context)
{
    GdkDisplay *display = gdk_display_get_default();
    if (!display) {
        done(context, NULL);
        return;
    }
    ClipboardRead *read = g_new0(ClipboardRead, 1);
    read->done = done;
    read->context = context;
    gdk_clipboard_read_text_async(gdk_display_get_clipboard(display), NULL, clipboard_read, read);
}

static void show_alert(void *data, pam_desktop_window_id window, const pam_desktop_alert_config *alert,
                       pam_desktop_alert_done done, void *context)
{
    PgtkBackend *self = data;
    size_t count = alert->button_count ? alert->button_count : 1;
    const char **labels = g_new0(const char *, count + 1);
    if (alert->button_count == 0)
        labels[0] = pam_desktop_i18n_text(PAM_DESKTOP_TEXT_OK);
    for (size_t i = 0; i < alert->button_count; i++)
        labels[i] = alert->buttons[i].label.ptr;
    PgtkAlert config = {alert->title.ptr, alert->message.ptr, labels, count, false, 0, 0};
    for (size_t i = 0; i < alert->button_count; i++)
        if (alert->buttons[i].style == PAM_DESKTOP_ALERT_BUTTON_CANCEL) {
            config.has_cancel = true;
            config.cancel = i;
            break;
        }
    /* The first non-cancel button answers to Enter. */
    for (size_t i = 0; i < alert->button_count; i++)
        if (alert->buttons[i].style != PAM_DESKTOP_ALERT_BUTTON_CANCEL) {
            config.default_button = i;
            break;
        }
    WindowEntry *entry = window_of(self, window);
    pgtk_choose(entry ? entry->window : NULL, &config, done, context);
    g_free(labels);
}

static void set_appearance(void *data, int8_t dark)
{
    PgtkBackend *self = data;
    GtkSettings *settings = gtk_settings_get_default();
    if (!settings)
        return;
    self->forced_appearance = dark != PAM_DESKTOP_UNSET;
    if (dark != PAM_DESKTOP_UNSET)
        g_object_set(settings, "gtk-application-prefer-dark-theme", (gboolean)(dark == 1), NULL);
    else
        gtk_settings_reset_property(settings, "gtk-application-prefer-dark-theme");
}

static void set_menu_bar(void *data, pam_desktop_menu menu)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, PAM_DESKTOP_MAIN_WINDOW);
    pgtk_shell_set_menu_bar(self->shell, menu.nodes, menu.count, entry ? entry->window : NULL,
                            PAM_DESKTOP_MAIN_WINDOW);
}

static bool share(void *data, pam_desktop_window_id window, const pam_desktop_share_request *request)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    return entry && pgtk_share_open(self->shell, entry->window, entry->host, request);
}

typedef struct {
    pam_desktop_menu_done done;
    void *context;
} MenuAnswer;

static void menu_chosen(void *data, const char *id)
{
    MenuAnswer *answer = data;
    if (id) {
        pam_desktop_str chosen = pgtk_str_from(id);
        answer->done(answer->context, &chosen);
    } else {
        answer->done(answer->context, NULL);
    }
}

static void popup_menu(void *data, pam_desktop_window_id window, pam_desktop_point position, pam_desktop_menu menu,
                       pam_desktop_menu_done done, void *context)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (!entry) {
        done(context, NULL);
        return;
    }
    MenuAnswer *answer = g_new0(MenuAnswer, 1);
    answer->done = done;
    answer->context = context;
    pgtk_shell_popup_menu(self->shell, entry->host, position, menu.nodes, menu.count, menu_chosen, answer, g_free);
}

static void set_tray(void *data, const pam_desktop_tray_config *tray)
{
    PgtkBackend *self = data;
    if (!self->tray && tray) {
        const char *application_id = g_application_get_application_id(G_APPLICATION(self->application));
        const char *id = application_id ? application_id : "pam-desktop";
        WindowEntry *entry = window_of(self, PAM_DESKTOP_MAIN_WINDOW);
        const char *title = entry ? gtk_window_get_title(entry->window) : NULL;
        self->tray = pgtk_tray_new(id, title ? title : id, self->events);
    }
    if (self->tray)
        pgtk_tray_set(self->tray, tray);
}

typedef struct {
    pam_desktop_files_done done;
    void *context;
} FilesAnswer;

static void files_chosen(void *data, const char *const *paths, size_t count)
{
    FilesAnswer *answer = data;
    pam_desktop_str *list = g_new0(pam_desktop_str, count + 1);
    for (size_t i = 0; i < count; i++)
        list[i] = pgtk_str_from(paths[i]);
    answer->done(answer->context, list, count);
    g_free(list);
    g_free(answer);
}

static void pick_files(void *data, pam_desktop_window_id window, const pam_desktop_file_dialog_config *config,
                       pam_desktop_files_done done, void *context)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    FilesAnswer *answer = g_new0(FilesAnswer, 1);
    answer->done = done;
    answer->context = context;
    pgtk_shell_pick_files(self->shell, entry ? entry->window : NULL, config, files_chosen, answer);
}

static void notify(void *data, const pam_desktop_notification_config *notification)
{
    PgtkBackend *self = data;
    pgtk_shell_notify(self->shell, notification);
}

static void window_command(void *data, pam_desktop_window_id window, const pam_desktop_window_command *command)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (entry)
        pgtk_window_command(entry->window, entry->host, command);
}

static void window_state(void *data, pam_desktop_window_id window, pam_desktop_window_state *out)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    *out = entry ? pgtk_window_state(entry->window) : (pam_desktop_window_state){false, false, false, false};
}

/* Shortcuts of the focused window are matched by the core; only the global
   ones are registered with the system. */
static void set_shortcuts(void *data, const pam_desktop_shortcut *shortcuts, size_t count)
{
    PgtkBackend *self = data;
    bool any_global = false;
    for (size_t i = 0; i < count; i++)
        any_global |= shortcuts[i].global;
    if (!self->hotkeys && any_global)
        self->hotkeys = pgtk_hotkeys_new(self->events);
    if (self->hotkeys)
        pgtk_hotkeys_set(self->hotkeys, shortcuts, count);
}

static void set_cursor(void *data, pam_desktop_node_id id, pam_desktop_cursor cursor)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_cursor");
    ViewEntry *entry = view_of(self, id);
    if (entry)
        gtk_widget_set_cursor_from_name(entry->widget, pgtk_cursor_name(cursor));
}

static void set_tooltip(void *data, pam_desktop_node_id id, const pam_desktop_str *text)
{
    PgtkBackend *self = data;
    PGTK_SPAN("set_tooltip");
    ViewEntry *entry = view_of(self, id);
    if (entry)
        gtk_widget_set_tooltip_text(entry->widget, text ? text->ptr : NULL);
}

static void begin_window_drag(void *data, pam_desktop_window_id window)
{
    PgtkBackend *self = data;
    WindowEntry *entry = window_of(self, window);
    if (!entry || !self->last_press.has)
        return;
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(entry->window));
    if (surface && GDK_IS_TOPLEVEL(surface))
        gdk_toplevel_begin_move(GDK_TOPLEVEL(surface), self->last_press.device, self->last_press.button,
                                self->last_press.x, self->last_press.y, self->last_press.time);
}

typedef struct Wake {
    PgtkBackend *self;
} Wake;

/* Forgets `wake` as the pending one: it fired or its source is going. */
static void wake_settle(Wake *wake)
{
    if (wake->self->wake_pending == wake) {
        wake->self->wake_pending = NULL;
        wake->self->wake_source = 0;
    }
}

static void wake(gpointer data)
{
    Wake *wake = data;
    /* Settled first: the push may run the core, which may schedule again. */
    wake_settle(wake);
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WAKE};
    pam_desktop_event_queue_push(wake->self->events, &event);
}

static void wake_free(gpointer data)
{
    wake_settle(data);
    g_free(data);
}

static void schedule_wake(void *data, uint32_t delay_ms)
{
    PgtkBackend *self = data;
    /* Only a source that has not run yet is removed (an error in GLib
       otherwise); its wake_free settles it. */
    if (self->wake_pending)
        g_source_remove(self->wake_source);
    Wake *pending = g_new0(Wake, 1);
    pending->self = self;
    self->wake_pending = pending;
    self->wake_source = pgtk_timeout_once_full(delay_ms, wake, pending, wake_free);
}

static void quit(void *data)
{
    PgtkBackend *self = data;
    for (guint i = 0; i < self->windows->len; i++) {
        WindowEntry *entry = self->windows->pdata[i];
        gtk_window_destroy(entry->window);
        window_entry_free(entry);
    }
    g_ptr_array_set_size(self->windows, 0);
    g_application_quit(G_APPLICATION(self->application));
}

static void set_asset_root(void *data, pam_desktop_str root) { pgtk_fonts_set_root(root.ptr); }

const pam_desktop_backend_vtable PAM_DESKTOP_GTK_VTABLE = {
    .abi_version = PAM_DESKTOP_BACKEND_ABI_VERSION,
    .size = sizeof(pam_desktop_backend_vtable),
    .set_asset_root = set_asset_root,
    .open_window = open_window,
    .close_window = close_window,
    .window_metrics = window_metrics,
    .set_window_root = set_window_root,
    .set_window_overlays = set_window_overlays,
    .create_view = create_view,
    .destroy_view = destroy_view,
    .set_children = set_children,
    .set_frame = set_frame,
    .set_decoration = set_decoration,
    .set_layer = set_layer,
    .set_text = set_text,
    .set_text_geometry = set_text_geometry,
    .set_focusable = set_focusable,
    .set_key_capture = set_key_capture,
    .set_text_input = set_text_input,
    .set_pointer_events = set_pointer_events,
    .set_accessibility = set_accessibility,
    .focus = focus,
    .set_input_config = set_input_config,
    .set_input_text = set_input_text,
    .set_input_selection = set_input_selection,
    .load_image = load_image,
    .release_image = release_image,
    .set_image = set_image,
    .text_index_at = text_index_at,
    .set_text_selection = set_text_selection,
    .begin_text_drag = begin_text_drag,
    .announce = announce,
    .print_document = print_document,
    .share = share,
    .set_content_protection = NULL,
    .screen_reader_active = screen_reader_active,
    .composites_backdrop_boxes = composites_backdrop_boxes,
    .set_media = set_media,
    .media_position = media_position,
    .set_web_view = set_web_view,
    .set_drawing = set_drawing,
    .set_scroll_content = set_scroll_content,
    .set_scroll_config = set_scroll_config,
    .scroll_to = scroll_to,
    .measure_text = measure_text,
    .text_control_metrics = text_control_metrics,
    .request_frame = request_frame,
    .schedule_wake = schedule_wake,
    .clipboard_set_text = clipboard_set_text,
    .clipboard_text = clipboard_text,
    .show_alert = show_alert,
    .set_appearance = set_appearance,
    .set_menu_bar = set_menu_bar,
    .popup_menu = popup_menu,
    .set_tray = set_tray,
    .pick_files = pick_files,
    .notify = notify,
    .window_command = window_command,
    .window_state = window_state,
    .set_shortcuts = set_shortcuts,
    .set_cursor = set_cursor,
    .set_tooltip = set_tooltip,
    .begin_window_drag = begin_window_drag,
    .quit = quit,
};

pam_desktop_backend pam_desktop_gtk_backend(PgtkBackend *self)
{
    return (pam_desktop_backend){&PAM_DESKTOP_GTK_VTABLE, self};
}

/* ---- scrollbar styles ------------------------------------------------------------ */

/* One display-wide stylesheet holding a rule per distinct scrollbar style
   (thickness, colour); classes are reused across scroll views. */
static GtkCssProvider *SCROLLBAR_PROVIDER;
static GPtrArray *SCROLLBAR_CLASSES;
static GString *SCROLLBAR_CSS;

typedef char *(*RuleBuilder)(const char *class_name, const void *data);

/* Adds `class_name`'s rule (built once) to the display-wide scrollbar stylesheet. */
static void add_scrollbar_rule(const char *class_name, RuleBuilder rule, const void *data)
{
    if (!SCROLLBAR_CLASSES) {
        SCROLLBAR_CLASSES = g_ptr_array_new_with_free_func(g_free);
        SCROLLBAR_CSS = g_string_new(NULL);
    }
    for (guint i = 0; i < SCROLLBAR_CLASSES->len; i++)
        if (strcmp(SCROLLBAR_CLASSES->pdata[i], class_name) == 0)
            return;
    char *built = rule(class_name, data);
    g_ptr_array_add(SCROLLBAR_CLASSES, g_strdup(class_name));
    g_string_append(SCROLLBAR_CSS, built);
    g_free(built);
    if (!SCROLLBAR_PROVIDER) {
        SCROLLBAR_PROVIDER = gtk_css_provider_new();
        GdkDisplay *display = gdk_display_get_default();
        if (display)
            gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(SCROLLBAR_PROVIDER),
                                                       GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    pgtk_load_css(SCROLLBAR_PROVIDER, SCROLLBAR_CSS->str);
}

static uint32_t argb(pam_desktop_color c)
{
    return ((uint32_t)c.a << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.b;
}

static char *css_color(pam_desktop_color c)
{
    /* Rust's `{:.4}` ignores the locale. */
    char alpha[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(alpha, sizeof alpha, "%.4f", (double)((float)c.a / 255.0f));
    return g_strdup_printf("rgba(%u,%u,%u,%s)", c.r, c.g, c.b, alpha);
}

static void remove_classes_with_prefix(GtkWidget *widget, const char *prefix)
{
    char **classes = gtk_widget_get_css_classes(widget);
    for (char **class_name = classes; class_name && *class_name; class_name++)
        if (g_str_has_prefix(*class_name, prefix))
            gtk_widget_remove_css_class(widget, *class_name);
    g_strfreev(classes);
}

/* Lists of background images, sizes and positions of a triangle. */
typedef struct {
    GString *images, *sizes, *positions;
} Layers;

static void layers_init(Layers *layers)
{
    layers->images = g_string_new(NULL);
    layers->sizes = g_string_new(NULL);
    layers->positions = g_string_new(NULL);
}

static void layers_push(Layers *layers, const char *image, const char *size, const char *position)
{
    const char *separator = layers->images->len ? ", " : "";
    g_string_append_printf(layers->images, "%s%s", separator, image);
    g_string_append_printf(layers->sizes, "%s%s", separator, size);
    g_string_append_printf(layers->positions, "%s%s", separator, position);
}

static void layers_clear(Layers *layers)
{
    g_string_free(layers->images, TRUE);
    g_string_free(layers->sizes, TRUE);
    g_string_free(layers->positions, TRUE);
}

static char *repeat_list(size_t count)
{
    GString *repeat = g_string_new(NULL);
    for (size_t i = 0; i < count; i++)
        g_string_append(repeat, i ? ", no-repeat" : "no-repeat");
    return g_string_free(repeat, FALSE);
}

typedef struct {
    const char *track, *thumb_color;
} ClassicColors;

/* Chromium's 15 px classic bar in `track`/`thumb_color`; the corner between
   two bars (GTK's junction) takes the track colour. */
static char *classic_rule(const char *c, const void *data)
{
    const ClassicColors *colors = data;
    const float THICKNESS = 15.0f, INSET = 3.0f;
    float thumb = THICKNESS - 2.0f * INSET;
    /* The triangle's apex sits 6 px from the bar's end, its base 4 rows further. */
    const uint32_t rows = 5;
    const float apex = 6.0f;
    Layers vertical, horizontal;
    layers_init(&vertical);
    layers_init(&horizontal);
    char image[128], a[64], b[64], c1[64];
    snprintf(image, sizeof image, "image(%s)", colors->thumb_color);
    size_t count = 0;
    for (uint32_t row = 0; row < rows; row++) {
        uint32_t width = 2 * row + 1;
        float across = (THICKNESS - (float)width) / 2.0f;
        float along = apex + (float)row;
        char alongs[2][96];
        snprintf(alongs[0], sizeof alongs[0], "%spx", pgtk_fmt_f32(along, a));
        snprintf(alongs[1], sizeof alongs[1], "calc(100%% - %spx)", pgtk_fmt_f32(along + 1.0f, b));
        for (int k = 0; k < 2; k++) {
            char size[64], position[160];
            snprintf(size, sizeof size, "%upx 1px", width);
            snprintf(position, sizeof position, "%spx %s", pgtk_fmt_f32(across, c1), alongs[k]);
            layers_push(&vertical, image, size, position);
            snprintf(size, sizeof size, "1px %upx", width);
            snprintf(position, sizeof position, "%s %spx", alongs[k], pgtk_fmt_f32(across, c1));
            layers_push(&horizontal, image, size, position);
            count++;
        }
    }
    char *repeat = repeat_list(count);
    char t[64], th[64], r[64], in[64], e[64], m[64];
    pgtk_fmt_f32(THICKNESS, t);
    pgtk_fmt_f32(thumb, th);
    pgtk_fmt_f32(thumb / 2.0f, r);
    pgtk_fmt_f32(INSET, in);
    pgtk_fmt_f32(THICKNESS + INSET, e);
    pgtk_fmt_f32(THICKNESS + 1.0f, m);
    const char *track = colors->track, *thumb_color = colors->thumb_color;
    char *css = g_strdup_printf(
        ".%s > scrollbar { background-color: %s; border: none; padding: 0; margin: 0; min-width: %spx; min-height: %spx; opacity: 1; transition: none; }\n"
        ".%s > junction { background: %s; border: none; }\n"
        ".%s > scrollbar trough { background: transparent; border: none; padding: 0; }\n"
        ".%s > scrollbar slider { min-width: %spx; min-height: %spx; margin: 0; padding: 0; border: none; border-radius: %spx; background-color: %s; opacity: 1; transition: none; }\n"
        ".%s > scrollbar.vertical:not(.overlay-indicator) { background-image: %s; background-size: %s; background-position: %s; background-repeat: %s; }\n"
        ".%s > scrollbar.horizontal:not(.overlay-indicator) { background-image: %s; background-size: %s; background-position: %s; background-repeat: %s; }\n"
        ".%s > scrollbar.vertical trough { margin: %spx 0; }\n"
        ".%s > scrollbar.horizontal trough { margin: 0 %spx; }\n"
        ".%s > scrollbar.vertical slider { margin: 0 %spx; min-height: %spx; }\n"
        ".%s > scrollbar.horizontal slider { margin: %spx 0; min-width: %spx; }\n",
        c, track, t, t, c, track, c, c, th, th, r, thumb_color, c, vertical.images->str, vertical.sizes->str,
        vertical.positions->str, repeat, c, horizontal.images->str, horizontal.sizes->str, horizontal.positions->str,
        repeat, c, e, c, e, c, in, m, c, in, m);
    g_free(repeat);
    layers_clear(&vertical);
    layers_clear(&horizontal);
    return css;
}

/* Chromium's default classic bar on Linux: dark track #2C2C2C, thumb
   #9F9F9F; light track #FCFCFC, thumb #8B8B8B. */
static char *classic_default_rule(const char *class_name, const void *data)
{
    bool dark = *(const bool *)data;
    ClassicColors colors = dark ? (ClassicColors){"#2C2C2C", "#9F9F9F"} : (ClassicColors){"#FCFCFC", "#8B8B8B"};
    return classic_rule(class_name, &colors);
}

typedef struct {
    float thickness, inset;
    const char *color;
} Thin;

/* Chromium's classic `thin` bar (Fluent). */
static char *classic_thin_rule(const char *c, const void *data)
{
    const Thin *thin = data;
    float thickness = thin->thickness, inset = thin->inset;
    float thumb = thickness - 2.0f * inset;
    uint32_t rows = pgtk_f32_to_u32(fmaxf(floorf(thumb / 2.0f), 1.0f));
    /* The first row (2px wide) sits this far from the bar's end. */
    float start = roundf((thickness - (float)rows) / 2.0f);
    float edge = thickness + inset;
    Layers vertical, horizontal;
    layers_init(&vertical);
    layers_init(&horizontal);
    char image[160], a[64], c1[64];
    snprintf(image, sizeof image, "image(%s)", thin->color);
    size_t count = 0;
    for (uint32_t row = 0; row < rows; row++) {
        uint32_t width = 2 * (row + 1);
        float across = (thickness - (float)width) / 2.0f;
        float along = start + (float)row;
        /* GTK has no `bottom 4px` positions: the far end is `100% - offset`. */
        char alongs[2][96];
        snprintf(alongs[0], sizeof alongs[0], "%spx", pgtk_fmt_f32(along, a));
        snprintf(alongs[1], sizeof alongs[1], "calc(100%% - %spx)", pgtk_fmt_f32(along, a));
        for (int k = 0; k < 2; k++) {
            char size[64], position[160];
            snprintf(size, sizeof size, "%upx 1px", width);
            snprintf(position, sizeof position, "%spx %s", pgtk_fmt_f32(across, c1), alongs[k]);
            layers_push(&vertical, image, size, position);
            snprintf(size, sizeof size, "1px %upx", width);
            snprintf(position, sizeof position, "%s %spx", alongs[k], pgtk_fmt_f32(across, c1));
            layers_push(&horizontal, image, size, position);
            count++;
        }
    }
    char *repeat = repeat_list(count);
    char e[64], m[64];
    pgtk_fmt_f32(edge, e);
    pgtk_fmt_f32(thickness + 1.0f, m);
    char *css = g_strdup_printf(
        ".%s > scrollbar.vertical:not(.overlay-indicator) { background-image: %s; background-size: %s; background-position: %s; background-repeat: %s; }\n"
        ".%s > scrollbar.horizontal:not(.overlay-indicator) { background-image: %s; background-size: %s; background-position: %s; background-repeat: %s; }\n"
        ".%s > scrollbar.vertical:not(.overlay-indicator) trough { margin: %spx 0; }\n"
        ".%s > scrollbar.horizontal:not(.overlay-indicator) trough { margin: 0 %spx; }\n"
        ".%s > scrollbar.vertical:not(.overlay-indicator) slider { min-height: %spx; }\n"
        ".%s > scrollbar.horizontal:not(.overlay-indicator) slider { min-width: %spx; }\n",
        c, vertical.images->str, vertical.sizes->str, vertical.positions->str, repeat, c, horizontal.images->str,
        horizontal.sizes->str, horizontal.positions->str, repeat, c, e, c, e, c, m, c, m);
    g_free(repeat);
    layers_clear(&vertical);
    layers_clear(&horizontal);
    return css;
}

typedef struct {
    float thickness, inset, thumb;
    const char *color;
} Styled;

static char *styled_rule(const char *c, const void *data)
{
    const Styled *styled = data;
    char t[64], th[64], r[64], in[64];
    pgtk_fmt_f32(styled->thickness, t);
    pgtk_fmt_f32(styled->thumb, th);
    pgtk_fmt_f32(styled->thumb / 2.0f, r);
    pgtk_fmt_f32(styled->inset, in);
    return g_strdup_printf(
        ".%s > scrollbar { background: transparent; border: none; padding: 0; margin: 0; min-width: %spx; min-height: %spx; opacity: 1; transition: none; }\n"
        ".%s > scrollbar trough { background: transparent; border: none; padding: 0; margin: 0; }\n"
        ".%s > scrollbar slider { min-width: %spx; min-height: %spx; margin: 0; padding: 0; border: none; border-radius: %spx; background-clip: border-box; background-color: %s; opacity: 1; transition: none; }\n"
        ".%s > scrollbar.vertical slider { margin: 0 %spx; min-height: 40px; }\n"
        ".%s > scrollbar.horizontal slider { margin: %spx 0; min-width: 40px; }\n",
        c, t, t, c, c, th, th, r, styled->color, c, in, c, in);
}

/* Whether the nearest mostly opaque view background around `widget` is dark. */
static bool backdrop_is_dark(GtkWidget *widget)
{
    for (GtkWidget *current = widget; current; current = gtk_widget_get_parent(current)) {
        if (!PAM_IS_VIEW(current))
            continue;
        pam_desktop_color background = pam_view_state(PAM_VIEW(current))->decoration.background;
        if (background.a >= 128) {
            float luminance = 0.2126f * (float)background.r + 0.7152f * (float)background.g +
                              0.0722f * (float)background.b;
            return luminance < 128.0f;
        }
    }
    return false;
}

static void apply_default_classic(GtkScrolledWindow *scrolled)
{
    GtkWidget *widget = GTK_WIDGET(scrolled);
    gtk_widget_remove_css_class(widget, "pam-scrollbar-default-0");
    gtk_widget_remove_css_class(widget, "pam-scrollbar-default-1");
    bool dark = backdrop_is_dark(widget);
    char class_name[64];
    snprintf(class_name, sizeof class_name, "pam-scrollbar-default-%u", dark ? 1u : 0u);
    add_scrollbar_rule(class_name, classic_default_rule, &dark);
    gtk_widget_add_css_class(widget, class_name);
}

static void reapply_default_classic(gpointer data)
{
    GtkScrolledWindow *scrolled = g_weak_ref_get(data);
    if (scrolled) {
        apply_default_classic(scrolled);
        g_object_unref(scrolled);
    }
}

static void weak_ref_free(gpointer data)
{
    g_weak_ref_clear(data);
    g_free(data);
}

/* CSS `scrollbar-width`/`scrollbar-color`: the bar is drawn at the authored
   thickness and exact colour. With a reserved gutter the bar is classic
   (shown only while the content overflows); otherwise it is an overlay. */
void pgtk_style_scrollbar(GtkScrolledWindow *scrolled, const pam_desktop_scroll_config *config)
{
    GtkWidget *widget = GTK_WIDGET(scrolled);
    remove_classes_with_prefix(widget, "pam-scrollbar-");
    bool styled = config->has_scrollbar_thickness || config->has_scrollbar_color;
    gtk_scrolled_window_set_overlay_scrolling(scrolled, !config->reserved_gutter);
    if (!config->has_scrollbar_thickness && config->has_scrollbar_color && config->reserved_gutter) {
        /* `scrollbar-color` with the default width: Chromium's 15 px classic
           bar in the authored thumb colour on the authored track colour. */
        pam_desktop_color c = config->scrollbar_color;
        char class_name[96];
        snprintf(class_name, sizeof class_name, "pam-scrollbar-classic-%u-%u", argb(c),
                 config->has_scrollbar_track ? argb(config->scrollbar_track) : 0u);
        char *thumb = css_color(c);
        char *track = config->has_scrollbar_track ? css_color(config->scrollbar_track) : g_strdup("transparent");
        ClassicColors colors = {track, thumb};
        add_scrollbar_rule(class_name, classic_rule, &colors);
        gtk_widget_add_css_class(widget, class_name);
        g_free(thumb);
        g_free(track);
        return;
    }
    if (!styled) {
        if (config->reserved_gutter) {
            /* A reserved gutter without an authored bar: Chromium's default
               classic bar, its colour scheme following the backdrop. */
            apply_default_classic(scrolled);
            /* The views around it may be attached after the configuration. */
            GWeakRef *weak = g_new0(GWeakRef, 1);
            g_weak_ref_init(weak, scrolled);
            pgtk_idle_once_full(G_PRIORITY_DEFAULT_IDLE, reapply_default_classic, weak, weak_ref_free);
        }
        return;
    }
    float thickness = pgtk_clampf(config->has_scrollbar_thickness ? config->scrollbar_thickness : 10.0f, 0.0f, 64.0f);
    float inset = pgtk_clampf(config->thumb_inset, 0.0f, thickness / 4.0f);
    float thumb = thickness - 2.0f * inset;
    char *color = config->has_scrollbar_color ? css_color(config->scrollbar_color)
                                              : g_strdup("alpha(currentColor, 0.35)");
    char class_name[128];
    snprintf(class_name, sizeof class_name, "pam-scrollbar-%u-%u-%u", pgtk_f32_to_u32(roundf(thickness * 100.0f)),
             pgtk_f32_to_u32(roundf(inset * 100.0f)), config->has_scrollbar_color ? argb(config->scrollbar_color) : 0u);
    Styled rule = {thickness, inset, thumb, color};
    add_scrollbar_rule(class_name, styled_rule, &rule);
    gtk_widget_add_css_class(widget, class_name);
    if (config->reserved_gutter && config->thumb_inset > 0.0f) {
        char classic[160];
        snprintf(classic, sizeof classic, "%s-classic", class_name);
        Thin thin = {thickness, inset, color};
        add_scrollbar_rule(classic, classic_thin_rule, &thin);
        gtk_widget_add_css_class(widget, classic);
    }
    g_free(color);
}

static char *gutter_rule(const char *c, const void *data)
{
    const pam_desktop_decoration *decoration = data;
    char *color = css_color(decoration->background);
    char tr[64], br[64], bl[64];
    pgtk_fmt_f32(decoration->radii.top_right, tr);
    pgtk_fmt_f32(decoration->radii.bottom_right, br);
    pgtk_fmt_f32(decoration->radii.bottom_left, bl);
    char *css = g_strdup_printf(
        ".pam-gutter.%s > scrollbar:not(.overlay-indicator) { background-color: %s; }\n"
        ".pam-gutter.%s > scrollbar.vertical:not(.overlay-indicator) { border-radius: 0 %spx %spx 0; }\n"
        ".pam-gutter.%s > scrollbar.horizontal:not(.overlay-indicator) { border-radius: 0 0 %spx %spx; }\n",
        c, color, c, tr, br, c, br, bl);
    g_free(color);
    return css;
}

/* The reserved gutter of a classic bar shows the scroll element's own
   background, following its outer corner radii, as in Chromium. */
void pgtk_style_gutter(GtkScrolledWindow *scrolled, const pam_desktop_decoration *decoration)
{
    GtkWidget *widget = GTK_WIDGET(scrolled);
    remove_classes_with_prefix(widget, "pam-gutter");
    pam_desktop_color c = decoration->background;
    if (c.a == 0)
        return;
    pam_desktop_radii r = decoration->radii;
    char class_name[128];
    snprintf(class_name, sizeof class_name, "pam-gutter-%u-%u-%u-%u", argb(c),
             pgtk_f32_to_u32(roundf(r.top_right * 100.0f)), pgtk_f32_to_u32(roundf(r.bottom_right * 100.0f)),
             pgtk_f32_to_u32(roundf(r.bottom_left * 100.0f)));
    add_scrollbar_rule(class_name, gutter_rule, decoration);
    gtk_widget_add_css_class(widget, "pam-gutter");
    gtk_widget_add_css_class(widget, class_name);
}

/* ---- environment probes ----------------------------------------------------- */

/* A device that renders: a DRM render node (Mesa's hardware drivers,
   nvidia-drm) or the NVIDIA device. A display-only DRM device (simpledrm,
   the bochs and Hyper-V adapters of virtual machines, a server's BMC) has a
   card node but no render node, and vgem's render node draws nothing: GTK
   ends up on Mesa's software rasterizers there too. */
bool pgtk_gpu_device(void)
{
    struct stat info;
    if (stat("/dev/nvidia0", &info) == 0)
        return true;
    bool render = false;
    DIR *directory = opendir("/dev/dri");
    if (directory) {
        struct dirent *entry;
        while (!render && (entry = readdir(directory))) {
            if (!g_str_has_prefix(entry->d_name, "renderD"))
                continue;
            char *link = g_strdup_printf("/sys/class/drm/%s/device/driver", entry->d_name);
            char *driver = g_file_read_link(link, NULL);
            char *name = driver ? g_path_get_basename(driver) : NULL;
            /* An unreadable /sys (some containers) counts as a GPU, as before. */
            render = !name || strcmp(name, "vgem") != 0;
            g_free(name);
            g_free(driver);
            g_free(link);
        }
        closedir(directory);
    }
    return render;
}

/* Without a GPU GTK draws with Cairo in the end, but first loads Mesa's
   software OpenGL (llvmpipe) and, from GTK 4.16 on, where Vulkan is the
   default renderer, its software Vulkan (lavapipe): libLLVM and 60-80 MB in
   the host. GTK up to 4.14 skips the GL probe with GDK_DEBUG=gl-disable and
   never tries Vulkan unless asked; 4.16 reads GDK_DISABLE and warns that
   gl-disable is not a GDK_DEBUG value. A renderer or GL setting of the user
   (GSK_RENDERER other than cairo, GDK_DISABLE, GDK_DEBUG=gl-…) is kept. */
void pgtk_skip_gpu_stacks(unsigned gtk_minor, bool gpu)
{
    const char *renderer = g_getenv("GSK_RENDERER");
    const char *debug = g_getenv("GDK_DEBUG");
    bool chosen = (renderer && strcmp(renderer, "cairo") != 0) || g_getenv("GDK_DISABLE") != NULL ||
                  (debug && strstr(debug, "gl") != NULL);
    if (chosen || gpu)
        return;
    if (gtk_minor >= 16) {
        g_setenv("GDK_DISABLE", "gl,vulkan", TRUE);
        return;
    }
    char *value = debug && *debug ? g_strdup_printf("%s,gl-disable", debug) : g_strdup("gl-disable");
    g_setenv("GDK_DEBUG", value, TRUE);
    g_free(value);
}

/* A session bus address, or the per-user socket GIO falls back to. */
static bool session_bus(void)
{
    const char *address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address && *address)
        return true;
    const char *runtime = g_getenv("XDG_RUNTIME_DIR");
    if (!runtime)
        return false;
    char *bus = g_build_filename(runtime, "bus", NULL);
    struct stat info;
    bool exists = stat(bus, &info) == 0;
    g_free(bus);
    return exists;
}

/* Without a session bus no assistive technology can reach the application,
   yet GTK up to 4.14 waits for every widget's registration to fail. */
static void skip_a11y_without_bus(void)
{
    if (g_getenv("GTK_A11Y") || session_bus())
        return;
    g_setenv("GTK_A11Y", "none", TRUE);
}

/* ---- run --------------------------------------------------------------------- */

/* Focus ring of keyboard-focusable boxes, drawn by GTK around the widget. */
static const char STYLESHEET[] = "\n"
                                 ".pam-focusable:focus-visible {\n"
                                 "    outline: 2px solid @accent_color;\n"
                                 "    outline-offset: 2px;\n"
                                 "}\n";

/* The display-wide setup of `run` (and of the trace replay). */
void pgtk_prepare_display(void)
{
    GdkDisplay *display = gdk_display_get_default();
    if (display) {
        /* Without a settings daemon GTK's X11 fallback is full hinting; the
           fontconfig default (what Chromium and Qt use) is kept instead. */
        const char *style = pgtk_x11_xsettings_managed(display) == 0 ? pgtk_default_hint_style() : NULL;
        GtkSettings *settings = gtk_settings_get_for_display(display);
        if (style && settings)
            g_object_set(settings, "gtk-xft-hintstyle", style, NULL);
        GtkCssProvider *provider = gtk_css_provider_new();
        pgtk_load_css(provider, STYLESHEET);
        gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider),
                                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(provider);
    }
}

typedef struct {
    pam_desktop_runtime_config *config; /* NULL once taken */
    pam_desktop_event_queue *events;
    PgtkBackend *backend;
    pam_desktop_runtime *runtime;
    bool failed;
    pd_tracing_backend tracing; /* PAM_DESKTOP_TRACE: wraps the backend */
    GApplication *application;
} Run;

/* PAM_DESKTOP_TRACE_CAPTURE (trace.rs schedule_capture): renders the main
   window PAM_DESKTOP_TRACE_CAPTURE_AFTER ms (3000) after the start, marks
   the trace (`< capture`) and quits. */
static void capture_now(gpointer data)
{
    Run *run = data;
    const char *png = g_getenv("PAM_DESKTOP_TRACE_CAPTURE");
    char *error = NULL;
    if (!pam_desktop_gtk_capture_window(run->backend, PAM_DESKTOP_MAIN_WINDOW, png, &error)) {
        fprintf(stderr, "pam-desktop: capture failed: %s\n", error ? error : "");
        g_free(error);
    }
    pd_trace_capture_marker();
    g_application_quit(run->application);
}

static void schedule_capture(Run *run)
{
    const char *png = g_getenv("PAM_DESKTOP_TRACE_CAPTURE");
    if (!png || !*png)
        return;
    const char *after = g_getenv("PAM_DESKTOP_TRACE_CAPTURE_AFTER");
    char *end = NULL;
    unsigned long ms = after ? strtoul(after, &end, 10) : 3000;
    if (!after || end == after || *end)
        ms = 3000;
    pgtk_timeout_once_full((guint)ms, capture_now, run, NULL);
}

static gboolean pump_once(gpointer data)
{
    pam_desktop_pump();
    return G_SOURCE_REMOVE;
}

/* Always queued, never run in place: a reply posted while the runtime
   drains would find it borrowed and strand the inbox. */
static void wake_pump(void *context) { g_idle_add_full(G_PRIORITY_DEFAULT, pump_once, NULL, NULL); }

static void present_last(GApplication *application)
{
    GList *windows = gtk_application_get_windows(GTK_APPLICATION(application));
    GList *last = g_list_last(windows);
    if (last)
        gtk_window_present(last->data);
}

static void application_open(GApplication *application, GFile **files, int count, const char *hint, gpointer data)
{
    Run *run = data;
    if (!run->events)
        return;
    present_last(application);
    for (int i = 0; i < count; i++) {
        char *uri = g_file_get_uri(files[i]);
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_OPEN_URL};
        event.u.open_url.url = pgtk_str_from(uri);
        pam_desktop_event_queue_push(run->events, &event);
        g_free(uri);
    }
}

static void application_activate(GApplication *application, gpointer data)
{
    Run *run = data;
    pam_desktop_runtime_config *config = run->config;
    if (!config) {
        /* A second launch without a link: bring the application forward. */
        present_last(application);
        return;
    }
    /* gtk_init set every category from the environment; the core formats and
       parses numbers as Rust does, with '.' whatever the user's locale. */
    setlocale(LC_NUMERIC, "C");
    run->config = NULL;
    pgtk_prepare_display();
    run->events = pam_desktop_event_queue_new();
    run->backend = pam_desktop_gtk_backend_new(GTK_APPLICATION(application), run->events);
    pam_desktop_backend backend = pam_desktop_gtk_backend(run->backend);
    /* PAM_DESKTOP_TRACE: a `.pdt` trace of this run (docs/trace-format.md). */
    const char *trace = g_getenv("PAM_DESKTOP_TRACE");
    bool traced = trace && *trace;
    if (traced) {
        if (!pd_trace_record_to(trace, config)) {
            run->failed = true;
            g_application_quit(application);
            return;
        }
        run->tracing.inner = backend;
        backend = pd_tracing_backend_make(&run->tracing);
    }
    char error[512] = {0};
    run->runtime = pam_desktop_runtime_start(backend, run->events, config, wake_pump, NULL, error, sizeof error);
    if (run->runtime && traced)
        schedule_capture(run);
    if (run->runtime) {
        pam_desktop_pump();
    } else {
        fprintf(stderr, "pam-desktop: could not start the PHP worker: %s\n", error);
        run->failed = true;
        g_application_quit(application);
    }
}

/* Runs a PAM Desktop application on GTK until its window closes. */
int pam_desktop_gtk_run(const char *application_id, pam_desktop_runtime_config *config)
{
    pgtk_skip_gpu_stacks(gtk_get_minor_version(), pgtk_gpu_device());
    skip_a11y_without_bus();
    /* One instance per application: a second launch hands its URL over. */
    bool single = pam_desktop_runtime_config_single_instance(config);
    GtkApplication *application =
        gtk_application_new(application_id, single ? G_APPLICATION_HANDLES_OPEN : G_APPLICATION_NON_UNIQUE);
    if (single && g_application_register(G_APPLICATION(application), NULL, NULL) &&
        g_application_get_is_remote(G_APPLICATION(application))) {
        /* Running a remote application forwards its arguments and returns. */
        const char *url = pam_desktop_runtime_config_launch_url(config);
        char *arguments[3] = {"pam-desktop", (char *)url, NULL};
        g_application_run(G_APPLICATION(application), url ? 2 : 1, arguments);
        g_object_unref(application);
        return 0;
    }
    Run run = {.config = config, .application = G_APPLICATION(application)};
    g_signal_connect(application, "open", G_CALLBACK(application_open), &run);
    g_signal_connect(application, "activate", G_CALLBACK(application_activate), &run);
    char *arguments[1] = {NULL};
    int status = g_application_run(G_APPLICATION(application), 0, arguments);
    if (run.runtime)
        pam_desktop_runtime_free(run.runtime);
    pd_trace_finish();
    pam_desktop_gtk_backend_free(run.backend);
    if (run.events)
        pam_desktop_event_queue_free(run.events);
    g_object_unref(application);
    return run.failed || status != 0 ? 1 : 0;
}

/* Renders the content of `window` (without decorations) to a PNG file, as
   the trace harness's `GtkBackend::capture_window` does. */
bool pam_desktop_gtk_capture_window(PgtkBackend *self, pam_desktop_window_id window, const char *path, char **error)
{
    WindowEntry *entry = window_of(self, window);
    if (!entry) {
        *error = g_strdup_printf("no window %u", window);
        return false;
    }
    GtkWidget *widget = GTK_WIDGET(entry->host);
    int width = gtk_widget_get_width(widget), height = gtk_widget_get_height(widget);
    if (width <= 0 || height <= 0) {
        *error = g_strdup("the window is not laid out");
        return false;
    }
    GdkPaintable *paintable = gtk_widget_paintable_new(widget);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, GDK_SNAPSHOT(snapshot), (double)width, (double)height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    g_object_unref(paintable);
    if (!node) {
        *error = g_strdup("the window painted nothing");
        return false;
    }
    GtkNative *native = gtk_widget_get_native(widget);
    GskRenderer *renderer = native ? gtk_native_get_renderer(native) : NULL;
    if (!renderer) {
        gsk_render_node_unref(node);
        *error = g_strdup("the window has no renderer");
        return false;
    }
    graphene_rect_t bounds = GRAPHENE_RECT_INIT(0.0f, 0.0f, (float)width, (float)height);
    GdkTexture *texture = gsk_renderer_render_texture(renderer, node, &bounds);
    gsk_render_node_unref(node);
    bool saved = pgtk_save_capture_png(texture, path);
    if (saved && g_getenv("PGTK_CHECK_PNG")) {
        char *reference = g_strconcat(path, ".gtk.png", NULL);
        gdk_texture_save_to_png(texture, reference);
        g_free(reference);
    }
    if (!saved)
        saved = gdk_texture_save_to_png(texture, path);
    g_object_unref(texture);
    if (!saved)
        *error = g_strdup_printf("could not write %s", path);
    return saved;
}

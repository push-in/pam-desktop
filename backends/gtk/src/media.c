/* The media player of a `Media` view: a GtkMediaFile (GStreamer) shown by a
   picture, with GTK's transport controls over it. Port of
   crates/pam-desktop-gtk/src/media.rs. */
#include "gtk_backend.h"

#include <string.h>

#define MICROSECONDS 1000000.0

typedef struct {
    int refs;
    pam_desktop_node_id id;
    pam_desktop_event_queue *events;
    /* Position to start at once the stream is prepared, in seconds. */
    double start_at;
    /* Whether the stream should play once prepared. */
    bool play_when_ready;
    bool rendered;
    bool hovered;
    GWeakRef revealer;
} Shared;

struct PgtkMediaHost {
    Shared *shared;
    GtkWidget *overlay;
    GtkPicture *picture;
    GtkMediaControls *controls;
    GtkRevealer *revealer;
    GtkMediaFile *stream;
    gulong handlers[5];
    /* What the player was last asked to be. */
    bool has_state;
    pam_desktop_media_source_kind source_kind;
    char *source;
    uint32_t seek_serial;
};

static Shared *shared_ref(Shared *shared)
{
    shared->refs++;
    return shared;
}

static void shared_unref(gpointer data)
{
    Shared *shared = data;
    if (--shared->refs > 0)
        return;
    g_weak_ref_clear(&shared->revealer);
    g_free(shared);
}

static void shared_closure_unref(gpointer data, GClosure *closure) { shared_unref(data); }

static void push_media(Shared *shared, pam_desktop_media_event media)
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_MEDIA};
    event.u.media.id = shared->id;
    event.u.media.event = media;
    pam_desktop_event_queue_push(shared->events, &event);
}

static void entered(GtkEventControllerMotion *motion, double x, double y, gpointer data)
{
    Shared *shared = data;
    shared->hovered = true;
    GtkRevealer *revealer = g_weak_ref_get(&shared->revealer);
    if (revealer) {
        gtk_revealer_set_reveal_child(revealer, gtk_widget_get_visible(GTK_WIDGET(revealer)));
        g_object_unref(revealer);
    }
}

static void left(GtkEventControllerMotion *motion, gpointer data)
{
    Shared *shared = data;
    shared->hovered = false;
    GtkRevealer *revealer = g_weak_ref_get(&shared->revealer);
    if (revealer) {
        gtk_revealer_set_reveal_child(revealer, FALSE);
        g_object_unref(revealer);
    }
}

PgtkMediaHost *pgtk_media_new(pam_desktop_node_id id, PamView *container, pam_desktop_event_queue *events)
{
    PgtkMediaHost *host = g_new0(PgtkMediaHost, 1);
    Shared *shared = g_new0(Shared, 1);
    shared->refs = 1;
    shared->id = id;
    shared->events = events;
    host->shared = shared;
    GtkWidget *picture = gtk_picture_new();
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    pgtk_set_content_fit(GTK_PICTURE(picture), PAM_DESKTOP_IMAGE_FIT_COVER);
    GtkWidget *controls = gtk_media_controls_new(NULL);
    GtkWidget *revealer = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(revealer), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_widget_set_valign(revealer, GTK_ALIGN_END);
    gtk_revealer_set_child(GTK_REVEALER(revealer), controls);
    gtk_widget_add_css_class(controls, "osd");
    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), picture);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), revealer);
    gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_parent(overlay, GTK_WIDGET(container));
    g_weak_ref_init(&shared->revealer, revealer);
    /* The controls show while the pointer is over the player. */
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect_data(motion, "enter", G_CALLBACK(entered), shared_ref(shared), shared_closure_unref, 0);
    g_signal_connect_data(motion, "leave", G_CALLBACK(left), shared_ref(shared), shared_closure_unref, 0);
    gtk_widget_add_controller(overlay, motion);
    host->overlay = overlay;
    host->picture = GTK_PICTURE(picture);
    host->controls = GTK_MEDIA_CONTROLS(controls);
    host->revealer = GTK_REVEALER(revealer);
    return host;
}

GtkWidget *pgtk_media_widget(PgtkMediaHost *host) { return host->overlay; }

/* Stops the player and frees its decoder. */
static void release(PgtkMediaHost *host)
{
    if (host->stream) {
        GtkMediaFile *stream = host->stream;
        host->stream = NULL;
        for (int i = 0; i < 5; i++)
            if (host->handlers[i])
                g_signal_handler_disconnect(stream, host->handlers[i]);
        memset(host->handlers, 0, sizeof host->handlers);
        gtk_media_stream_set_playing(GTK_MEDIA_STREAM(stream), FALSE);
        gtk_media_controls_set_media_stream(host->controls, NULL);
        gtk_picture_set_paintable(host->picture, NULL);
        gtk_media_file_clear(stream);
        g_object_unref(stream);
    }
    host->shared->rendered = false;
}

static void prepared(GObject *object, GParamSpec *pspec, gpointer data)
{
    Shared *shared = data;
    GtkMediaStream *stream = GTK_MEDIA_STREAM(object);
    if (!gtk_media_stream_is_prepared(stream))
        return;
    double duration = (double)gtk_media_stream_get_duration(stream) / MICROSECONDS;
    pam_desktop_media_event ready = {PAM_DESKTOP_MEDIA_READY, 0, 0, 0.0, false, {"", 0}};
    ready.width = (uint32_t)MAX(gdk_paintable_get_intrinsic_width(GDK_PAINTABLE(stream)), 0);
    ready.height = (uint32_t)MAX(gdk_paintable_get_intrinsic_height(GDK_PAINTABLE(stream)), 0);
    ready.duration = fmax(duration, 0.0);
    push_media(shared, ready);
    double start = shared->start_at;
    if (start > 0.0 && gtk_media_stream_is_seekable(stream))
        gtk_media_stream_seek(stream, pgtk_f64_to_i64(start * MICROSECONDS));
    if (shared->play_when_ready)
        gtk_media_stream_play(stream);
}

static void ended(GObject *object, GParamSpec *pspec, gpointer data)
{
    GtkMediaStream *stream = GTK_MEDIA_STREAM(object);
    if (gtk_media_stream_get_ended(stream) && !gtk_media_stream_get_loop(stream)) {
        pam_desktop_media_event event = {PAM_DESKTOP_MEDIA_ENDED, 0, 0, 0.0, false, {"", 0}};
        push_media(data, event);
    }
}

static void failed(GObject *object, GParamSpec *pspec, gpointer data)
{
    const GError *error = gtk_media_stream_get_error(GTK_MEDIA_STREAM(object));
    if (!error)
        return;
    char *message = g_strdup_printf("Media playback failed (%s)", error->message);
    pam_desktop_media_event event = {PAM_DESKTOP_MEDIA_FAILED, 0, 0, 0.0, false, pgtk_str_from(message)};
    push_media(data, event);
    g_free(message);
}

static void playing(GObject *object, GParamSpec *pspec, gpointer data)
{
    pam_desktop_media_event event = {PAM_DESKTOP_MEDIA_PLAYING, 0, 0, 0.0,
                                     gtk_media_stream_get_playing(GTK_MEDIA_STREAM(object)), {"", 0}};
    push_media(data, event);
}

static void invalidated(GdkPaintable *paintable, gpointer data)
{
    Shared *shared = data;
    GtkMediaStream *stream = GTK_MEDIA_STREAM(paintable);
    /* The first new contents after preparation is the first frame. */
    if (!shared->rendered && gtk_media_stream_is_prepared(stream) && gtk_media_stream_has_video(stream)) {
        shared->rendered = true;
        pam_desktop_media_event event = {PAM_DESKTOP_MEDIA_RENDERED, 0, 0, 0.0, false, {"", 0}};
        push_media(shared, event);
    }
}

static void open_source(PgtkMediaHost *host, pam_desktop_media_source_kind kind, const char *source)
{
    GtkMediaFile *stream;
    if (kind == PAM_DESKTOP_MEDIA_SOURCE_FILE) {
        stream = GTK_MEDIA_FILE(gtk_media_file_new_for_filename(source));
    } else {
        GFile *file = g_file_new_for_uri(source);
        stream = GTK_MEDIA_FILE(gtk_media_file_new_for_file(file));
        g_object_unref(file);
    }
    Shared *shared = host->shared;
    host->handlers[0] = g_signal_connect_data(stream, "notify::prepared", G_CALLBACK(prepared), shared_ref(shared),
                                              shared_closure_unref, 0);
    host->handlers[1] = g_signal_connect_data(stream, "notify::ended", G_CALLBACK(ended), shared_ref(shared),
                                              shared_closure_unref, 0);
    host->handlers[2] = g_signal_connect_data(stream, "notify::error", G_CALLBACK(failed), shared_ref(shared),
                                              shared_closure_unref, 0);
    host->handlers[3] = g_signal_connect_data(stream, "notify::playing", G_CALLBACK(playing), shared_ref(shared),
                                              shared_closure_unref, 0);
    host->handlers[4] = g_signal_connect_data(stream, "invalidate-contents", G_CALLBACK(invalidated),
                                              shared_ref(shared), shared_closure_unref, 0);
    gtk_picture_set_paintable(host->picture, GDK_PAINTABLE(stream));
    gtk_media_controls_set_media_stream(host->controls, GTK_MEDIA_STREAM(stream));
    host->stream = stream;
}

void pgtk_media_apply(PgtkMediaHost *host, const pam_desktop_media_state *state)
{
    bool has_source = state->source_kind != PAM_DESKTOP_MEDIA_SOURCE_NONE;
    bool source_changed = !host->has_state || host->source_kind != state->source_kind ||
                          (has_source && strcmp(host->source, state->source.ptr) != 0);
    bool seek_changed = host->has_state && host->seek_serial != state->seek_serial;
    Shared *shared = host->shared;
    double seek = fmax(state->seek_position, 0.0);
    if (source_changed) {
        release(host);
        shared->start_at = seek;
        shared->play_when_ready = state->playing;
        if (has_source)
            open_source(host, state->source_kind, state->source.ptr);
    }
    shared->play_when_ready = state->playing;
    pgtk_set_content_fit(host->picture, state->fit);
    gtk_widget_set_visible(GTK_WIDGET(host->revealer), state->controls);
    gtk_revealer_set_reveal_child(host->revealer, state->controls && shared->hovered);
    if (host->stream) {
        GtkMediaStream *stream = GTK_MEDIA_STREAM(host->stream);
        gtk_media_stream_set_loop(stream, state->looping);
        gtk_media_stream_set_muted(stream, state->muted);
        gtk_media_stream_set_volume(stream, (double)state->volume);
        if (seek_changed && !source_changed) {
            if (gtk_media_stream_is_prepared(stream)) {
                if (gtk_media_stream_is_seekable(stream))
                    gtk_media_stream_seek(stream, pgtk_f64_to_i64(seek * MICROSECONDS));
            } else {
                shared->start_at = seek;
            }
        }
        if (gtk_media_stream_is_prepared(stream) && gtk_media_stream_get_playing(stream) != state->playing) {
            /* A finished stream restarts from the beginning. */
            if (state->playing && gtk_media_stream_get_ended(stream) && gtk_media_stream_is_seekable(stream))
                gtk_media_stream_seek(stream, 0);
            gtk_media_stream_set_playing(stream, state->playing);
        }
    }
    host->has_state = true;
    host->source_kind = state->source_kind;
    g_free(host->source);
    host->source = g_strndup(state->source.ptr, state->source.len);
    host->seek_serial = state->seek_serial;
}

bool pgtk_media_position(PgtkMediaHost *host, double *position, double *duration)
{
    if (!host->stream || !gtk_media_stream_is_prepared(GTK_MEDIA_STREAM(host->stream)))
        return false;
    GtkMediaStream *stream = GTK_MEDIA_STREAM(host->stream);
    *position = (double)gtk_media_stream_get_timestamp(stream) / MICROSECONDS;
    *duration = fmax((double)gtk_media_stream_get_duration(stream) / MICROSECONDS, 0.0);
    return true;
}

void pgtk_media_destroy(PgtkMediaHost *host)
{
    release(host);
    gtk_widget_unparent(host->overlay);
    shared_unref(host->shared);
    g_free(host->source);
    g_free(host);
}

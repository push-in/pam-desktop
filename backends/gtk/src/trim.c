/* Gives the heap memory freed by the interface back to the system once the
   windows settle. Port of crates/pam-desktop-gtk/src/trim.rs. */
#include "gtk_backend.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif

/* Quiet time after the last painted frame before the heap is trimmed. */
#define SETTLE_MS 500
/* The one later look at the heap after a pause. */
#define FOLLOW_UP_MS 3000
/* Free heap memory below this is not worth a trim. */
#define WORTH_TRIMMING ((size_t)1 << 20)

static bool has_last_paint;
static gint64 last_paint_us;
static bool armed;

static void release(void)
{
#ifdef __GLIBC__
    static bool has_left;
    static size_t left;
#if __GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33)
    size_t free_bytes = mallinfo2().fordblks;
#else
    size_t free_bytes = (size_t)mallinfo().fordblks;
#endif
    if (!has_left || free_bytes >= left + WORTH_TRIMMING) {
        malloc_trim(0);
#if __GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33)
        left = mallinfo2().fordblks;
#else
        left = (size_t)mallinfo().fordblks;
#endif
        has_left = true;
    }
#endif
}

static gboolean follow_up(gpointer data)
{
    (void)data;
    if (!armed)
        release();
    return G_SOURCE_REMOVE;
}

static void arm(guint delay_ms);

static gboolean settled(gpointer data)
{
    (void)data;
    gint64 quiet_ms = has_last_paint ? (g_get_monotonic_time() - last_paint_us) / 1000 : SETTLE_MS;
    if (quiet_ms < SETTLE_MS) {
        arm((guint)(SETTLE_MS - quiet_ms));
        return G_SOURCE_REMOVE;
    }
    armed = false;
    release();
    g_timeout_add(FOLLOW_UP_MS, follow_up, NULL);
    return G_SOURCE_REMOVE;
}

static void arm(guint delay_ms)
{
    g_timeout_add(delay_ms, settled, NULL);
}

static void painted(GdkFrameClock *clock, gpointer data)
{
    (void)clock;
    (void)data;
    has_last_paint = true;
    last_paint_us = g_get_monotonic_time();
    if (!armed) {
        armed = true;
        arm(SETTLE_MS);
    }
}

static void realized(GtkWidget *widget, gpointer data)
{
    (void)data;
    GdkFrameClock *clock = gtk_widget_get_frame_clock(widget);
    if (clock)
        g_signal_connect(clock, "after-paint", G_CALLBACK(painted), NULL);
}

void pgtk_trim_watch(GtkWidget *window)
{
    g_signal_connect(window, "realize", G_CALLBACK(realized), NULL);
}

/* Backend events pushed later (glib::idle_add_local_full in the Rust
   backend): the event and the strings it points to are copied first. */
#include "gtk_backend.h"

#include <string.h>

typedef struct {
    pam_desktop_event_queue *queue;
    pam_desktop_backend_event event;
    pam_desktop_str action; /* NOTIFICATION_ACTIVATED */
    pam_desktop_str *paths; /* FILES_DROPPED */
} Later;

static void own(pam_desktop_str *text) { *text = pgtk_str_dup(*text); }

static Later *later_new(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event)
{
    Later *later = g_new0(Later, 1);
    later->queue = queue;
    later->event = *event;
    pam_desktop_backend_event *copy = &later->event;
    switch (event->kind) {
    case PAM_DESKTOP_EVENT_KEY: own(&copy->u.key.key); break;
    case PAM_DESKTOP_EVENT_INPUT: own(&copy->u.input.event.text); break;
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED: own(&copy->u.text_committed.text); break;
    case PAM_DESKTOP_EVENT_MENU_ACTION: own(&copy->u.menu_action.id); break;
    case PAM_DESKTOP_EVENT_SHORTCUT: own(&copy->u.shortcut.id); break;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        own(&copy->u.notification_activated.id);
        if (event->u.notification_activated.action) {
            later->action = pgtk_str_dup(*event->u.notification_activated.action);
            copy->u.notification_activated.action = &later->action;
        }
        break;
    case PAM_DESKTOP_EVENT_FILES_DROPPED: {
        size_t count = event->u.files_dropped.paths.count;
        later->paths = g_new0(pam_desktop_str, count + 1);
        for (size_t i = 0; i < count; i++)
            later->paths[i] = pgtk_str_dup(event->u.files_dropped.paths.items[i]);
        copy->u.files_dropped.paths.items = later->paths;
        break;
    }
    case PAM_DESKTOP_EVENT_OPEN_URL: own(&copy->u.open_url.url); break;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED: own(&copy->u.text_dropped.text); break;
    case PAM_DESKTOP_EVENT_MEDIA: own(&copy->u.media.event.message); break;
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        own(&copy->u.web_view.event.message);
        own(&copy->u.web_view.event.url);
        break;
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION: own(&copy->u.accessibility_action.name); break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED: own(&copy->u.image_failed.message); break;
    default: break;
    }
    return later;
}

static void later_free(Later *later)
{
    pam_desktop_backend_event *event = &later->event;
    switch (event->kind) {
    case PAM_DESKTOP_EVENT_KEY: pgtk_str_clear(&event->u.key.key); break;
    case PAM_DESKTOP_EVENT_INPUT: pgtk_str_clear(&event->u.input.event.text); break;
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED: pgtk_str_clear(&event->u.text_committed.text); break;
    case PAM_DESKTOP_EVENT_MENU_ACTION: pgtk_str_clear(&event->u.menu_action.id); break;
    case PAM_DESKTOP_EVENT_SHORTCUT: pgtk_str_clear(&event->u.shortcut.id); break;
    case PAM_DESKTOP_EVENT_NOTIFICATION_ACTIVATED:
        pgtk_str_clear(&event->u.notification_activated.id);
        if (event->u.notification_activated.action)
            pgtk_str_clear(&later->action);
        break;
    case PAM_DESKTOP_EVENT_FILES_DROPPED:
        for (size_t i = 0; i < event->u.files_dropped.paths.count; i++)
            pgtk_str_clear(&later->paths[i]);
        g_free(later->paths);
        break;
    case PAM_DESKTOP_EVENT_OPEN_URL: pgtk_str_clear(&event->u.open_url.url); break;
    case PAM_DESKTOP_EVENT_TEXT_DROPPED: pgtk_str_clear(&event->u.text_dropped.text); break;
    case PAM_DESKTOP_EVENT_MEDIA: pgtk_str_clear(&event->u.media.event.message); break;
    case PAM_DESKTOP_EVENT_WEB_VIEW:
        pgtk_str_clear(&event->u.web_view.event.message);
        pgtk_str_clear(&event->u.web_view.event.url);
        break;
    case PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION: pgtk_str_clear(&event->u.accessibility_action.name); break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED: pgtk_str_clear(&event->u.image_failed.message); break;
    default: break;
    }
    g_free(later);
}

static void push_later(gpointer data)
{
    Later *later = data;
    pam_desktop_event_queue_push(later->queue, &later->event);
}

void pgtk_push_later(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event, gint priority)
{
    pgtk_idle_once_full(priority, push_later, later_new(queue, event), (GDestroyNotify)later_free);
}

/* A copy that outlives the call (free with pgtk_event_free). */
pam_desktop_backend_event *pgtk_event_copy(const pam_desktop_backend_event *event)
{
    Later *later = later_new(NULL, event);
    return &later->event;
}

void pgtk_event_free(pam_desktop_backend_event *event)
{
    later_free((Later *)((char *)event - offsetof(Later, event)));
}

/* AppKit copy: from pam-desktop-s9-win32 backends/win32/replay/core_events.c (stage 9, commit 5907ac0),
   unchanged. The lead keeps one copy at merge time. */
/* The core services the backend calls, for the replay (no runtime): the
 * event queue logs events and remembers decoded images; the pump does
 * nothing. Mirrors pam-desktop-s6-gtk backends/gtk/replay/replay.c. */
#include "replay.h"

pam_desktop_event_queue *pam_desktop_event_queue_new(void) { return calloc(1, sizeof(pam_desktop_event_queue)); }

void pam_desktop_event_queue_free(pam_desktop_event_queue *queue)
{
    if (!queue)
        return;
    free(queue->decoded);
    free(queue);
}

bool replay_decoded(const pam_desktop_event_queue *queue, uint64_t key)
{
    for (size_t i = 0; i < queue->decoded_len; i++)
        if (queue->decoded[i] == key)
            return true;
    return false;
}

void pam_desktop_event_queue_push(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event)
{
    if (event->kind == PAM_DESKTOP_EVENT_IMAGE_LOADED || event->kind == PAM_DESKTOP_EVENT_IMAGE_FAILED) {
        uint64_t key = event->kind == PAM_DESKTOP_EVENT_IMAGE_LOADED ? event->u.image_loaded.key
                                                                     : event->u.image_failed.key;
        if (queue->decoded_len == queue->decoded_cap) {
            queue->decoded_cap = queue->decoded_cap ? queue->decoded_cap * 2 : 16;
            queue->decoded = realloc(queue->decoded, queue->decoded_cap * sizeof(uint64_t));
        }
        queue->decoded[queue->decoded_len++] = key;
    }
    queue->count++;
    if (queue->log) {
        char *line = pdt_event_line(event);
        fprintf(queue->log, "%s\n", line);
        fflush(queue->log);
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

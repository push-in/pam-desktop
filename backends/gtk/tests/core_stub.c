/* Test stand-ins for the core services of pam_desktop_backend.h (the C core
   of stage 5 provides them in the application): the queue records a copy of
   every event so tests can read the stream. */
#include "../src/gtk_backend.h"
#include "core_stub.h"

struct pam_desktop_event_queue {
    GPtrArray *events; /* pam_desktop_backend_event* (pgtk_event_copy) */
};

pam_desktop_event_queue *pam_desktop_event_queue_new(void)
{
    pam_desktop_event_queue *queue = g_new0(pam_desktop_event_queue, 1);
    queue->events = g_ptr_array_new_with_free_func((GDestroyNotify)pgtk_event_free);
    return queue;
}

void pam_desktop_event_queue_free(pam_desktop_event_queue *queue)
{
    if (!queue)
        return;
    g_ptr_array_unref(queue->events);
    g_free(queue);
}

void pam_desktop_event_queue_push(pam_desktop_event_queue *queue, const pam_desktop_backend_event *event)
{
    g_ptr_array_add(queue->events, pgtk_event_copy(event));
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
    g_strlcpy(error, "no core in the unit tests", error_capacity);
    return NULL;
}

bool pam_desktop_runtime_finished(const pam_desktop_runtime *runtime) { return true; }

void pam_desktop_runtime_free(pam_desktop_runtime *runtime) {}

size_t test_queue_count(const pam_desktop_event_queue *queue) { return queue->events->len; }

const pam_desktop_backend_event *test_queue_event(const pam_desktop_event_queue *queue, size_t index)
{
    return queue->events->pdata[index];
}

void test_queue_clear(pam_desktop_event_queue *queue) { g_ptr_array_set_size(queue->events, 0); }

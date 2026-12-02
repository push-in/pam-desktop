#ifndef PGTK_CORE_STUB_H
#define PGTK_CORE_STUB_H
#include "../include/pam_desktop_backend.h"
size_t test_queue_count(const pam_desktop_event_queue *queue);
const pam_desktop_backend_event *test_queue_event(const pam_desktop_event_queue *queue, size_t index);
void test_queue_clear(pam_desktop_event_queue *queue);
#endif

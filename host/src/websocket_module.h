/* `websocket`: text WebSockets for PHP (port of modules/websocket.rs). */
#ifndef PAM_HOST_WEBSOCKET_MODULE_H
#define PAM_HOST_WEBSOCKET_MODULE_H

#include <stdbool.h>
#include <stddef.h>

#include "module_assumed.h"

pam_module *pam_websocket_module_new(bool development);
/* For tests: threads still running. */
size_t pam_websocket_active(pam_module *module);
size_t pam_websocket_connections(pam_module *module);

/* For tests: the event queue on its own. */
typedef struct pam_ws_events pam_ws_events;
pam_ws_events *pam_ws_events_new(void);
bool pam_ws_events_offer(pam_ws_events *events, long kind, const char *text);
void pam_ws_events_next(pam_ws_events *events, pam_reply *reply);
void pam_ws_events_release(pam_ws_events *events);

/* base64(SHA-1(text)): the Sec-WebSocket-Accept of `key + GUID` (tests). */
void pam_ws_accept_digest(const char *text, char out[29]);

#endif

/* Test-only helpers of the stand-ins (not part of any assumed interface). */
#ifndef PAM_STANDIN_H
#define PAM_STANDIN_H

#include <stdbool.h>
#include <stdint.h>

#include "pam_module_assumed.h"

/* Reply::channel(): a reply whose answer is read from the receiver. */
typedef struct pam_reply_receiver pam_reply_receiver;
pam_reply *pam_reply_channel(pam_reply_receiver **receiver);
/* Waits up to timeout_ms (-1: forever). true with the answer; false on
 * timeout (the receiver stays usable) or when the reply was dropped
 * (*dropped set). payload is malloc'd (NUL-terminated for convenience). */
bool pam_reply_receiver_wait(pam_reply_receiver *receiver, int timeout_ms,
                             uint8_t *status, uint8_t **payload, size_t *length,
                             bool *dropped);
void pam_reply_receiver_free(pam_reply_receiver *receiver);

bool pam_wiremap_insert_float(pam_wiremap *map, const char *key, double value);

#endif

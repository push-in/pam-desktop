/* ASSUMED interfaces of other render core stages, as the stage 5h modules use
 * them. To reconcile at merge time (delete this header and
 * src/modules_assumed.c, include the real ones):
 *
 *   - Stage 5b (pd_runtime.h, runtime.c, runtime_modules.c): `pd_inbox`,
 *     `pd_inbound` (only the MODULE_RESULT fields here), `pd_reply` and its
 *     functions, `pd_host_module`, PD_MODULE_SUCCESS/FAILURE. The
 *     declarations below are copied from 5b's pd_runtime.h unchanged.
 *     One addition 5b does not export yet: `pd_inbox_take` (runtime.c has it
 *     as the static `inbox_take`); the module tests and the parity driver
 *     read replies through it, as Rust's tests use `Reply::channel()`.
 *   - Stage 5e (pd_input_format.h): `pd_system_locale` (input_format.rs
 *     `system_locale`), used by `locale_tag`.
 */
#ifndef PD_MODULES_ASSUMED_H
#define PD_MODULES_ASSUMED_H

#include "pam_desktop_backend.h"
#include "pd_base.h"

struct pd_wiremap;

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PD_RUNTIME_H

#define PD_MODULE_SUCCESS 1
#define PD_MODULE_FAILURE 2

/* `Inbound` (runtime.rs); only module results matter to the modules. */
typedef enum pd_inbound_kind {
    PD_INBOUND_WORKER = 0,
    PD_INBOUND_MODULE_RESULT /* generation, request, status, payload */
} pd_inbound_kind;

typedef struct pd_inbound {
    pd_inbound_kind kind;
    uint64_t generation;
    uint64_t request;
    uint8_t status;
    uint8_t *payload;
    size_t payload_len;
    struct pd_inbound *next;
} pd_inbound;

pd_inbound *pd_inbound_new(pd_inbound_kind kind);
void pd_inbound_free(pd_inbound *item);
void pd_inbound_list_free(pd_inbound *list);

typedef struct pd_inbox pd_inbox;

pd_inbox *pd_inbox_new(pam_desktop_waker waker, void *waker_context);
pd_inbox *pd_inbox_retain(pd_inbox *inbox);
void pd_inbox_release(pd_inbox *inbox);
/* Takes `item`. Any thread. */
void pd_inbox_post(pd_inbox *inbox, pd_inbound *item);

/* Answers one module request exactly once, from any thread; tagged with the
 * worker generation that asked. Holds a reference on the inbox until sent
 * (or dropped unanswered with pd_reply_drop). */
typedef struct pd_reply {
    pd_inbox *inbox;
    uint64_t generation;
    uint64_t request;
} pd_reply;

pd_reply pd_reply_new(pd_inbox *inbox, uint64_t generation, uint64_t request);
/* Copies `payload`. */
void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len);
void pd_reply_done(pd_reply reply);
void pd_reply_map(pd_reply reply, const struct pd_wiremap *map);
void pd_reply_failure(pd_reply reply, const char *message);
void pd_reply_failuref(pd_reply reply, const char *format, ...);
void pd_reply_drop(pd_reply reply);

/* A native module (`Module`): what PHP reaches through `pam_desktop_call`. */
typedef struct pd_host_module pd_host_module;
struct pd_host_module {
    void (*call)(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply);
    void (*reset)(pd_host_module *self); /* may be NULL */
    void (*free)(pd_host_module *self);
};

#endif /* PD_RUNTIME_H */

/* PROPOSED for 5b: takes every posted item in posting order (NULL when
 * none); the caller frees them with pd_inbound_list_free. */
pd_inbound *pd_inbox_take(pd_inbox *inbox);

/* Stage 5e: `input_format::system_locale()`. */
pd_string pd_system_locale(void);

#ifdef __cplusplus
}
#endif

#endif

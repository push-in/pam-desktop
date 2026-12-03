/* The module contract of the C render core, as the host adapters use it.
 *
 * ASSUMED INTERFACE, copied declaration for declaration from the core's
 * `core/include/pd_runtime.h` and `pd_base.h` (norust/core-integration):
 * `pd_str`, `pd_reply` (passed by value: inbox + generation + request),
 * `pd_reply_send`/`pd_reply_drop` and `pd_host_module`. Build with
 * -DPAM_HOST_WITH_CORE and the core's include directory to use the real
 * header instead (`make core-check`); delete this copy once the host and the
 * core build together. */
#ifndef PAM_HOST_CORE_ASSUMED_H
#define PAM_HOST_CORE_ASSUMED_H

#ifdef PAM_HOST_WITH_CORE
#include "pd_runtime.h"
#else

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PD_MODULE_SUCCESS 1
#define PD_MODULE_FAILURE 2

/* borrowed UTF-8 text (Rust `&str`), not NUL terminated */
typedef struct pd_str {
    const char *ptr;
    size_t len;
} pd_str;

static inline pd_str pd_str_make(const char *ptr, size_t len) {
    pd_str s = {ptr, len};
    return s;
}

typedef struct pd_inbox pd_inbox;

/* Answers one module request exactly once, from any thread. */
typedef struct pd_reply {
    pd_inbox *inbox;
    uint64_t generation;
    uint64_t request;
} pd_reply;

/* Copies `payload`. */
void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len);
void pd_reply_drop(pd_reply reply);

/* A native module (`Module`), owned by the runtime once registered. */
typedef struct pd_host_module pd_host_module;
struct pd_host_module {
    void (*call)(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply);
    void (*reset)(pd_host_module *self); /* may be NULL */
    void (*free)(pd_host_module *self);
};

#endif
#endif

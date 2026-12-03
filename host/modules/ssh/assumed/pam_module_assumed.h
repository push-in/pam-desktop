/* ASSUMED interface (the C module registry and Reply belong to stage 5h/7:
 * crates/pam-desktop-ui/src/modules/mod.rs). Written against the Rust API.
 *
 * A module answers each request exactly once through its reply, from any
 * thread and at any later time. Answering consumes the reply; dropping it
 * without an answer is pam_reply_drop (Rust: dropping Reply). All pam_reply_*
 * functions are thread-safe.
 */
#ifndef PAM_MODULE_ASSUMED_H
#define PAM_MODULE_ASSUMED_H

#include <stddef.h>
#include <stdint.h>

#include "pam_wiremap_assumed.h"

#ifdef __cplusplus
extern "C" {
#endif

/* runtime.rs MODULE_SUCCESS / MODULE_FAILURE */
#define PAM_MODULE_SUCCESS 1u
#define PAM_MODULE_FAILURE 2u

typedef struct pam_reply pam_reply;

/* Success with a raw payload (copied). */
void pam_reply_success(pam_reply *reply, const uint8_t *payload, size_t length);
/* Success with an empty payload (Reply::done). */
void pam_reply_done(pam_reply *reply);
/* Success with an encoded WireMap (Reply::map). */
void pam_reply_map(pam_reply *reply, const pam_wiremap *map);
/* Failure with a message (UTF-8, copied). */
void pam_reply_failure(pam_reply *reply, const char *message);
/* Never answers. */
void pam_reply_drop(pam_reply *reply);

/* A module as the registry holds it (Rust: Box<dyn Module>). */
typedef struct pam_module {
    void *self;
    /* method is NUL-terminated; payload is a WireMap (empty = empty map). */
    void (*call)(void *self, const char *method, const uint8_t *payload,
                 size_t length, pam_reply *reply);
    /* The PHP worker restarted (Module::reset). */
    void (*reset)(void *self);
    /* Drop. */
    void (*destroy)(void *self);
} pam_module;

/* Module::request_map: an empty payload is an empty map. NULL with *error
 * set to the WireMapError text otherwise. */
pam_wiremap *pam_request_map(const uint8_t *payload, size_t length,
                             const char **error);

/* support.rs uuid(): a random version 4 UUID, 36 characters + NUL. */
void pam_uuid(char out[37]);

#ifdef __cplusplus
}
#endif
#endif

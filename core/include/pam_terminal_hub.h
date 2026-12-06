/* The terminal hub of the render core (stage 5g): the C port of
 * crates/pam-desktop-ui/src/modules/terminal.rs. Terminal byte routing that
 * does not pass through PHP.
 *
 * Producers (an ssh shell) register a channel with an input vtable and push
 * output with pam_terminal_channel_output; consumers (a native terminal
 * element) subscribe to it: they get the recent output kept in a bounded
 * ring, then every new chunk through their callback, and write keystrokes
 * back with pam_terminal_hub_write / _resize. Callbacks run on the
 * producer's thread, never under a lock of the hub. The hub never logs or
 * inspects bytes.
 *
 * Every declaration of host/modules/ssh/assumed/pam_terminal_hub_assumed.h
 * (stage 7b) is here unchanged: this header is its drop-in. The additions
 * are marked "extension". Thread safety: every function may be called from
 * any thread (pthreads).
 */
#ifndef PAM_TERMINAL_HUB_H
#define PAM_TERMINAL_HUB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Output kept per channel for a consumer that attaches later. */
#define PAM_TERMINAL_RING_BYTES (128u * 1024u)
/* Channels that may be registered at once in one hub. */
#define PAM_TERMINAL_MAX_CHANNELS 256u

typedef struct pam_terminal_hub pam_terminal_hub;
typedef struct pam_terminal_channel pam_terminal_channel;
typedef struct pam_terminal_subscription pam_terminal_subscription;

/* TerminalInput (Arc<dyn TerminalInput>): both calls queue and must not block.
 * The hub calls release once it holds the input no more (when the channel's
 * last reference, the hub's or the producer's, goes). */
typedef struct pam_terminal_input {
    void *context;
    bool (*write)(void *context, const uint8_t *bytes, size_t length);
    bool (*resize)(void *context, uint16_t cols, uint16_t rows);
    void (*release)(void *context);
} pam_terminal_input;

/* TerminalEvent: output (bytes, length) or exited (has_status, status). */
typedef enum { PAM_TERMINAL_OUTPUT = 1, PAM_TERMINAL_EXITED = 2 } pam_terminal_event_kind;
typedef struct pam_terminal_event {
    pam_terminal_event_kind kind;
    const uint8_t *bytes;
    size_t length;
    bool has_status;
    int64_t status;
} pam_terminal_event;
typedef void (*pam_terminal_subscriber)(void *context, const pam_terminal_event *event);

typedef enum { PAM_TERMINAL_SUBSCRIBED = 0, PAM_TERMINAL_UNKNOWN = 1, PAM_TERMINAL_BUSY = 2 } pam_terminal_subscribe_result;

/* NULL when out of memory. */
pam_terminal_hub *pam_terminal_hub_new(void);
/* Drops the hub's channels without telling their subscribers (as dropping
 * the Rust hub does); the producers' references stay valid. */
void pam_terminal_hub_free(pam_terminal_hub *hub);
/* TerminalHub::shared(): the hub of this process. */
pam_terminal_hub *pam_terminal_hub_shared(void);

/* register: NULL when the id is taken or the hub is full (the input is then
 * not retained: release is not called). The returned channel reference
 * belongs to the producer: pam_terminal_channel_release when done. */
pam_terminal_channel *pam_terminal_hub_register(pam_terminal_hub *hub, const char *id,
                                                const pam_terminal_input *input);
/* Removes a channel and tells its subscriber it ended. */
void pam_terminal_hub_unregister(pam_terminal_hub *hub, const char *id,
                                 bool has_status, int64_t status);
bool pam_terminal_hub_contains(pam_terminal_hub *hub, const char *id);
/* False when the channel is unknown or its input refused. */
bool pam_terminal_hub_write(pam_terminal_hub *hub, const char *id,
                            const uint8_t *bytes, size_t length);
bool pam_terminal_hub_resize(pam_terminal_hub *hub, const char *id,
                             uint16_t cols, uint16_t rows);

/* TerminalChannel::output: true when a subscriber received the bytes. Called
 * by a single producer thread at a time so chunks keep their order. */
bool pam_terminal_channel_output(pam_terminal_channel *channel,
                                 const uint8_t *bytes, size_t length);
bool pam_terminal_channel_has_subscriber(pam_terminal_channel *channel);
void pam_terminal_channel_release(pam_terminal_channel *channel);

/* Attaches a consumer (one at a time): UNKNOWN when no channel has that id
 * or it exited, BUSY when another consumer is attached. */
pam_terminal_subscribe_result pam_terminal_hub_subscribe(
    pam_terminal_hub *hub, const char *id, pam_terminal_subscriber subscriber,
    void *context, pam_terminal_subscription **out);
/* The output recorded before the subscription (at most RING_BYTES). Apply
 * it before the first callback is handled. */
const uint8_t *pam_terminal_subscription_backlog(const pam_terminal_subscription *s,
                                                 size_t *length);
/* Extension (TerminalSubscription::take_backlog): releases the backlog
 * buffer once it was applied. */
void pam_terminal_subscription_drop_backlog(pam_terminal_subscription *s);
/* Drop: detaches the consumer. When a callback of this subscription is
 * running on another thread, waits for it to return, so the context may be
 * freed right after (Rust keeps the closure alive through its Arc instead).
 * May be called from inside the callback. */
void pam_terminal_subscription_free(pam_terminal_subscription *s);

#ifdef __cplusplus
}
#endif
#endif

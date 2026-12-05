/* ASSUMED interface (the terminal hub belongs to the render core, stage 5g/5h:
 * crates/pam-desktop-ui/src/modules/terminal.rs). Written against the Rust API.
 *
 * Producers (an ssh shell) register a channel with an input vtable; consumers
 * (a native terminal element) subscribe to it. Callbacks run on the
 * producer's thread, never under a lock of the hub.
 */
#ifndef PAM_TERMINAL_HUB_ASSUMED_H
#define PAM_TERMINAL_HUB_ASSUMED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAM_TERMINAL_RING_BYTES (128u * 1024u)
#define PAM_TERMINAL_MAX_CHANNELS 256u

typedef struct pam_terminal_hub pam_terminal_hub;
typedef struct pam_terminal_channel pam_terminal_channel;
typedef struct pam_terminal_subscription pam_terminal_subscription;

/* TerminalInput (Arc<dyn TerminalInput>): both calls queue and must not block.
 * The hub calls release once it holds the input no more. */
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

pam_terminal_hub *pam_terminal_hub_new(void);
void pam_terminal_hub_free(pam_terminal_hub *hub);
/* TerminalHub::shared(): the hub of this process. */
pam_terminal_hub *pam_terminal_hub_shared(void);

/* register: NULL when the id is taken or the hub is full (the input is then
 * not retained: release is not called). The returned channel reference
 * belongs to the producer: pam_terminal_channel_release when done. */
pam_terminal_channel *pam_terminal_hub_register(pam_terminal_hub *hub, const char *id,
                                                const pam_terminal_input *input);
void pam_terminal_hub_unregister(pam_terminal_hub *hub, const char *id,
                                 bool has_status, int64_t status);
bool pam_terminal_hub_contains(pam_terminal_hub *hub, const char *id);
bool pam_terminal_hub_write(pam_terminal_hub *hub, const char *id,
                            const uint8_t *bytes, size_t length);
bool pam_terminal_hub_resize(pam_terminal_hub *hub, const char *id,
                             uint16_t cols, uint16_t rows);

/* TerminalChannel::output: true when a subscriber received the bytes. */
bool pam_terminal_channel_output(pam_terminal_channel *channel,
                                 const uint8_t *bytes, size_t length);
bool pam_terminal_channel_has_subscriber(pam_terminal_channel *channel);
void pam_terminal_channel_release(pam_terminal_channel *channel);

pam_terminal_subscribe_result pam_terminal_hub_subscribe(
    pam_terminal_hub *hub, const char *id, pam_terminal_subscriber subscriber,
    void *context, pam_terminal_subscription **out);
const uint8_t *pam_terminal_subscription_backlog(const pam_terminal_subscription *s,
                                                 size_t *length);
/* Drop: detaches the consumer. */
void pam_terminal_subscription_free(pam_terminal_subscription *s);

#ifdef __cplusplus
}
#endif
#endif

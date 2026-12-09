/* Glue between the PHP worker, the layout engine, the scene and a backend
 * (runtime.rs). Everything here runs on the UI thread, except
 * pd_inbox_post. Background threads (the worker reader, module workers)
 * post into the inbox and wake the UI thread; backends push events into the
 * event queue. One drain then applies everything and flushes the scene and
 * the worker once.
 *
 * The backend-facing part of this API (event queue, pump, runtime
 * lifecycle) is declared in pam_desktop_backend.h; this header holds what
 * the host (stage 7), the trace driver and the core's own modules use. */
#ifndef PD_RUNTIME_H
#define PD_RUNTIME_H

#include "pam_desktop_backend.h"
#include "pam_http.h"
#include "pd_base.h"
#include "pd_worker.h"

struct pd_scene;
struct pd_wiremap;

#ifdef __cplusplus
extern "C" {
#endif

#define PD_MODULE_SUCCESS 1
#define PD_MODULE_FAILURE 2

/* ---- inbox (runtime.rs `Inbound`, `Inbox`) ---------------------------------------- */

typedef enum pd_inbound_kind {
    PD_INBOUND_WORKER = 0,     /* generation, message */
    PD_INBOUND_MODULE_RESULT,  /* generation, request, status, payload */
    PD_INBOUND_RELOAD,         /* development: sources changed */
    PD_INBOUND_CONTEXT_MENU,   /* node, text = item id */
    PD_INBOUND_OPEN_URL,       /* text = url */
    PD_INBOUND_IMAGE_PROGRESS, /* key, loaded, total */
    PD_INBOUND_IMAGE_FETCHED,  /* key, ok: source (kind, payload | text = path); else text = message */
    PD_INBOUND_MEDIA_PROGRESS, /* node, ticket, loaded, total */
    PD_INBOUND_MEDIA_STORED,   /* node, ticket, ok: text = path, size; else text = message */
    PD_INBOUND_TERMINAL        /* node: a terminal has new output */
} pd_inbound_kind;

/* One item of work posted to the UI thread. Owns its buffers. */
typedef struct pd_inbound {
    pd_inbound_kind kind;
    uint64_t generation;
    pd_worker_message message;
    uint64_t request;
    uint8_t status;
    uint8_t *payload; /* module result payload, or image bytes */
    size_t payload_len;
    uint64_t node;
    uint64_t key;
    uint64_t ticket;
    uint64_t loaded;
    uint64_t total;
    uint64_t size;
    bool ok;
    pam_desktop_image_source_kind source_kind;
    char *text;
    size_t text_len;
    struct pd_inbound *next;
} pd_inbound;

pd_inbound *pd_inbound_new(pd_inbound_kind kind);
void pd_inbound_free(pd_inbound *item);
/* Frees a whole list. */
void pd_inbound_list_free(pd_inbound *list);

typedef struct pd_inbox pd_inbox;

/* `waker` must schedule pam_desktop_pump on the UI thread; it may be
 * called from any thread. The inbox is reference counted (Rust's Arc). */
pd_inbox *pd_inbox_new(pam_desktop_waker waker, void *waker_context);
pd_inbox *pd_inbox_retain(pd_inbox *inbox);
void pd_inbox_release(pd_inbox *inbox);
/* Takes `item`. Any thread. */
void pd_inbox_post(pd_inbox *inbox, pd_inbound *item);
/* Everything posted so far, oldest first (through the trace hook). */
pd_inbound *pd_inbox_take(pd_inbox *inbox);

/* ---- module replies and modules (modules/mod.rs `Reply`, `Module`) ----------------- */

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

/* A native module (`Module`): what PHP reaches through `pam_desktop_call`.
 * Owned by the runtime once registered. */
typedef struct pd_host_module pd_host_module;
struct pd_host_module {
    void (*call)(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply);
    void (*reset)(pd_host_module *self); /* may be NULL */
    void (*free)(pd_host_module *self);
};

/* ---- configuration (`RuntimeConfig`, `Directories`) ------------------------------- */

typedef struct pd_directories {
    char *data;
    char *cache;
    char *state;
    char *assets; /* where `asset://` paths resolve */
} pd_directories;

/* The HTTP stack of the host binary (stage 7's pam_http.h). Rust shares an
 * `Arc<dyn HttpClient>` whose response bodies are `Box<dyn Read>`; here the
 * client travels with the two body functions, so the core does not link
 * against the host and tests can serve bodies of their own. The host fills
 * them with `pam_http_body_read` and `pam_http_response_free`. The client
 * must outlive the runtime and every job it started. */
typedef struct pd_http {
    pam_http_client *client; /* NULL: network features fail */
    long (*body_read)(pam_http_body *body, void *buffer, size_t capacity, char **error);
    void (*response_free)(pam_http_response *response);
} pd_http;

struct pam_desktop_runtime_config {
    pd_worker_command worker;
    pam_desktop_window_config window; /* title owned */
    const char *platform;             /* "linux", "macos", "windows" (static) */
    bool development;
    char **watch; /* development: directories whose changes restart the worker */
    size_t watch_count;
    pd_directories directories;
    char *app_version;
    char *build_number;
    char *launch_url; /* NULL: none */
    bool single_instance;
    char **module_names; /* registered after the core's own */
    pd_host_module **modules;
    size_t module_count;
    pd_http http; /* http.client NULL: network features fail */
    char *script;                       /* PAM_DESKTOP_SCRIPT, NULL: none */
};

/* Every pointer member owned (malloc); pd_runtime_config_free releases
 * them. `platform` is static. */
pam_desktop_runtime_config *pd_runtime_config_new(void);
void pd_runtime_config_free(pam_desktop_runtime_config *config);
void pd_set_string(char **slot, const char *value);

/* ---- the runtime ---------------------------------------------------------------------- */

typedef struct pam_desktop_runtime pd_runtime;

/* `Runtime::new`: opens the main window, builds the engine and spawns the
 * worker. Takes `config`. NULL with a message in `error` on failure. */
pd_runtime *pd_runtime_new(pam_desktop_backend backend, pd_inbox *inbox, pam_desktop_event_queue *events,
                           pam_desktop_runtime_config *config, char *error, size_t error_capacity);
void pd_runtime_drop(pd_runtime *runtime);
/* Applies all queued work, then flushes the scene and the worker once. */
void pd_runtime_drain(pd_runtime *runtime);
pd_inbox *pd_runtime_inbox(pd_runtime *runtime);
bool pd_runtime_is_finished(const pd_runtime *runtime);
/* True once a worker outside development ended before it booted or sent a
 * frame: the application never started (a PHP runtime that cannot start, a
 * fatal error while booting). The host then exits with an error. */
bool pd_runtime_worker_failed(void);
pam_desktop_window_metrics pd_runtime_metrics(const pd_runtime *runtime);
const struct pd_scene *pd_runtime_scene(const pd_runtime *runtime);
uint64_t pd_runtime_uptime_ms(const pd_runtime *runtime);
const char *pd_runtime_platform(const pd_runtime *runtime);
/* Development: restarts the worker keeping the window. */
void pd_runtime_reload(pd_runtime *runtime);

/* Installs `runtime` as this thread's pump target (`Shared::install`), or
 * uninstalls with NULL. */
void pd_runtime_install(pd_runtime *runtime);
/* Starts the PHP worker before the toolkit when its bootstrap supports a
 * deferred boot (not while tracing, nor with PAM_DESKTOP_PRESTART=0); the
 * first runtime adopts it. Call before the backend runs. */
void pd_worker_prestart(const pam_desktop_runtime_config *config);
/* Ends a prestarted worker no runtime adopted. Call after the backend ran. */
void pd_worker_prestart_discard(void);
/* Sets whether the current pump handles backend events only (the trace
 * driver replays both kinds of pumps); answers the previous value. */
bool pd_set_events_only(bool only);

/* Every queued event, without draining (a trace replay watches what its
 * backend reports). Owned events: pd_event_free each, then free(). */
pam_desktop_backend_event *pd_event_queue_take_all(pam_desktop_event_queue *queue, size_t *count);

/* Default size used before the native window reports its real one. */
pam_desktop_size pd_default_window_size(void);

/* `PAM_BOOT_METRICS` and `PAM_RENDERER_CONTRACT` (malloc'd). */
char *pd_boot_metrics_json(const pam_desktop_window_metrics *metrics);
char *pd_renderer_contract_json(void);
/* A one-paragraph description of an error report from PHP (malloc'd). */
char *pd_describe_php_error(const char *report, size_t len);

#ifdef __cplusplus
}
#endif

#endif

/* ASSUMED interfaces of other render core stages, as the stage 5f
 * controllers (images.rs, media.rs, webview.rs, drawing.rs) use them.
 * Written against the Rust semantics; reconcile at merge time:
 *
 *   - stage 5b (runtime): `Inbound`/`Inbox` (pd_runtime.h of
 *     pam-desktop-s5b-runtime, copied field for field below, only the
 *     members the image and media results use), `Directories`, and the
 *     controller shapes of its pd_controllers_assumed.h.
 *   - stage 5d (animator.rs): `Owner`, `Easing`, `Curve`, `Animator::start`
 *     and `Animator::cancel` (5b's pd_controllers_assumed.h has the owner
 *     but not these two).
 *   - stage 5h (modules/support.rs, files.rs, image.rs, fetch.rs):
 *     `uuid`, `WorkerPool`, `files::resolve`,
 *     `files::resolve_uri`, `image::cache_path`, `image::parse_request_headers`,
 *     `image::fetch_to_cache_reporting` and the `HttpClient` contract.
 *
 * Every block is skipped when the owner's real header was included first,
 * so the merged tree only has to delete the duplicates. The test stand-ins
 * live in core/tests/media/stubs.c. */
#ifndef PD_MEDIA_ASSUMED_H
#define PD_MEDIA_ASSUMED_H

#include <stdatomic.h>

#include "pam_desktop_backend.h"
#include "pd_base.h"
#include "pd_context_assumed.h"
#include "pd_geometry.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- stage 5b: inbox (runtime.rs `Inbound`, `Inbox`) ------------------------------ */

#ifndef PD_RUNTIME_H
typedef enum pd_inbound_kind {
    PD_INBOUND_WORKER = 0,
    PD_INBOUND_MODULE_RESULT,
    PD_INBOUND_RELOAD,
    PD_INBOUND_CONTEXT_MENU,
    PD_INBOUND_OPEN_URL,
    PD_INBOUND_IMAGE_PROGRESS, /* key, loaded, total */
    PD_INBOUND_IMAGE_FETCHED,  /* key, ok: source (kind, payload | text = path); else text = message */
    PD_INBOUND_MEDIA_PROGRESS, /* node, ticket, loaded, total */
    PD_INBOUND_MEDIA_STORED,   /* node, ticket, ok: text = path, size; else text = message */
    PD_INBOUND_TERMINAL
} pd_inbound_kind;

/* The members of 5b's `pd_inbound` the image and media results use. */
typedef struct pd_inbound {
    pd_inbound_kind kind;
    uint8_t *payload; /* image bytes */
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

typedef struct pd_inbox pd_inbox;
pd_inbox *pd_inbox_retain(pd_inbox *inbox);
void pd_inbox_release(pd_inbox *inbox);
/* Takes `item`. Any thread. */
void pd_inbox_post(pd_inbox *inbox, pd_inbound *item);

typedef struct pd_directories {
    char *data;
    char *cache;
    char *state;
    char *assets;
} pd_directories;

struct pd_http_client;
#endif /* PD_RUNTIME_H */

/* ---- stage 5b: controller shapes (pd_controllers_assumed.h) ------------------------ */

#ifndef PD_CONTROLLERS_ASSUMED_H
typedef struct pd_controller pd_controller; /* every controller is opaque */

typedef struct pd_poster_change {
    uint64_t id;
    bool hidden;
} pd_poster_change;

typedef struct pd_controller_env {
    const pd_directories *directories;
    struct pd_http_client *http_client;
    pd_inbox *inbox;
    bool development;
    bool dark;
} pd_controller_env;

/* ---- stage 5d: animator.rs `Owner` ------------------------------------------------ */

typedef enum pd_owner_kind {
    PD_OWNER_NAVIGATION = 0,
    PD_OWNER_MODAL_BACKDROP,
    PD_OWNER_MODAL_CONTENT,
    PD_OWNER_PRESS,
    PD_OWNER_CONTROL,
    PD_OWNER_SCROLL,
    PD_OWNER_IMAGE,
    PD_OWNER_SHEET_DRAG,
    PD_OWNER_MEDIA_BAR,
    PD_OWNER_GESTURE,
    PD_OWNER_GESTURE_POSE,
    PD_OWNER_MARQUEE,
    PD_OWNER_SHARED_FLIGHT,
    PD_OWNER_TOAST,
    PD_OWNER_TRANSITION,
    PD_OWNER_MOTION,
    PD_OWNER_STYLE
} pd_owner_kind;

typedef struct pd_owner {
    pd_owner_kind kind;
    uint64_t node;
    uint32_t detail;
} pd_owner;
#endif /* PD_CONTROLLERS_ASSUMED_H */

static inline pd_owner pd_owner_make(pd_owner_kind kind, uint64_t node) {
    pd_owner owner = {kind, node, 0};
    return owner;
}

/* ---- stage 5d: animator.rs `Easing`, `Curve`, `Animator::{start, cancel}` -------- */

#ifndef PD_ANIMATOR_H
typedef enum pd_easing_kind {
    PD_EASING_LINEAR = 0,
    PD_EASING_BEZIER, /* x1, y1, x2, y2 */
    PD_EASING_IN_QUAD,
    PD_EASING_OUT_QUAD,
    PD_EASING_IN_OUT_QUAD,
    PD_EASING_IN_CUBIC,
    PD_EASING_OUT_CUBIC,
    PD_EASING_IN_OUT_CUBIC,
    PD_EASING_DECELERATE /* factor */
} pd_easing_kind;

typedef struct pd_easing {
    pd_easing_kind kind;
    float values[4];
} pd_easing;

/* `Curve::Timing { duration_ms, easing }` (springs are not used here). */
typedef struct pd_curve {
    bool spring;
    uint32_t duration_ms;
    pd_easing easing;
} pd_curve;

static inline pd_curve pd_curve_timing(uint32_t duration_ms, pd_easing_kind easing) {
    pd_curve curve;
    memset(&curve, 0, sizeof curve);
    curve.duration_ms = duration_ms;
    curve.easing.kind = easing;
    return curve;
}

struct pd_animator;
/* `Animator::start(owner, from, to, curve, delay_ms, now_ms)`. */
void pd_animator_start(struct pd_animator *animator, pd_owner owner, float from, float to, pd_curve curve,
                       uint32_t delay_ms, uint64_t now_ms);
/* `Animator::cancel(owner, now_ms)`: false for None, else the value. */
bool pd_animator_cancel(struct pd_animator *animator, pd_owner owner, uint64_t now_ms, float *value);
#endif /* PD_ANIMATOR_H */

/* ---- stage 5h: modules/support.rs ------------------------------------------------- */

#ifndef PD_SUPPORT_H
/* `uuid()`: a random version 4 UUID and a NUL into `out`. */
void pd_uuid(char out[37]);

/* `WorkerPool::new(name, limit)`: at most `limit` threads, started on demand. */
typedef struct pd_worker_pool pd_worker_pool;
pd_worker_pool *pd_worker_pool_new(const char *name, size_t limit);
/* Runs `job(data)` on a pool thread. */
void pd_worker_pool_run(pd_worker_pool *pool, void (*job)(void *data), void *data);
/* Drops the pool (threads finish the queued jobs and exit). */
void pd_worker_pool_free(pd_worker_pool *pool);
#endif /* PD_SUPPORT_H */

/* ---- stage 5h: modules/files.rs --------------------------------------------------- */

#ifndef PD_FILES_H
/* `files::resolve(root, path)`: malloc'd path, or NULL (and a malloc'd
 * message in `error` when not NULL). */
char *pd_files_resolve(const char *root, pd_str path, char **error);
/* `files::resolve_uri(root, uri)`: malloc'd path, or NULL for None. */
char *pd_files_resolve_uri(const char *root, pd_str uri);
#endif /* PD_FILES_H */

/* ---- stage 5h: modules/image.rs and modules/fetch.rs ------------------------------ */

#ifndef PD_FETCH_H
typedef struct pd_http_header {
    char *name;
    char *value;
} pd_http_header;

typedef struct pd_http_headers {
    pd_http_header *items;
    size_t len;
} pd_http_headers;

void pd_http_headers_free(pd_http_headers *headers);

/* `HttpRequest` (only what media.rs sets: a GET with headers and timeouts). */
typedef struct pd_http_request {
    const char *method;
    pd_str url;
    const pd_http_header *headers;
    size_t header_count;
    uint32_t connect_timeout_ms;
    uint32_t read_timeout_ms;
    bool follow_redirects;
} pd_http_request;

/* `HttpResponse`: status, optional content length and a body reader. */
typedef struct pd_http_response {
    uint16_t status;
    bool has_content_length;
    uint64_t content_length;
    void *body;
    /* Bytes read (0 at the end), or -1 on an error. */
    long (*read)(void *body, uint8_t *buffer, size_t capacity);
    void (*close)(void *body);
} pd_http_response;

/* `HttpClient::send(request, None, cancel)`: false on a transport error. */
bool pd_http_send(struct pd_http_client *client, const pd_http_request *request, const atomic_bool *cancel,
                  pd_http_response *out);
#endif /* PD_FETCH_H */

#ifndef PD_IMAGE_MODULE_H
/* `image::cache_path(cache_root, key)`: malloc'd. */
char *pd_image_cache_path(const char *cache_root, pd_str key);
/* `image::parse_request_headers(packed)`. */
pd_http_headers pd_image_parse_request_headers(pd_str packed);
/* `image::fetch_to_cache_reporting(client, cache_root, url, key, headers,
 * cancel, report)`: true with a malloc'd `path`, else false with a malloc'd
 * `error`. `report(context, loaded, total)` may be called on the way. */
bool pd_image_fetch_to_cache_reporting(struct pd_http_client *client, const char *cache_root, pd_str url,
                                       pd_str key, const pd_http_headers *headers, const atomic_bool *cancel,
                                       void (*report)(void *context, uint64_t loaded, uint64_t total),
                                       void *context, char **path, char **error);
#endif /* PD_IMAGE_MODULE_H */

#ifdef __cplusplus
}
#endif

#endif

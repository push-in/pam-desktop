/* Media players (media.rs): source resolution, the disk cache, the play
 * gate (intent, visibility, visible autoplay), progress reports and the
 * events of `Media` nodes. The backend only owns the platform player: it
 * receives a pam_desktop_media_state and reports what the player does. */
#ifndef PD_MEDIA_H
#define PD_MEDIA_H

#include "pam_desktop_backend.h"
#include "pd_base.h"
#include "pd_animator.h"
#include "pd_context.h"
#include "pd_controller.h"
#include "pd_module_support.h"
#include "pd_net_modules.h"
#include "pd_runtime.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `MediaEnvironment`. */
typedef struct pd_media_environment {
    char *cache_root; /* <cache dir>/pam-media-v1 */
    char *files_root; /* the sandbox `pam-file:///` and relative sources resolve in */
    char *assets;     /* the application bundle */
    pd_http http; /* http.client NULL: network media fail */
    pd_inbox *inbox; /* retained */
} pd_media_environment;

/* `Media::new(environment)`: takes the strings and the inbox reference. */
pd_controller *pd_media_new_with(pd_media_environment environment);
/* The runtime's constructor (cache/pam-media-v1, data/pam-files, assets). */
pd_controller *pd_media_new(const pd_controller_env *env);
void pd_media_free(pd_controller *self);

void pd_media_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_media_after_commit(pd_controller *self, pd_ctx *ctx);
/* `take_poster_changes()`: malloc'd, NULL when `*count` is 0. */
pd_poster_change *pd_media_take_poster_changes(pd_controller *self, size_t *count);
/* PD_INBOUND_MEDIA_PROGRESS or PD_INBOUND_MEDIA_STORED. */
void pd_media_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item);
/* `on_timer(timer, position)`: MEDIA_PROGRESS or MEDIA_RELEASE, with the
 * backend's `media_position` when it answered. */
void pd_media_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer, bool has_position, double position,
                       double duration);
void pd_media_on_scroll(pd_controller *self);
void pd_media_evaluate(pd_controller *self, pd_ctx *ctx);
void pd_media_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_media_event *event);
void pd_media_on_bar_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);

/* `format_clock(seconds)`: `m:ss`, or `h:mm:ss` from one hour on. Appended. */
void pd_media_format_clock(double seconds, pd_string *out);
/* `clock_text(format, position, duration)`. Appended. */
void pd_media_clock_text(int64_t format, double position, double duration, pd_string *out);
/* Lower-case hex SHA-256 (the `sha2` crate's digest) into `out`. */
void pd_media_sha256_hex(const uint8_t *bytes, size_t length, char out[65]);
/* `file_sha256(path)`: false when the file cannot be read. */
bool pd_media_file_sha256(const char *path, char out[65]);
/* `cache_file(root, identity)`: malloc'd. */
char *pd_media_cache_file(const char *root, pd_str identity);
/* `trim_cache(root, budget)`. */
void pd_media_trim_cache(const char *root, uint64_t budget);

#ifdef __cplusplus
}
#endif

#endif

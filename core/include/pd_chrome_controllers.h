/* The stage 5h controllers the runtime drives: the error overlay
 * (error_overlay.rs), the inspector (inspector.rs), toasts (toast.rs),
 * element observers (observers.rs) and marquees (marquee.rs).
 *
 * The functions have the names and signatures stage 5b's runtime calls
 * (pd_controllers_assumed.h in norust/s5b-runtime). The shared shapes that
 * header declares (`pd_controller`, `pd_controller_env`,
 * `pd_overlay_effect`) are repeated below, under its include guard, until
 * the merge. Known difference: 5b assumed `PD_TOAST_DISMISS_COMMAND` 0xFFFF;
 * toast.rs uses 100 (`PD_TOAST_DISMISS`). */
#ifndef PD_CHROME_CONTROLLERS_H
#define PD_CHROME_CONTROLLERS_H

#include "pam_desktop_backend.h"
#include "pd_chrome.h"
#include "pd_modules_assumed.h"
#include "pd_wiremap.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PD_CONTROLLERS_ASSUMED_H
typedef struct pd_controller pd_controller; /* every controller is opaque */

typedef enum pd_overlay_effect_kind {
    PD_OVERLAY_EFFECT_NONE = 0,
    PD_OVERLAY_EFFECT_RELOAD,
    PD_OVERLAY_EFFECT_COPY /* text */
} pd_overlay_effect_kind;

typedef struct pd_overlay_effect {
    pd_overlay_effect_kind kind;
    char *text; /* owned */
    size_t text_len;
} pd_overlay_effect;

struct pd_directories;
struct pd_http_client;
typedef struct pd_controller_env {
    const struct pd_directories *directories;
    struct pd_http_client *http_client;
    pd_inbox *inbox;
    bool development;
    bool dark;
} pd_controller_env;
#endif

/* `toast::DISMISS_COMMAND` */
#define PD_TOAST_DISMISS 100

/* `error_overlay::command` */
enum {
    PD_OVERLAY_OPEN = 1,
    PD_OVERLAY_DISMISS_ALL = 2,
    PD_OVERLAY_MINIMIZE = 3,
    PD_OVERLAY_DISMISS = 4,
    PD_OVERLAY_COPY = 5,
    PD_OVERLAY_RELOAD = 6,
    PD_OVERLAY_PREVIOUS = 7,
    PD_OVERLAY_NEXT = 8,
    PD_OVERLAY_TOGGLE_FRAMES = 9
};

/* ---- error overlay ------------------------------------------------------------------ */

/* `ErrorOverlay::new(env->development)` */
pd_controller *pd_error_overlay_new(const pd_controller_env *env);
void pd_error_overlay_free(pd_controller *self);
/* Some(delay): production schedules a recovery. */
bool pd_error_overlay_report(pd_controller *self, const char *message, size_t len, uint32_t *delay);
void pd_error_overlay_worker_stopped(pd_controller *self);
bool pd_error_overlay_is_visible(const pd_controller *self);
bool pd_error_overlay_frame_committed(pd_controller *self);
void pd_error_overlay_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure, bool dark);
const uint64_t *pd_error_overlay_roots(const pd_controller *self, size_t *count);
/* The effect's text is malloc'd: free it. */
pd_overlay_effect pd_error_overlay_run(pd_controller *self, uint16_t command);
bool pd_error_overlay_is_blocking(const pd_controller *self);
bool pd_error_overlay_escape(pd_controller *self);
void pd_error_overlay_reset(pd_controller *self);

/* ---- inspector ------------------------------------------------------------------------ */

pd_controller *pd_inspector_new(const pd_controller_env *env);
void pd_inspector_free(pd_controller *self);
bool pd_inspector_enabled(const pd_controller *self);
bool pd_inspector_pointer(pd_controller *self, const pd_scene *scene, const pam_desktop_pointer_event *pointer);
bool pd_inspector_target(const pd_controller *self, uint64_t *id);
void pd_inspector_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure);
const uint64_t *pd_inspector_roots(const pd_controller *self, size_t *count);
void pd_inspector_toggle(pd_controller *self);
/* `inspector::describe`: the card's lines (each malloc'd, array malloc'd). */
char **pd_inspector_describe(const pd_scene *scene, pd_node_id id, size_t *count);
void pd_inspector_lines_free(char **lines, size_t count);

/* ---- toasts ----------------------------------------------------------------------------- */

pd_controller *pd_toasts_new(const pd_controller_env *env);
void pd_toasts_free(pd_controller *self);
void pd_toasts_show(pd_controller *self, pd_ctx *ctx, pd_measure *measure, const struct pd_wiremap *request);
bool pd_toasts_dismiss(pd_controller *self, pd_ctx *ctx);
void pd_toasts_remove(pd_controller *self, pd_ctx *ctx);
const uint64_t *pd_toasts_roots(const pd_controller *self, size_t *count);
bool pd_toasts_on_sample(pd_controller *self, pd_ctx *ctx, float value, bool finished);

/* ---- observers ------------------------------------------------------------------------- */

pd_controller *pd_observers_new(const pd_controller_env *env);
void pd_observers_free(pd_controller *self);
void pd_observers_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_observers_invalidate(pd_controller *self);
void pd_observers_evaluate(pd_controller *self, pd_ctx *ctx);

/* ---- marquees -------------------------------------------------------------------------- */

/* `marquee::MARQUEE`, the wire value of `TextEllipsizeMode::Marquee`. */
#define PD_MARQUEE 5

pd_controller *pd_marquees_new(const pd_controller_env *env);
void pd_marquees_free(pd_controller *self);
void pd_marquees_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_marquees_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure);
void pd_marquees_on_timer(pd_controller *self, pd_ctx *ctx, uint64_t id);
void pd_marquees_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value, bool finished);

#ifdef __cplusplus
}
#endif

#endif

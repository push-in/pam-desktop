/* What the runtime hands every controller it builds (runtime.rs
 * `Runtime::new`), and the shapes controllers that are not typed by their
 * own header share with it. */
#ifndef PD_CONTROLLER_H
#define PD_CONTROLLER_H

#include "pd_base.h"
#include "pd_geometry.h"
#include "pd_net_modules.h"
#include "pd_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PD_CONTROLLER_TYPEDEF
#define PD_CONTROLLER_TYPEDEF
typedef struct pd_controller pd_controller; /* a controller behind its own header */
#endif

/* What the controllers that reach other threads need (images, media,
 * terminals) and the flags the chrome controllers start from. */
typedef struct pd_controller_env {
    const pd_directories *directories;
    const pd_http *http; /* http->client NULL: network features fail */
    pd_inbox *inbox;
    bool development;
    bool dark;
} pd_controller_env;

/* `media.take_poster_changes()` */
typedef struct pd_poster_change {
    uint64_t id;
    bool hidden;
} pd_poster_change;

/* `windows.take_resized()` */
typedef struct pd_surface_size {
    uint64_t surface;
    bool has_size;
    pd_size size;
} pd_surface_size;

/* `error_overlay.run(command)` */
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

#ifdef __cplusplus
}
#endif

#endif

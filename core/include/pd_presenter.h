/* Presentation controllers (presenter/): what the mobile hosts implement with
 * native navigation controllers, tab bars and dialogs is done here once, on
 * top of plain scene nodes, so every desktop backend behaves the same.
 *
 * Each controller is `pd_<name>` with `_init`/`_free` (Rust `Default`/drop)
 * and the methods of the Rust type as `pd_<name>_<method>`. Controllers
 * never touch a backend: they change the scene, run tweens on the animator
 * and queue events for PHP through the context. */
#ifndef PD_PRESENTER_H
#define PD_PRESENTER_H

#include "pd_hash.h"
#include "pam_desktop_engine.h"
#include "pd_animator_assumed.h"
#include "pd_context.h"
#include "pd_presenter_assumed.h"
#include "pd_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- coverage.rs: `RouteCovered` / `RouteFocused` ---------------------------------------- */

typedef struct pd_coverage {
    pd_idmap listeners; /* bool: last reported as covered */
    bool dirty;
} pd_coverage;

void pd_coverage_init(pd_coverage *self);
void pd_coverage_free(pd_coverage *self);
void pd_coverage_on_change(pd_coverage *self, pd_ctx *ctx, const pd_change *change);
/* Call after anything that may have hidden or shown a route. */
void pd_coverage_invalidate(pd_coverage *self);
/* Edge-triggered: reports only listeners whose state changed. */
void pd_coverage_evaluate(pd_coverage *self, pd_ctx *ctx);

/* ---- header.rs: the bar a `NavigationHost` asks the host to draw ------------------------- */

typedef struct pd_headers {
    pd_idmap hosts; /* struct pd_header_chrome */
    bool dirty;
} pd_headers;

void pd_headers_init(pd_headers *self);
void pd_headers_free(pd_headers *self);
void pd_headers_on_change(pd_headers *self, pd_ctx *ctx, const pd_change *change);
/* The host whose header owns the search field `input`. */
bool pd_headers_search_host(const pd_headers *self, pd_node_id input, pd_node_id *host);
void pd_headers_after_commit(pd_headers *self, pd_ctx *ctx, bool dark);

/* ---- navigation.rs: `NavigationHost` stack transitions ----------------------------------- */

/* A transition that just started, for the shared elements. */
typedef struct pd_flight_start {
    pd_node_id outgoing, incoming;
    bool pop;
    uint32_t duration;
} pd_flight_start;

typedef struct pd_navigation {
    pd_idmap hosts; /* struct pd_navigation_host */
    bool dirty;
    bool has_started;
    pd_flight_start started;
} pd_navigation;

void pd_navigation_init(pd_navigation *self);
void pd_navigation_free(pd_navigation *self);
void pd_navigation_on_change(pd_navigation *self, pd_ctx *ctx, const pd_change *change);
/* Runs once the whole commit is applied. */
void pd_navigation_after_commit(pd_navigation *self, pd_ctx *ctx);
/* Frame-clock sample of a host's transition. */
void pd_navigation_on_sample(pd_navigation *self, pd_ctx *ctx, pd_node_id id, float progress, bool finished);
/* The transition that started in the commit just applied, once. */
bool pd_navigation_take_started(pd_navigation *self, pd_flight_start *out);
bool pd_navigation_is_transitioning(const pd_navigation *self, pd_node_id id);
bool pd_navigation_active_route(const pd_navigation *self, pd_node_id id, pd_node_id *out);

/* ---- tabs.rs: `TabHost` ------------------------------------------------------------------ */

typedef struct pd_tabs {
    pd_idmap hosts; /* struct pd_tab_host */
    bool dirty;
} pd_tabs;

void pd_tabs_init(pd_tabs *self);
void pd_tabs_free(pd_tabs *self);
void pd_tabs_on_change(pd_tabs *self, pd_ctx *ctx, const pd_change *change);
void pd_tabs_after_commit(pd_tabs *self, pd_ctx *ctx);
/* The user picked a tab (1-based). */
void pd_tabs_select(pd_tabs *self, pd_ctx *ctx, pd_node_id id, uint32_t index);
bool pd_tabs_selected(const pd_tabs *self, pd_node_id id, uint32_t *out);

/* ---- modal.rs: `Modal` and bottom sheets ------------------------------------------------- */

typedef struct pd_sheet_drag {
    pd_node_id modal;
    float start_y;
    float last_y;
    uint64_t last_ms;
    float velocity; /* smoothed, logical units per second */
    bool moving;
} pd_sheet_drag;

typedef struct pd_modals {
    pd_idmap modals; /* struct pd_modal */
    pd_id_vec stack; /* presented, oldest first */
    bool has_drag;
    pd_sheet_drag drag;
    bool dirty;
} pd_modals;

/* `on_pointer` results. */
typedef enum pd_pointer_claim {
    PD_POINTER_NOT_SHEET = -1, /* None */
    PD_POINTER_KEPT = 0,       /* Some(false) */
    PD_POINTER_TAKEN = 1       /* Some(true): cancel the press under it */
} pd_pointer_claim;

void pd_modals_init(pd_modals *self);
void pd_modals_free(pd_modals *self);
void pd_modals_on_change(pd_modals *self, pd_ctx *ctx, const pd_change *change);
void pd_modals_after_commit(pd_modals *self, pd_ctx *ctx);
/* The topmost presented modal (window layers do not count). */
bool pd_modals_top(const pd_modals *self, pd_node_id *out);
bool pd_modals_is_presented(const pd_modals *self, pd_node_id id);
/* A view scrolled: boxes the backdrop composites inside it moved. */
void pd_modals_on_scroll(pd_modals *self, pd_ctx *ctx, pd_node_id id);
/* Frame-clock sample of a backdrop or content tween. */
void pd_modals_on_sample(pd_modals *self, pd_ctx *ctx, pd_owner owner, float value, bool finished);
/* A frame of a released sheet returning to its snap. */
void pd_modals_on_sheet_sample(pd_modals *self, pd_ctx *ctx, pd_node_id id, float offset);
pd_pointer_claim pd_modals_on_pointer(pd_modals *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
/* Escape or a system back: whether a modal consumed the request. */
bool pd_modals_request_close_top(pd_modals *self, pd_ctx *ctx);
void pd_modals_backdrop_pressed(pd_modals *self, pd_ctx *ctx, pd_node_id id);

/* ---- shared.rs: shared element transitions ----------------------------------------------- */

typedef struct pd_flight pd_flight;

typedef struct pd_shared_elements {
    pd_flight *flights;
    size_t flight_count, flight_cap;
    pd_id_vec roots;
} pd_shared_elements;

void pd_shared_elements_init(pd_shared_elements *self);
void pd_shared_elements_free(pd_shared_elements *self);
const pd_node_id *pd_shared_elements_roots(const pd_shared_elements *self, size_t *count);
/* Starts the flights of a navigation; whether the host overlays changed. */
bool pd_shared_elements_start(pd_shared_elements *self, pd_ctx *ctx, pd_node_id outgoing, pd_node_id incoming,
                              bool pop, uint32_t navigation_ms);
bool pd_shared_elements_on_sample(pd_shared_elements *self, pd_ctx *ctx, float progress, bool finished);
/* Lands every flight; whether the host overlays changed. */
bool pd_shared_elements_finish(pd_shared_elements *self, pd_ctx *ctx);

/* Internals exposed for the unit tests (shared.rs `timing`, `element_style`,
 * `Flight::place`; modal.rs `snap_points`; tabs.rs `parse_items`). */
uint32_t pd_shared_timing(pd_str config, bool pop, uint32_t fallback_ms, pd_curve *curve);
void pd_shared_element_style(pd_str config, bool *scale, bool *cross_fade);
typedef enum pd_flight_copy_kind { PD_FLIGHT_PICTURE = 0, PD_FLIGHT_ELEMENTS } pd_flight_copy_kind;
struct pd_flight {
    pd_flight_copy_kind kind;
    pd_node_id picture;        /* picture */
    float from_radius, to_radius;
    pd_node_id arriving;       /* elements */
    bool has_leaving;
    pd_node_id leaving;
    bool scale;
    pd_node_id source, destination;
    pd_rect from, to;
};
void pd_flight_place(const pd_flight *flight, pd_scene *scene, float progress);
/* The copies, from the lowest to the topmost (up to two). */
size_t pd_flight_roots(const pd_flight *flight, pd_node_id out[2]);
/* malloc'd; NULL with *count = 0 when empty. */
float *pd_modal_snap_points(const uint8_t *bytes, size_t length, bool present, size_t *count);

#ifdef __cplusplus
}
#endif

#endif

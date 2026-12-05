/* Images (images.rs): resolves the source of `Image`, `ImageBackground`,
 * `DrawingCanvas` and `Media` (poster) nodes, downloads remote ones into
 * the disk cache, shares decoded images between nodes and reports the load
 * events. A decoded image is a pam_desktop_image_key owned by the backend;
 * nodes showing the same source at a similar size share one key, and a key
 * nobody shows stays decoded for a while (a bounded least-recently-used
 * set). */
#ifndef PD_IMAGES_H
#define PD_IMAGES_H

#include "pam_desktop_backend.h"
#include "pd_base.h"
#include "pd_geometry.h"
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

/* `ImageEnvironment`: where sources resolve and how remote ones are fetched. */
typedef struct pd_image_environment {
    char *cache_root; /* <cache dir>/pam-images-v1 */
    char *files_root; /* the sandbox `pam-file:///` URIs resolve in */
    char *assets;     /* the application bundle */
    pd_http http;      /* http.client NULL: network images fail */
    pd_inbox *inbox;               /* retained */
    bool allow_insecure;           /* development: plain http:// allowed */
} pd_image_environment;

/* `Images::new(environment)`: takes the strings and the inbox reference. */
pd_controller *pd_images_new_with(pd_image_environment environment);
/* The runtime's constructor: the environment from `env` as runtime.rs
 * builds it (cache/pam-images-v1, data/pam-files, assets, development). */
pd_controller *pd_images_new(const pd_controller_env *env);
void pd_images_free(pd_controller *self);

void pd_images_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_images_after_commit(pd_controller *self, pd_ctx *ctx);
/* `purge_idle`: memory is short, every image nobody shows goes away. */
void pd_images_purge_idle(pd_controller *self, pd_ctx *ctx);
/* `on_inbound(ImageInbound)`: PD_INBOUND_IMAGE_PROGRESS or
 * PD_INBOUND_IMAGE_FETCHED. The payload bytes of a fetched image are taken
 * (`item->payload` is set to NULL). */
void pd_images_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item);
/* The backend decoded `key` (`size` in image pixels). */
void pd_images_loaded(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_size size);
/* The download or the decoding of `key` failed. */
void pd_images_failed(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_str message);
void pd_images_set_suppressed(pd_controller *self, pd_ctx *ctx, uint64_t id, bool hidden);
void pd_images_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value);

/* `take_natural_sizes()`: `(node, Option<Size>)` of the pictures under
 * freehand canvases that changed. (5b's pd_natural_size has no `has_size`.) */
typedef struct pd_image_natural_size {
    uint64_t id;
    bool has_size;
    pd_size size;
} pd_image_natural_size;

/* malloc'd (NULL when `*count` is 0). */
pd_image_natural_size *pd_images_take_natural_sizes(pd_controller *self, size_t *count);

/* ---- pure helpers, exposed for the tests ------------------------------------------- */

/* `pick_from_source_set(set, scale, width)`: false for None; `out` borrows `set`. */
bool pd_images_pick_from_source_set(pd_str set, float scale, float width, pd_str *out);
/* `bucket_for(pixels)`. */
uint32_t pd_images_bucket_for(float pixels);

typedef enum pd_image_location_kind {
    PD_IMAGE_LOCATION_BYTES = 0,
    PD_IMAGE_LOCATION_FILE,
    PD_IMAGE_LOCATION_REMOTE,
    PD_IMAGE_LOCATION_INVALID
} pd_image_location_kind;

typedef struct pd_image_location {
    pd_image_location_kind kind;
    uint8_t *bytes; /* BYTES, malloc'd */
    size_t len;
    char *path;          /* FILE, malloc'd */
    const char *message; /* INVALID, static */
} pd_image_location;

void pd_image_location_free(pd_image_location *location);
/* `data_uri(uri)` (the `data:` prefix already checked). */
pd_image_location pd_images_data_uri(pd_str uri);
/* `asset_path(root, relative)`: malloc'd, NULL for None. */
char *pd_images_asset_path(const char *root, pd_str relative);

#ifdef __cplusplus
}
#endif

#endif

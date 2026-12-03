/* Drawing surfaces (drawing.rs, canvas_path.rs): the vector `Canvas` (a
 * list of solid primitives decoded from `CanvasCommands`) and the freehand
 * `DrawingCanvas` (strokes over an image). Both end as a list of
 * pam_desktop_draw_command in the view's logical coordinates; the backend
 * only rasterises it. */
#ifndef PD_DRAWING_H
#define PD_DRAWING_H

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

/* `Vec<DrawCommand>`: every pointer inside an item (segments, points, text,
 * font family and features) is owned by the list. */
typedef struct pd_draw_list {
    pam_desktop_draw_command *items;
    size_t len, cap;
} pd_draw_list;

void pd_draw_command_free(pam_desktop_draw_command *command);
void pd_draw_list_free(pd_draw_list *list);

/* `canvas_path::parse(spec)`: bounded absolute M/L/C/Q/Z paths. False for
 * None; `*segments` malloc'd otherwise. */
bool pd_canvas_path_parse(pd_str spec, pam_desktop_path_segment **segments, size_t *count);

/* `drawing::parse_canvas(json)`: rectangles, rounded rectangles, circles,
 * lines, paths and text. Anything malformed is skipped. */
pd_draw_list pd_parse_canvas(pd_str json);

/* ---- the `Drawings` controller (5b's pd_controllers_assumed.h shapes) ------ */

pd_controller *pd_drawings_new(const pd_controller_env *env);
void pd_drawings_free(pd_controller *self);
void pd_drawings_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);
void pd_drawings_after_commit(pd_controller *self, pd_ctx *ctx);
void pd_drawings_flush(pd_controller *self, pd_ctx *ctx);
/* `set_natural_size(id, natural)`: `has_size` false for None. (5b's
 * assumed header passes a size only; Rust passes an Option.) */
void pd_drawings_set_natural_size(pd_controller *self, pd_ctx *ctx, uint64_t id, bool has_size, pd_size size);
bool pd_drawings_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer);
bool pd_drawings_cancel(pd_controller *self, pd_ctx *ctx);

/* ---- internals, exposed for the tests and the parity driver ------------------------ */

/* `bitmap_space(frame, scale)`: the `Bitmap` command's size and scales. */
void pd_drawing_bitmap_space(pd_rect frame, float scale, pd_size *size, float *scale_x, float *scale_y);
/* `content_rect(view, natural)` (`has_natural` false for None). */
pd_rect pd_drawing_content_rect(pd_size view, bool has_natural, pd_size natural);
/* `encode_strokes(&decode_strokes(json))`, replacing `out`. */
void pd_drawing_normalize_strokes(pd_str json, pd_string *out);

#ifdef __cplusplus
}
#endif

#endif

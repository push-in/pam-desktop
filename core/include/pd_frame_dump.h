/* Development aid for layout parity (frame_dump.rs): with
 * `PAM_DESKTOP_DUMP_FRAMES=<path>` every flush that moves a frame rewrites
 * `<path>` (`{window}` replaced by the window id) with the frame of every
 * node, as laid out and as painted, in window coordinates. */
#ifndef PD_FRAME_DUMP_H
#define PD_FRAME_DUMP_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

struct pd_scene;

/* Whether frames are dumped in this process (the variable is read once). */
bool pd_frame_dump_enabled(void);
/* The dump of `scene` as compact JSON, byte-identical to
 * `serde_json::to_vec(&frame_dump::document(scene, window))`. Appended to `out`. */
void pd_frame_dump_document(const struct pd_scene *scene, uint64_t window, pd_string *out);
/* Rewrites the dump file; errors are reported once on stderr and ignored. */
void pd_frame_dump_write(const struct pd_scene *scene, uint64_t window);

/* serde_json's formatting of a finite f64 (zmij, shortest round trip), used
 * for every float of the dump. Non-finite values are written as `null`. */
void pd_json_write_f64(pd_string *out, double value);
/* serde_json's string escaping, quotes included. */
void pd_json_write_str(pd_string *out, pd_str text);

#ifdef __cplusplus
}
#endif

#endif

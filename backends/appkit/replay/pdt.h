/* AppKit copy: from pam-desktop-s9-win32 backends/win32/replay/pdt.h (stage 9, commit 5907ac0),
   unchanged. The lead keeps one copy at merge time. */
/* Copied from pam-desktop-s6-gtk backends/gtk/replay/pdt.h (stage 6, commit 02302ad),
   with GLib replaced by glib_compat.h. Owned by stage 6: fixes go there first. */
/* `.pdt` values for the C replay of traces (docs/trace-format.md). */
#ifndef PGTK_PDT_H
#define PGTK_PDT_H

#include "pam_desktop_backend.h"

#include "glib_compat.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct PdtReader PdtReader;

PdtReader *pdt_reader_new(const char *text, size_t len);
void pdt_reader_free(PdtReader *r);
const char *pdt_error(const PdtReader *r);
void *pdt_alloc(PdtReader *r, size_t size);
bool pdt_at_end(PdtReader *r);
bool pdt_open(PdtReader *r, char bracket);
bool pdt_close(PdtReader *r, char bracket);
bool pdt_at_close(PdtReader *r);
const char *pdt_peek_atom(PdtReader *r);
bool pdt_peek_none(PdtReader *r);
bool pdt_take_none(PdtReader *r);
bool pdt_atom(PdtReader *r, const char **out);
bool pdt_u64(PdtReader *r, uint64_t *out);
bool pdt_i64(PdtReader *r, int64_t *out);
bool pdt_u32(PdtReader *r, uint32_t *out);
bool pdt_bool(PdtReader *r, bool *out);
bool pdt_f32(PdtReader *r, float *out);
bool pdt_f64(PdtReader *r, double *out);
bool pdt_color(PdtReader *r, pam_desktop_color *out);
bool pdt_str(PdtReader *r, pam_desktop_str *out);
bool pdt_hex(PdtReader *r, uint8_t **out, size_t *len);
bool pdt_option_str(PdtReader *r, bool *has, pam_desktop_str *out);
bool pdt_option_u64(PdtReader *r, bool *has, uint64_t *out);
bool pdt_option_u32(PdtReader *r, bool *has, uint32_t *out);
bool pdt_option_bool(PdtReader *r, int8_t *out);
bool pdt_option_pair_u32(PdtReader *r, bool *has, uint32_t *a, uint32_t *b);

bool pdt_point(PdtReader *r, pam_desktop_point *out);
bool pdt_size(PdtReader *r, pam_desktop_size *out);
bool pdt_rect(PdtReader *r, pam_desktop_rect *out);
bool pdt_view_class(PdtReader *r, pam_desktop_view_class *out);
bool pdt_cursor(PdtReader *r, pam_desktop_cursor *out);
bool pdt_decoration(PdtReader *r, pam_desktop_decoration *out);
bool pdt_layer(PdtReader *r, pam_desktop_layer_state *out);
bool pdt_text_block(PdtReader *r, pam_desktop_text_block *out);
bool pdt_text_content(PdtReader *r, pam_desktop_text_content *out);
bool pdt_text_geometry(PdtReader *r, pam_desktop_text_geometry *out);
bool pdt_input_config(PdtReader *r, pam_desktop_input_config *out);
bool pdt_accessibility(PdtReader *r, pam_desktop_accessibility *out);
/* BYTES sources own their bytes: release them unless handed to a backend. */
bool pdt_image_source(PdtReader *r, pam_desktop_image_source *out);
bool pdt_image_content(PdtReader *r, pam_desktop_image_content *out);
bool pdt_media_state(PdtReader *r, pam_desktop_media_state *out);
bool pdt_web_view_state(PdtReader *r, pam_desktop_web_view_state *out);
bool pdt_draw_commands(PdtReader *r, const pam_desktop_draw_command **out, size_t *count);
bool pdt_scroll_config(PdtReader *r, pam_desktop_scroll_config *out);
bool pdt_window_config(PdtReader *r, pam_desktop_window_config *out);
bool pdt_menu(PdtReader *r, pam_desktop_menu *out);
bool pdt_tray(PdtReader *r, pam_desktop_tray_config *out);
bool pdt_shortcuts(PdtReader *r, const pam_desktop_shortcut **out, size_t *count);
bool pdt_window_command(PdtReader *r, pam_desktop_window_command *out);
bool pdt_ids(PdtReader *r, const pam_desktop_node_id **out, size_t *count);

/* `< event …` for a backend event (BackendEvent's `.pdt` form); g_free. */
char *pdt_event_line(const pam_desktop_backend_event *event);

#endif

/* `.pdt` values for the C replay of traces (docs/trace-format.md). */
#ifndef PGTK_PDT_H
#define PGTK_PDT_H

#include "../include/pam_desktop_backend.h"

#include <glib.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct RpdtReader RpdtReader;

RpdtReader *rpdt_reader_new(const char *text, size_t len);
void rpdt_reader_free(RpdtReader *r);
const char *rpdt_error(const RpdtReader *r);
void *rpdt_alloc(RpdtReader *r, size_t size);
bool rpdt_at_end(RpdtReader *r);
bool rpdt_open(RpdtReader *r, char bracket);
bool rpdt_close(RpdtReader *r, char bracket);
bool rpdt_at_close(RpdtReader *r);
const char *rpdt_peek_atom(RpdtReader *r);
bool rpdt_peek_none(RpdtReader *r);
bool rpdt_take_none(RpdtReader *r);
bool rpdt_atom(RpdtReader *r, const char **out);
bool rpdt_u64(RpdtReader *r, uint64_t *out);
bool rpdt_i64(RpdtReader *r, int64_t *out);
bool rpdt_u32(RpdtReader *r, uint32_t *out);
bool rpdt_bool(RpdtReader *r, bool *out);
bool rpdt_f32(RpdtReader *r, float *out);
bool rpdt_f64(RpdtReader *r, double *out);
bool rpdt_color(RpdtReader *r, pam_desktop_color *out);
bool rpdt_str(RpdtReader *r, pam_desktop_str *out);
bool rpdt_hex(RpdtReader *r, uint8_t **out, size_t *len);
bool rpdt_option_str(RpdtReader *r, bool *has, pam_desktop_str *out);
bool rpdt_option_u64(RpdtReader *r, bool *has, uint64_t *out);
bool rpdt_option_u32(RpdtReader *r, bool *has, uint32_t *out);
bool rpdt_option_bool(RpdtReader *r, int8_t *out);
bool rpdt_option_pair_u32(RpdtReader *r, bool *has, uint32_t *a, uint32_t *b);

bool rpdt_point(RpdtReader *r, pam_desktop_point *out);
bool rpdt_size(RpdtReader *r, pam_desktop_size *out);
bool rpdt_rect(RpdtReader *r, pam_desktop_rect *out);
bool rpdt_view_class(RpdtReader *r, pam_desktop_view_class *out);
bool rpdt_cursor(RpdtReader *r, pam_desktop_cursor *out);
bool rpdt_decoration(RpdtReader *r, pam_desktop_decoration *out);
bool rpdt_layer(RpdtReader *r, pam_desktop_layer_state *out);
bool rpdt_text_block(RpdtReader *r, pam_desktop_text_block *out);
bool rpdt_text_content(RpdtReader *r, pam_desktop_text_content *out);
bool rpdt_text_geometry(RpdtReader *r, pam_desktop_text_geometry *out);
bool rpdt_input_config(RpdtReader *r, pam_desktop_input_config *out);
bool rpdt_accessibility(RpdtReader *r, pam_desktop_accessibility *out);
/* BYTES sources own their bytes: release them unless handed to a backend. */
bool rpdt_image_source(RpdtReader *r, pam_desktop_image_source *out);
bool rpdt_image_content(RpdtReader *r, pam_desktop_image_content *out);
bool rpdt_media_state(RpdtReader *r, pam_desktop_media_state *out);
bool rpdt_web_view_state(RpdtReader *r, pam_desktop_web_view_state *out);
bool rpdt_draw_commands(RpdtReader *r, const pam_desktop_draw_command **out, size_t *count);
bool rpdt_scroll_config(RpdtReader *r, pam_desktop_scroll_config *out);
bool rpdt_window_config(RpdtReader *r, pam_desktop_window_config *out);
bool rpdt_menu(RpdtReader *r, pam_desktop_menu *out);
bool rpdt_tray(RpdtReader *r, pam_desktop_tray_config *out);
bool rpdt_shortcuts(RpdtReader *r, const pam_desktop_shortcut **out, size_t *count);
bool rpdt_window_command(RpdtReader *r, pam_desktop_window_command *out);
bool rpdt_ids(RpdtReader *r, const pam_desktop_node_id **out, size_t *count);

/* `< event …` for a backend event (BackendEvent's `.pdt` form); g_free. */
char *rpdt_event_line(const pam_desktop_backend_event *event);

#endif

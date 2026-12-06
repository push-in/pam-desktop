/* `.pdt` writers of the backend values (trace/types.rs), for the tracing
 * backend and tests. Struct fields in the Rust declaration order. */
#ifndef PD_TRACE_TYPES_H
#define PD_TRACE_TYPES_H

#include "pd_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

void pdt_put_view_class(pdt_writer *w, pam_desktop_view_class value);
void pdt_put_cursor(pdt_writer *w, pam_desktop_cursor value);
void pdt_put_point(pdt_writer *w, pam_desktop_point p);
void pdt_put_size(pdt_writer *w, pam_desktop_size s);
void pdt_put_rect(pdt_writer *w, pam_desktop_rect rect);
void pdt_put_decoration(pdt_writer *w, const pam_desktop_decoration *d);
void pdt_put_layer(pdt_writer *w, const pam_desktop_layer_state *layer);
void pdt_put_char_metrics(pdt_writer *w, const pam_desktop_char_metrics *m);
void pdt_put_text_content(pdt_writer *w, const pam_desktop_text_content *c);
void pdt_put_text_geometry(pdt_writer *w, pam_desktop_text_geometry g);
void pdt_put_input_config(pdt_writer *w, const pam_desktop_input_config *c);
void pdt_put_accessibility(pdt_writer *w, const pam_desktop_accessibility *a);
void pdt_put_image_content(pdt_writer *w, const pam_desktop_image_content *c);
void pdt_put_media_state(pdt_writer *w, const pam_desktop_media_state *s);
void pdt_put_web_view_state(pdt_writer *w, const pam_desktop_web_view_state *s);
void pdt_put_draw_command(pdt_writer *w, const pam_desktop_draw_command *c);
void pdt_put_alert(pdt_writer *w, const pam_desktop_alert_config *a);
void pdt_put_scroll_config(pdt_writer *w, const pam_desktop_scroll_config *c);
void pdt_put_backdrop_boxes(pdt_writer *w, pam_desktop_backdrop_boxes value);
void pdt_put_menu(pdt_writer *w, pam_desktop_menu menu);
void pdt_put_file_dialog(pdt_writer *w, const pam_desktop_file_dialog_config *c);
void pdt_put_tray(pdt_writer *w, const pam_desktop_tray_config *t);
void pdt_put_notification(pdt_writer *w, const pam_desktop_notification_config *n);
void pdt_put_shortcut(pdt_writer *w, const pam_desktop_shortcut *s);
void pdt_put_share(pdt_writer *w, const pam_desktop_share_request *s);
void pdt_put_window_state(pdt_writer *w, const pam_desktop_window_state *s);
void pdt_put_window_command(pdt_writer *w, const pam_desktop_window_command *c);
void pdt_put_print_document(pdt_writer *w, const pam_desktop_print_document *d);

bool pdt_get_char_metrics(pdt_reader *r, pam_desktop_char_metrics *out);

#ifdef __cplusplus
}
#endif

#endif

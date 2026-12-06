/* values.c: owned deep copies of the ABI values the backend keeps. */
#ifndef PAB_VALUES_H
#define PAB_VALUES_H

#include "../../../include/pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

pam_desktop_str str_dup(pam_desktop_str text);
pam_desktop_str str_from(const char *text);
void str_clear(pam_desktop_str *text);
bool str_eq(pam_desktop_str a, pam_desktop_str b);

void decoration_init(pam_desktop_decoration *d);
void decoration_copy(pam_desktop_decoration *dst, const pam_desktop_decoration *src);
void decoration_clear(pam_desktop_decoration *d);
bool color_matrix_eq(const pam_desktop_decoration *a, const pam_desktop_decoration *b);
pam_desktop_radii radii_all(float v);
bool layer_eq(const pam_desktop_layer_state *a, const pam_desktop_layer_state *b);
bool scroll_config_eq(const pam_desktop_scroll_config *a, const pam_desktop_scroll_config *b);
bool image_content_eq(const pam_desktop_image_content *a, const pam_desktop_image_content *b);
bool font_spec_eq(const pam_desktop_font_spec *a, const pam_desktop_font_spec *b);
void text_block_copy(pam_desktop_text_block *dst, const pam_desktop_text_block *src);
void text_block_clear(pam_desktop_text_block *block);
void text_content_copy(pam_desktop_text_content *dst, const pam_desktop_text_content *src);
void text_content_clear(pam_desktop_text_content *content);
pam_desktop_draw_command *draw_commands_copy(const pam_desktop_draw_command *commands, size_t count);
void draw_commands_free(pam_desktop_draw_command *commands, size_t count);
pam_desktop_accessibility *accessibility_dup(const pam_desktop_accessibility *a);
void accessibility_free(pam_desktop_accessibility *a);
bool accessibility_eq(const pam_desktop_accessibility *a, const pam_desktop_accessibility *b);
void input_config_copy(pam_desktop_input_config *dst, const pam_desktop_input_config *src);
void input_config_clear(pam_desktop_input_config *c);
pam_desktop_menu_node *menu_copy(const pam_desktop_menu_node *nodes, size_t count);
void menu_free(pam_desktop_menu_node *nodes, size_t count);
void media_state_copy(pam_desktop_media_state *dst, const pam_desktop_media_state *src);
void media_state_clear(pam_desktop_media_state *state);
bool media_source_eq(const pam_desktop_media_state *a, const pam_desktop_media_state *b);
void web_view_state_copy(pam_desktop_web_view_state *dst, const pam_desktop_web_view_state *src);
void web_view_state_clear(pam_desktop_web_view_state *state);
bool web_source_eq(const pam_desktop_web_view_state *a, const pam_desktop_web_view_state *b);

#ifdef __cplusplus
}
#endif

#endif

/* backend.rs `InputConfig`, owned. */
#include "pd_input_config.h"

static pd_string string_clone(const pd_string *s) {
    pd_string out = {0};
    if (s->ptr) {
        pd_string_push(&out, s->ptr, s->len);
    }
    return out;
}

void pd_input_config_init(pd_input_config *config) {
    memset(config, 0, sizeof *config);
    config->font = pd_font_spec_default();
    config->align = PD_ALIGN_START;
    config->vertical = PAM_DESKTOP_VERTICAL_CENTER;
    config->insets = PD_INSETS_ZERO;
    config->editable = true;
    config->enabled = true;
    config->purpose = PAM_DESKTOP_INPUT_PURPOSE_TEXT;
    config->capitalization = PAM_DESKTOP_CAPITALIZATION_SENTENCES;
    config->spellcheck = true;
}

void pd_input_config_free(pd_input_config *config) {
    pd_string_free(&config->placeholder);
    pd_string_free(&config->font.family);
    pd_string_free(&config->font.features);
}

pd_input_config pd_input_config_clone(const pd_input_config *config) {
    pd_input_config out = *config;
    out.placeholder = string_clone(&config->placeholder);
    out.font.family = string_clone(&config->font.family);
    out.font.features = string_clone(&config->font.features);
    return out;
}

bool pd_input_config_eq(const pd_input_config *a, const pd_input_config *b) {
    return pd_str_eq(pd_string_view(&a->placeholder), pd_string_view(&b->placeholder)) &&
           pd_opt_color_eq(a->placeholder_color, b->placeholder_color) && pd_font_spec_eq(&a->font, &b->font) &&
           pd_opt_color_eq(a->color, b->color) && a->align == b->align && a->vertical == b->vertical &&
           a->insets.left == b->insets.left && a->insets.top == b->insets.top &&
           a->insets.right == b->insets.right && a->insets.bottom == b->insets.bottom &&
           a->letter_spacing == b->letter_spacing && a->has_line_height == b->has_line_height &&
           (!a->has_line_height || a->line_height == b->line_height) && a->antialiased == b->antialiased &&
           a->secure == b->secure && a->editable == b->editable && a->enabled == b->enabled &&
           a->has_max_length == b->has_max_length && (!a->has_max_length || a->max_length == b->max_length) &&
           a->purpose == b->purpose && a->capitalization == b->capitalization && a->spellcheck == b->spellcheck &&
           pd_opt_color_eq(a->selection_color, b->selection_color) && pd_opt_color_eq(a->caret_color, b->caret_color) &&
           a->caret_hidden == b->caret_hidden && a->context_menu_hidden == b->context_menu_hidden &&
           a->select_on_focus == b->select_on_focus && a->submit_on_enter == b->submit_on_enter;
}

static pam_desktop_str view(const pd_string *s) {
    pam_desktop_str out = {s->ptr ? s->ptr : "", s->len};
    return out;
}

static pam_desktop_color color_of(pd_color c) {
    pam_desktop_color out = {c.r, c.g, c.b, c.a};
    return out;
}

pam_desktop_input_config pd_input_config_view(const pd_input_config *config) {
    pam_desktop_input_config out;
    memset(&out, 0, sizeof out);
    out.placeholder = view(&config->placeholder);
    out.has_placeholder_color = config->placeholder_color.some;
    out.placeholder_color = color_of(config->placeholder_color.value);
    out.font.family = view(&config->font.family);
    out.font.size = config->font.size;
    out.font.weight = config->font.weight;
    out.font.italic = config->font.italic;
    out.font.features = view(&config->font.features);
    out.has_color = config->color.some;
    out.color = color_of(config->color.value);
    out.align = (pam_desktop_text_align)config->align;
    out.vertical = config->vertical;
    out.insets.left = config->insets.left;
    out.insets.top = config->insets.top;
    out.insets.right = config->insets.right;
    out.insets.bottom = config->insets.bottom;
    out.letter_spacing = config->letter_spacing;
    out.has_line_height = config->has_line_height;
    out.line_height = config->line_height;
    out.antialiased = config->antialiased;
    out.secure = config->secure;
    out.editable = config->editable;
    out.enabled = config->enabled;
    out.has_max_length = config->has_max_length;
    out.max_length = config->max_length;
    out.purpose = config->purpose;
    out.capitalization = config->capitalization;
    out.spellcheck = config->spellcheck;
    out.has_selection_color = config->selection_color.some;
    out.selection_color = color_of(config->selection_color.value);
    out.has_caret_color = config->caret_color.some;
    out.caret_color = color_of(config->caret_color.value);
    out.caret_hidden = config->caret_hidden;
    out.context_menu_hidden = config->context_menu_hidden;
    out.select_on_focus = config->select_on_focus;
    out.submit_on_enter = config->submit_on_enter;
    return out;
}

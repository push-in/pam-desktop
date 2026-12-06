/* Native text entry: GtkText for single-line fields and GtkTextView for
   editors; the surrounding box is painted by the PamView that holds the
   control. Port of crates/pam-desktop-gtk/src/input.rs. */
#include "gtk_backend.h"

#include <stdio.h>
#include <string.h>

static guint64 NEXT_CLASS = 1;

struct PgtkInputHost {
    int refs;
    pam_desktop_node_id id;
    pam_desktop_event_queue *events;
    /* Line: `text`; area: `scrolled` holding `view`. */
    GtkText *text;
    GtkScrolledWindow *scrolled;
    GtkTextView *view;
    /* Set while the host itself changes the text or the selection. */
    bool updating;
    pam_desktop_input_config config; /* owned strings */
    GtkCssProvider *provider;
    char *css_class;
    pam_desktop_size size;
    GWeakRef container;
};

static void config_clear(pam_desktop_input_config *config)
{
    pgtk_str_clear(&config->placeholder);
    pgtk_str_clear(&config->font.family);
    pgtk_str_clear(&config->font.features);
}

static void config_copy(pam_desktop_input_config *dst, const pam_desktop_input_config *src)
{
    *dst = *src;
    dst->placeholder = pgtk_str_dup(src->placeholder);
    dst->font.family = pgtk_str_dup(src->font.family);
    dst->font.features = pgtk_str_dup(src->font.features);
}

/* `InputConfig::default()`. */
static void config_default(pam_desktop_input_config *config)
{
    memset(config, 0, sizeof *config);
    config->placeholder = pgtk_str_dup(pgtk_str_from(""));
    config->font.family = pgtk_str_dup(pgtk_str_from(""));
    config->font.features = pgtk_str_dup(pgtk_str_from(""));
    config->font.size = 14.0f;
    config->font.weight = 400;
    config->align = PAM_DESKTOP_TEXT_ALIGN_START;
    config->vertical = PAM_DESKTOP_VERTICAL_CENTER;
    config->editable = true;
    config->enabled = true;
    config->purpose = PAM_DESKTOP_INPUT_PURPOSE_TEXT;
    config->capitalization = PAM_DESKTOP_CAPITALIZATION_SENTENCES;
    config->spellcheck = true;
}

static PgtkInputHost *host_ref(PgtkInputHost *host)
{
    host->refs++;
    return host;
}

static void host_unref(gpointer data)
{
    PgtkInputHost *host = data;
    if (--host->refs > 0)
        return;
    config_clear(&host->config);
    g_object_unref(host->provider);
    g_free(host->css_class);
    g_weak_ref_clear(&host->container);
    g_free(host);
}

static void host_closure_unref(gpointer data, GClosure *closure) { host_unref(data); }

static char *css_color(pam_desktop_color color)
{
    /* Rust's `{:.3}` ignores the locale. */
    char alpha[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(alpha, sizeof alpha, "%.3f", (double)((float)color.a / 255.0f));
    return g_strdup_printf("rgba(%u,%u,%u,%s)", color.r, color.g, color.b, alpha);
}

/* Reports an input event once GTK finished the signal emission it came from. */
static void emit(PgtkInputHost *host, pam_desktop_input_event event)
{
    pam_desktop_backend_event wrapped = {.kind = PAM_DESKTOP_EVENT_INPUT};
    wrapped.u.input.id = host->id;
    wrapped.u.input.event = event;
    pgtk_push_later(host->events, &wrapped, G_PRIORITY_HIGH);
}

static void emit_text(PgtkInputHost *host, pam_desktop_input_event_kind kind, const char *text, uint32_t start,
                      uint32_t end)
{
    pam_desktop_input_event event = {kind, pgtk_str_from(text), start, end, {0, 0}};
    emit(host, event);
}

/* Rust char::is_control: general category Cc. */
static bool is_control(gunichar character) { return character < 0x20 || (character >= 0x7F && character < 0xA0); }

/* The text of a key for KeyPressed (g_free), NULL for none. */
static char *key_text(guint keyval, GdkModifierType state)
{
    if (state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_META_MASK))
        return NULL;
    switch (keyval) {
    case GDK_KEY_BackSpace: return g_strdup("Backspace");
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
    case GDK_KEY_ISO_Enter: return g_strdup("Enter");
    default: break;
    }
    gunichar character = gdk_keyval_to_unicode(keyval);
    if (character == 0 || is_control(character))
        return NULL;
    char buffer[8] = {0};
    g_unichar_to_utf8(character, buffer);
    return g_strdup(buffer);
}

uint32_t pgtk_char_to_utf16(const char *text, uint32_t chars)
{
    uint32_t units = 0, count = 0;
    for (const char *p = text; *p && count < chars; p = g_utf8_next_char(p), count++)
        units += g_utf8_get_char(p) >= 0x10000 ? 2 : 1;
    return units;
}

uint32_t pgtk_utf16_to_char(const char *text, uint32_t offset)
{
    uint32_t units = 0, characters = 0;
    for (const char *p = text; *p; p = g_utf8_next_char(p)) {
        uint32_t width = g_utf8_get_char(p) >= 0x10000 ? 2 : 1;
        if (units + width > offset)
            break;
        units += width;
        characters++;
    }
    return characters;
}

static char *buffer_text(GtkTextBuffer *buffer)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

/* GtkTextView has no placeholder: the box paints it while the editor is empty. */
static void show_placeholder(PamView *container, const pam_desktop_input_config *config, bool empty)
{
    if (!empty || config->placeholder.len == 0) {
        pam_view_set_text(container, NULL);
        return;
    }
    pam_desktop_color color;
    if (config->has_placeholder_color)
        color = config->placeholder_color;
    else
        color = pam_desktop_color_with_alpha(config->has_color ? config->color : (pam_desktop_color){128, 128, 128, 255},
                                             0.45f);
    pam_desktop_text_run run;
    memset(&run, 0, sizeof run);
    run.text = config->placeholder;
    run.font = config->font;
    run.has_color = true;
    run.color = color;
    run.letter_spacing = config->letter_spacing;
    pam_desktop_text_content content;
    memset(&content, 0, sizeof content);
    content.block.runs = &run;
    content.block.run_count = 1;
    content.block.align = config->align;
    content.block.line_height = config->has_line_height ? config->line_height : 0.0f;
    content.insets = config->insets;
    content.vertical = PAM_DESKTOP_VERTICAL_TOP;
    content.is_inline = false;
    pam_view_set_text(container, &content);
}

/* GTK lays out its entries' text at whole-pixel glyph positions at scale 1:
   their contexts use unrounded positions too. */
static void subpixel_text(GtkWidget *widget)
{
    GPtrArray *pending = g_ptr_array_new();
    g_ptr_array_add(pending, widget);
    while (pending->len > 0) {
        GtkWidget *current = g_ptr_array_steal_index(pending, pending->len - 1);
        PangoContext *context = gtk_widget_get_pango_context(current);
        if (pango_context_get_round_glyph_positions(context)) {
            pango_context_set_round_glyph_positions(context, FALSE);
            gtk_widget_queue_draw(current);
        }
        for (GtkWidget *child = gtk_widget_get_first_child(current); child; child = gtk_widget_get_next_sibling(child))
            g_ptr_array_add(pending, child);
    }
    g_ptr_array_unref(pending);
}

/* ---- signal handlers --------------------------------------------------- */

static void area_changed(GtkTextBuffer *buffer, gpointer data)
{
    PgtkInputHost *host = data;
    char *text = buffer_text(buffer);
    PamView *container = g_weak_ref_get(&host->container);
    if (container) {
        show_placeholder(container, &host->config, text[0] == 0);
        g_object_unref(container);
    }
    if (!host->updating) {
        int position;
        g_object_get(buffer, "cursor-position", &position, NULL);
        uint32_t caret = pgtk_char_to_utf16(text, (uint32_t)MAX(position, 0));
        emit_text(host, PAM_DESKTOP_INPUT_EDITED, text, caret, caret);
    }
    g_free(text);
}

static void area_cursor(GObject *object, GParamSpec *pspec, gpointer data)
{
    PgtkInputHost *host = data;
    if (host->updating)
        return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(object);
    char *text = buffer_text(buffer);
    GtkTextIter start, end;
    int a, b;
    if (gtk_text_buffer_get_selection_bounds(buffer, &start, &end)) {
        a = gtk_text_iter_get_offset(&start);
        b = gtk_text_iter_get_offset(&end);
    } else {
        g_object_get(buffer, "cursor-position", &a, NULL);
        b = a;
    }
    emit_text(host, PAM_DESKTOP_INPUT_SELECTION_CHANGED, "", pgtk_char_to_utf16(text, (uint32_t)MAX(a, 0)),
              pgtk_char_to_utf16(text, (uint32_t)MAX(b, 0)));
    g_free(text);
}

static gboolean area_key(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state,
                         gpointer data)
{
    PgtkInputHost *host = data;
    char *text = key_text(keyval, state);
    if (!text)
        return GDK_EVENT_PROPAGATE;
    bool submits = strcmp(text, "Enter") == 0 && host->config.submit_on_enter && !(state & GDK_SHIFT_MASK);
    emit_text(host, PAM_DESKTOP_INPUT_KEY_PRESSED, text, 0, 0);
    g_free(text);
    if (submits) {
        emit_text(host, PAM_DESKTOP_INPUT_SUBMITTED, "", 0, 0);
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static void line_changed(GtkEditable *editable, gpointer data)
{
    PgtkInputHost *host = data;
    if (host->updating)
        return;
    const char *value = gtk_editable_get_text(editable);
    uint32_t caret = pgtk_char_to_utf16(value, (uint32_t)MAX(gtk_editable_get_position(editable), 0));
    emit_text(host, PAM_DESKTOP_INPUT_EDITED, value, caret, caret);
}

static void line_activate(GtkText *text, gpointer data)
{
    emit_text(data, PAM_DESKTOP_INPUT_SUBMITTED, "", 0, 0);
}

static void line_selection(GObject *object, GParamSpec *pspec, gpointer data)
{
    PgtkInputHost *host = data;
    if (host->updating)
        return;
    GtkEditable *editable = GTK_EDITABLE(object);
    const char *value = gtk_editable_get_text(editable);
    int start, end;
    if (!gtk_editable_get_selection_bounds(editable, &start, &end)) {
        start = gtk_editable_get_position(editable);
        end = start;
    }
    emit_text(host, PAM_DESKTOP_INPUT_SELECTION_CHANGED, "", pgtk_char_to_utf16(value, (uint32_t)MAX(start, 0)),
              pgtk_char_to_utf16(value, (uint32_t)MAX(end, 0)));
}

static gboolean line_key(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state,
                         gpointer data)
{
    char *text = key_text(keyval, state);
    if (text) {
        emit_text(data, PAM_DESKTOP_INPUT_KEY_PRESSED, text, 0, 0);
        g_free(text);
    }
    return GDK_EVENT_PROPAGATE;
}

static void resized(void *data, float width, float height)
{
    GtkWidget *target = g_weak_ref_get(data);
    if (target) {
        subpixel_text(target);
        g_object_unref(target);
    }
}

static void weak_free(void *data)
{
    g_weak_ref_clear(data);
    g_free(data);
}

static void select_all(gpointer data)
{
    GtkWidget *widget = data;
    if (GTK_IS_TEXT(widget)) {
        gtk_editable_select_region(GTK_EDITABLE(widget), 0, -1);
    } else if (GTK_IS_TEXT_VIEW(widget)) {
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        gtk_text_buffer_select_range(buffer, &start, &end);
    }
}

static void focus_enter(GtkEventControllerFocus *controller, gpointer data)
{
    PgtkInputHost *host = data;
    if (!host->config.select_on_focus)
        return;
    GtkWidget *widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
    if (!widget)
        return;
    /* After GTK placed the caret for the click that focused it. */
    pgtk_idle_once_full(G_PRIORITY_DEFAULT_IDLE, select_all, g_object_ref(widget), g_object_unref);
}

static GtkEventController *key_controller(GCallback callback, PgtkInputHost *host)
{
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_data(keys, "key-pressed", callback, host_ref(host), host_closure_unref, 0);
    return keys;
}

/* ---- the host ----------------------------------------------------------- */

PgtkInputHost *pgtk_input_host_new(pam_desktop_node_id id, bool multiline, PamView *container,
                                   pam_desktop_event_queue *events)
{
    PgtkInputHost *host = g_new0(PgtkInputHost, 1);
    host->refs = 1;
    host->id = id;
    host->events = events;
    config_default(&host->config);
    host->css_class = g_strdup_printf("pam-input-%" G_GUINT64_FORMAT, NEXT_CLASS++);
    host->provider = gtk_css_provider_new();
    g_weak_ref_init(&host->container, container);
    GdkDisplay *display = gdk_display_get_default();
    if (display)
        gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(host->provider),
                                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    GtkWidget *target;
    if (multiline) {
        GtkWidget *view = gtk_text_view_new();
        gtk_widget_add_css_class(view, host->css_class);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
        gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(view), FALSE);
        GtkWidget *scrolled = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), FALSE);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), view);
        gtk_widget_set_parent(scrolled, GTK_WIDGET(container));
        host->scrolled = GTK_SCROLLED_WINDOW(scrolled);
        host->view = GTK_TEXT_VIEW(view);
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        g_signal_connect_data(buffer, "changed", G_CALLBACK(area_changed), host_ref(host), host_closure_unref, 0);
        g_signal_connect_data(buffer, "notify::cursor-position", G_CALLBACK(area_cursor), host_ref(host),
                              host_closure_unref, 0);
        gtk_widget_add_controller(view, key_controller(G_CALLBACK(area_key), host));
        target = view;
    } else {
        GtkWidget *text = gtk_text_new();
        gtk_widget_add_css_class(text, host->css_class);
        gtk_text_set_propagate_text_width(GTK_TEXT(text), FALSE);
        gtk_text_set_truncate_multiline(GTK_TEXT(text), TRUE);
        gtk_editable_set_width_chars(GTK_EDITABLE(text), 0);
        gtk_editable_set_max_width_chars(GTK_EDITABLE(text), 0);
        /* Chromium clips a long placeholder at the field edge. */
        gtk_widget_set_overflow(text, GTK_OVERFLOW_HIDDEN);
        pgtk_layout_entry(text)->clip_width = true;
        gtk_widget_set_parent(text, GTK_WIDGET(container));
        host->text = GTK_TEXT(text);
        g_signal_connect_data(text, "changed", G_CALLBACK(line_changed), host_ref(host), host_closure_unref, 0);
        g_signal_connect_data(text, "activate", G_CALLBACK(line_activate), host_ref(host), host_closure_unref, 0);
        g_signal_connect_data(text, "notify::cursor-position", G_CALLBACK(line_selection), host_ref(host),
                              host_closure_unref, 0);
        g_signal_connect_data(text, "notify::selection-bound", G_CALLBACK(line_selection), host_ref(host),
                              host_closure_unref, 0);
        gtk_widget_add_controller(text, key_controller(G_CALLBACK(line_key), host));
        target = text;
    }
    /* GTK resets its text contexts to whole-pixel glyph positions on every
       style update at scale 1: unrounded again when the box is allocated. */
    GWeakRef *weak = g_new0(GWeakRef, 1);
    g_weak_ref_init(weak, target);
    pam_view_set_on_resize(container, resized, weak, weak_free);
    /* Select everything on focus when the application asks for it. */
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect_data(focus, "enter", G_CALLBACK(focus_enter), host_ref(host), host_closure_unref, 0);
    gtk_widget_add_controller(target, focus);
    return host;
}

void pgtk_input_host_free(PgtkInputHost *host) { host_unref(host); }

/* The widget placed inside the container. */
static GtkWidget *host_widget(PgtkInputHost *host)
{
    return host->text ? GTK_WIDGET(host->text) : GTK_WIDGET(host->scrolled);
}

GtkWidget *pgtk_input_host_focus_target(PgtkInputHost *host)
{
    return host->text ? GTK_WIDGET(host->text) : GTK_WIDGET(host->view);
}

static char *current_text(PgtkInputHost *host)
{
    if (host->text)
        return g_strdup(gtk_editable_get_text(GTK_EDITABLE(host->text)));
    return buffer_text(gtk_text_view_get_buffer(host->view));
}

void pgtk_input_host_layout(PgtkInputHost *host, pam_desktop_size size, PamView *container)
{
    host->size = size;
    pam_desktop_insets insets = host->config.insets;
    PgtkChildLayout *layout = pgtk_layout_entry(host_widget(host));
    layout->frame = (pam_desktop_rect){insets.left, insets.top, fmaxf(size.width - (insets.left + insets.right), 0.0f),
                                       fmaxf(size.height - (insets.top + insets.bottom), 0.0f)};
    gtk_widget_queue_allocate(GTK_WIDGET(container));
}

void pgtk_input_host_configure(PgtkInputHost *host, const pam_desktop_input_config *config, PamView *container)
{
    pam_desktop_input_config copy;
    config_copy(&copy, config);
    config_clear(&host->config);
    host->config = copy;
    config = &host->config;
    char size[64], spacing[64];
    pgtk_fmt_f64(pgtk_text_face_size(config->font.size) / (double)PANGO_SCALE, size);
    pgtk_fmt_f32(config->letter_spacing, spacing);
    GString *rules = g_string_new(NULL);
    g_string_append_printf(rules,
                           "font-size: %spx; font-weight: %u; font-style: %s; letter-spacing: %spx; "
                           "background: none; border: none; box-shadow: none; outline: none; padding: 0; margin: 0; "
                           "min-height: 0;",
                           size, config->font.weight, config->font.italic ? "italic" : "normal", spacing);
    char *families = NULL;
    if (config->font.family.len) {
        bool changed;
        families = pgtk_font_stack(config->font.family.ptr, &changed);
        if (changed) {
            PangoFontMap *map = pango_context_get_font_map(gtk_widget_get_pango_context(host_widget(host)));
            if (map)
                pgtk_invalidate_map(map);
        }
    } else {
        families = g_strdup("");
    }
    if (families[0]) {
        char *list = pgtk_css_list(families);
        g_string_append_printf(rules, " font-family: %s;", list);
        g_free(list);
    }
    if (config->has_color) {
        char *color = css_color(config->color);
        g_string_append_printf(rules, " color: %s;", color);
        g_free(color);
    }
    if (config->caret_hidden) {
        g_string_append(rules, " caret-color: transparent;");
    } else if (config->has_caret_color) {
        char *color = css_color(config->caret_color);
        g_string_append_printf(rules, " caret-color: %s;", color);
        g_free(color);
    }
    const char *cls = host->css_class;
    GString *css = g_string_new(NULL);
    g_string_append_printf(css, ".%s, .%s text { %s }\n", cls, cls, rules->str);
    if (config->has_placeholder_color) {
        char *color = css_color(config->placeholder_color);
        g_string_append_printf(css, ".%s > placeholder { color: %s; opacity: 1; }\n", cls, color);
        g_free(color);
    } else {
        /* Without an authored colour the hint is a dimmed version of the text. */
        g_string_append_printf(css, ".%s > placeholder { color: alpha(currentColor, 0.45); opacity: 1; }\n", cls);
    }
    if (config->has_selection_color) {
        char *color = css_color(config->selection_color);
        g_string_append_printf(css, ".%s selection, .%s text selection { background-color: %s; }\n", cls, cls, color);
        g_free(color);
    }
    pgtk_load_css(host->provider, css->str);
    g_string_free(css, TRUE);
    g_string_free(rules, TRUE);

    GtkInputPurpose purpose;
    switch (config->purpose) {
    case PAM_DESKTOP_INPUT_PURPOSE_EMAIL: purpose = GTK_INPUT_PURPOSE_EMAIL; break;
    case PAM_DESKTOP_INPUT_PURPOSE_NUMBER: purpose = GTK_INPUT_PURPOSE_DIGITS; break;
    case PAM_DESKTOP_INPUT_PURPOSE_DECIMAL: purpose = GTK_INPUT_PURPOSE_NUMBER; break;
    case PAM_DESKTOP_INPUT_PURPOSE_PHONE: purpose = GTK_INPUT_PURPOSE_PHONE; break;
    case PAM_DESKTOP_INPUT_PURPOSE_URL: purpose = GTK_INPUT_PURPOSE_URL; break;
    default: purpose = GTK_INPUT_PURPOSE_FREE_FORM; break;
    }
    GtkInputHints hints = config->spellcheck ? GTK_INPUT_HINT_SPELLCHECK : GTK_INPUT_HINT_NO_SPELLCHECK;
    switch (config->capitalization) {
    case PAM_DESKTOP_CAPITALIZATION_NONE: hints |= GTK_INPUT_HINT_LOWERCASE; break;
    case PAM_DESKTOP_CAPITALIZATION_SENTENCES: hints |= GTK_INPUT_HINT_UPPERCASE_SENTENCES; break;
    case PAM_DESKTOP_CAPITALIZATION_WORDS: hints |= GTK_INPUT_HINT_UPPERCASE_WORDS; break;
    case PAM_DESKTOP_CAPITALIZATION_CHARACTERS: hints |= GTK_INPUT_HINT_UPPERCASE_CHARS; break;
    }
    float alignment = config->align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? 0.5f
                      : config->align == PAM_DESKTOP_TEXT_ALIGN_END  ? 1.0f
                                                                     : 0.0f;
    if (host->text) {
        GtkText *text = host->text;
        gtk_text_set_placeholder_text(text, config->placeholder.len ? config->placeholder.ptr : NULL);
        /* GTK's placeholder label ellipsizes by default. */
        for (GtkWidget *child = gtk_widget_get_first_child(GTK_WIDGET(text)); child;
             child = gtk_widget_get_next_sibling(child))
            if (GTK_IS_LABEL(child))
                gtk_label_set_ellipsize(GTK_LABEL(child), PANGO_ELLIPSIZE_NONE);
        gtk_text_set_invisible_char(text, 0x2022);
        gtk_text_set_visibility(text, !config->secure);
        gtk_text_set_input_purpose(text, config->secure ? GTK_INPUT_PURPOSE_PASSWORD : purpose);
        gtk_text_set_input_hints(text, hints);
        gtk_editable_set_editable(GTK_EDITABLE(text), config->editable);
        gtk_widget_set_sensitive(GTK_WIDGET(text), config->enabled);
        gtk_editable_set_alignment(GTK_EDITABLE(text), alignment);
        gtk_text_set_max_length(text, config->has_max_length ? (int)MIN(config->max_length, (uint32_t)INT32_MAX) : 0);
        gtk_widget_set_valign(GTK_WIDGET(text), config->vertical == PAM_DESKTOP_VERTICAL_TOP      ? GTK_ALIGN_START
                                                : config->vertical == PAM_DESKTOP_VERTICAL_CENTER ? GTK_ALIGN_FILL
                                                                                                  : GTK_ALIGN_END);
    } else {
        GtkTextView *view = host->view;
        gtk_text_view_set_input_purpose(view, purpose);
        gtk_text_view_set_input_hints(view, hints);
        gtk_text_view_set_editable(view, config->editable);
        gtk_widget_set_sensitive(GTK_WIDGET(view), config->enabled);
        gtk_text_view_set_cursor_visible(view, !config->caret_hidden);
        /* A CSS line box: the half-leading of `line-height` above and below each line. */
        int leading = 0;
        if (config->has_line_height) {
            PangoFontDescription *description = pango_font_description_new();
            if (families[0])
                pango_font_description_set_family(description, families);
            pango_font_description_set_weight(description, pgtk_text_weight(config->font.weight));
            pango_font_description_set_absolute_size(description, (double)config->font.size * (double)PANGO_SCALE);
            PangoFontMetrics *metrics =
                pango_context_get_metrics(gtk_widget_get_pango_context(GTK_WIDGET(view)), description, NULL);
            float natural = roundf((float)pango_font_metrics_get_ascent(metrics) / (float)PANGO_SCALE) +
                            roundf((float)pango_font_metrics_get_descent(metrics) / (float)PANGO_SCALE);
            pango_font_metrics_unref(metrics);
            pango_font_description_free(description);
            leading = pgtk_f32_to_i32(floorf(fmaxf((config->line_height - natural) / 2.0f, 0.0f)));
        }
        gtk_text_view_set_pixels_above_lines(view, leading);
        gtk_text_view_set_pixels_below_lines(view, leading);
        gtk_text_view_set_justification(view, config->align == PAM_DESKTOP_TEXT_ALIGN_CENTER ? GTK_JUSTIFY_CENTER
                                              : config->align == PAM_DESKTOP_TEXT_ALIGN_END  ? GTK_JUSTIFY_RIGHT
                                              : config->align == PAM_DESKTOP_TEXT_ALIGN_JUSTIFY ? GTK_JUSTIFY_FILL
                                                                                                : GTK_JUSTIFY_LEFT);
        char *text = current_text(host);
        show_placeholder(container, config, text[0] == 0);
        g_free(text);
    }
    g_free(families);
    pgtk_input_host_layout(host, host->size, container);
}

void pgtk_input_host_set_text(PgtkInputHost *host, const char *value, bool has_selection, uint32_t start, uint32_t end)
{
    host->updating = true;
    if (host->text) {
        GtkEditable *text = GTK_EDITABLE(host->text);
        if (strcmp(gtk_editable_get_text(text), value) != 0)
            gtk_editable_set_text(text, value);
        if (has_selection && start != end)
            gtk_editable_select_region(text, (int)pgtk_utf16_to_char(value, start), (int)pgtk_utf16_to_char(value, end));
        else if (has_selection)
            gtk_editable_set_position(text, (int)pgtk_utf16_to_char(value, start));
        else
            gtk_editable_set_position(text, -1);
    } else {
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(host->view);
        char *current = buffer_text(buffer);
        if (strcmp(current, value) != 0)
            gtk_text_buffer_set_text(buffer, value, -1);
        g_free(current);
        if (!has_selection) {
            uint32_t count = (uint32_t)MIN(g_utf8_strlen(value, -1), (glong)UINT32_MAX);
            start = end = count;
        }
        GtkTextIter a, b;
        gtk_text_buffer_get_iter_at_offset(buffer, &a, (int)pgtk_utf16_to_char(value, start));
        gtk_text_buffer_get_iter_at_offset(buffer, &b, (int)pgtk_utf16_to_char(value, end));
        gtk_text_buffer_select_range(buffer, &a, &b);
    }
    host->updating = false;
}

void pgtk_input_host_set_selection(PgtkInputHost *host, uint32_t start, uint32_t end)
{
    char *value = current_text(host);
    host->updating = true;
    int a = (int)pgtk_utf16_to_char(value, start), b = (int)pgtk_utf16_to_char(value, end);
    if (host->text) {
        gtk_editable_select_region(GTK_EDITABLE(host->text), a, b);
    } else {
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(host->view);
        GtkTextIter first, second;
        gtk_text_buffer_get_iter_at_offset(buffer, &first, a);
        gtk_text_buffer_get_iter_at_offset(buffer, &second, b);
        gtk_text_buffer_select_range(buffer, &first, &second);
    }
    host->updating = false;
    g_free(value);
}

/* Detaches the control and its stylesheet. */
void pgtk_input_host_destroy(PgtkInputHost *host)
{
    GtkWidget *widget = host_widget(host);
    GtkRoot *root = gtk_widget_get_root(widget);
    if (root && GTK_IS_WINDOW(root)) {
        GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(root));
        if (focused && (focused == widget || gtk_widget_is_ancestor(focused, widget)))
            /* Deliver focus-out while the GtkText is still attached. */
            gtk_window_set_focus(GTK_WINDOW(root), NULL);
    }
    pgtk_forget_layout(widget);
    if (gtk_widget_get_parent(widget))
        gtk_widget_unparent(widget);
    GdkDisplay *display = gdk_display_get_default();
    if (display)
        gtk_style_context_remove_provider_for_display(display, GTK_STYLE_PROVIDER(host->provider));
}

/* input.rs assert_placeholder_fallback support: show_placeholder. */
void pgtk_input_show_placeholder(PamView *container, const pam_desktop_input_config *config, bool empty)
{
    show_placeholder(container, config, empty);
}

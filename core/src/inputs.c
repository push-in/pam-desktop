/* Text inputs (inputs.rs). */
#include "pd_inputs.h"

#include <stdlib.h>

#include "pd_style.h"
#include "pd_wiremap.h"

#define SUBMIT_BLUR_AND_SUBMIT 2
#define SUBMIT_NEWLINE 3

/* ---- helpers ---------------------------------------------------------------- */

static pd_string string_from(pd_str text) {
    pd_string out = {0};
    pd_string_push(&out, text.ptr, text.len);
    return out;
}

static pd_string string_clone(const pd_string *s) { return string_from(pd_string_view(s)); }

static bool string_eq(const pd_string *a, const pd_string *b) {
    return pd_str_eq(pd_string_view(a), pd_string_view(b));
}

/* `text.chars().take(limit).collect()` */
static pd_string take_chars(pd_str text, size_t limit) {
    size_t offset = 0, n = 0;
    while (offset < text.len && n < limit) {
        pd_utf8_next(text.ptr, text.len, &offset);
        n++;
    }
    return string_from(pd_str_make(text.ptr, offset));
}

/* `HostCommand::InputText`'s text: takes `text`. */
static void set_command_text(pd_host_command *command, pd_string *text) {
    command->text_len = text->len;
    command->text = pd_string_finish(text);
}

/* `HostCommand::InputConfig`, applied by the runtime's flush. */
static void apply_input_config(pam_desktop_backend *backend, const pd_host_command *command) {
    pam_desktop_input_config view = pd_input_config_view((const pd_input_config *)command->payload);
    backend->vtable->set_input_config(backend->self, command->id, &view);
}

static void free_input_config(void *payload) {
    pd_input_config_free(payload);
    free(payload);
}

static void emit_string(pd_ctx *ctx, pd_node_id id, uint16_t marker, uint16_t kind, pd_string *text) {
    size_t length = text->len;
    char *bytes = pd_string_finish(text);
    pd_ctx_emit_if_owned(ctx, id, marker, kind, (uint8_t *)bytes, length);
}

static void emit_map(pd_ctx *ctx, pd_node_id id, uint16_t marker, uint16_t kind, pd_wiremap *map) {
    size_t length = 0;
    uint8_t *payload = pd_wiremap_encode(map, &length);
    pd_wiremap_free(map);
    pd_ctx_emit_if_owned(ctx, id, marker, kind, payload, length);
}

static pd_timer debounce_timer(pd_node_id id) { return pd_timer_make(PD_TIMER_INPUT_DEBOUNCE, id); }

static void input_free(pd_input *input) {
    pd_string_free(&input->text);
    for (size_t i = 0; i < input->in_flight_len; i++) {
        pd_string_free(&input->in_flight[i].text);
    }
    free(input->in_flight);
    pd_string_free(&input->last_sent);
    if (input->has_config) {
        pd_input_config_free(&input->config);
    }
    memset(input, 0, sizeof *input);
}

static void in_flight_clear(pd_input *input) {
    for (size_t i = 0; i < input->in_flight_len; i++) {
        pd_string_free(&input->in_flight[i].text);
    }
    input->in_flight_len = 0;
}

/* Drops the `count` oldest entries. */
static void in_flight_drain_front(pd_input *input, size_t count) {
    for (size_t i = 0; i < count; i++) {
        pd_string_free(&input->in_flight[i].text);
    }
    memmove(input->in_flight, input->in_flight + count, sizeof(pd_input_in_flight) * (input->in_flight_len - count));
    input->in_flight_len -= count;
}

static pd_input *input_get(const pd_inputs *inputs, pd_node_id id) { return pd_idmap_get(&inputs->inputs, id); }

static bool sync_flushes(int64_t sync, int64_t a, int64_t b, int64_t c) { return sync == a || sync == b || sync == c; }

/* ---- props ------------------------------------------------------------------ */

static pd_string locale_of(pd_props props) {
    pd_str locale;
    if (pd_props_text(props, PD_KEY_INPUT_FORMAT_LOCALE, &locale) && locale.len > 0) {
        return string_from(locale);
    }
    return pd_system_locale();
}

static int64_t clamp_i64(int64_t value, int64_t minimum, int64_t maximum) {
    return value < minimum ? minimum : value > maximum ? maximum : value;
}

pd_format pd_inputs_format_of(pd_props props) {
    pd_format format;
    pd_format_init(&format);
    switch (pd_props_integer_or(props, PD_KEY_INPUT_FORMAT, 1)) {
    case 2: {
        format.kind = PD_FORMAT_PATTERN;
        format.pattern = take_chars(pd_props_text_or_empty(props, PD_KEY_INPUT_FORMAT_PATTERN), 128);
        pd_str slot;
        format.slot = '#';
        if (pd_props_text(props, PD_KEY_INPUT_FORMAT_PLACEHOLDER, &slot) && slot.len > 0) {
            size_t offset = 0;
            format.slot = pd_utf8_next(slot.ptr, slot.len, &offset);
        }
        break;
    }
    case 3:
        format.kind = PD_FORMAT_CURRENCY;
        format.prefix = take_chars(pd_props_text_or_empty(props, PD_KEY_INPUT_FORMAT_PREFIX), 16);
        format.suffix = take_chars(pd_props_text_or_empty(props, PD_KEY_INPUT_FORMAT_SUFFIX), 16);
        format.decimals = (uint8_t)clamp_i64(pd_props_integer_or(props, PD_KEY_INPUT_FORMAT_DECIMAL_DIGITS, 2), 0, 6);
        format.locale = locale_of(props);
        break;
    case 4: {
        uint8_t maximum_decimals =
            (uint8_t)clamp_i64(pd_props_integer_or(props, PD_KEY_INPUT_FORMAT_DECIMAL_DIGITS, 6), 0, 6);
        format.kind = PD_FORMAT_DECIMAL;
        format.prefix = take_chars(pd_props_text_or_empty(props, PD_KEY_INPUT_FORMAT_PREFIX), 16);
        format.suffix = take_chars(pd_props_text_or_empty(props, PD_KEY_INPUT_FORMAT_SUFFIX), 16);
        format.minimum_decimals = (uint8_t)clamp_i64(
            pd_props_integer_or(props, PD_KEY_INPUT_FORMAT_DECIMAL_MIN_DIGITS, 0), 0, maximum_decimals);
        format.maximum_decimals = maximum_decimals;
        format.locale = locale_of(props);
        break;
    }
    default:
        break;
    }
    return format;
}

/* The controlled value of an input node (`Value`, or `Text` as a fallback). */
static bool authored_value(pd_props props, pd_str *out) {
    return pd_props_text(props, PD_KEY_VALUE, out) || pd_props_text(props, PD_KEY_TEXT, out);
}

static pd_string string_text(pd_props props, uint16_t key) { return string_from(pd_props_text_or_empty(props, key)); }

static pd_opt_color opt_color(pd_props props, uint16_t key) {
    pd_opt_color out = {false, PD_COLOR_TRANSPARENT};
    out.some = pd_props_color(props, key, &out.value);
    return out;
}

pd_input_config pd_inputs_resolve_config(pd_props props, bool multiline, float font_scale) {
    pd_insets padding = pd_props_padding(props);
    /* The border comes from the props, not from the node's resolved
     * decoration: a new input is configured before the scene resolves its
     * decoration, which left the text one border width too far left/up. */
    pd_decoration decoration = pd_decoration_resolve(PD_KIND_INPUT, props);
    float border[4];
    memcpy(border, decoration.border.widths, sizeof border);
    pd_decoration_free(&decoration);
    int64_t format = pd_props_integer_or(props, PD_KEY_INPUT_FORMAT, 1);
    pam_desktop_input_purpose purpose;
    int64_t mode = pd_props_integer_or(props, PD_KEY_INPUT_MODE, 1);
    switch (mode) {
    case 3: purpose = PAM_DESKTOP_INPUT_PURPOSE_DECIMAL; break;
    case 4: purpose = PAM_DESKTOP_INPUT_PURPOSE_NUMBER; break;
    case 5: purpose = PAM_DESKTOP_INPUT_PURPOSE_PHONE; break;
    case 7: purpose = PAM_DESKTOP_INPUT_PURPOSE_EMAIL; break;
    case 8: purpose = PAM_DESKTOP_INPUT_PURPOSE_URL; break;
    default:
        switch (pd_props_integer_or(props, PD_KEY_KEYBOARD_TYPE, 1)) {
        case 2: purpose = PAM_DESKTOP_INPUT_PURPOSE_EMAIL; break;
        case 3: purpose = PAM_DESKTOP_INPUT_PURPOSE_NUMBER; break;
        case 4: purpose = PAM_DESKTOP_INPUT_PURPOSE_PHONE; break;
        case 5: purpose = PAM_DESKTOP_INPUT_PURPOSE_DECIMAL; break;
        case 6: purpose = PAM_DESKTOP_INPUT_PURPOSE_URL; break;
        default: purpose = mode == 6 ? PAM_DESKTOP_INPUT_PURPOSE_SEARCH : PAM_DESKTOP_INPUT_PURPOSE_TEXT; break;
        }
        break;
    }
    int64_t submit_behavior =
        pd_props_integer_or(props, PD_KEY_INPUT_SUBMIT_BEHAVIOR, multiline ? SUBMIT_NEWLINE : SUBMIT_BLUR_AND_SUBMIT);
    float scale = pd_effective_font_scale(props, font_scale);

    pd_input_config config;
    pd_input_config_init(&config);
    config.placeholder = string_text(props, PD_KEY_PLACEHOLDER);
    config.placeholder_color = opt_color(props, PD_KEY_PLACEHOLDER_COLOR);
    config.font.family = string_text(props, PD_KEY_FONT_FAMILY);
    config.font.size = pd_maxf(pd_props_number_or(props, PD_KEY_FONT_SIZE, 14.0f), 1.0f) * scale;
    config.font.weight = (uint16_t)clamp_i64(pd_props_integer_or(props, PD_KEY_FONT_WEIGHT, 400), 1, 1000);
    int64_t style;
    config.font.italic = pd_props_integer(props, PD_KEY_FONT_STYLE, &style) && style == 2;
    config.font.features = string_text(props, PD_KEY_FONT_FEATURE_SETTINGS);
    config.color = opt_color(props, PD_KEY_TEXT_COLOR);
    int64_t align;
    if (pd_props_integer(props, PD_KEY_TEXT_ALIGN, &align) && align == 2) {
        config.align = PD_ALIGN_CENTER;
    } else if (pd_props_integer(props, PD_KEY_TEXT_ALIGN, &align) && align == 3) {
        config.align = PD_ALIGN_END;
    } else {
        config.align = PD_ALIGN_START;
    }
    switch (pd_props_integer_or(props, PD_KEY_INPUT_TEXT_ALIGN_VERTICAL, 1)) {
    case 2: config.vertical = PAM_DESKTOP_VERTICAL_TOP; break;
    case 3: config.vertical = PAM_DESKTOP_VERTICAL_CENTER; break;
    case 4: config.vertical = PAM_DESKTOP_VERTICAL_BOTTOM; break;
    default: config.vertical = multiline ? PAM_DESKTOP_VERTICAL_TOP : PAM_DESKTOP_VERTICAL_CENTER; break;
    }
    config.insets = pd_insets_new(padding.left + border[0], padding.top + border[1], padding.right + border[2],
                                  padding.bottom + border[3]);
    config.letter_spacing = pd_props_number_or(props, PD_KEY_LETTER_SPACING, 0.0f);
    float height;
    if (pd_props_number(props, PD_KEY_LINE_HEIGHT, &height) && height > 0.0f) {
        config.has_line_height = true;
        config.line_height = height * pd_effective_font_scale(props, font_scale);
    }
    config.antialiased = pd_str_eq_c(pd_props_text_or_empty(props, PD_KEY_FONT_SMOOTHING), "antialiased");
    config.secure = pd_props_flag_or(props, PD_KEY_SECURE, false) && !multiline;
    config.editable = pd_props_flag_or(props, PD_KEY_INPUT_EDITABLE, true);
    config.enabled = pd_props_flag_or(props, PD_KEY_ENABLED, true);
    int64_t length;
    if (pd_props_integer(props, PD_KEY_MAX_LENGTH, &length) && length >= 0) {
        config.has_max_length = true;
        config.max_length = (uint32_t)(length < (int64_t)UINT32_MAX ? length : (int64_t)UINT32_MAX);
    }
    config.purpose = purpose;
    switch (pd_props_integer_or(props, PD_KEY_INPUT_AUTO_CAPITALIZE, 2)) {
    case 1: config.capitalization = PAM_DESKTOP_CAPITALIZATION_NONE; break;
    case 3: config.capitalization = PAM_DESKTOP_CAPITALIZATION_WORDS; break;
    case 4: config.capitalization = PAM_DESKTOP_CAPITALIZATION_CHARACTERS; break;
    default: config.capitalization = PAM_DESKTOP_CAPITALIZATION_SENTENCES; break;
    }
    /* Masks own the text: corrections would fight them. */
    config.spellcheck = format == 1 && pd_props_flag_or(props, PD_KEY_INPUT_AUTO_CORRECT, true);
    config.selection_color = opt_color(props, PD_KEY_SELECTION_COLOR);
    config.caret_color = opt_color(props, PD_KEY_INPUT_CURSOR_COLOR);
    if (!config.caret_color.some) {
        config.caret_color = opt_color(props, PD_KEY_SELECTION_COLOR);
    }
    if (!config.caret_color.some) {
        config.caret_color = opt_color(props, PD_KEY_TEXT_COLOR);
    }
    config.caret_hidden = pd_props_flag_or(props, PD_KEY_INPUT_CARET_HIDDEN, false);
    config.context_menu_hidden = pd_props_flag_or(props, PD_KEY_INPUT_CONTEXT_MENU_HIDDEN, false);
    config.select_on_focus = pd_props_flag_or(props, PD_KEY_INPUT_SELECT_TEXT_ON_FOCUS, false);
    config.submit_on_enter = submit_behavior != SUBMIT_NEWLINE;
    return config;
}

/* ---- Inputs ----------------------------------------------------------------- */

void pd_inputs_init(pd_inputs *inputs) {
    pd_idmap_init(&inputs->inputs, sizeof(pd_input));
    inputs->dirty = false;
}

void pd_inputs_free(pd_inputs *inputs) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&inputs->inputs, &position, &key, &value)) {
        input_free(value);
    }
    pd_idmap_free(&inputs->inputs);
    inputs->dirty = false;
}

void pd_inputs_on_change(pd_inputs *inputs, pd_ctx *ctx, const pd_change *change) {
    switch (change->kind) {
    case PD_CHANGE_CREATED: {
        if (change->node_kind != PD_KIND_INPUT) {
            return;
        }
        pd_input input;
        memset(&input, 0, sizeof input);
        input.reconfigure = true;
        input.value_changed = true;
        input.selection_changed = true;
        pd_input previous;
        if (pd_idmap_insert(&inputs->inputs, change->id, &input, &previous)) {
            input_free(&previous);
        }
        inputs->dirty = true;
        return;
    }
    case PD_CHANGE_REMOVED: {
        if (change->node_kind != PD_KIND_INPUT) {
            return;
        }
        pd_input removed;
        if (pd_idmap_remove(&inputs->inputs, change->id, &removed)) {
            input_free(&removed);
        }
        pd_timers_cancel(ctx->timers, debounce_timer(change->id));
        return;
    }
    case PD_CHANGE_UPDATED: {
        pd_input *input = input_get(inputs, change->id);
        if (!input) {
            return;
        }
        switch (change->key) {
        case PD_KEY_VALUE:
        case PD_KEY_TEXT:
            input->value_changed = true;
            break;
        case PD_KEY_INPUT_SELECTION_START:
        case PD_KEY_INPUT_SELECTION_END:
            input->selection_changed = true;
            break;
        case PD_KEY_INPUT_FORMAT:
        case PD_KEY_INPUT_FORMAT_PATTERN:
        case PD_KEY_INPUT_FORMAT_PLACEHOLDER:
        case PD_KEY_INPUT_FORMAT_PREFIX:
        case PD_KEY_INPUT_FORMAT_SUFFIX:
        case PD_KEY_INPUT_FORMAT_DECIMAL_DIGITS:
        case PD_KEY_INPUT_FORMAT_DECIMAL_MIN_DIGITS:
        case PD_KEY_INPUT_FORMAT_LOCALE:
            /* A new mask re-formats the current text. */
            input->value_changed = true;
            input->reconfigure = true;
            break;
        case PD_KEY_AUTO_FOCUS:
            input->autofocused = false;
            input->reconfigure = true;
            break;
        default:
            input->reconfigure = true;
            break;
        }
        inputs->dirty = true;
        return;
    }
    default:
        return;
    }
}

/* A value arrived from PHP. */
static void apply_value(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_str authored;
    if (!authored_value(props, &authored)) {
        return;
    }
    pd_format format = pd_inputs_format_of(props);
    pd_string value = pd_format_format(&format, authored);
    pd_string echo = pd_format_value_for_php(&format, pd_string_view(&value));
    pd_input *input = input_get(inputs, id);
    if (!input) {
        goto done;
    }
    if (input->focused) {
        while (input->in_flight_len > 0 &&
               (ctx->now_ms > input->in_flight[0].sent_ms ? ctx->now_ms - input->in_flight[0].sent_ms : 0) >
                   PD_INPUT_IN_FLIGHT_WINDOW_MS) {
            in_flight_drain_front(input, 1);
        }
        pd_string current = pd_format_value_for_php(&format, pd_string_view(&input->text));
        bool same = string_eq(&echo, &current);
        pd_string_free(&current);
        if (same) {
            in_flight_clear(input);
            goto done;
        }
        for (size_t position = 0; position < input->in_flight_len; position++) {
            if (string_eq(&input->in_flight[position].text, &echo)) {
                /* An echo of something typed earlier: newer keystrokes win. */
                in_flight_drain_front(input, position + 1);
                goto done;
            }
        }
        /* An authored change (cleared after sending, replaced by a suggestion). */
        in_flight_clear(input);
    } else if (string_eq(&value, &input->text)) {
        goto done;
    }
    {
        uint32_t caret = input->focused ? pd_utf16_len(pd_string_view(&value)) : 0;
        pd_string_free(&input->text);
        input->text = string_clone(&value);
        pd_string_free(&input->last_sent);
        input->last_sent = echo;
        input->has_last_sent = true;
        echo = (pd_string){0};
        input->pending = false;
        pd_timers_cancel(ctx->timers, debounce_timer(id));
        pd_host_command command;
        memset(&command, 0, sizeof command);
        command.kind = PD_COMMAND_INPUT_TEXT;
        command.has_id = true;
        command.id = id;
        set_command_text(&command, &value);
        value = (pd_string){0};
        command.has_range = true;
        command.start = caret;
        command.end = caret;
        pd_ctx_push_command(ctx, &command);
    }
done:
    pd_string_free(&value);
    pd_string_free(&echo);
    pd_format_free(&format);
}

static void send_change(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id) {
    pd_format format;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (node) {
        format = pd_inputs_format_of(pd_scene_node_props(node));
    } else {
        pd_format_init(&format);
    }
    pd_input *input = input_get(inputs, id);
    if (!input) {
        pd_format_free(&format);
        return;
    }
    input->pending = false;
    pd_timers_cancel(ctx->timers, debounce_timer(id));
    pd_string text = pd_format_value_for_php(&format, pd_string_view(&input->text));
    pd_format_free(&format);
    if (input->has_last_sent && string_eq(&input->last_sent, &text)) {
        pd_string_free(&text);
        return;
    }
    pd_string_free(&input->last_sent);
    input->last_sent = string_clone(&text);
    input->has_last_sent = true;
    if (input->in_flight_len == 0 || !string_eq(&input->in_flight[input->in_flight_len - 1].text, &text)) {
        pd_input_in_flight entry = {string_clone(&text), ctx->now_ms};
        PD_VEC_PUSH(input->in_flight, input->in_flight_len, input->in_flight_cap, entry);
        if (input->in_flight_len > PD_INPUT_IN_FLIGHT_LIMIT) {
            in_flight_drain_front(input, 1);
        }
    }
    emit_string(ctx, id, PD_KEY_ON_CHANGE, PD_EVENT_CHANGE, &text);
}

void pd_inputs_after_commit(pd_inputs *inputs, pd_ctx *ctx) {
    if (!inputs->dirty) {
        return;
    }
    inputs->dirty = false;
    size_t count = 0, position = 0;
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (pd_idmap_len(&inputs->inputs) + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&inputs->inputs, &position, &key, &value)) {
        pd_input *input = value;
        if (input->reconfigure || input->value_changed || input->selection_changed || !input->autofocused) {
            ids[count++] = key;
        }
    }
    for (size_t i = 0; i < count; i++) {
        pd_node_id id = ids[i];
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        pd_props props = pd_scene_node_props(node);
        bool multiline = pd_props_flag_or(props, PD_KEY_MULTILINE, false);
        pd_input_config config = pd_inputs_resolve_config(props, multiline, ctx->scene->environment.font_scale);
        bool has_selection = false;
        uint32_t start = 0, end = 0;
        int64_t raw;
        if (pd_props_integer(props, PD_KEY_INPUT_SELECTION_START, &raw)) {
            has_selection = true;
            start = (uint32_t)(raw > 0 ? raw : 0);
            end = start;
            int64_t raw_end;
            if (pd_props_integer(props, PD_KEY_INPUT_SELECTION_END, &raw_end)) {
                uint32_t clamped = (uint32_t)(raw_end > 0 ? raw_end : 0);
                end = clamped > start ? clamped : start;
            }
        }
        bool wants_focus = pd_props_flag_or(props, PD_KEY_AUTO_FOCUS, false);
        pd_input *input = input_get(inputs, id);
        if (!input) {
            pd_input_config_free(&config);
            continue;
        }
        bool reconfigure = input->reconfigure;
        input->reconfigure = false;
        if (reconfigure && !(input->has_config && pd_input_config_eq(&input->config, &config))) {
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_INPUT_CONFIG;
            command.has_id = true;
            command.id = id;
            command.payload = pd_xmalloc(sizeof(pd_input_config));
            *(pd_input_config *)command.payload = pd_input_config_clone(&config);
            command.apply = apply_input_config;
            command.free_payload = free_input_config;
            pd_ctx_push_command(ctx, &command);
            if (input->has_config) {
                pd_input_config_free(&input->config);
            }
            input->config = config;
            input->has_config = true;
        } else {
            pd_input_config_free(&config);
        }
        bool value_changed = input->value_changed;
        input->value_changed = false;
        if (value_changed) {
            apply_value(inputs, ctx, id);
        }
        input = input_get(inputs, id);
        if (!input) {
            continue;
        }
        bool selection_changed = input->selection_changed;
        input->selection_changed = false;
        if (selection_changed && has_selection) {
            uint32_t length = pd_utf16_len(pd_string_view(&input->text));
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_INPUT_SELECTION;
            command.has_id = true;
            command.id = id;
            command.start = start < length ? start : length;
            command.end = end < length ? end : length;
            pd_ctx_push_command(ctx, &command);
        }
        /* AutoFocus waits until the field is actually on screen (a hidden
         * route or a closed modal becoming visible retries it). */
        if (!input->autofocused) {
            if (!wants_focus) {
                input->autofocused = true;
            } else if (pd_scene_is_effectively_visible(ctx->scene, id)) {
                input->autofocused = true;
                pd_host_command command;
                memset(&command, 0, sizeof command);
                command.kind = PD_COMMAND_FOCUS;
                command.has_id = true;
                command.id = id;
                pd_ctx_push_command(ctx, &command);
            } else {
                inputs->dirty = true;
            }
        }
    }
    free(ids);
}

void pd_inputs_retry_autofocus(pd_inputs *inputs) {
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&inputs->inputs, &position, &key, &value)) {
        if (!((pd_input *)value)->autofocused) {
            inputs->dirty = true;
            return;
        }
    }
}

void pd_inputs_on_event(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id, const pam_desktop_input_event *event) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    bool multiline = pd_props_flag_or(props, PD_KEY_MULTILINE, false);
    int64_t sync = pd_props_integer_or(props, PD_KEY_INPUT_SYNC_MODE, PD_INPUT_SYNC_DEBOUNCED);
    uint64_t debounce = (uint64_t)clamp_i64(pd_props_integer_or(props, PD_KEY_INPUT_DEBOUNCE_MS, 48), 0, 5000);
    int64_t submit_behavior =
        pd_props_integer_or(props, PD_KEY_INPUT_SUBMIT_BEHAVIOR, multiline ? SUBMIT_NEWLINE : SUBMIT_BLUR_AND_SUBMIT);
    pd_input *input = input_get(inputs, id);
    if (!input) {
        return;
    }
    pd_format format = pd_inputs_format_of(props);
    pd_str text = pd_str_make(event->text.ptr ? event->text.ptr : "", event->text.ptr ? event->text.len : 0);
    switch (event->kind) {
    case PAM_DESKTOP_INPUT_EDITED: {
        size_t caret = pd_utf16_to_char_offset(text, event->end);
        size_t new_caret = 0;
        pd_string formatted = pd_format_edit(&format, pd_string_view(&input->text), text, caret, &new_caret);
        if (!pd_str_eq(pd_string_view(&formatted), text)) {
            uint32_t caret16 = pd_char_to_utf16_offset(pd_string_view(&formatted), (uint32_t)new_caret);
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_INPUT_TEXT;
            command.has_id = true;
            command.id = id;
            {
                pd_string copy = string_clone(&formatted);
                set_command_text(&command, &copy);
            }
            command.has_range = true;
            command.start = caret16;
            command.end = caret16;
            pd_ctx_push_command(ctx, &command);
        }
        if (string_eq(&formatted, &input->text)) {
            pd_string_free(&formatted);
            break;
        }
        pd_string_free(&input->text);
        input->text = formatted;
        if (sync == PD_INPUT_SYNC_IMMEDIATE) {
            send_change(inputs, ctx, id);
        } else if (sync == PD_INPUT_SYNC_DEBOUNCED && debounce == 0) {
            send_change(inputs, ctx, id);
        } else if (sync == PD_INPUT_SYNC_DEBOUNCED) {
            input->pending = true;
            pd_timers_schedule(ctx->timers, debounce_timer(id), ctx->now_ms + debounce);
        } else {
            input->pending = true;
        }
        break;
    }
    case PAM_DESKTOP_INPUT_SELECTION_CHANGED: {
        pd_wiremap map = {0};
        pd_wiremap_insert_integer(&map, "start", (int64_t)event->start);
        pd_wiremap_insert_integer(&map, "end", (int64_t)event->end);
        emit_map(ctx, id, PD_KEY_ON_INPUT_SELECTION_CHANGE, PD_EVENT_INPUT_SELECTION_CHANGE, &map);
        break;
    }
    case PAM_DESKTOP_INPUT_KEY_PRESSED: {
        pd_string key = take_chars(text, 64);
        pd_wiremap map = {0};
        pd_wiremap_insert_text(&map, "key", pd_string_view(&key));
        pd_string_free(&key);
        emit_map(ctx, id, PD_KEY_ON_INPUT_KEY_PRESS, PD_EVENT_INPUT_KEY_PRESS, &map);
        break;
    }
    case PAM_DESKTOP_INPUT_SUBMITTED: {
        if (submit_behavior == SUBMIT_NEWLINE) {
            break;
        }
        if (input->pending &&
            sync_flushes(sync, PD_INPUT_SYNC_NATIVE, PD_INPUT_SYNC_DEBOUNCED, PD_INPUT_SYNC_ON_SUBMIT)) {
            send_change(inputs, ctx, id);
        }
        pd_input *current = input_get(inputs, id);
        pd_string value = current ? pd_format_value_for_php(&format, pd_string_view(&current->text))
                                  : string_from(pd_str_make("", 0));
        emit_string(ctx, id, PD_KEY_ON_SUBMIT, PD_EVENT_SUBMIT, &value);
        if (submit_behavior == SUBMIT_BLUR_AND_SUBMIT) {
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_FOCUS;
            pd_ctx_push_command(ctx, &command);
        }
        break;
    }
    case PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED: {
        pd_wiremap map = {0};
        pd_wiremap_insert_float(&map, "width", (double)event->size.width);
        pd_wiremap_insert_float(&map, "height", (double)event->size.height);
        emit_map(ctx, id, PD_KEY_ON_INPUT_CONTENT_SIZE_CHANGE, PD_EVENT_INPUT_CONTENT_SIZE_CHANGE, &map);
        break;
    }
    }
    pd_format_free(&format);
}

static int64_t sync_mode_of(pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    return node ? pd_props_integer_or(pd_scene_node_props(node), PD_KEY_INPUT_SYNC_MODE, PD_INPUT_SYNC_DEBOUNCED)
                : PD_INPUT_SYNC_DEBOUNCED;
}

bool pd_inputs_on_focus(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id, bool focused) {
    pd_input *input = input_get(inputs, id);
    if (!input) {
        return false;
    }
    if (input->focused == focused) {
        return true;
    }
    input->focused = focused;
    if (focused) {
        pd_ctx_emit_if_owned(ctx, id, PD_KEY_ON_FOCUS, PD_EVENT_FOCUS, NULL, 0);
        return true;
    }
    pd_format format;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (node) {
        format = pd_inputs_format_of(pd_scene_node_props(node));
    } else {
        pd_format_init(&format);
    }
    int64_t sync = sync_mode_of(ctx, id);
    if (input->pending && sync_flushes(sync, PD_INPUT_SYNC_NATIVE, PD_INPUT_SYNC_DEBOUNCED, PD_INPUT_SYNC_ON_BLUR)) {
        send_change(inputs, ctx, id);
    }
    pd_ctx_emit_if_owned(ctx, id, PD_KEY_ON_BLUR, PD_EVENT_BLUR, NULL, 0);
    input = input_get(inputs, id);
    if (!input) {
        pd_format_free(&format);
        return true;
    }
    in_flight_clear(input);
    pd_string text = pd_format_value_for_php(&format, pd_string_view(&input->text));
    pd_format_free(&format);
    emit_string(ctx, id, PD_KEY_ON_INPUT_END_EDITING, PD_EVENT_INPUT_END_EDITING, &text);
    /* A value PHP sent while the user was typing is now authoritative. */
    apply_value(inputs, ctx, id);
    return true;
}

void pd_inputs_on_timer(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id) {
    pd_input *input = input_get(inputs, id);
    if (input && input->pending) {
        send_change(inputs, ctx, id);
    }
}

void pd_inputs_flush_before_press(pd_inputs *inputs, pd_ctx *ctx) {
    size_t count = 0, position = 0;
    pd_node_id *pending = pd_xmalloc(sizeof(pd_node_id) * (pd_idmap_len(&inputs->inputs) + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&inputs->inputs, &position, &key, &value)) {
        pd_input *input = value;
        if (input->focused && input->pending) {
            pending[count++] = key;
        }
    }
    for (size_t i = 0; i < count; i++) {
        int64_t sync = sync_mode_of(ctx, pending[i]);
        if (sync == PD_INPUT_SYNC_NATIVE || sync == PD_INPUT_SYNC_DEBOUNCED) {
            send_change(inputs, ctx, pending[i]);
        }
    }
    free(pending);
}

bool pd_inputs_is_focused(const pd_inputs *inputs, pd_node_id id) {
    const pd_input *input = input_get(inputs, id);
    return input && input->focused;
}

bool pd_inputs_text(const pd_inputs *inputs, pd_node_id id, pd_str *out) {
    const pd_input *input = input_get(inputs, id);
    if (!input) {
        return false;
    }
    *out = pd_string_view(&input->text);
    return true;
}

void pd_inputs_set_text(pd_inputs *inputs, pd_ctx *ctx, pd_node_id id, pd_str text) {
    pd_input *input = input_get(inputs, id);
    if (!input) {
        return;
    }
    if (pd_str_eq(pd_string_view(&input->text), text)) {
        return;
    }
    pd_string_free(&input->text);
    input->text = string_from(text);
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_INPUT_TEXT;
    command.has_id = true;
    command.id = id;
    {
        pd_string copy = string_from(text);
        set_command_text(&command, &copy);
    }
    pd_ctx_push_command(ctx, &command);
    send_change(inputs, ctx, id);
}

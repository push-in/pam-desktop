/* Selecting text with the pointer (selection.rs). */
#include "pd_selection.h"

#include <stdlib.h>

#include "pd_unicode.h"

static bool is_word(uint32_t c) { return pd_char_is_alphanumeric(c) || c == '_' || c == '\''; }

void pd_word_at(pd_str text, uint32_t offset, uint32_t *start_out, uint32_t *end_out) {
    size_t count = 0, position = 0;
    uint32_t *characters = pd_xmalloc(sizeof(uint32_t) * (text.len + 1));
    while (position < text.len) {
        characters[count++] = pd_utf8_next(text.ptr, text.len, &position);
    }
    if (count == 0) {
        free(characters);
        *start_out = 0;
        *end_out = 0;
        return;
    }
    size_t index = pd_utf16_to_char_offset(text, offset);
    if (index > count - 1) {
        index = count - 1;
    }
    size_t start = index, end = index + 1;
    if (is_word(characters[index])) {
        while (start > 0 && is_word(characters[start - 1])) {
            start--;
        }
        while (end < count && is_word(characters[end])) {
            end++;
        }
    }
    free(characters);
    *start_out = pd_char_to_utf16_offset(text, (uint32_t)start);
    *end_out = pd_char_to_utf16_offset(text, (uint32_t)end);
}

void pd_text_selection_init(pd_text_selection *selection) { memset(selection, 0, sizeof *selection); }

static void drop_selected(pd_text_selection *selection) {
    if (selection->has_selected) {
        pd_string_free(&selection->selected.text);
    }
    selection->has_selected = false;
    memset(&selection->selected, 0, sizeof selection->selected);
}

void pd_text_selection_free(pd_text_selection *selection) {
    drop_selected(selection);
    selection->dragging = false;
}

bool pd_text_selection_target(const pd_scene *scene, pd_node_id id, pd_node_id *out) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return false;
    }
    if (!pd_scene_node_is_text_bearing(node) ||
        !pd_props_flag_or(pd_scene_node_props(node), PD_KEY_TEXT_SELECTABLE, false)) {
        return false;
    }
    pd_node_id current = id;
    for (const pd_scene_node *walk = pd_scene_node_get(scene, current); walk;
         walk = pd_scene_node_get(scene, current)) {
        if (pd_scene_node_is_pressable(walk) || pd_scene_node_handles(walk, PD_KEY_WINDOW_DRAG)) {
            return false;
        }
        if (walk->parent == 0) {
            break;
        }
        current = walk->parent;
    }
    *out = id;
    return true;
}

bool pd_text_selection_node(const pd_text_selection *selection, pd_node_id *out) {
    if (!selection->has_selected) {
        return false;
    }
    *out = selection->selected.id;
    return true;
}

/* `String::from_utf16_lossy` of `units[start..end]`. */
static void push_utf16_lossy(pd_string *out, const uint16_t *units, size_t start, size_t end) {
    for (size_t i = start; i < end; i++) {
        uint32_t unit = units[i];
        if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < end && units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF) {
            uint32_t c = 0x10000 + ((unit - 0xD800) << 10) + (units[i + 1] - 0xDC00);
            pd_string_push_char(out, c);
            i++;
        } else if (unit >= 0xD800 && unit <= 0xDFFF) {
            pd_string_push_char(out, 0xFFFD);
        } else {
            pd_string_push_char(out, unit);
        }
    }
}

bool pd_text_selection_text(const pd_text_selection *selection, pd_string *out) {
    if (!selection->has_selected) {
        return false;
    }
    uint32_t start = selection->selected.range[0], end = selection->selected.range[1];
    if (start >= end) {
        return false;
    }
    pd_str text = pd_string_view(&selection->selected.text);
    uint16_t *units = pd_xmalloc(sizeof(uint16_t) * (text.len * 2 + 1));
    size_t count = 0, position = 0;
    while (position < text.len) {
        uint32_t c = pd_utf8_next(text.ptr, text.len, &position);
        if (c >= 0x10000) {
            c -= 0x10000;
            units[count++] = (uint16_t)(0xD800 + (c >> 10));
            units[count++] = (uint16_t)(0xDC00 + (c & 0x3FF));
        } else {
            units[count++] = (uint16_t)c;
        }
    }
    size_t stop = end < count ? end : count;
    if (start > stop) {
        free(units);
        return false;
    }
    push_utf16_lossy(out, units, start, stop);
    if (!out->ptr) {
        pd_string_push(out, "", 0);
    }
    free(units);
    return true;
}

static void push_selection(pd_ctx *ctx, pd_node_id id, bool has_range, uint32_t start, uint32_t end) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_SET_TEXT_SELECTION;
    command.has_id = true;
    command.id = id;
    command.has_range = has_range;
    command.start = has_range ? start : 0;
    command.end = has_range ? end : 0;
    pd_ctx_push_command(ctx, &command);
}

static void push(const pd_text_selection *selection, pd_ctx *ctx) {
    if (selection->has_selected) {
        const pd_selected *selected = &selection->selected;
        push_selection(ctx, selected->id, selected->range[0] < selected->range[1], selected->range[0],
                       selected->range[1]);
    }
}

void pd_text_selection_clear(pd_text_selection *selection, pd_ctx *ctx) {
    selection->dragging = false;
    if (selection->has_selected) {
        pd_node_id id = selection->selected.id;
        drop_selected(selection);
        push_selection(ctx, id, false, 0, 0);
    }
}

void pd_text_selection_on_change(pd_text_selection *selection, pd_ctx *ctx, const pd_change *change) {
    pd_node_id id;
    if (!pd_text_selection_node(selection, &id)) {
        return;
    }
    if (change->kind == PD_CHANGE_REMOVED && change->id == id) {
        drop_selected(selection);
        selection->dragging = false;
    } else if (change->kind == PD_CHANGE_UPDATED &&
               (change->key == PD_KEY_TEXT || change->key == PD_KEY_TEXT_SELECTABLE) && change->id == id) {
        /* New text invalidates the offsets. */
        pd_text_selection_clear(selection, ctx);
    }
}

void pd_text_selection_extend(pd_text_selection *selection, pd_ctx *ctx, uint32_t index) {
    if (!selection->has_selected) {
        return;
    }
    pd_selected *selected = &selection->selected;
    uint32_t length = pd_utf16_len(pd_string_view(&selected->text));
    if (index > length) {
        index = length;
    }
    uint32_t range[2];
    switch (selected->granularity) {
    case PD_GRANULARITY_ALL:
        range[0] = 0;
        range[1] = length;
        break;
    case PD_GRANULARITY_CHARACTER:
        range[0] = selected->anchor[0] < index ? selected->anchor[0] : index;
        range[1] = selected->anchor[1] > index ? selected->anchor[1] : index;
        break;
    case PD_GRANULARITY_WORD:
    default: {
        uint32_t word[2];
        pd_word_at(pd_string_view(&selected->text), index, &word[0], &word[1]);
        range[0] = selected->anchor[0] < word[0] ? selected->anchor[0] : word[0];
        range[1] = selected->anchor[1] > word[1] ? selected->anchor[1] : word[1];
        break;
    }
    }
    if (range[0] != selected->range[0] || range[1] != selected->range[1]) {
        selected->range[0] = range[0];
        selected->range[1] = range[1];
        push(selection, ctx);
    }
}

void pd_text_selection_begin(pd_text_selection *selection, pd_ctx *ctx, pd_node_id id, uint32_t index,
                             uint8_t click_count, bool extend) {
    pd_string text = {0};
    if (!pd_scene_plain_text(ctx->scene, id, &text)) {
        text.len = 0; /* `unwrap_or_default()` */
    }
    if (!text.ptr) {
        pd_string_push(&text, "", 0);
    }
    uint32_t length = pd_utf16_len(pd_string_view(&text));
    if (index > length) {
        index = length;
    }
    if (extend && selection->has_selected && selection->selected.id == id) {
        pd_string_free(&text);
        selection->selected.granularity = PD_GRANULARITY_CHARACTER;
        selection->dragging = true;
        pd_text_selection_extend(selection, ctx, index);
        return;
    }
    if (selection->has_selected && selection->selected.id != id) {
        pd_text_selection_clear(selection, ctx);
    }
    pd_granularity granularity;
    uint32_t anchor[2];
    if (click_count <= 1) {
        granularity = PD_GRANULARITY_CHARACTER;
        anchor[0] = index;
        anchor[1] = index;
    } else if (click_count == 2) {
        granularity = PD_GRANULARITY_WORD;
        pd_word_at(pd_string_view(&text), index, &anchor[0], &anchor[1]);
    } else {
        granularity = PD_GRANULARITY_ALL;
        anchor[0] = 0;
        anchor[1] = length;
    }
    drop_selected(selection);
    selection->has_selected = true;
    selection->selected.id = id;
    selection->selected.text = text;
    selection->selected.anchor[0] = anchor[0];
    selection->selected.anchor[1] = anchor[1];
    selection->selected.range[0] = anchor[0];
    selection->selected.range[1] = anchor[1];
    selection->selected.granularity = granularity;
    selection->dragging = true;
    push(selection, ctx);
}

void pd_text_selection_end(pd_text_selection *selection) { selection->dragging = false; }

void pd_text_selection_select_all(pd_text_selection *selection, pd_ctx *ctx) {
    if (selection->has_selected) {
        pd_selected *selected = &selection->selected;
        selected->range[0] = 0;
        selected->range[1] = pd_utf16_len(pd_string_view(&selected->text));
        selected->anchor[0] = selected->range[0];
        selected->anchor[1] = selected->range[1];
        push(selection, ctx);
    }
}

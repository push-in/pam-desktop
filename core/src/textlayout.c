/* TextLayout and SpanPress (textlayout.rs). */
#include "pd_textlayout.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_wiremap.h"

void pd_text_layouts_init(pd_text_layouts *layouts) {
    memset(layouts, 0, sizeof *layouts);
    pd_idmap_init(&layouts->listeners, sizeof(pd_reported_layout));
}

void pd_text_layouts_free(pd_text_layouts *layouts) {
    pd_idmap_free(&layouts->listeners);
    memset(layouts, 0, sizeof *layouts);
}

void pd_text_layouts_on_change(pd_text_layouts *layouts, pd_ctx *ctx, const pd_change *change) {
    if (change->kind == PD_CHANGE_CREATED ||
        (change->kind == PD_CHANGE_UPDATED && change->key == PD_KEY_ON_TEXT_LAYOUT)) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, change->id);
        if (node && pd_scene_node_handles(node, PD_KEY_ON_TEXT_LAYOUT)) {
            bool inserted;
            pd_idmap_entry(&layouts->listeners, change->id, &inserted);
            layouts->dirty = true;
        } else {
            pd_idmap_remove(&layouts->listeners, change->id, NULL);
        }
    } else if (change->kind == PD_CHANGE_REMOVED) {
        pd_idmap_remove(&layouts->listeners, change->id, NULL);
    } else if ((change->kind == PD_CHANGE_UPDATED || change->kind == PD_CHANGE_FRAME) &&
               pd_idmap_contains(&layouts->listeners, change->id)) {
        layouts->dirty = true;
    }
}

void pd_text_layouts_evaluate(pd_text_layouts *layouts, pd_ctx *ctx, pd_measure measure) {
    if (!layouts->dirty) {
        return;
    }
    layouts->dirty = false;
    size_t count = 0, position = 0;
    pd_node_id *ids = pd_xmalloc(sizeof(pd_node_id) * (pd_idmap_len(&layouts->listeners) + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&layouts->listeners, &position, &key, &value)) {
        ids[count++] = key;
    }
    for (size_t i = 0; i < count; i++) {
        pd_node_id id = ids[i];
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        pd_insets padding = pd_props_padding(pd_scene_node_props(node));
        float width = pd_maxf(node->frame.width - pd_insets_horizontal(padding), 0.0f);
        pd_text_block block;
        if (!pd_scene_text_block(ctx->scene, id, &block)) {
            continue;
        }
        if (width <= 0.0f) {
            pd_text_block_free(&block);
            continue;
        }
        pd_text_metrics visible;
        measure.measure(measure.context, &block, width, &visible);
        /* The same paragraph without the line limit tells how much was cut. */
        uint32_t total = visible.line_count;
        if (block.max_lines > 0) {
            block.max_lines = 0;
            pd_text_metrics unlimited;
            measure.measure(measure.context, &block, width, &unlimited);
            total = unlimited.line_count;
        }
        pd_text_block_free(&block);
        pd_reported_layout *reported = pd_idmap_get(&layouts->listeners, id);
        if (!reported) {
            continue;
        }
        if (reported->some && reported->lines == total && reported->visible_lines == visible.line_count &&
            reported->width == visible.width && reported->height == visible.height) {
            continue;
        }
        reported->some = true;
        reported->lines = total;
        reported->visible_lines = visible.line_count;
        reported->width = visible.width;
        reported->height = visible.height;
        pd_wiremap map = {0};
        pd_wiremap_insert_integer(&map, "lines", (int64_t)total);
        pd_wiremap_insert_integer(&map, "visibleLines", (int64_t)visible.line_count);
        pd_wiremap_insert_boolean(&map, "truncated", total > visible.line_count);
        pd_wiremap_insert_float(&map, "width", (double)visible.width);
        pd_wiremap_insert_float(&map, "height", (double)visible.height);
        size_t length = 0;
        uint8_t *payload = pd_wiremap_encode(&map, &length);
        pd_wiremap_free(&map);
        pd_ctx_emit_owned(ctx, id, PD_EVENT_TEXT_LAYOUT, payload, length);
    }
    free(ids);
}

/* The press slot of the run that holds the UTF-16 offset `index`. */
static bool slot_at(const pd_ctx *ctx, pd_node_id id, uint32_t index, uint32_t *slot) {
    pd_text_block block;
    if (!pd_scene_text_block(ctx->scene, id, &block)) {
        return false;
    }
    bool found = false;
    uint32_t start = 0;
    for (size_t i = 0; i < block.run_count; i++) {
        const pd_text_run *run = &block.runs[i];
        uint32_t end = start + pd_utf16_len(pd_string_view(&run->text));
        if (index >= start && index < end) {
            found = run->has_press;
            *slot = run->press;
            break;
        }
        start = end;
    }
    pd_text_block_free(&block);
    return found;
}

bool pd_text_layouts_listens(const pd_ctx *ctx, pd_node_id id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    return node && pd_scene_node_is_text_bearing(node) && pd_scene_node_handles(node, PD_KEY_ON_SPAN_PRESS);
}

bool pd_text_layouts_press_down(pd_text_layouts *layouts, const pd_ctx *ctx, pd_node_id id, uint32_t index) {
    uint32_t slot = 0;
    layouts->has_pressed = slot_at(ctx, id, index, &slot);
    layouts->pressed_id = layouts->has_pressed ? id : 0;
    layouts->pressed_slot = layouts->has_pressed ? slot : 0;
    return layouts->has_pressed;
}

bool pd_text_layouts_press_up(pd_text_layouts *layouts, pd_ctx *ctx, bool has_released, pd_node_id released_id,
                              uint32_t released_index) {
    if (!layouts->has_pressed) {
        return false;
    }
    pd_node_id id = layouts->pressed_id;
    uint32_t slot = layouts->pressed_slot;
    layouts->has_pressed = false;
    layouts->pressed_id = 0;
    layouts->pressed_slot = 0;
    uint32_t released_slot;
    if (has_released && released_id == id && slot_at(ctx, released_id, released_index, &released_slot) &&
        released_slot == slot) {
        char digits[16];
        int length = snprintf(digits, sizeof digits, "%" PRIu32, slot);
        uint8_t *payload = pd_xmalloc((size_t)length + 1);
        memcpy(payload, digits, (size_t)length + 1);
        pd_ctx_emit_if_owned(ctx, id, PD_KEY_ON_SPAN_PRESS, PD_EVENT_SPAN_PRESS, payload, (size_t)length);
    }
    return true;
}

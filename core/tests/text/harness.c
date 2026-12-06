/* Stage 5e test harness (see harness.h; case format in gen_cases.py). */
#include "harness.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- world ------------------------------------------------------------------ */

void world_init(world *w) {
    memset(w, 0, sizeof *w);
    pd_scene_init(&w->scene);
    pd_inputs_init(&w->inputs);
    pd_text_selection_init(&w->selection);
    pd_text_layouts_init(&w->layouts);
}

void world_free(world *w) {
    pd_inputs_free(&w->inputs);
    pd_text_selection_free(&w->selection);
    pd_text_layouts_free(&w->layouts);
    pd_timers_free(&w->timers);
    pd_out_events_free(&w->events);
    pd_host_commands_free(&w->commands);
    pd_scene_free(&w->scene);
}

pd_ctx world_ctx(world *w) {
    pd_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.scene = &w->scene;
    ctx.timers = &w->timers;
    ctx.events = &w->events;
    ctx.commands = &w->commands;
    ctx.now_ms = w->now_ms;
    ctx.viewport = (pam_desktop_size){800.0f, 600.0f};
    return ctx;
}

void world_commit(world *w) {
    for (int round = 0; round < 8; round++) {
        size_t count = 0;
        pd_change *changes = pd_scene_take_changes(&w->scene, &count);
        if (count == 0) {
            free(changes);
            break;
        }
        pd_ctx ctx = world_ctx(w);
        for (size_t i = 0; i < count; i++) {
            pd_inputs_on_change(&w->inputs, &ctx, &changes[i]);
            pd_text_selection_on_change(&w->selection, &ctx, &changes[i]);
            pd_text_layouts_on_change(&w->layouts, &ctx, &changes[i]);
        }
        free(changes);
        pd_inputs_after_commit(&w->inputs, &ctx);
        pd_inputs_retry_autofocus(&w->inputs);
    }
}

static pd_text_metrics fake_measure_value(void *context, const pd_text_block *block, float width) {
    (void)context;
    uint64_t units = 0;
    float size = 14.0f, spacing = 0.0f;
    for (size_t i = 0; i < block->run_count; i++) {
        units += pd_utf16_len(pd_string_view(&block->runs[i].text));
        if (i == 0) {
            size = block->runs[i].font.size;
            spacing = block->runs[i].letter_spacing;
        }
    }
    float advance = size * 0.5f + spacing;
    float raw = width / advance;
    uint64_t per_line = (isfinite(raw) && raw >= 1.0f) ? pd_f32_as_u32(raw) : 1;
    uint64_t lines = units == 0 ? 1 : (units + per_line - 1) / per_line;
    if (block->max_lines > 0 && lines > block->max_lines) {
        lines = block->max_lines;
    }
    float line_height = block->line_height > 0.0f ? block->line_height : size * 1.25f;
    float used = (float)(units < per_line ? units : per_line) * advance;
    if (used > width) {
        used = width;
    }
    pd_text_metrics metrics;
    metrics.width = used;
    metrics.height = (float)(uint32_t)lines * line_height;
    metrics.first_baseline = size;
    metrics.line_count = (uint32_t)lines;
    return metrics;
}

void fake_measure(void *context, const pd_text_block *block, float width, pd_text_metrics *out) {
    *out = fake_measure_value(context, block, width);
}

/* ---- output ----------------------------------------------------------------- */

void out_line(pd_string *out, const char *text) { pd_string_push(out, text, strlen(text)); }

void out_hex(pd_string *out, const void *bytes, size_t length) {
    static const char digits[] = "0123456789abcdef";
    pd_string_push(out, " ", 1);
    if (length == 0) {
        pd_string_push(out, "-", 1);
        return;
    }
    const uint8_t *b = bytes;
    for (size_t i = 0; i < length; i++) {
        char pair[2] = {digits[b[i] >> 4], digits[b[i] & 15]};
        pd_string_push(out, pair, 2);
    }
}

void out_u64(pd_string *out, uint64_t value) {
    char buffer[32];
    int n = snprintf(buffer, sizeof buffer, " %" PRIu64, value);
    pd_string_push(out, buffer, (size_t)n);
}

void out_i64(pd_string *out, int64_t value) {
    char buffer[32];
    int n = snprintf(buffer, sizeof buffer, " %" PRId64, value);
    pd_string_push(out, buffer, (size_t)n);
}

void out_f32(pd_string *out, float value) {
    char buffer[16];
    int n = snprintf(buffer, sizeof buffer, " %08" PRIx32, pd_f32_bits(value));
    pd_string_push(out, buffer, (size_t)n);
}

static void out_bool(pd_string *out, bool value) { out_line(out, value ? " 1" : " 0"); }

static void out_str(pd_string *out, pd_str text) { out_hex(out, text.ptr, text.len); }

static void out_opt_color(pd_string *out, pd_opt_color color) {
    if (!color.some) {
        out_line(out, " N");
        return;
    }
    char buffer[16];
    snprintf(buffer, sizeof buffer, " %08" PRIx32, pd_color_to_argb(color.value));
    out_line(out, buffer);
}

static void out_config(pd_string *out, const pd_input_config *c) {
    out_str(out, pd_string_view(&c->placeholder));
    out_opt_color(out, c->placeholder_color);
    out_str(out, pd_string_view(&c->font.family));
    out_f32(out, c->font.size);
    out_u64(out, c->font.weight);
    out_bool(out, c->font.italic);
    out_str(out, pd_string_view(&c->font.features));
    out_opt_color(out, c->color);
    out_u64(out, (uint64_t)c->align);
    out_u64(out, (uint64_t)c->vertical);
    out_f32(out, c->insets.left);
    out_f32(out, c->insets.top);
    out_f32(out, c->insets.right);
    out_f32(out, c->insets.bottom);
    out_f32(out, c->letter_spacing);
    if (c->has_line_height) {
        out_f32(out, c->line_height);
    } else {
        out_line(out, " N");
    }
    out_bool(out, c->antialiased);
    out_bool(out, c->secure);
    out_bool(out, c->editable);
    out_bool(out, c->enabled);
    if (c->has_max_length) {
        out_u64(out, c->max_length);
    } else {
        out_line(out, " N");
    }
    out_u64(out, (uint64_t)c->purpose);
    out_u64(out, (uint64_t)c->capitalization);
    out_bool(out, c->spellcheck);
    out_opt_color(out, c->selection_color);
    out_opt_color(out, c->caret_color);
    out_bool(out, c->caret_hidden);
    out_bool(out, c->context_menu_hidden);
    out_bool(out, c->select_on_focus);
    out_bool(out, c->submit_on_enter);
}

static void out_range(pd_string *out, bool has, uint32_t start, uint32_t end) {
    if (!has) {
        out_line(out, " N");
        return;
    }
    out_u64(out, start);
    out_u64(out, end);
}

void out_drain(world *w, pd_string *out) {
    for (size_t i = 0; i < w->events.len; i++) {
        const pd_out_event *e = &w->events.items[i];
        out_line(out, "E");
        out_u64(out, e->node);
        out_u64(out, e->kind);
        out_hex(out, e->payload, e->payload_len);
        out_line(out, "\n");
    }
    pd_out_events_clear(&w->events);
    for (size_t i = 0; i < w->commands.len; i++) {
        const pd_host_command *c = &w->commands.items[i];
        switch (c->kind) {
        case PD_COMMAND_FOCUS:
            out_line(out, "C focus");
            if (c->has_id) {
                out_u64(out, c->id);
            } else {
                out_line(out, " N");
            }
            break;
        case PD_COMMAND_INPUT_CONFIG:
            out_line(out, "C config");
            out_u64(out, c->id);
            out_config(out, (const pd_input_config *)c->payload);
            break;
        case PD_COMMAND_INPUT_TEXT:
            out_line(out, "C text");
            out_u64(out, c->id);
            out_str(out, pd_str_make(c->text ? c->text : "", c->text ? c->text_len : 0));
            out_range(out, c->has_range, c->start, c->end);
            break;
        case PD_COMMAND_INPUT_SELECTION:
            out_line(out, "C isel");
            out_u64(out, c->id);
            out_u64(out, c->start);
            out_u64(out, c->end);
            break;
        case PD_COMMAND_SET_TEXT_SELECTION:
            out_line(out, "C tsel");
            out_u64(out, c->id);
            out_range(out, c->has_range, c->start, c->end);
            break;
        default:
            out_line(out, "C other");
            break;
        }
        out_line(out, "\n");
    }
    pd_host_commands_clear(&w->commands);
    uint64_t next;
    out_line(out, "T");
    if (pd_timers_next_deadline(&w->timers, &next)) {
        out_u64(out, next);
    } else {
        out_line(out, " N");
    }
    out_line(out, "\n");
}

/* ---- tokens ----------------------------------------------------------------- */

const char *tok(tokens *t) {
    char *c = t->cursor;
    while (*c == ' ') {
        c++;
    }
    if (!*c) {
        fprintf(stderr, "missing token\n");
        abort();
    }
    char *start = c;
    while (*c && *c != ' ') {
        c++;
    }
    if (*c) {
        *c++ = 0;
    }
    t->cursor = c;
    return start;
}

uint64_t tok_u64(tokens *t) { return strtoull(tok(t), NULL, 10); }
int64_t tok_i64(tokens *t) { return strtoll(tok(t), NULL, 10); }
float tok_f32(tokens *t) { return pd_f32_from_bits((uint32_t)strtoul(tok(t), NULL, 16)); }

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return (c | 32) - 'a' + 10;
}

static size_t unhex(const char *text, char **out) {
    size_t length = strlen(text);
    if (length == 1 && text[0] == '-') {
        length = 0;
    }
    char *bytes = pd_xmalloc(length / 2 + 1);
    for (size_t i = 0; i + 1 < length; i += 2) {
        bytes[i / 2] = (char)(hex_digit(text[i]) * 16 + hex_digit(text[i + 1]));
    }
    bytes[length / 2] = 0;
    *out = bytes;
    return length / 2;
}

size_t tok_hex(tokens *t, char **out) { return unhex(tok(t), out); }

/* ---- mutations -------------------------------------------------------------- */

typedef struct arena {
    void **items;
    size_t len, cap;
} arena;

static void *arena_keep(arena *a, void *pointer) {
    PD_VEC_PUSH(a->items, a->len, a->cap, pointer);
    return pointer;
}

static void arena_free(arena *a) {
    for (size_t i = 0; i < a->len; i++) {
        free(a->items[i]);
    }
    free(a->items);
}

/* `N` (none), `S:hex`, `I:int`, `F:hex64`, `B:0|1`, `Y:hex`. */
static bool parse_value(tokens *t, pam_value *value, arena *a) {
    const char *word = tok(t);
    memset(value, 0, sizeof *value);
    if (strcmp(word, "N") == 0) {
        return false;
    }
    const char *rest = word + 2;
    char *bytes;
    size_t length;
    switch (word[0]) {
    case 'S':
    case 'Y':
        length = unhex(*rest ? rest : "-", &bytes);
        arena_keep(a, bytes);
        value->tag = word[0] == 'S' ? PAM_VALUE_STRING : PAM_VALUE_BYTES;
        value->length = (uint32_t)length;
        value->u.bytes = (const uint8_t *)bytes;
        break;
    case 'I':
        value->tag = PAM_VALUE_INTEGER;
        value->u.integer = strtoll(rest, NULL, 10);
        break;
    case 'F':
        value->tag = PAM_VALUE_FLOAT;
        value->u.number = pd_f64_from_bits(strtoull(rest, NULL, 16));
        break;
    case 'B':
        value->tag = PAM_VALUE_BOOLEAN;
        value->boolean = rest[0] == '1';
        break;
    default:
        fprintf(stderr, "bad value %s\n", word);
        abort();
    }
    return true;
}

static void parse_mutation(char *line, pam_mutation *m, arena *a) {
    tokens t = {line};
    memset(m, 0, sizeof *m);
    if (strcmp(tok(&t), "m") != 0) {
        abort();
    }
    const char *op = tok(&t);
    if (strcmp(op, "create") == 0) {
        pam_node *node = arena_keep(a, pd_xcalloc(1, sizeof(pam_node)));
        node->id = tok_u64(&t);
        node->parent = tok_u64(&t);
        node->index = (uint32_t)tok_u64(&t);
        node->kind = (uint8_t)tok_u64(&t);
        size_t count = tok_u64(&t);
        pam_property *properties = arena_keep(a, pd_xcalloc(count + 1, sizeof(pam_property)));
        size_t kept = 0;
        for (size_t i = 0; i < count; i++) {
            uint16_t key = (uint16_t)tok_u64(&t);
            pam_value value;
            if (parse_value(&t, &value, a)) {
                properties[kept].key = key;
                properties[kept].value = value;
                kept++;
            }
        }
        node->properties = properties;
        node->property_count = (uint16_t)kept;
        node->property_capacity = (uint16_t)kept;
        m->kind = PAM_MUTATION_CREATE;
        m->id = node->id;
        m->u.node = node;
    } else if (strcmp(op, "remove") == 0) {
        m->kind = PAM_MUTATION_REMOVE;
        m->id = tok_u64(&t);
    } else if (strcmp(op, "update") == 0) {
        m->kind = PAM_MUTATION_UPDATE;
        m->id = tok_u64(&t);
        m->key = (uint16_t)tok_u64(&t);
        pam_value *value = arena_keep(a, pd_xcalloc(1, sizeof(pam_value)));
        m->has_value = parse_value(&t, value, a);
        m->u.value = value;
    } else if (strcmp(op, "move") == 0) {
        m->kind = PAM_MUTATION_MOVE;
        m->id = tok_u64(&t);
        m->parent = tok_u64(&t);
        m->index = (uint32_t)tok_u64(&t);
    } else if (strcmp(op, "layout") == 0) {
        m->kind = PAM_MUTATION_LAYOUT;
        m->id = tok_u64(&t);
        m->u.frame.x = tok_f32(&t);
        m->u.frame.y = tok_f32(&t);
        m->u.frame.width = tok_f32(&t);
        m->u.frame.height = tok_f32(&t);
    } else if (strcmp(op, "root") == 0) {
        m->kind = PAM_MUTATION_SET_ROOT;
        m->id = tok_u64(&t);
    } else {
        fprintf(stderr, "bad mutation %s\n", op);
        abort();
    }
}

/* ---- formats ---------------------------------------------------------------- */

static pd_string string_hex(tokens *t) {
    char *bytes;
    size_t length = tok_hex(t, &bytes);
    pd_string s = {0};
    pd_string_push(&s, bytes, length);
    free(bytes);
    return s;
}

static pd_format parse_format(tokens *t) {
    pd_format f;
    pd_format_init(&f);
    const char *kind = tok(t);
    switch (kind[0]) {
    case 'P':
        f.kind = PD_FORMAT_PATTERN;
        f.pattern = string_hex(t);
        f.slot = (uint32_t)tok_u64(t);
        break;
    case 'C':
        f.kind = PD_FORMAT_CURRENCY;
        f.prefix = string_hex(t);
        f.suffix = string_hex(t);
        f.decimals = (uint8_t)tok_u64(t);
        f.locale = string_hex(t);
        break;
    case 'D':
        f.kind = PD_FORMAT_DECIMAL;
        f.prefix = string_hex(t);
        f.suffix = string_hex(t);
        f.minimum_decimals = (uint8_t)tok_u64(t);
        f.maximum_decimals = (uint8_t)tok_u64(t);
        f.locale = string_hex(t);
        break;
    default:
        break;
    }
    return f;
}

/* ---- cases ------------------------------------------------------------------ */

static pd_str hex_arg(tokens *t, arena *a) {
    char *bytes;
    size_t length = tok_hex(t, &bytes);
    arena_keep(a, bytes);
    return pd_str_make(bytes, length);
}

static pam_desktop_str abi_str(pd_str s) {
    pam_desktop_str out = {s.ptr, s.len};
    return out;
}

void run_case(char **lines, size_t count, pd_string *out) {
    world w;
    world_init(&w);
    for (size_t i = 0; i < count; i++) {
        tokens t = {lines[i]};
        const char *op = tok(&t);
        arena a = {0};
        pd_ctx ctx = world_ctx(&w);
        bool drain = true;
        if (strcmp(op, "ff") == 0 || strcmp(op, "fe") == 0 || strcmp(op, "fp") == 0) {
            drain = false;
            pd_format f = parse_format(&t);
            pd_string result;
            out_line(out, op);
            if (op[1] == 'f') {
                result = pd_format_format(&f, hex_arg(&t, &a));
                out_str(out, pd_string_view(&result));
            } else if (op[1] == 'p') {
                result = pd_format_value_for_php(&f, hex_arg(&t, &a));
                out_str(out, pd_string_view(&result));
            } else {
                pd_str previous = hex_arg(&t, &a);
                pd_str proposed = hex_arg(&t, &a);
                size_t caret = tok_u64(&t), new_caret = 0;
                result = pd_format_edit(&f, previous, proposed, caret, &new_caret);
                out_str(out, pd_string_view(&result));
                out_u64(out, new_caret);
            }
            out_line(out, "\n");
            pd_string_free(&result);
            pd_format_free(&f);
        } else if (strcmp(op, "loc") == 0) {
            drain = false;
            pd_string locale = pd_system_locale();
            out_line(out, "loc");
            out_str(out, pd_string_view(&locale));
            out_line(out, "\n");
            pd_string_free(&locale);
        } else if (strcmp(op, "apply") == 0) {
            drain = false;
            size_t n = tok_u64(&t);
            pam_mutation *batch = pd_xcalloc(n + 1, sizeof(pam_mutation));
            for (size_t j = 0; j < n; j++) {
                parse_mutation(lines[++i], &batch[j], &a);
            }
            pd_scene_apply(&w.scene, batch, n);
            free(batch);
        } else if (strcmp(op, "commit") == 0) {
            world_commit(&w);
        } else if (strcmp(op, "now") == 0) {
            drain = false;
            w.now_ms = tok_u64(&t);
        } else if (strcmp(op, "scale") == 0) {
            drain = false;
            w.scene.environment.font_scale = tok_f32(&t);
        } else if (strcmp(op, "edit") == 0) {
            pd_node_id id = tok_u64(&t);
            pam_desktop_input_event event;
            memset(&event, 0, sizeof event);
            event.kind = PAM_DESKTOP_INPUT_EDITED;
            event.text = abi_str(hex_arg(&t, &a));
            event.start = (uint32_t)tok_u64(&t);
            event.end = (uint32_t)tok_u64(&t);
            pd_inputs_on_event(&w.inputs, &ctx, id, &event);
        } else if (strcmp(op, "selchange") == 0) {
            pd_node_id id = tok_u64(&t);
            pam_desktop_input_event event;
            memset(&event, 0, sizeof event);
            event.kind = PAM_DESKTOP_INPUT_SELECTION_CHANGED;
            event.text = abi_str(pd_str_make("", 0));
            event.start = (uint32_t)tok_u64(&t);
            event.end = (uint32_t)tok_u64(&t);
            pd_inputs_on_event(&w.inputs, &ctx, id, &event);
        } else if (strcmp(op, "key") == 0) {
            pd_node_id id = tok_u64(&t);
            pam_desktop_input_event event;
            memset(&event, 0, sizeof event);
            event.kind = PAM_DESKTOP_INPUT_KEY_PRESSED;
            event.text = abi_str(hex_arg(&t, &a));
            pd_inputs_on_event(&w.inputs, &ctx, id, &event);
        } else if (strcmp(op, "submit") == 0) {
            pd_node_id id = tok_u64(&t);
            pam_desktop_input_event event;
            memset(&event, 0, sizeof event);
            event.kind = PAM_DESKTOP_INPUT_SUBMITTED;
            event.text = abi_str(pd_str_make("", 0));
            pd_inputs_on_event(&w.inputs, &ctx, id, &event);
        } else if (strcmp(op, "csize") == 0) {
            pd_node_id id = tok_u64(&t);
            pam_desktop_input_event event;
            memset(&event, 0, sizeof event);
            event.kind = PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED;
            event.text = abi_str(pd_str_make("", 0));
            event.size.width = tok_f32(&t);
            event.size.height = tok_f32(&t);
            pd_inputs_on_event(&w.inputs, &ctx, id, &event);
        } else if (strcmp(op, "focus") == 0) {
            pd_node_id id = tok_u64(&t);
            bool focused = tok_u64(&t) != 0;
            bool result = pd_inputs_on_focus(&w.inputs, &ctx, id, focused);
            out_line(out, "focus");
            out_bool(out, result);
            out_line(out, "\n");
        } else if (strcmp(op, "tick") == 0) {
            size_t n = 0;
            pd_timer *due = pd_timers_take_due(&w.timers, w.now_ms, &n);
            out_line(out, "due");
            for (size_t j = 0; j < n; j++) {
                out_u64(out, (uint64_t)due[j].kind);
                out_u64(out, due[j].node);
            }
            out_line(out, "\n");
            for (size_t j = 0; j < n; j++) {
                if (due[j].kind == PD_TIMER_INPUT_DEBOUNCE) {
                    pd_inputs_on_timer(&w.inputs, &ctx, due[j].node);
                }
            }
            free(due);
        } else if (strcmp(op, "flush") == 0) {
            pd_inputs_flush_before_press(&w.inputs, &ctx);
        } else if (strcmp(op, "settext") == 0) {
            pd_node_id id = tok_u64(&t);
            pd_inputs_set_text(&w.inputs, &ctx, id, hex_arg(&t, &a));
        } else if (strcmp(op, "qinput") == 0) {
            drain = false;
            pd_node_id id = tok_u64(&t);
            pd_str text;
            out_line(out, "qinput");
            out_bool(out, pd_inputs_is_focused(&w.inputs, id));
            if (pd_inputs_text(&w.inputs, id, &text)) {
                out_str(out, text);
            } else {
                out_line(out, " N");
            }
            out_line(out, "\n");
        } else if (strcmp(op, "pend") == 0) {
            drain = false;
            pd_node_id id = tok_u64(&t);
            out_line(out, "pend");
            out_bool(out, pd_timers_is_pending(&w.timers, pd_timer_make(PD_TIMER_INPUT_DEBOUNCE, id)));
            out_line(out, "\n");
        } else if (strcmp(op, "retry") == 0) {
            drain = false;
            pd_inputs_retry_autofocus(&w.inputs);
        } else if (strcmp(op, "starget") == 0) {
            drain = false;
            pd_node_id id = tok_u64(&t), target;
            out_line(out, "starget");
            if (pd_text_selection_target(&w.scene, id, &target)) {
                out_u64(out, target);
            } else {
                out_line(out, " N");
            }
            out_line(out, "\n");
        } else if (strcmp(op, "sbegin") == 0) {
            pd_node_id id = tok_u64(&t);
            uint32_t index = (uint32_t)tok_u64(&t);
            uint8_t clicks = (uint8_t)tok_u64(&t);
            bool extend = tok_u64(&t) != 0;
            pd_text_selection_begin(&w.selection, &ctx, id, index, clicks, extend);
        } else if (strcmp(op, "sextend") == 0) {
            pd_text_selection_extend(&w.selection, &ctx, (uint32_t)tok_u64(&t));
        } else if (strcmp(op, "send") == 0) {
            pd_text_selection_end(&w.selection);
        } else if (strcmp(op, "sall") == 0) {
            pd_text_selection_select_all(&w.selection, &ctx);
        } else if (strcmp(op, "sclear") == 0) {
            pd_text_selection_clear(&w.selection, &ctx);
        } else if (strcmp(op, "squery") == 0) {
            drain = false;
            pd_node_id node;
            pd_string text = {0};
            out_line(out, "squery");
            if (pd_text_selection_node(&w.selection, &node)) {
                out_u64(out, node);
            } else {
                out_line(out, " N");
            }
            out_bool(out, pd_text_selection_is_dragging(&w.selection));
            if (pd_text_selection_text(&w.selection, &text)) {
                out_str(out, pd_string_view(&text));
            } else {
                out_line(out, " N");
            }
            out_line(out, "\n");
            pd_string_free(&text);
        } else if (strcmp(op, "tleval") == 0) {
            pd_measure measure = {fake_measure, NULL};
            pd_text_layouts_evaluate(&w.layouts, &ctx, measure);
        } else if (strcmp(op, "tllistens") == 0) {
            drain = false;
            out_line(out, "tllistens");
            out_bool(out, pd_text_layouts_listens(&ctx, tok_u64(&t)));
            out_line(out, "\n");
        } else if (strcmp(op, "tldown") == 0) {
            pd_node_id id = tok_u64(&t);
            uint32_t index = (uint32_t)tok_u64(&t);
            out_line(out, "tldown");
            out_bool(out, pd_text_layouts_press_down(&w.layouts, &ctx, id, index));
            out_line(out, "\n");
        } else if (strcmp(op, "tlup") == 0) {
            bool has = tok_u64(&t) != 0;
            pd_node_id id = tok_u64(&t);
            uint32_t index = (uint32_t)tok_u64(&t);
            out_line(out, "tlup");
            out_bool(out, pd_text_layouts_press_up(&w.layouts, &ctx, has, id, index));
            out_line(out, "\n");
        } else if (strcmp(op, "tlpressing") == 0) {
            drain = false;
            out_line(out, "tlpressing");
            out_bool(out, pd_text_layouts_is_pressing(&w.layouts));
            out_line(out, "\n");
        } else {
            fprintf(stderr, "bad op %s\n", op);
            abort();
        }
        if (drain) {
            out_drain(&w, out);
        }
        arena_free(&a);
    }
    world_free(&w);
}

/* C side of the stage 5h chrome parity check: replays the cases of
 * gen_cases.py against the C toasts, marquees, error overlay, inspector and
 * observers, on a real scene flushed to the stage 5a recording backend
 * (tests/parity/trace.c), and prints exactly what recorder/src/main.rs
 * prints for the Rust ones. Usage: chrome_driver < cases.txt > out.txt */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../parity/trace.h"
#include "pd_chrome_controllers.h"
#include "pd_i18n.h"
#include "pd_keys.h"

/* ---- output (as tests/parity/driver.c) ------------------------------------------------- */

static pd_string OUT;

static void w_raw(const char *text) { pd_string_push(&OUT, text, strlen(text)); }
static void w_f(float v) { pd_trace_f32(&OUT, v); }
static void w_u(uint64_t v) { pd_trace_u64(&OUT, v); }
static void w_b(bool v) { w_raw(v ? " 1" : " 0"); }
static void w_s(const char *p, size_t n) { pd_trace_str(&OUT, p, n); }
static void w_y(const uint8_t *p, size_t n) {
    static const char hex[] = "0123456789abcdef";
    w_raw(" y");
    for (size_t i = 0; i < n; i++) {
        char pair[2] = {hex[p[i] >> 4], hex[p[i] & 15]};
        pd_string_push(&OUT, pair, 2);
    }
}
static void w_none(void) { w_raw(" -"); }
static void w_end(void) { w_raw("\n"); }

/* ---- input (as tests/parity/driver.c) -------------------------------------------------- */

typedef struct tok {
    char *p;
} tok;

static char *t_tok(tok *t) {
    while (*t->p == ' ' || *t->p == '\t') {
        t->p++;
    }
    if (!*t->p) {
        fprintf(stderr, "missing token\n");
        exit(2);
    }
    char *start = t->p;
    while (*t->p && *t->p != ' ' && *t->p != '\t') {
        t->p++;
    }
    if (*t->p) {
        *t->p++ = '\0';
    }
    return start;
}

static uint64_t t_u64(tok *t) { return strtoull(t_tok(t), NULL, 10); }
static float t_f32(tok *t) { return pd_f32_from_bits((uint32_t)strtoul(t_tok(t) + 1, NULL, 16)); }

static int hexval(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }

static uint8_t *unhex(const char *text, size_t *len) {
    size_t n = strlen(text) / 2;
    uint8_t *out = pd_xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(hexval(text[2 * i]) << 4 | hexval(text[2 * i + 1]));
    }
    out[n] = 0;
    *len = n;
    return out;
}

/* `S:<hex>` / `Y:<hex>` */
static uint8_t *t_bytes(tok *t, size_t *len) { return unhex(t_tok(t) + 2, len); }

static bool t_value(tok *t, pam_value *out) {
    char *s = t_tok(t);
    memset(out, 0, sizeof *out);
    if (strcmp(s, "N") == 0) {
        return false;
    }
    size_t n;
    switch (s[0]) {
    case 'S':
    case 'Y':
        out->tag = s[0] == 'S' ? PAM_VALUE_STRING : PAM_VALUE_BYTES;
        out->u.bytes = unhex(s + 2, &n);
        out->length = (uint32_t)n;
        out->owned = 1;
        break;
    case 'I': *out = pd_value_integer(strtoll(s + 2, NULL, 10)); break;
    case 'F': *out = pd_value_float(pd_f64_from_bits(strtoull(s + 2, NULL, 16))); break;
    case 'B': *out = pd_value_boolean(s[2] == '1'); break;
    default: fprintf(stderr, "bad value %s\n", s); exit(2);
    }
    return true;
}

static pd_propmap t_props(tok *t) {
    pd_propmap map = {NULL, 0, 0};
    uint64_t count = t_u64(t);
    for (uint64_t i = 0; i < count; i++) {
        uint16_t key = (uint16_t)t_u64(t);
        pam_value value;
        if (t_value(t, &value)) {
            pd_propmap_insert_owned(&map, key, value);
        }
    }
    return map;
}

typedef struct batch {
    pam_mutation *items;
    pam_node *nodes;
    pd_propmap *maps;
    pam_value *values;
    size_t len, node_len, value_len;
} batch;

static void read_mutation(batch *b, char *line) {
    tok t = {line};
    t_tok(&t); /* "m" */
    char *kind = t_tok(&t);
    pam_mutation *m = &b->items[b->len++];
    memset(m, 0, sizeof *m);
    if (strcmp(kind, "create") == 0) {
        pam_node *node = &b->nodes[b->node_len];
        pd_propmap *map = &b->maps[b->node_len++];
        memset(node, 0, sizeof *node);
        node->id = t_u64(&t);
        node->parent = t_u64(&t);
        node->index = (uint32_t)t_u64(&t);
        node->kind = (uint8_t)t_u64(&t);
        *map = t_props(&t);
        node->properties = map->items;
        node->property_count = (uint16_t)map->len;
        m->kind = PAM_MUTATION_CREATE;
        m->u.node = node;
    } else if (strcmp(kind, "remove") == 0) {
        m->kind = PAM_MUTATION_REMOVE;
        m->id = t_u64(&t);
    } else if (strcmp(kind, "update") == 0) {
        m->kind = PAM_MUTATION_UPDATE;
        m->id = t_u64(&t);
        m->key = (uint16_t)t_u64(&t);
        pam_value *v = &b->values[b->value_len];
        if (t_value(&t, v)) {
            b->value_len++;
            m->has_value = 1;
            m->u.value = v;
        }
    } else if (strcmp(kind, "move") == 0) {
        m->kind = PAM_MUTATION_MOVE;
        m->id = t_u64(&t);
        m->parent = t_u64(&t);
        m->index = (uint32_t)t_u64(&t);
    } else if (strcmp(kind, "layout") == 0) {
        m->kind = PAM_MUTATION_LAYOUT;
        m->id = t_u64(&t);
        m->u.frame.x = t_f32(&t);
        m->u.frame.y = t_f32(&t);
        m->u.frame.width = t_f32(&t);
        m->u.frame.height = t_f32(&t);
    } else if (strcmp(kind, "root") == 0) {
        m->kind = PAM_MUTATION_SET_ROOT;
        m->id = t_u64(&t);
    } else {
        fprintf(stderr, "bad mutation %s\n", kind);
        exit(2);
    }
}

/* ---- the fake typesetter (recorder `fake_measure`) -------------------------------------- */

static void fake_measure(void *context, const pd_text_block *block, float width, pd_text_metrics *out) {
    (void)context;
    uint64_t units = 0;
    float size = 14.0f;
    for (size_t i = 0; i < block->run_count; i++) {
        const pd_string *text = &block->runs[i].text;
        for (size_t b = 0; b < text->len; b++) {
            units += ((unsigned char)text->ptr[b] & 0xC0) != 0x80;
        }
        if (i == 0) {
            size = block->runs[i].font.size;
        }
    }
    float advance = size * 0.5f;
    float total = (float)units * advance;
    uint32_t lines;
    float used;
    if (!isfinite(width) || total <= width || advance <= 0.0f) {
        lines = 1;
        used = total;
    } else {
        float raw = width / advance;
        uint64_t per_line = (isnan(raw) || raw <= 0.0f) ? 0 : (raw >= 18446744073709551615.0f ? UINT64_MAX : (uint64_t)raw);
        if (per_line < 1) {
            per_line = 1;
        }
        lines = (uint32_t)((units + per_line - 1) / per_line);
        used = (float)per_line * advance;
    }
    if (block->max_lines > 0 && lines > block->max_lines) {
        lines = block->max_lines;
    }
    float line_height = block->line_height > 0.0f ? block->line_height : size * 1.25f;
    out->width = used;
    out->height = (float)lines * line_height;
    out->first_baseline = size;
    out->line_count = lines;
}

/* ---- the world ------------------------------------------------------------------------- */

typedef struct world {
    pd_scene scene;
    pd_animator animator;
    pd_timers timers;
    pd_out_events events;
    pd_host_commands commands;
    uint64_t now;
    pam_desktop_size viewport;
    bool reduced;
    pd_controller *toasts, *marquees, *overlay, *inspector, *observers;
    pd_trace trace;
    pam_desktop_backend backend;
    pd_measure measure;
} world;

static pd_ctx ctx_of(world *w) {
    pd_ctx ctx = {&w->scene, &w->animator, &w->timers, &w->events, &w->commands, w->now, w->viewport, w->reduced};
    return ctx;
}

static void world_init(world *w) {
    memset(w, 0, sizeof *w);
    pd_scene_init(&w->scene);
    pd_animator_init(&w->animator);
    w->now = 1000;
    w->viewport.width = 800.0f;
    w->viewport.height = 600.0f;
    pd_controller_env env = {NULL, NULL, NULL, true, false};
    w->toasts = pd_toasts_new(&env);
    w->marquees = pd_marquees_new(&env);
    w->overlay = pd_error_overlay_new(&env);
    w->inspector = pd_inspector_new(&env);
    w->observers = pd_observers_new(&env);
    pd_trace_init(&w->trace);
    w->backend = pd_trace_backend(&w->trace);
    w->measure.measure = fake_measure;
    w->measure.context = NULL;
}

static void world_free(world *w) {
    pd_toasts_free(w->toasts);
    pd_marquees_free(w->marquees);
    pd_error_overlay_free(w->overlay);
    pd_inspector_free(w->inspector);
    pd_observers_free(w->observers);
    pd_trace_free(&w->trace);
    pd_animator_release(&w->animator);
    pd_timers_free(&w->timers);
    pd_out_events_free(&w->events);
    pd_host_commands_free(&w->commands);
    pd_scene_free(&w->scene);
}

static void route_changes(world *w) {
    size_t count;
    pd_change *changes = pd_scene_take_changes(&w->scene, &count);
    for (size_t i = 0; i < count; i++) {
        pd_ctx ctx = ctx_of(w);
        pd_marquees_on_change(w->marquees, &ctx, &changes[i]);
        ctx = ctx_of(w);
        pd_observers_on_change(w->observers, &ctx, &changes[i]);
    }
    free(changes);
}

static void host_overlays(world *w) {
    size_t a, b, c;
    const uint64_t *ra = pd_toasts_roots(w->toasts, &a);
    const uint64_t *rb = pd_error_overlay_roots(w->overlay, &b);
    const uint64_t *rc = pd_inspector_roots(w->inspector, &c);
    pd_node_id *all = pd_xmalloc(sizeof(pd_node_id) * (a + b + c + 1));
    for (size_t k = 0; k < a; k++) {
        all[k] = ra[k];
    }
    for (size_t k = 0; k < b; k++) {
        all[a + k] = rb[k];
    }
    for (size_t k = 0; k < c; k++) {
        all[a + b + k] = rc[k];
    }
    pd_scene_set_host_overlays(&w->scene, all, a + b + c);
    free(all);
}

static void drain_trace(pd_trace *trace) {
    const char *p = trace->lines.ptr ? trace->lines.ptr : "";
    while (*p) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        w_raw("> ");
        pd_string_push(&OUT, p, n);
        w_raw("\n");
        p += n + (end ? 1 : 0);
    }
    pd_trace_clear(trace);
}

static void write_roots(const uint64_t *roots, size_t count) {
    w_u(count);
    for (size_t i = 0; i < count; i++) {
        w_u(roots[i]);
    }
}

static void run_case(char **lines, size_t count) {
    world w;
    world_init(&w);
    size_t i = 0;
    while (i < count) {
        tok t = {lines[i++]};
        char *op = t_tok(&t);
        if (strcmp(op, "viewport") == 0) {
            w.viewport.width = t_f32(&t);
            w.viewport.height = t_f32(&t);
        } else if (strcmp(op, "now") == 0) {
            w.now = t_u64(&t);
        } else if (strcmp(op, "reduced") == 0) {
            w.reduced = t_u64(&t) == 1;
        } else if (strcmp(op, "dev") == 0) {
            pd_controller_env env = {NULL, NULL, NULL, t_u64(&t) == 1, false};
            pd_error_overlay_free(w.overlay);
            w.overlay = pd_error_overlay_new(&env);
        } else if (strcmp(op, "locale") == 0) {
            size_t n;
            uint8_t *tag = t_bytes(&t, &n);
            pd_i18n_set_locale(pd_str_make((const char *)tag, n));
            free(tag);
        } else if (strcmp(op, "apply") == 0) {
            size_t n = (size_t)t_u64(&t);
            batch b = {0};
            b.items = pd_xcalloc(n ? n : 1, sizeof(pam_mutation));
            b.nodes = pd_xcalloc(n ? n : 1, sizeof(pam_node));
            b.maps = pd_xcalloc(n ? n : 1, sizeof(pd_propmap));
            b.values = pd_xcalloc(n ? n : 1, sizeof(pam_value));
            for (size_t k = 0; k < n; k++) {
                read_mutation(&b, lines[i + k]);
            }
            i += n;
            pd_scene_apply(&w.scene, b.items, b.len);
            for (size_t k = 0; k < b.node_len; k++) {
                pd_propmap_free(&b.maps[k]);
            }
            for (size_t k = 0; k < b.value_len; k++) {
                pd_value_release(&b.values[k]);
            }
            free(b.items);
            free(b.nodes);
            free(b.maps);
            free(b.values);
            route_changes(&w);
        } else if (strcmp(op, "evaluate") == 0) {
            route_changes(&w);
            pd_ctx ctx = ctx_of(&w);
            pd_marquees_evaluate(w.marquees, &ctx, &w.measure);
            ctx = ctx_of(&w);
            pd_observers_evaluate(w.observers, &ctx);
        } else if (strcmp(op, "invalidate") == 0) {
            pd_observers_invalidate(w.observers);
        } else if (strcmp(op, "tick") == 0) {
            size_t n;
            pd_sample *samples = pd_animator_tick(&w.animator, w.now, &n);
            for (size_t k = 0; k < n; k++) {
                pd_sample s = samples[k];
                w_raw("s");
                pd_ctx ctx = ctx_of(&w);
                if (s.owner.kind == PD_OWNER_TOAST) {
                    w_u(0);
                    bool changed = pd_toasts_on_sample(w.toasts, &ctx, s.value, s.finished);
                    w_f(s.value);
                    w_b(s.finished);
                    w_b(changed);
                } else if (s.owner.kind == PD_OWNER_MARQUEE) {
                    w_u(s.owner.node);
                    pd_marquees_on_sample(w.marquees, &ctx, s.owner.node, s.value, s.finished);
                    w_f(s.value);
                    w_b(s.finished);
                } else {
                    fprintf(stderr, "unexpected owner\n");
                    exit(2);
                }
                w_end();
            }
            free(samples);
        } else if (strcmp(op, "timers") == 0) {
            size_t n;
            pd_timer *due = pd_timers_take_due(&w.timers, w.now, &n);
            for (size_t k = 0; k < n; k++) {
                w_raw("t");
                w_u((uint64_t)due[k].kind);
                w_u(due[k].node);
                pd_ctx ctx = ctx_of(&w);
                if (due[k].kind == PD_TIMER_TOAST_DISMISS) {
                    w_b(pd_toasts_dismiss(w.toasts, &ctx));
                } else if (due[k].kind == PD_TIMER_MARQUEE) {
                    pd_marquees_on_timer(w.marquees, &ctx, due[k].node);
                }
                w_end();
            }
            free(due);
        } else if (strcmp(op, "toast") == 0) {
            size_t n;
            uint8_t *bytes = t_bytes(&t, &n);
            pd_wiremap request = {0};
            if (pd_wiremap_decode(bytes, n, &request) != PD_WIREMAP_OK) {
                fprintf(stderr, "bad request\n");
                exit(2);
            }
            pd_ctx ctx = ctx_of(&w);
            pd_toasts_show(w.toasts, &ctx, &w.measure, &request);
            pd_wiremap_free(&request);
            free(bytes);
        } else if (strcmp(op, "tdismiss") == 0) {
            pd_ctx ctx = ctx_of(&w);
            bool changed = pd_toasts_dismiss(w.toasts, &ctx);
            w_raw("td");
            w_b(changed);
            w_end();
        } else if (strcmp(op, "tremove") == 0) {
            pd_ctx ctx = ctx_of(&w);
            pd_toasts_remove(w.toasts, &ctx);
        } else if (strcmp(op, "report") == 0) {
            size_t n;
            uint8_t *raw = t_bytes(&t, &n);
            uint32_t delay = 0;
            w_raw("r");
            if (pd_error_overlay_report(w.overlay, (const char *)raw, n, &delay)) {
                w_b(true);
                w_u(delay);
            } else {
                w_b(false);
            }
            w_end();
            free(raw);
        } else if (strcmp(op, "stopped") == 0) {
            pd_error_overlay_worker_stopped(w.overlay);
        } else if (strcmp(op, "committed") == 0) {
            w_raw("c");
            w_b(pd_error_overlay_frame_committed(w.overlay));
            w_end();
        } else if (strcmp(op, "run") == 0) {
            pd_overlay_effect effect = pd_error_overlay_run(w.overlay, (uint16_t)t_u64(&t));
            w_raw("x");
            w_u((uint64_t)effect.kind);
            if (effect.kind == PD_OVERLAY_EFFECT_COPY) {
                w_s(effect.text, effect.text_len);
            }
            w_end();
            free(effect.text);
        } else if (strcmp(op, "escape") == 0) {
            w_raw("esc");
            w_b(pd_error_overlay_escape(w.overlay));
            w_end();
        } else if (strcmp(op, "oreset") == 0) {
            pd_error_overlay_reset(w.overlay);
        } else if (strcmp(op, "orebuild") == 0) {
            bool dark = t_u64(&t) == 1;
            pd_ctx ctx = ctx_of(&w);
            pd_error_overlay_rebuild(w.overlay, &ctx, &w.measure, dark);
        } else if (strcmp(op, "otoggle") == 0) {
            pd_inspector_toggle(w.inspector);
        } else if (strcmp(op, "ipointer") == 0) {
            static const pam_desktop_pointer_phase PHASES[] = {PAM_DESKTOP_POINTER_DOWN, PAM_DESKTOP_POINTER_UP,
                                                               PAM_DESKTOP_POINTER_MOVE, PAM_DESKTOP_POINTER_CANCEL,
                                                               PAM_DESKTOP_POINTER_LEAVE};
            static const pam_desktop_pointer_button BUTTONS[] = {
                PAM_DESKTOP_POINTER_PRIMARY, PAM_DESKTOP_POINTER_SECONDARY, PAM_DESKTOP_POINTER_MIDDLE};
            uint64_t phase = t_u64(&t), button = t_u64(&t);
            pam_desktop_pointer_event event;
            memset(&event, 0, sizeof event);
            event.window = 1;
            event.phase = PHASES[phase < 4 ? phase : 4];
            event.button = BUTTONS[button < 2 ? button : 2];
            event.position.x = t_f32(&t);
            event.position.y = t_f32(&t);
            event.click_count = 1;
            event.time_ms = w.now;
            bool rebuild = pd_inspector_pointer(w.inspector, &w.scene, &event);
            w_raw("ip");
            w_b(rebuild);
            uint64_t target;
            if (pd_inspector_target(w.inspector, &target)) {
                w_u(target);
            } else {
                w_none();
            }
            w_end();
        } else if (strcmp(op, "irebuild") == 0) {
            pd_ctx ctx = ctx_of(&w);
            pd_inspector_rebuild(w.inspector, &ctx, &w.measure);
        } else if (strcmp(op, "describe") == 0) {
            size_t n;
            char **described = pd_inspector_describe(&w.scene, t_u64(&t), &n);
            for (size_t k = 0; k < n; k++) {
                w_raw("dl");
                w_s(described[k], strlen(described[k]));
                w_end();
            }
            pd_inspector_lines_free(described, n);
        } else if (strcmp(op, "state") == 0) {
            w_raw("st");
            w_b(pd_error_overlay_is_visible(w.overlay));
            w_b(pd_error_overlay_is_blocking(w.overlay));
            w_b(pd_inspector_enabled(w.inspector));
            size_t n;
            const uint64_t *roots = pd_toasts_roots(w.toasts, &n);
            write_roots(roots, n);
            roots = pd_error_overlay_roots(w.overlay, &n);
            write_roots(roots, n);
            roots = pd_inspector_roots(w.inspector, &n);
            write_roots(roots, n);
            w_b(pd_animator_is_idle(&w.animator));
            uint64_t deadline;
            if (pd_timers_next_deadline(&w.timers, &deadline)) {
                w_u(deadline);
            } else {
                w_none();
            }
            w_end();
        } else if (strcmp(op, "flush") == 0) {
            route_changes(&w);
            host_overlays(&w);
            pd_scene_flush(&w.scene, &w.backend, 1);
            drain_trace(&w.trace);
        } else {
            fprintf(stderr, "unknown op %s\n", op);
            exit(2);
        }
        for (size_t k = 0; k < w.events.len; k++) {
            pd_out_event *e = &w.events.items[k];
            w_raw("e");
            w_u(e->node);
            w_u(e->kind);
            w_y(e->payload, e->payload_len);
            w_end();
        }
        pd_out_events_clear(&w.events);
    }
    world_free(&w);
}

int main(void) {
    pd_string input = {0};
    char buffer[65536];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, stdin)) > 0) {
        pd_string_push(&input, buffer, n);
    }
    char **lines = NULL;
    size_t count = 0, cap = 0;
    char *p = input.ptr ? input.ptr : "";
    while (*p) {
        char *end = strchr(p, '\n');
        if (end) {
            *end = '\0';
        }
        PD_VEC_PUSH(lines, count, cap, p);
        if (!end) {
            break;
        }
        p = end + 1;
    }
    size_t i = 0;
    while (i < count) {
        char *line = lines[i++];
        if (!*line) {
            continue;
        }
        size_t start = i;
        while (strcmp(lines[i], "end") != 0) {
            i++;
        }
        w_raw(line);
        w_raw("\n");
        run_case(lines + start, i - start);
        i++;
        w_raw("end\n");
    }
    fwrite(OUT.ptr ? OUT.ptr : "", 1, OUT.len, stdout);
    free(lines);
    pd_string_free(&input);
    pd_string_free(&OUT);
    return 0;
}

/* C side of the Terminals controller parity check (stage 5g): runs a .ctl
 * script against pd_terminals on a stage 5a scene and a stage 5b context
 * and prints what recorder/src/bin/terminals.rs prints for the Rust
 * controller (format: ../README.md, "Controller script format"). */
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pam_native_protocol.h"
#include "pd_keys.h"
#include "pd_props.h"
#include "pd_terminals.h"

/* ---- output ------------------------------------------------------------------------------- */

typedef struct buf {
    char *data;
    size_t len, cap;
} buf;

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static buf out, log_buf, measure_buf;

static void buf_put(buf *b, const char *bytes, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->data = realloc(b->data, b->cap);
        if (!b->data)
            abort();
    }
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void buf_fmt(buf *b, const char *format, ...) {
    char small[512];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(small, sizeof small, format, args);
    va_end(args);
    if (n < 0)
        return;
    if ((size_t)n < sizeof small) {
        buf_put(b, small, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    va_start(args, format);
    vsnprintf(big, (size_t)n + 1, format, args);
    va_end(args);
    buf_put(b, big, (size_t)n);
    free(big);
}

static void buf_quoted(buf *b, const uint8_t *data, size_t len) {
    buf_put(b, "\"", 1);
    for (size_t i = 0; i < len; i++) {
        uint8_t c = data[i];
        if (c >= 0x20 && c < 0x7f && c != '\\' && c != '"')
            buf_put(b, (const char *)&c, 1);
        else
            buf_fmt(b, "\\x%02x", c);
    }
    buf_put(b, "\"", 1);
}

static uint32_t bits(float value) {
    uint32_t b;
    memcpy(&b, &value, sizeof b);
    return b;
}

static uint32_t argb(pam_desktop_color c) {
    return ((uint32_t)c.a << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
}

/* ---- script parsing ---------------------------------------------------------------------- */

static size_t unescape(const char *in, uint8_t *outp) {
    size_t n = 0;
    for (size_t i = 0; in[i];) {
        if (in[i] != '\\' || !in[i + 1]) {
            outp[n++] = (uint8_t)in[i++];
            continue;
        }
        char e = in[i + 1];
        i += 2;
        switch (e) {
        case 'e': outp[n++] = 0x1b; break;
        case 'n': outp[n++] = '\n'; break;
        case 'r': outp[n++] = '\r'; break;
        case 't': outp[n++] = '\t'; break;
        case 'a': outp[n++] = 0x07; break;
        case 'b': outp[n++] = 0x08; break;
        case '0': outp[n++] = 0; break;
        case 's': outp[n++] = ' '; break;
        case '\\': outp[n++] = '\\'; break;
        case 'x':
            if (in[i] && in[i + 1]) {
                char hex[3] = {in[i], in[i + 1], 0};
                char *end;
                unsigned long v = strtoul(hex, &end, 16);
                outp[n++] = *end ? 0 : (uint8_t)v;
                i += 2;
                break;
            }
            /* fall through */
        default:
            outp[n++] = '\\';
            outp[n++] = (uint8_t)e;
            break;
        }
    }
    return n;
}

/* Rust `String::from_utf8_lossy` (one U+FFFD per maximal invalid prefix). */
static size_t lossy(const uint8_t *in, size_t len, char *o) {
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        uint8_t c = in[i];
        size_t need = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
        size_t valid = 0;
        if (need == 1) {
            o[n++] = (char)c;
            i++;
            continue;
        }
        if (need) {
            valid = 1;
            for (size_t k = 1; k < need && i + k < len; k++) {
                uint8_t d = in[i + k];
                uint8_t lo = 0x80, hi = 0xBF;
                if (k == 1) {
                    if (c == 0xE0) lo = 0xA0;
                    if (c == 0xED) hi = 0x9F;
                    if (c == 0xF0) lo = 0x90;
                    if (c == 0xF4) hi = 0x8F;
                }
                if (d < lo || d > hi)
                    break;
                valid++;
            }
        }
        if (need && valid == need) {
            memcpy(o + n, in + i, need);
            n += need;
            i += need;
        } else {
            memcpy(o + n, "\xef\xbf\xbd", 3);
            n += 3;
            i += valid ? valid : 1;
        }
    }
    o[n] = 0;
    return n;
}

static char *text_arg(const char *raw, size_t *len) {
    size_t cap = strlen(raw) + 1;
    uint8_t *bytes = malloc(cap);
    size_t n = unescape(raw, bytes);
    char *text = malloc(n * 3 + 1);
    *len = lossy(bytes, n, text);
    free(bytes);
    return text;
}

/* `rest` after skipping `skip` space-separated words (splitn semantics). */
static const char *after_words(const char *rest, int skip) {
    const char *p = rest;
    for (int i = 0; i < skip; i++) {
        const char *space = strchr(p, ' ');
        if (!space)
            return "";
        p = space + 1;
    }
    return p;
}

static double num(char **args, int count, int index) {
    if (index >= count)
        return 0;
    char *end;
    double v = strtod(args[index], &end);
    return *end ? 0 : v;
}

static uint64_t num_u64(char **args, int count, int index) {
    if (index >= count)
        return 0;
    char *end;
    unsigned long long v = strtoull(args[index], &end, 10);
    return *end ? 0 : (uint64_t)v;
}

static int64_t num_i64(char **args, int count, int index) {
    if (index >= count)
        return 0;
    char *end;
    long long v = strtoll(args[index], &end, 10);
    return *end ? 0 : (int64_t)v;
}

/* ---- the hub's producers ------------------------------------------------------------------ */

typedef struct producer {
    char *name;
    pam_terminal_channel *channel;
} producer;

static bool input_write(void *context, const uint8_t *bytes, size_t length) {
    pthread_mutex_lock(&log_lock);
    buf_fmt(&log_buf, "hub write %s ", (const char *)context);
    buf_quoted(&log_buf, bytes, length);
    buf_put(&log_buf, "\n", 1);
    pthread_mutex_unlock(&log_lock);
    return true;
}

static bool input_resize(void *context, uint16_t cols, uint16_t rows) {
    pthread_mutex_lock(&log_lock);
    buf_fmt(&log_buf, "hub resize %s %u %u\n", (const char *)context, (unsigned)cols, (unsigned)rows);
    pthread_mutex_unlock(&log_lock);
    return true;
}

static void input_release(void *context) { free(context); }

static uint64_t notified[4096];
static size_t notified_len;

static void notify(void *context, uint64_t id) {
    (void)context;
    pthread_mutex_lock(&log_lock);
    buf_fmt(&log_buf, "notify %" PRIu64 "\n", id);
    if (notified_len < sizeof notified / sizeof notified[0])
        notified[notified_len++] = id;
    pthread_mutex_unlock(&log_lock);
}

static void fake_measure(void *context, const pd_text_block *block, float max_width, pd_text_metrics *metrics) {
    (void)context;
    const pd_text_run *run = &block->runs[0];
    size_t chars = 0;
    for (size_t i = 0; i < run->text.len; i++)
        if (((unsigned char)run->text.ptr[i] & 0xC0) != 0x80)
            chars++;
    buf_put(&measure_buf, "measure ", 8);
    buf_quoted(&measure_buf, (const uint8_t *)run->font.family.ptr, run->font.family.len);
    buf_fmt(&measure_buf, " %08x %u %u ", bits(run->font.size), (unsigned)run->font.weight, run->font.italic ? 1u : 0u);
    buf_quoted(&measure_buf, (const uint8_t *)run->font.features.ptr, run->font.features.len);
    buf_fmt(&measure_buf, " %08x\n", bits(max_width));
    metrics->width = (float)chars * run->font.size * 0.55f;
    metrics->height = run->font.size * 1.3f;
    metrics->first_baseline = run->font.size * 1.05f;
    metrics->line_count = 1;
}

static void print_commands(const pd_host_commands *commands) {
    for (size_t i = 0; i < commands->len; i++) {
        const pd_host_command *c = &commands->items[i];
        if (c->kind == PD_COMMAND_FOCUS) {
            if (c->has_id)
                buf_fmt(&out, "cmd focus %" PRIu64 "\n", c->id);
            else
                buf_put(&out, "cmd focus -\n", 12);
        } else if (c->kind == PD_COMMAND_SET_DRAWING) {
            const pd_terminal_drawing *d = c->payload;
            buf_fmt(&out, "cmd drawing %" PRIu64 " %zu\n", c->id, d->len);
            for (size_t k = 0; k < d->len; k++) {
                const pam_desktop_draw_command *x = &d->items[k];
                if (x->kind == PAM_DESKTOP_DRAW_RECT) {
                    buf_fmt(&out, "  rect %08x %08x %08x %08x %08x #%08x\n", bits(x->u.rect.rect.x),
                            bits(x->u.rect.rect.y), bits(x->u.rect.rect.width), bits(x->u.rect.rect.height),
                            bits(x->u.rect.radius), argb(x->u.rect.color));
                } else if (x->kind == PAM_DESKTOP_DRAW_TEXT) {
                    buf_put(&out, "  text ", 7);
                    buf_quoted(&out, (const uint8_t *)x->u.text.text.ptr, x->u.text.text.len);
                    buf_fmt(&out, " %08x %08x ", bits(x->u.text.baseline.x), bits(x->u.text.baseline.y));
                    buf_quoted(&out, (const uint8_t *)x->u.text.font.family.ptr, x->u.text.font.family.len);
                    buf_fmt(&out, " %08x %u %u ", bits(x->u.text.font.size), (unsigned)x->u.text.font.weight,
                            x->u.text.font.italic ? 1u : 0u);
                    buf_quoted(&out, (const uint8_t *)x->u.text.font.features.ptr, x->u.text.font.features.len);
                    buf_fmt(&out, " #%08x %u\n", argb(x->u.text.color),
                            x->u.text.align != PAM_DESKTOP_TEXT_ALIGN_START ? 1u : 0u);
                } else {
                    buf_put(&out, "  other\n", 8);
                }
            }
        } else {
            buf_fmt(&out, "cmd other %d\n", (int)c->kind);
        }
    }
}

static const char *timer_name(pd_timer_kind kind) {
    return kind == PD_TIMER_TERMINAL_FRAME ? "TerminalFrame" : kind == PD_TIMER_TERMINAL_RESIZE ? "TerminalResize" : "Other";
}

static int compare_strings(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static uint8_t kind_of(const char *name) {
    if (strcmp(name, "Terminal") == 0)
        return PD_KIND_TERMINAL;
    if (strcmp(name, "Text") == 0)
        return PD_KIND_TEXT;
    return PD_KIND_VIEW;
}

/* ---- main ---------------------------------------------------------------------------------- */

typedef struct pending_create {
    pam_node node;
} pending_create;

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: terminals_driver <script.ctl>\n");
        return 64;
    }
    FILE *file = fopen(argv[1], "rb");
    if (!file)
        return 66;
    buf script = {0};
    char chunk[4096];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, file)) > 0)
        buf_put(&script, chunk, got);
    fclose(file);

    pam_terminal_hub *hub = pam_terminal_hub_new();
    pd_controller *terminals = pd_terminals_create(hub, notify, NULL);
    pd_scene scene;
    pd_scene_init(&scene);
    pd_timers timers = {0};
    pd_out_events events = {0};
    pd_host_commands commands = {0};
    uint64_t now_ms = 0;
    pd_measure measure = {fake_measure, NULL};
    producer producers[64];
    size_t producer_count = 0;
    /* pending mutations and the storage they borrow */
    pam_mutation *mutations = NULL;
    size_t mutation_len = 0, mutation_cap = 0;
    void **owned = NULL;
    size_t owned_len = 0, owned_cap = 0;
    uint64_t sibling_parent[1024];
    uint32_t sibling_index[1024];
    size_t sibling_len = 0;
    bool has_focused = false;
    uint64_t focused = 0;

    char *line = script.data ? script.data : "";
    while (*line) {
        char *end = strchr(line, '\n');
        if (end)
            *end = 0;
        size_t line_len = strlen(line);
        if (line_len && line[line_len - 1] == '\r')
            line[--line_len] = 0;
        char *next = end ? end + 1 : line + line_len;
        if (!line_len || line[0] == '#') {
            line = next;
            continue;
        }
        buf_fmt(&out, "> %s\n", line);
        char *copy = strdup(line);
        char *space = strchr(copy, ' ');
        const char *rest = "";
        if (space) {
            *space = 0;
            rest = line + (space - copy) + 1;
        }
        const char *op = copy;
        char *words = strdup(rest);
        char *args[32];
        int count = 0;
        for (char *tok = strtok(words, " "); tok && count < 32; tok = strtok(NULL, " "))
            args[count++] = tok;
        size_t events_before = events.len;
        for (size_t i = 0; i < commands.len; i++)
            pd_host_command_free(&commands.items[i]);
        commands.len = 0;
        pd_ctx ctx = {&scene, NULL, &timers, &events, &commands, now_ms, {0, 0}, false};

#define PUSH_MUTATION(m)                                                                          \
    do {                                                                                          \
        if (mutation_len == mutation_cap) {                                                       \
            mutation_cap = mutation_cap ? mutation_cap * 2 : 16;                                  \
            mutations = realloc(mutations, mutation_cap * sizeof *mutations);                     \
        }                                                                                         \
        mutations[mutation_len++] = (m);                                                          \
    } while (0)
#define OWN(p)                                                                                    \
    do {                                                                                          \
        if (owned_len == owned_cap) {                                                             \
            owned_cap = owned_cap ? owned_cap * 2 : 16;                                           \
            owned = realloc(owned, owned_cap * sizeof *owned);                                    \
        }                                                                                         \
        owned[owned_len++] = (p);                                                                 \
    } while (0)

        if (strcmp(op, "root") == 0) {
            pam_mutation m = {0};
            m.kind = PAM_MUTATION_SET_ROOT;
            m.id = num_u64(args, count, 0);
            PUSH_MUTATION(m);
        } else if (strcmp(op, "create") == 0) {
            pam_node *node = calloc(1, sizeof *node);
            OWN(node);
            node->id = num_u64(args, count, 0);
            node->parent = num_u64(args, count, 1);
            size_t s = 0;
            while (s < sibling_len && sibling_parent[s] != node->parent)
                s++;
            if (s == sibling_len && sibling_len < 1024) {
                sibling_parent[sibling_len] = node->parent;
                sibling_index[sibling_len++] = 0;
            }
            node->index = sibling_index[s]++;
            node->kind = kind_of(count > 2 ? args[2] : "View");
            pam_mutation m = {0};
            m.kind = PAM_MUTATION_CREATE;
            m.id = node->id;
            m.u.node = node;
            PUSH_MUTATION(m);
        } else if (strcmp(op, "prop") == 0) {
            pam_mutation m = {0};
            m.kind = PAM_MUTATION_UPDATE;
            m.id = num_u64(args, count, 0);
            m.key = (uint16_t)num_u64(args, count, 1);
            const char *type = count > 2 ? args[2] : "-";
            pam_value *value = calloc(1, sizeof *value);
            OWN(value);
            m.has_value = 1;
            if (strcmp(type, "i") == 0) {
                value->tag = PAM_VALUE_INTEGER;
                value->u.integer = num_i64(args, count, 3);
            } else if (strcmp(type, "f") == 0) {
                value->tag = PAM_VALUE_FLOAT;
                value->u.number = num(args, count, 3);
            } else if (strcmp(type, "b") == 0) {
                value->tag = PAM_VALUE_BOOLEAN;
                value->boolean = num_u64(args, count, 3) != 0;
            } else if (strcmp(type, "s") == 0) {
                size_t len;
                char *text = text_arg(after_words(rest, 3), &len);
                OWN(text);
                value->tag = PAM_VALUE_STRING;
                value->length = (uint32_t)len;
                value->u.bytes = (const uint8_t *)text;
            } else {
                m.has_value = 0;
            }
            m.u.value = value;
            PUSH_MUTATION(m);
        } else if (strcmp(op, "layout") == 0) {
            pam_mutation m = {0};
            m.kind = PAM_MUTATION_LAYOUT;
            m.id = num_u64(args, count, 0);
            m.u.frame = (pam_layout){(float)num(args, count, 1), (float)num(args, count, 2), (float)num(args, count, 3),
                                     (float)num(args, count, 4)};
            PUSH_MUTATION(m);
        } else if (strcmp(op, "remove") == 0) {
            pam_mutation m = {0};
            m.kind = PAM_MUTATION_REMOVE;
            m.id = num_u64(args, count, 0);
            PUSH_MUTATION(m);
        } else if (strcmp(op, "scale") == 0) {
            scene.environment.scale = (float)num(args, count, 0);
        } else if (strcmp(op, "settle") == 0) {
            pd_scene_apply(&scene, mutations, mutation_len);
            mutation_len = 0;
            for (size_t i = 0; i < owned_len; i++)
                free(owned[i]);
            owned_len = 0;
            size_t change_count = 0;
            pd_change *changes = pd_scene_take_changes(&scene, &change_count);
            for (size_t i = 0; i < change_count; i++)
                pd_terminals_on_change(terminals, &ctx, &changes[i]);
            free(changes);
            pd_terminals_evaluate(terminals, &ctx, &measure);
        } else if (strcmp(op, "evaluate") == 0) {
            pd_terminals_evaluate(terminals, &ctx, &measure);
        } else if (strcmp(op, "register") == 0) {
            const char *name = count ? args[0] : "";
            pam_terminal_input input = {strdup(name), input_write, input_resize, input_release};
            pam_terminal_channel *channel = pam_terminal_hub_register(hub, name, &input);
            if (channel && producer_count < 64) {
                producers[producer_count].name = strdup(name);
                producers[producer_count++].channel = channel;
            } else {
                free(input.context);
                buf_put(&out, "= refused\n", 10);
            }
        } else if (strcmp(op, "output") == 0) {
            const char *name = count ? args[0] : "";
            const char *raw = after_words(rest, 1);
            uint8_t *data = malloc(strlen(raw) + 1);
            size_t len = unescape(raw, data);
            for (size_t i = 0; i < producer_count; i++) {
                if (strcmp(producers[i].name, name) == 0) {
                    bool delivered = pam_terminal_channel_output(producers[i].channel, data, len);
                    pthread_mutex_lock(&log_lock);
                    buf_fmt(&log_buf, "= delivered %d\n", delivered ? 1 : 0);
                    pthread_mutex_unlock(&log_lock);
                    break;
                }
            }
            free(data);
        } else if (strcmp(op, "exit") == 0) {
            const char *name = count ? args[0] : "";
            char *endp = NULL;
            long long status = count > 1 ? strtoll(args[1], &endp, 10) : 0;
            bool has_status = count > 1 && endp && *endp == 0 && endp != args[1];
            pam_terminal_hub_unregister(hub, name, has_status, has_status ? (int64_t)status : 0);
            for (size_t i = 0; i < producer_count;) {
                if (strcmp(producers[i].name, name) == 0) {
                    pam_terminal_channel_release(producers[i].channel);
                    free(producers[i].name);
                    producers[i] = producers[--producer_count];
                } else {
                    i++;
                }
            }
        } else if (strcmp(op, "deliver") == 0) {
            pthread_mutex_lock(&log_lock);
            size_t n = notified_len;
            uint64_t ids[4096];
            memcpy(ids, notified, n * sizeof ids[0]);
            notified_len = 0;
            pthread_mutex_unlock(&log_lock);
            for (size_t i = 0; i < n; i++)
                pd_terminals_on_output(terminals, &ctx, ids[i]);
        } else if (strcmp(op, "time") == 0) {
            now_ms = num_u64(args, count, 0);
            ctx.now_ms = now_ms;
            size_t due = 0;
            pd_timer *fired = pd_timers_take_due(&timers, now_ms, &due);
            for (size_t i = 0; i < due; i++) {
                buf_fmt(&out, "fire %s(%" PRIu64 ")\n", timer_name(fired[i].kind), fired[i].node);
                pd_terminals_on_timer(terminals, &ctx, fired[i]);
            }
            free(fired);
        } else if (strcmp(op, "focus") == 0) {
            uint64_t id = num_u64(args, count, 0);
            bool on = num_u64(args, count, 1) != 0;
            has_focused = on;
            focused = id;
            pd_terminals_on_focus(terminals, &ctx, id, on);
        } else if (strcmp(op, "pointer") == 0) {
            const char *phase = count ? args[0] : "";
            pam_desktop_pointer_event pointer;
            memset(&pointer, 0, sizeof pointer);
            pointer.window = 1;
            pointer.phase = strcmp(phase, "down") == 0     ? PAM_DESKTOP_POINTER_DOWN
                            : strcmp(phase, "up") == 0     ? PAM_DESKTOP_POINTER_UP
                            : strcmp(phase, "move") == 0   ? PAM_DESKTOP_POINTER_MOVE
                            : strcmp(phase, "cancel") == 0 ? PAM_DESKTOP_POINTER_CANCEL
                                                           : PAM_DESKTOP_POINTER_LEAVE;
            pointer.position = (pam_desktop_point){(float)num(args, count, 1), (float)num(args, count, 2)};
            uint64_t button = num_u64(args, count, 3);
            pointer.button = button == 1 ? PAM_DESKTOP_POINTER_SECONDARY
                             : button == 2 ? PAM_DESKTOP_POINTER_MIDDLE
                                           : PAM_DESKTOP_POINTER_PRIMARY;
            pointer.click_count = (uint8_t)num_u64(args, count, 4);
            pointer.time_ms = now_ms;
            bool used = pd_terminals_on_pointer(terminals, &ctx, &pointer);
            buf_fmt(&out, "= %d\n", used ? 1 : 0);
        } else if (strcmp(op, "wheel") == 0) {
            bool used = pd_terminals_on_wheel(
                terminals, &ctx, (pam_desktop_point){(float)num(args, count, 0), (float)num(args, count, 1)},
                (pam_desktop_point){(float)num(args, count, 2), (float)num(args, count, 3)});
            buf_fmt(&out, "= %d\n", used ? 1 : 0);
        } else if (strcmp(op, "key") == 0) {
            size_t name_len;
            char *name = text_arg(count ? args[0] : "", &name_len);
            const char *mods = count > 1 ? args[1] : "-";
            pam_desktop_key_event key;
            memset(&key, 0, sizeof key);
            key.window = 1;
            key.pressed = num_u64(args, count, 2) != 0;
            key.key = (pam_desktop_str){name, name_len};
            key.modifiers = (pam_desktop_modifiers){strchr(mods, 's') != NULL, strchr(mods, 'c') != NULL,
                                                    strchr(mods, 'a') != NULL, strchr(mods, 'm') != NULL};
            bool target = !(count > 3 && strcmp(args[3], "-") == 0) && has_focused;
            pd_terminal_key_outcome outcome = pd_terminals_on_key(terminals, &ctx, target, focused, &key);
            switch (outcome.kind) {
            case PD_TERMINAL_KEY_IGNORED: buf_put(&out, "= ignored\n", 10); break;
            case PD_TERMINAL_KEY_HANDLED: buf_put(&out, "= handled\n", 10); break;
            case PD_TERMINAL_KEY_COPY:
                buf_put(&out, "= copy ", 7);
                buf_quoted(&out, (const uint8_t *)outcome.text, outcome.text_len);
                buf_put(&out, "\n", 1);
                break;
            case PD_TERMINAL_KEY_PASTE: buf_fmt(&out, "= paste %s %d\n", outcome.channel, outcome.bracketed ? 1 : 0); break;
            }
            pd_terminal_key_outcome_free(&outcome);
            free(name);
        } else if (strcmp(op, "text") == 0) {
            uint64_t id = num_u64(args, count, 0);
            size_t len;
            char *text = text_arg(after_words(rest, 1), &len);
            pd_terminals_on_text(terminals, &ctx, id, (pam_desktop_str){text, len});
            free(text);
        } else if (strcmp(op, "paste") == 0) {
            const char *name = count ? args[0] : "";
            bool bracketed = num_u64(args, count, 1) != 0;
            size_t len;
            char *text = text_arg(after_words(rest, 2), &len);
            pd_terminal_paste_into(hub, name, (pam_desktop_str){text, len}, bracketed);
            free(text);
        } else if (strcmp(op, "grid") == 0) {
            size_t cols, rows;
            if (pd_terminals_grid(terminals, num_u64(args, count, 0), &cols, &rows))
                buf_fmt(&out, "= grid %zu %zu\n", cols, rows);
            else
                buf_put(&out, "= grid -\n", 9);
        } else {
            buf_put(&out, "? unknown op\n", 13);
        }
        buf_put(&out, measure_buf.data ? measure_buf.data : "", measure_buf.len);
        measure_buf.len = 0;
        pthread_mutex_lock(&log_lock);
        buf_put(&out, log_buf.data ? log_buf.data : "", log_buf.len);
        log_buf.len = 0;
        pthread_mutex_unlock(&log_lock);
        for (size_t i = events_before; i < events.len; i++) {
            buf_fmt(&out, "ev %" PRIu64 " %u x", events.items[i].node, (unsigned)events.items[i].kind);
            for (size_t k = 0; k < events.items[i].payload_len; k++)
                buf_fmt(&out, "%02x", events.items[i].payload[k]);
            buf_put(&out, "\n", 1);
        }
        print_commands(&commands);
        char *names[2048];
        size_t name_count = 0;
        size_t position = 0;
        const pd_scene_node *node;
        while ((node = pd_scene_nodes_next(&scene, &position)) && name_count + 2 <= 2048) {
            pd_timer kinds[2] = {pd_timer_make(PD_TIMER_TERMINAL_FRAME, node->id),
                                 pd_timer_make(PD_TIMER_TERMINAL_RESIZE, node->id)};
            for (int k = 0; k < 2; k++) {
                if (pd_timers_is_pending(&timers, kinds[k])) {
                    char text[64];
                    snprintf(text, sizeof text, "%s(%" PRIu64 ")", timer_name(kinds[k].kind), node->id);
                    names[name_count++] = strdup(text);
                }
            }
        }
        qsort(names, name_count, sizeof names[0], compare_strings);
        buf_put(&out, "timers [", 8);
        for (size_t i = 0; i < name_count; i++) {
            if (i)
                buf_put(&out, " ", 1);
            buf_put(&out, names[i], strlen(names[i]));
            free(names[i]);
        }
        uint64_t next_at;
        if (pd_timers_next_deadline(&timers, &next_at))
            buf_fmt(&out, "] next %" PRIu64 "\n", next_at);
        else
            buf_put(&out, "] next -\n", 9);
        free(words);
        free(copy);
        line = next;
    }
    fwrite(out.data ? out.data : "", 1, out.len, stdout);

    for (size_t i = 0; i < commands.len; i++)
        pd_host_command_free(&commands.items[i]);
    pd_host_commands_free(&commands);
    pd_terminals_free(terminals);
    for (size_t i = 0; i < producer_count; i++) {
        pam_terminal_channel_release(producers[i].channel);
        free(producers[i].name);
    }
    pam_terminal_hub_free(hub);
    pd_out_events_free(&events);
    pd_timers_free(&timers);
    pd_scene_free(&scene);
    for (size_t i = 0; i < owned_len; i++)
        free(owned[i]);
    free(owned);
    free(mutations);
    free(script.data);
    free(out.data);
    free(log_buf.data);
    free(measure_buf.data);
    return 0;
}

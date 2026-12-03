/* Terminals: the C port of `Terminals` (crates/pam-desktop-ui/src/terminal.rs,
 * lines 394-1290): one emulator per Terminal node, bound to a channel of
 * the terminal hub. The emulator is shared with the hub's subscriber
 * callback (the producer's thread) under a mutex, like Rust's
 * Arc<Shared>. */
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "pd_keys.h"
#include "pd_props.h"
#include "pd_terminal.h"
#include "pd_terminals.h"
#include "pd_wiremap.h"

#define FRAME_MS 16u
#define RESIZE_DEBOUNCE_MS 80u
#define PASTE_CHUNK (32u * 1024u)
#define FONT_FEATURES "\"liga\" 0, \"calt\" 0"

/* ---- Rust float helpers ---------------------------------------------------------------- */

static float f32_max(float a, float b) { return isnan(a) ? b : isnan(b) ? a : (a > b ? a : b); }
static float f32_min(float a, float b) { return isnan(a) ? b : isnan(b) ? a : (a < b ? a : b); }
static size_t f32_as_usize(float value) { /* `as usize`: saturating, NaN is 0 */
    if (!(value > 0.0f))
        return 0;
    if (value >= 18446744073709551615.0f)
        return SIZE_MAX;
    return (size_t)value;
}
static int32_t f32_as_i32(float value) {
    if (isnan(value))
        return 0;
    if (value >= 2147483647.0f)
        return INT32_MAX;
    if (value <= -2147483648.0f)
        return INT32_MIN;
    return (int32_t)value;
}
static uint16_t usize_to_u16(size_t value) { return value > UINT16_MAX ? UINT16_MAX : (uint16_t)value; }
static uint16_t f32_clamp_u16(float value) { /* value.clamp(0, 65535) as u16 */
    if (isnan(value))
        return 0;
    if (value < 0.0f)
        value = 0.0f;
    if (value > 65535.0f)
        value = 65535.0f;
    return (uint16_t)value;
}

/* ---- shared state (Rust `Shared`, `Notes`, the listener's window) ----------------------- */

typedef struct notes {
    bool has_title;   /* Some(_) */
    bool title_some;  /* Some(Some(_)): else ResetTitle */
    char *title;
    size_t title_len;
    bool bell;
    bool has_exited;
    bool exit_has_status;
    int64_t exit_status;
} notes;

typedef struct window_info {
    uint16_t lines, cols, cell_width, cell_height;
    pd_vt_rgba colors[3]; /* foreground, background, cursor */
} window_info;

typedef struct shared {
    pthread_mutex_t emulator_lock;
    pd_vt *term;
    pthread_mutex_t notes_lock;
    notes notes;
    pthread_mutex_t window_lock;
    window_info window;
    atomic_bool changed;
    atomic_bool posted;
    pam_terminal_hub *hub;
    char *channel;
    pd_terminals_notify notify;
    void *notify_context;
    uint64_t id;
} shared;

typedef struct instance {
    char *channel; /* never NULL */
    shared *shared;
    pam_terminal_subscription *subscription;
    pd_font_spec font; /* family and features owned */
    float line_height;
    pd_size cell;
    float baseline;
    pd_point inset;
    pd_vt_theme theme;
    size_t scrollback;
    size_t grid_cols, grid_rows;
    size_t reported_cols, reported_rows;
    bool measure;
    bool paint;
    uint64_t last_paint;
    bool focused;
    float wheel;
    bool exited;
} instance;

typedef struct drag {
    uint64_t id;
    pd_vt_point origin;
    bool moved;
} drag;

typedef struct terminals {
    pam_terminal_hub *hub;
    pd_terminals_notify notify;
    void *notify_context;
    pd_idmap nodes; /* instance * */
    bool has_drag;
    drag drag;
    bool dirty;
} terminals;

static void notes_clear(notes *n) {
    free(n->title);
    memset(n, 0, sizeof *n);
}

/* Truncates UTF-8 to `limit` characters (`chars().take(limit)`). */
static size_t utf8_prefix(const char *text, size_t len, size_t limit) {
    size_t chars = 0;
    for (size_t i = 0; i < len; i++) {
        if (((unsigned char)text[i] & 0xC0) != 0x80) {
            if (chars == limit)
                return i;
            chars++;
        }
    }
    return len;
}

static void post(shared *s) {
    if (!atomic_exchange(&s->posted, true) && s->notify)
        s->notify(s->notify_context, s->id);
}

/* `Listener::send_event`, on the thread that advances the emulator. */
static void listener(void *context, const pd_vt_event *event) {
    shared *s = context;
    char reply[128];
    switch (event->kind) {
    case PD_VT_EVENT_PTY_WRITE:
        pam_terminal_hub_write(s->hub, s->channel, event->bytes, event->len);
        break;
    case PD_VT_EVENT_TITLE: {
        size_t len = utf8_prefix((const char *)event->bytes, event->len, 256);
        pthread_mutex_lock(&s->notes_lock);
        free(s->notes.title);
        s->notes.title = malloc(len + 1);
        if (s->notes.title) {
            memcpy(s->notes.title, event->bytes, len);
            s->notes.title[len] = 0;
        }
        s->notes.title_len = s->notes.title ? len : 0;
        s->notes.has_title = true;
        s->notes.title_some = true;
        pthread_mutex_unlock(&s->notes_lock);
        break;
    }
    case PD_VT_EVENT_RESET_TITLE:
        pthread_mutex_lock(&s->notes_lock);
        free(s->notes.title);
        s->notes.title = NULL;
        s->notes.title_len = 0;
        s->notes.has_title = true;
        s->notes.title_some = false;
        pthread_mutex_unlock(&s->notes_lock);
        break;
    case PD_VT_EVENT_BELL:
        pthread_mutex_lock(&s->notes_lock);
        s->notes.bell = true;
        pthread_mutex_unlock(&s->notes_lock);
        break;
    case PD_VT_EVENT_TEXT_AREA_SIZE_REQUEST: {
        pthread_mutex_lock(&s->window_lock);
        window_info w = s->window;
        pthread_mutex_unlock(&s->window_lock);
        size_t n = pd_vt_text_area_reply(w.lines, w.cols, w.cell_width, w.cell_height, reply, sizeof reply);
        pam_terminal_hub_write(s->hub, s->channel, (const uint8_t *)reply, n);
        break;
    }
    case PD_VT_EVENT_COLOR_REQUEST: {
        if (event->index < 256 || event->index > 258)
            break;
        pthread_mutex_lock(&s->window_lock);
        pd_vt_rgba color = s->window.colors[event->index - 256];
        pthread_mutex_unlock(&s->window_lock);
        size_t n = pd_vt_color_reply(event, color.r, color.g, color.b, reply, sizeof reply);
        pam_terminal_hub_write(s->hub, s->channel, (const uint8_t *)reply, n);
        break;
    }
    default: /* OSC 52 clipboard access is not granted to the remote end. */
        break;
    }
}

/* The subscriber callback (bind's closure), on the producer's thread. */
static void subscriber(void *context, const pam_terminal_event *event) {
    shared *s = context;
    if (event->kind == PAM_TERMINAL_OUTPUT) {
        pthread_mutex_lock(&s->emulator_lock);
        pd_vt_advance(s->term, event->bytes, event->length);
        pthread_mutex_unlock(&s->emulator_lock);
        atomic_store(&s->changed, true);
        post(s);
    } else {
        pthread_mutex_lock(&s->notes_lock);
        s->notes.has_exited = true;
        s->notes.exit_has_status = event->has_status;
        s->notes.exit_status = event->status;
        pthread_mutex_unlock(&s->notes_lock);
        post(s);
    }
}

static void shared_free(shared *s) {
    if (!s)
        return;
    pd_vt_free(s->term);
    notes_clear(&s->notes);
    pthread_mutex_destroy(&s->emulator_lock);
    pthread_mutex_destroy(&s->notes_lock);
    pthread_mutex_destroy(&s->window_lock);
    free(s->channel);
    free(s);
}

/* ---- instances --------------------------------------------------------------------------- */

static pd_font_spec font_empty(void) {
    pd_font_spec font = pd_font_spec_default(); /* FontSpec::default() */
    return font;
}

static instance *instance_new(void) {
    instance *in = pd_xcalloc(1, sizeof *in);
    in->channel = pd_xstrndup("", 0);
    in->font = font_empty();
    pd_vt_theme_default(&in->theme);
    in->scrollback = PD_VT_DEFAULT_SCROLLBACK;
    in->measure = true;
    in->paint = true;
    return in;
}

/* Drops the subscription first (it waits for a running callback), then the
 * emulator. */
static void instance_unbind(instance *in) {
    if (in->subscription) {
        pam_terminal_subscription_free(in->subscription);
        in->subscription = NULL;
    }
    shared_free(in->shared);
    in->shared = NULL;
}

static void instance_free(instance *in) {
    if (!in)
        return;
    instance_unbind(in);
    free(in->channel);
    pd_string_free(&in->font.family);
    pd_string_free(&in->font.features);
    free(in);
}

static instance *instance_get(const terminals *t, uint64_t id) {
    instance **slot = pd_idmap_get(&t->nodes, id);
    return slot ? *slot : NULL;
}

static window_info make_window_info(const instance *in) {
    window_info w;
    w.lines = usize_to_u16(in->grid_rows);
    w.cols = usize_to_u16(in->grid_cols);
    w.cell_width = f32_clamp_u16(in->cell.width);
    w.cell_height = f32_clamp_u16(in->cell.height);
    w.colors[0] = in->theme.foreground;
    w.colors[1] = in->theme.background;
    w.colors[2] = in->theme.cursor;
    return w;
}

/* ---- the controller ------------------------------------------------------------------------ */

pd_controller *pd_terminals_create(pam_terminal_hub *hub, pd_terminals_notify notify, void *notify_context) {
    terminals *t = pd_xcalloc(1, sizeof *t);
    t->hub = hub;
    t->notify = notify;
    t->notify_context = notify_context;
    pd_idmap_init(&t->nodes, sizeof(instance *));
    return (pd_controller *)t;
}

void pd_terminals_free(pd_controller *self) {
    terminals *t = (terminals *)self;
    if (!t)
        return;
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&t->nodes, &position, &key, &value))
        instance_free(*(instance **)value);
    pd_idmap_free(&t->nodes);
    free(t);
}

bool pd_terminals_contains(const pd_controller *self, uint64_t id) {
    return pd_idmap_contains(&((const terminals *)self)->nodes, id);
}

bool pd_terminals_grid(const pd_controller *self, uint64_t id, size_t *cols, size_t *rows) {
    const instance *in = instance_get((const terminals *)self, id);
    if (!in)
        return false;
    *cols = in->grid_cols;
    *rows = in->grid_rows;
    return true;
}

void pd_terminals_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    (void)ctx;
    terminals *t = (terminals *)self;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (change->node_kind == PD_KIND_TERMINAL) {
            instance *fresh = instance_new(), *previous = NULL;
            if (pd_idmap_insert(&t->nodes, change->id, &fresh, &previous))
                instance_free(previous);
            t->dirty = true;
        }
        break;
    case PD_CHANGE_REMOVED:
        if (change->node_kind == PD_KIND_TERMINAL) {
            instance *removed = NULL;
            if (pd_idmap_remove(&t->nodes, change->id, &removed))
                instance_free(removed);
            if (t->has_drag && t->drag.id == change->id)
                t->has_drag = false;
        }
        break;
    case PD_CHANGE_UPDATED: {
        instance *in = instance_get(t, change->id);
        if (in && change->key != PD_KEY_ON_TERMINAL_RESIZE && change->key != PD_KEY_ON_TERMINAL_TITLE &&
            change->key != PD_KEY_ON_TERMINAL_EXIT && change->key != PD_KEY_ON_TERMINAL_BELL) {
            in->measure = true;
            t->dirty = true;
        }
        break;
    }
    case PD_CHANGE_FRAME: {
        instance *in = instance_get(t, change->id);
        if (in) {
            in->measure = true;
            t->dirty = true;
        }
        break;
    }
    default: break;
    }
}

static void emit_payload(pd_ctx *ctx, uint64_t id, uint16_t marker, uint16_t kind, pd_wiremap *map) {
    size_t len = 0;
    uint8_t *payload = pd_wiremap_encode(map, &len);
    pd_ctx_emit_if(ctx, id, marker, kind, payload, len);
    free(payload);
    pd_wiremap_free(map);
}

static void schedule_paint(pd_ctx *ctx, uint64_t id, instance *in) {
    uint64_t due = in->last_paint + FRAME_MS;
    pd_timer timer = pd_timer_make(PD_TIMER_TERMINAL_FRAME, id);
    if (ctx->now_ms >= due)
        in->paint = true;
    else if (!pd_timers_is_pending(ctx->timers, timer))
        pd_timers_schedule(ctx->timers, timer, due);
}

void pd_terminals_on_output(pd_controller *self, pd_ctx *ctx, uint64_t id) {
    terminals *t = (terminals *)self;
    instance *in = instance_get(t, id);
    if (!in || !in->shared)
        return;
    shared *s = in->shared;
    atomic_store(&s->posted, false);
    pthread_mutex_lock(&s->notes_lock);
    notes taken = s->notes;
    memset(&s->notes, 0, sizeof s->notes);
    pthread_mutex_unlock(&s->notes_lock);
    if (taken.has_title) {
        pd_wiremap map = {0};
        pd_wiremap_insert_text(&map, "title",
                               taken.title_some ? pd_str_make(taken.title ? taken.title : "", taken.title_len)
                                                : pd_str_make("", 0));
        emit_payload(ctx, id, PD_KEY_ON_TERMINAL_TITLE, PD_EVENT_TERMINAL_TITLE, &map);
    }
    if (taken.bell) {
        pd_wiremap map = {0};
        emit_payload(ctx, id, PD_KEY_ON_TERMINAL_BELL, PD_EVENT_TERMINAL_BELL, &map);
    }
    if (taken.has_exited && !in->exited) {
        in->exited = true;
        if (in->subscription) {
            pam_terminal_subscription_free(in->subscription);
            in->subscription = NULL;
        }
        pd_wiremap map = {0};
        pd_wiremap_insert_integer(&map, "exitCode", taken.exit_has_status ? taken.exit_status : -1);
        emit_payload(ctx, id, PD_KEY_ON_TERMINAL_EXIT, PD_EVENT_TERMINAL_EXIT, &map);
    }
    notes_clear(&taken);
    if (atomic_exchange(&in->shared->changed, false)) {
        schedule_paint(ctx, id, in);
        t->dirty = true;
    }
}

static void report_size(pd_ctx *ctx, pam_terminal_hub *hub, uint64_t id, instance *in) {
    if ((in->reported_cols == in->grid_cols && in->reported_rows == in->grid_rows) || !in->channel[0])
        return;
    in->reported_cols = in->grid_cols;
    in->reported_rows = in->grid_rows;
    pam_terminal_hub_resize(hub, in->channel, usize_to_u16(in->grid_cols), usize_to_u16(in->grid_rows));
    pd_wiremap map = {0};
    pd_wiremap_insert_integer(&map, "cols", (int64_t)in->grid_cols);
    pd_wiremap_insert_integer(&map, "rows", (int64_t)in->grid_rows);
    emit_payload(ctx, id, PD_KEY_ON_TERMINAL_RESIZE, PD_EVENT_TERMINAL_RESIZE, &map);
}

void pd_terminals_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer) {
    terminals *t = (terminals *)self;
    if (timer.kind == PD_TIMER_TERMINAL_FRAME) {
        instance *in = instance_get(t, timer.node);
        if (in) {
            in->paint = true;
            t->dirty = true;
        }
    } else if (timer.kind == PD_TIMER_TERMINAL_RESIZE) {
        instance *in = instance_get(t, timer.node);
        if (in)
            report_size(ctx, t->hub, timer.node, in);
    }
}

void pd_terminals_on_focus(pd_controller *self, pd_ctx *ctx, uint64_t id, bool focused) {
    (void)ctx;
    terminals *t = (terminals *)self;
    instance *in = instance_get(t, id);
    if (in && in->focused != focused) {
        in->focused = focused;
        in->paint = true;
        if (in->shared) {
            pthread_mutex_lock(&in->shared->emulator_lock);
            pd_vt_set_focused(in->shared->term, focused);
            pthread_mutex_unlock(&in->shared->emulator_lock);
        }
        t->dirty = true;
    }
}

/* measure_cell: the advance of `M` and the line height, snapped to device
 * pixels; and the baseline in the cell. */
static void measure_cell(const pd_font_spec *font, float line_height, float scale, pd_measure *measure,
                         pd_size *cell, float *baseline) {
    enum { SAMPLE = 64 };
    pd_text_block block;
    pd_text_block_init(&block);
    pd_text_run *run = pd_xcalloc(1, sizeof *run);
    char sample[SAMPLE];
    memset(sample, 'M', SAMPLE);
    pd_string_push(&run->text, sample, SAMPLE);
    run->font.family = (pd_string){0};
    pd_string_push_str(&run->font.family, pd_string_view(&font->family));
    run->font.size = font->size;
    run->font.weight = font->weight;
    run->font.italic = font->italic;
    pd_string_push_str(&run->font.features, pd_string_view(&font->features));
    block.runs = run;
    block.run_count = 1;
    pd_text_metrics metrics = {0, 0, 0, 0};
    if (measure && measure->measure)
        measure->measure(measure->context, &block, FLT_MAX, &metrics);
    pd_text_block_free(&block);
    float width = metrics.width > 0.0f ? metrics.width / (float)SAMPLE : font->size * 0.6f;
    float natural = metrics.height > 0.0f ? metrics.height / (float)(metrics.line_count > 1 ? metrics.line_count : 1)
                                          : font->size * 1.25f;
    float height;
    if (line_height <= 0.0f)
        height = natural;
    else if (line_height <= 4.0f)
        height = natural * line_height;
    else
        height = line_height;
    height = f32_max(roundf(height * scale) / scale, 1.0f);
    float first = metrics.first_baseline > 0.0f ? metrics.first_baseline : font->size;
    *baseline = first + (height - natural) / 2.0f;
    cell->width = width;
    cell->height = height;
}

static bool font_eq(const pd_font_spec *a, const pd_font_spec *b) { return pd_font_spec_eq(a, b); }

static bool theme_eq(const pd_vt_theme *a, const pd_vt_theme *b) {
    if (pd_vt_rgba_to_argb(a->background) != pd_vt_rgba_to_argb(b->background) ||
        pd_vt_rgba_to_argb(a->foreground) != pd_vt_rgba_to_argb(b->foreground) ||
        pd_vt_rgba_to_argb(a->cursor) != pd_vt_rgba_to_argb(b->cursor) ||
        pd_vt_rgba_to_argb(a->selection) != pd_vt_rgba_to_argb(b->selection))
        return false;
    for (int i = 0; i < 16; i++)
        if (pd_vt_rgba_to_argb(a->palette[i]) != pd_vt_rgba_to_argb(b->palette[i]))
            return false;
    return true;
}

static pd_vt_rgba rgba_of(pd_color color) { return (pd_vt_rgba){color.r, color.g, color.b, color.a}; }

/* bind: creates the emulator and subscribes it to the hub. */
static void bind(terminals *t, uint64_t id, instance *in) {
    shared *s = pd_xcalloc(1, sizeof *s);
    pthread_mutex_init(&s->emulator_lock, NULL);
    pthread_mutex_init(&s->notes_lock, NULL);
    pthread_mutex_init(&s->window_lock, NULL);
    s->window = make_window_info(in);
    s->hub = t->hub;
    s->channel = pd_xstrndup(in->channel, strlen(in->channel));
    s->notify = t->notify;
    s->notify_context = t->notify_context;
    s->id = id;
    atomic_init(&s->changed, true);
    atomic_init(&s->posted, false);
    s->term = pd_vt_new(in->grid_cols, in->grid_rows,
                        in->scrollback < PD_VT_MAX_SCROLLBACK ? in->scrollback : PD_VT_MAX_SCROLLBACK, listener, s);
    if (!s->term) {
        shared_free(s);
        return;
    }
    pd_vt_set_focused(s->term, in->focused);
    /* The backlog is fed under the emulator lock, so output that arrives
     * meanwhile waits for it and keeps its order. */
    pthread_mutex_lock(&s->emulator_lock);
    pam_terminal_subscription *subscription = NULL;
    if (pam_terminal_hub_subscribe(t->hub, in->channel, subscriber, s, &subscription) == PAM_TERMINAL_SUBSCRIBED) {
        size_t len = 0;
        const uint8_t *backlog = pam_terminal_subscription_backlog(subscription, &len);
        if (len)
            pd_vt_advance(s->term, backlog, len);
        pam_terminal_subscription_drop_backlog(subscription);
        in->subscription = subscription;
    } else {
        /* Unknown channel (closed, or not open yet): an empty screen. */
        in->exited = true;
    }
    pthread_mutex_unlock(&s->emulator_lock);
    in->shared = s;
}

/* configure: reads the properties and the grid size from the frame. */
static void configure(terminals *t, pd_ctx *ctx, uint64_t id, pd_measure *measure) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node)
        return;
    pd_props props = pd_scene_node_props(node);
    pd_rect frame = node->frame;
    pd_insets padding = pd_props_padding(props);
    float scale = f32_max(ctx->scene->environment.scale, 1.0f);
    pd_str family;
    if (!pd_props_text(props, PD_KEY_FONT_FAMILY, &family) || family.len == 0)
        family = pd_str_c(PD_VT_DEFAULT_FONT_FAMILY);
    float size;
    if (!pd_props_number(props, PD_KEY_FONT_SIZE, &size) || !isfinite(size) || !(size >= 4.0f))
        size = PD_VT_DEFAULT_FONT_SIZE;
    size = f32_min(size, 96.0f);
    float line_height;
    if (!pd_props_number(props, PD_KEY_LINE_HEIGHT, &line_height) || !isfinite(line_height) || !(line_height > 0.0f))
        line_height = 0.0f;
    pd_str channel = pd_props_text_or_empty(props, PD_KEY_TERMINAL_CHANNEL);
    int64_t scrollback_value = pd_props_integer_or(props, PD_KEY_TERMINAL_SCROLLBACK, PD_VT_DEFAULT_SCROLLBACK);
    if (scrollback_value < 0)
        scrollback_value = 0;
    if (scrollback_value > (int64_t)PD_VT_MAX_SCROLLBACK)
        scrollback_value = PD_VT_MAX_SCROLLBACK;
    size_t scrollback = (size_t)scrollback_value;
    pd_vt_theme theme;
    pd_vt_theme_default(&theme);
    pd_color color;
    if (pd_props_color(props, PD_KEY_BACKGROUND_COLOR, &color))
        theme.background = rgba_of(color);
    if (pd_props_color(props, PD_KEY_TEXT_COLOR, &color))
        theme.foreground = rgba_of(color);
    if (pd_props_color(props, PD_KEY_TERMINAL_CURSOR_COLOR, &color))
        theme.cursor = rgba_of(color);
    if (pd_props_color(props, PD_KEY_TERMINAL_SELECTION_COLOR, &color))
        theme.selection = rgba_of(color);
    pd_str palette;
    if (pd_props_text(props, PD_KEY_TERMINAL_PALETTE, &palette))
        pd_vt_parse_palette(palette.ptr ? palette.ptr : "", palette.len, theme.palette);
    pd_font_spec font = {0};
    pd_string_push_str(&font.family, family);
    font.size = size;
    font.weight = 400;
    font.italic = false;
    pd_string_push(&font.features, FONT_FEATURES, strlen(FONT_FEATURES));

    instance *in = instance_get(t, id);
    if (!in) {
        pd_string_free(&font.family);
        pd_string_free(&font.features);
        return;
    }
    if (!font_eq(&font, &in->font) || line_height != in->line_height || in->cell.width <= 0.0f) {
        pd_size cell;
        float baseline;
        measure_cell(&font, line_height, scale, measure, &cell, &baseline);
        pd_string_free(&in->font.family);
        pd_string_free(&in->font.features);
        in->font = font;
        in->line_height = line_height;
        in->cell = cell;
        in->baseline = baseline;
    } else {
        pd_string_free(&font.family);
        pd_string_free(&font.features);
    }
    if (!theme_eq(&theme, &in->theme))
        in->theme = theme;
    in->inset = (pd_point){padding.left, padding.top};
    float inner_width = f32_max(frame.width - padding.left - padding.right, 0.0f);
    float inner_height = f32_max(frame.height - padding.top - padding.bottom, 0.0f);
    size_t cols, rows;
    pd_vt_grid_size(inner_width, inner_height, in->cell.width, in->cell.height, &cols, &rows);
    bool same_channel = channel.len == strlen(in->channel) && memcmp(channel.ptr ? channel.ptr : "", in->channel, channel.len) == 0;
    if (!same_channel || !in->shared) {
        instance_unbind(in);
        in->exited = false;
        in->reported_cols = in->reported_rows = 0;
        free(in->channel);
        in->channel = pd_xstrndup(channel.ptr ? channel.ptr : "", channel.len);
        in->scrollback = scrollback;
        in->grid_cols = cols;
        in->grid_rows = rows;
        if (in->channel[0])
            bind(t, id, in);
        report_size(ctx, t->hub, id, in);
    } else {
        if (scrollback != in->scrollback) {
            in->scrollback = scrollback;
            pthread_mutex_lock(&in->shared->emulator_lock);
            pd_vt_set_scrolling_history(in->shared->term, scrollback);
            pthread_mutex_unlock(&in->shared->emulator_lock);
        }
        if (cols != in->grid_cols || rows != in->grid_rows) {
            in->grid_cols = cols;
            in->grid_rows = rows;
            pthread_mutex_lock(&in->shared->emulator_lock);
            pd_vt_resize(in->shared->term, cols, rows);
            pthread_mutex_unlock(&in->shared->emulator_lock);
            pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_TERMINAL_RESIZE, id),
                               ctx->now_ms + RESIZE_DEBOUNCE_MS);
        }
    }
    if (in->shared) {
        pthread_mutex_lock(&in->shared->window_lock);
        in->shared->window = make_window_info(in);
        pthread_mutex_unlock(&in->shared->window_lock);
    }
    in->paint = true;
}

/* ---- painting ------------------------------------------------------------------------------ */

static pam_desktop_color abi_color(pd_vt_rgba color) {
    pam_desktop_color out = {color.r, color.g, color.b, color.a};
    return out;
}

static void drawing_free(void *payload) {
    pd_terminal_drawing *drawing = payload;
    if (!drawing)
        return;
    for (size_t i = 0; i < drawing->len; i++) {
        pam_desktop_draw_command *c = &drawing->items[i];
        if (c->kind == PAM_DESKTOP_DRAW_TEXT) {
            free((void *)c->u.text.text.ptr);
            free((void *)c->u.text.font.family.ptr);
            free((void *)c->u.text.font.features.ptr);
        }
    }
    free(drawing->items);
    free(drawing);
}

static void drawing_apply(pam_desktop_backend *backend, const pd_host_command *command) {
    const pd_terminal_drawing *drawing = command->payload;
    backend->vtable->set_drawing(backend->self, command->id, drawing->items, drawing->len);
}

static pam_desktop_str owned_str(const char *text, size_t len) {
    pam_desktop_str out = {pd_xstrndup(text ? text : "", len), len};
    return out;
}

/* paint: the background, then the grid (`paint_grid`). */
static void paint(pd_ctx *ctx, uint64_t id, const instance *in) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    pd_vt_draws draws = {0};
    if (node) {
        pd_vt_draws_rect(&draws, 0.0f, 0.0f, node->frame.width, node->frame.height, in->theme.background);
        if (in->shared) {
            char *family = pd_xstrndup(in->font.family.ptr ? in->font.family.ptr : "", in->font.family.len);
            char *features = pd_xstrndup(in->font.features.ptr ? in->font.features.ptr : "", in->font.features.len);
            pd_vt_look look;
            look.origin_x = in->inset.x;
            look.origin_y = in->inset.y;
            look.theme = &in->theme;
            look.font = (pd_vt_font){family, in->font.size, in->font.weight, in->font.italic, features};
            look.cell_width = in->cell.width;
            look.cell_height = in->cell.height;
            look.baseline = in->baseline;
            look.focused = in->focused;
            pthread_mutex_lock(&in->shared->emulator_lock);
            pd_vt_paint_grid(in->shared->term, &look, &draws);
            pthread_mutex_unlock(&in->shared->emulator_lock);
            free(family);
            free(features);
        }
    }
    pd_terminal_drawing *drawing = pd_xcalloc(1, sizeof *drawing);
    drawing->items = pd_xcalloc(draws.len ? draws.len : 1, sizeof *drawing->items);
    drawing->len = draws.len;
    for (size_t i = 0; i < draws.len; i++) {
        const pd_vt_draw *d = &draws.items[i];
        pam_desktop_draw_command *c = &drawing->items[i];
        if (d->kind == PD_VT_DRAW_RECT) {
            c->kind = PAM_DESKTOP_DRAW_RECT;
            c->u.rect.rect = (pam_desktop_rect){d->x, d->y, d->width, d->height};
            c->u.rect.radius = d->radius;
            c->u.rect.color = abi_color(d->color);
        } else {
            c->kind = PAM_DESKTOP_DRAW_TEXT;
            c->u.text.text = owned_str(d->text, d->text_len);
            c->u.text.baseline = (pam_desktop_point){d->baseline_x, d->baseline_y};
            c->u.text.font.family = owned_str(in->font.family.ptr, in->font.family.len);
            c->u.text.font.size = in->font.size;
            c->u.text.font.weight = d->weight;
            c->u.text.font.italic = d->italic;
            c->u.text.font.features = owned_str(in->font.features.ptr, in->font.features.len);
            c->u.text.color = abi_color(d->color);
            c->u.text.align = PAM_DESKTOP_TEXT_ALIGN_START;
        }
    }
    pd_vt_draws_free(&draws);
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_SET_DRAWING;
    command.has_id = true;
    command.id = id;
    command.payload = drawing;
    command.apply = drawing_apply;
    command.free_payload = drawing_free;
    pd_host_commands_push(ctx->commands, &command);
}

void pd_terminals_evaluate(pd_controller *self, pd_ctx *ctx, pd_measure *measure) {
    terminals *t = (terminals *)self;
    if (!t->dirty)
        return;
    t->dirty = false;
    size_t count = pd_idmap_len(&t->nodes), n = 0;
    uint64_t *ids = pd_xmalloc((count ? count : 1) * sizeof *ids);
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&t->nodes, &position, &key, &value) && n < count)
        ids[n++] = key;
    for (size_t i = 0; i < n; i++) {
        uint64_t id = ids[i];
        instance *in = instance_get(t, id);
        if (!in)
            continue;
        if (in->measure) {
            in->measure = false;
            configure(t, ctx, id, measure);
        }
        in = instance_get(t, id);
        if (!in)
            continue;
        if (in->paint) {
            if (!pd_scene_is_effectively_visible(ctx->scene, id)) {
                t->dirty = true; /* painted when it shows again */
                continue;
            }
            in->paint = false;
            in->last_paint = ctx->now_ms;
            paint(ctx, id, in);
        }
    }
    free(ids);
}

/* ---- pointer, wheel, text, keys ------------------------------------------------------------ */

static bool hit(const terminals *t, pd_ctx *ctx, pd_point position, uint64_t *out) {
    uint64_t current;
    if (!pd_scene_hit_test(ctx->scene, position, &current))
        return false;
    for (int i = 0; i < 512; i++) {
        if (pd_idmap_contains(&t->nodes, current)) {
            *out = current;
            return true;
        }
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, current);
        if (!node)
            return false;
        uint64_t parent = node->parent;
        if (parent == 0 || parent == current)
            return false;
        current = parent;
    }
    return false;
}

static bool instance_enabled(pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    return node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true);
}

static pd_vt_point grid_point(pd_ctx *ctx, uint64_t id, const instance *in, const pd_vt *term, pd_point position,
                              pd_vt_side *side) {
    pd_point origin = pd_scene_window_origin(ctx->scene, id);
    float x = f32_max(position.x - origin.x - in->inset.x, 0.0f);
    float y = f32_max(position.y - origin.y - in->inset.y, 0.0f);
    size_t cols = pd_vt_columns(term), rows = pd_vt_screen_lines(term);
    if (cols < 1)
        cols = 1;
    if (rows < 1)
        rows = 1;
    float cell_width = f32_max(in->cell.width, 1.0f), cell_height = f32_max(in->cell.height, 1.0f);
    size_t column = f32_as_usize(x / cell_width);
    if (column > cols - 1)
        column = cols - 1;
    size_t row = f32_as_usize(y / cell_height);
    if (row > rows - 1)
        row = rows - 1;
    float within = x / cell_width - (float)column;
    *side = within < 0.5f ? PD_VT_LEFT : PD_VT_RIGHT;
    pd_vt_point point = {(int32_t)row - (int32_t)pd_vt_display_offset(term), (uint32_t)column};
    return point;
}

static void push_focus(pd_ctx *ctx, uint64_t id) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_FOCUS;
    command.has_id = true;
    command.id = id;
    pd_host_commands_push(ctx->commands, &command);
}

bool pd_terminals_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    terminals *t = (terminals *)self;
    pd_point position = {pointer->position.x, pointer->position.y};
    if (t->has_drag) {
        drag current = t->drag;
        instance *in = instance_get(t, current.id);
        if (!in) {
            t->has_drag = false;
            return false;
        }
        if (!in->shared) {
            t->has_drag = false;
            return true;
        }
        switch (pointer->phase) {
        case PAM_DESKTOP_POINTER_MOVE: {
            pthread_mutex_lock(&in->shared->emulator_lock);
            pd_vt_side side;
            pd_vt_point point = grid_point(ctx, current.id, in, in->shared->term, position, &side);
            const pd_vt_selection *selection = pd_vt_get_selection(in->shared->term);
            if (selection) {
                pd_vt_selection updated = *selection;
                pd_vt_selection_update(&updated, point, side);
                pd_vt_set_selection(in->shared->term, &updated);
            }
            if (point.line != current.origin.line || point.column != current.origin.column)
                t->drag.moved = true;
            pthread_mutex_unlock(&in->shared->emulator_lock);
            in->paint = true;
            t->dirty = true;
            break;
        }
        case PAM_DESKTOP_POINTER_UP:
        case PAM_DESKTOP_POINTER_CANCEL: {
            t->has_drag = false;
            pthread_mutex_lock(&in->shared->emulator_lock);
            const pd_vt_selection *selection = pd_vt_get_selection(in->shared->term);
            if (!current.moved && selection && selection->ty == PD_VT_SELECTION_SIMPLE)
                pd_vt_set_selection(in->shared->term, NULL);
            pthread_mutex_unlock(&in->shared->emulator_lock);
            in->paint = true;
            t->dirty = true;
            break;
        }
        default: break;
        }
        return true;
    }
    if (pointer->phase != PAM_DESKTOP_POINTER_DOWN)
        return false;
    uint64_t id;
    if (!hit(t, ctx, position, &id))
        return false;
    if (!instance_enabled(ctx, id))
        return false;
    push_focus(ctx, id);
    if (pointer->button != PAM_DESKTOP_POINTER_PRIMARY)
        return true;
    instance *in = instance_get(t, id);
    if (!in)
        return false;
    if (!in->shared)
        return true;
    pthread_mutex_lock(&in->shared->emulator_lock);
    pd_vt_side side;
    pd_vt_point point = grid_point(ctx, id, in, in->shared->term, position, &side);
    pd_vt_selection_type kind = pointer->click_count <= 1   ? PD_VT_SELECTION_SIMPLE
                                : pointer->click_count == 2 ? PD_VT_SELECTION_SEMANTIC
                                                            : PD_VT_SELECTION_LINES;
    pd_vt_selection selection = pd_vt_selection_new(kind, point, side);
    pd_vt_set_selection(in->shared->term, &selection);
    pthread_mutex_unlock(&in->shared->emulator_lock);
    t->has_drag = true;
    t->drag = (drag){id, point, kind != PD_VT_SELECTION_SIMPLE};
    in->paint = true;
    t->dirty = true;
    return true;
}

bool pd_terminals_on_wheel(pd_controller *self, pd_ctx *ctx, pam_desktop_point position, pam_desktop_point delta) {
    terminals *t = (terminals *)self;
    uint64_t id;
    if (!hit(t, ctx, (pd_point){position.x, position.y}, &id))
        return false;
    instance *in = instance_get(t, id);
    if (!in)
        return false;
    if (!in->shared)
        return true;
    float cell = f32_max(in->cell.height, 1.0f);
    in->wheel += delta.y / cell;
    int32_t lines = f32_as_i32(truncf(in->wheel));
    if (lines == 0)
        return true;
    in->wheel -= (float)lines;
    pthread_mutex_lock(&in->shared->emulator_lock);
    uint32_t mode = pd_vt_mode(in->shared->term);
    if ((mode & PD_VT_MODE_ALT_SCREEN) && (mode & PD_VT_MODE_ALTERNATE_SCROLL)) {
        pthread_mutex_unlock(&in->shared->emulator_lock);
        const char *key = lines > 0 ? "ArrowDown" : "ArrowUp";
        bool application = (mode & PD_VT_MODE_APP_CURSOR) != 0;
        uint8_t bytes[32];
        size_t len = 0;
        pd_vt_modifiers none = {false, false, false, false};
        if (pd_vt_encode_key(key, strlen(key), none, application, bytes, &len)) {
            uint32_t count = lines < 0 ? (uint32_t)0 - (uint32_t)lines : (uint32_t)lines;
            if (count > 64)
                count = 64;
            uint8_t *repeated = pd_xmalloc(len * count + 1);
            for (uint32_t i = 0; i < count; i++)
                memcpy(repeated + i * len, bytes, len);
            pam_terminal_hub_write(t->hub, in->channel, repeated, len * count);
            free(repeated);
        }
        return true;
    }
    /* Positive y scrolls the content up: towards the bottom. */
    pd_vt_scroll_display(in->shared->term, PD_VT_SCROLL_DELTA, (int32_t)(0u - (uint32_t)lines) /* -lines, wrapping */);
    pthread_mutex_unlock(&in->shared->emulator_lock);
    in->paint = true;
    t->dirty = true;
    return true;
}

void pd_terminals_on_text(pd_controller *self, pd_ctx *ctx, uint64_t id, pam_desktop_str text) {
    (void)ctx;
    terminals *t = (terminals *)self;
    if (text.len == 0 || text.len > 4096)
        return;
    instance *in = instance_get(t, id);
    if (!in || !in->shared)
        return;
    bool repaint = false;
    pthread_mutex_lock(&in->shared->emulator_lock);
    if (pd_vt_display_offset(in->shared->term) != 0) {
        pd_vt_scroll_display(in->shared->term, PD_VT_SCROLL_BOTTOM, 0);
        repaint = true;
    }
    if (pd_vt_get_selection(in->shared->term)) {
        pd_vt_set_selection(in->shared->term, NULL);
        repaint = true;
    }
    pthread_mutex_unlock(&in->shared->emulator_lock);
    pam_terminal_hub_write(t->hub, in->channel, (const uint8_t *)text.ptr, text.len);
    if (repaint) {
        in->paint = true;
        t->dirty = true;
    }
}

static bool eq_ignore_ascii_case(pam_desktop_str key, const char *expected) {
    size_t n = strlen(expected);
    if (key.len != n)
        return false;
    for (size_t i = 0; i < n; i++) {
        char a = key.ptr[i], b = expected[i];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return false;
    }
    return true;
}

static bool key_is(pam_desktop_str key, const char *expected) {
    return key.len == strlen(expected) && memcmp(key.ptr, expected, key.len) == 0;
}

pd_terminal_key_outcome pd_terminals_on_key(pd_controller *self, pd_ctx *ctx, bool has_focused, uint64_t focused,
                                            const pam_desktop_key_event *key) {
    (void)ctx;
    terminals *t = (terminals *)self;
    pd_terminal_key_outcome outcome;
    memset(&outcome, 0, sizeof outcome);
    outcome.kind = PD_TERMINAL_KEY_IGNORED;
    if (!has_focused || !pd_idmap_contains(&t->nodes, focused))
        return outcome;
    outcome.kind = PD_TERMINAL_KEY_HANDLED;
    if (!key->pressed)
        return outcome;
    instance *in = instance_get(t, focused);
    if (!in) {
        outcome.kind = PD_TERMINAL_KEY_IGNORED;
        return outcome;
    }
    if (!in->shared)
        return outcome;
    pam_desktop_str name = key->key;
    if (!name.ptr)
        name.ptr = "";
    pam_desktop_modifiers m = key->modifiers;
#if defined(__APPLE__)
    bool shortcut = m.meta && !m.control && !m.alt;
#else
    bool shortcut = m.control && m.shift && !m.alt && !m.meta;
#endif
    pd_vt *term = in->shared->term;
    pthread_mutex_lock(&in->shared->emulator_lock);
    if (shortcut && eq_ignore_ascii_case(name, "c")) {
        size_t len = 0;
        char *text = pd_vt_selection_to_string(term, &len);
        pthread_mutex_unlock(&in->shared->emulator_lock);
        if (text && len) {
            outcome.kind = PD_TERMINAL_KEY_COPY;
            outcome.text = text;
            outcome.text_len = len;
        } else {
            free(text);
        }
        return outcome;
    }
    if (shortcut && eq_ignore_ascii_case(name, "v")) {
        bool bracketed = (pd_vt_mode(term) & PD_VT_MODE_BRACKETED_PASTE) != 0;
        pthread_mutex_unlock(&in->shared->emulator_lock);
        outcome.kind = PD_TERMINAL_KEY_PASTE;
        outcome.channel = pd_xstrndup(in->channel, strlen(in->channel));
        outcome.bracketed = bracketed;
        return outcome;
    }
    if (m.shift && !m.control && (key_is(name, "PageUp") || key_is(name, "PageDown"))) {
        pd_vt_scroll_display(term, key_is(name, "PageUp") ? PD_VT_SCROLL_PAGE_UP : PD_VT_SCROLL_PAGE_DOWN, 0);
        pthread_mutex_unlock(&in->shared->emulator_lock);
        in->paint = true;
        t->dirty = true;
        return outcome;
    }
    bool application = (pd_vt_mode(term) & PD_VT_MODE_APP_CURSOR) != 0;
    uint8_t bytes[32];
    size_t len = 0;
    pd_vt_modifiers modifiers = {m.shift, m.control, m.alt, m.meta};
    if (!pd_vt_encode_key(name.ptr, name.len, modifiers, application, bytes, &len)) {
        pthread_mutex_unlock(&in->shared->emulator_lock);
        if (m.meta)
            outcome.kind = PD_TERMINAL_KEY_IGNORED;
        return outcome;
    }
    /* Typing returns to the bottom and drops the selection. */
    bool repaint = false;
    if (pd_vt_display_offset(term) != 0) {
        pd_vt_scroll_display(term, PD_VT_SCROLL_BOTTOM, 0);
        repaint = true;
    }
    if (pd_vt_get_selection(term)) {
        pd_vt_set_selection(term, NULL);
        repaint = true;
    }
    pthread_mutex_unlock(&in->shared->emulator_lock);
    pam_terminal_hub_write(t->hub, in->channel, bytes, len);
    if (repaint) {
        in->paint = true;
        t->dirty = true;
    }
    return outcome;
}

void pd_terminal_key_outcome_free(pd_terminal_key_outcome *outcome) {
    free(outcome->text);
    free(outcome->channel);
    outcome->text = outcome->channel = NULL;
}

void pd_terminal_paste_into(pam_terminal_hub *hub, const char *channel, pam_desktop_str text, bool bracketed) {
    size_t len = 0;
    uint8_t *bytes = pd_vt_paste_bytes(text.ptr ? text.ptr : "", text.len, bracketed, &len);
    for (size_t at = 0; at < len; at += PASTE_CHUNK) {
        size_t n = len - at < PASTE_CHUNK ? len - at : PASTE_CHUNK;
        if (!pam_terminal_hub_write(hub, channel, bytes + at, n))
            break;
    }
    free(bytes);
}

void pd_terminal_paste(const char *channel, pam_desktop_str text, bool bracketed) {
    pd_terminal_paste_into(pam_terminal_hub_shared(), channel, text, bracketed);
}

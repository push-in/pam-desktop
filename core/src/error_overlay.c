/* What the user sees when PHP reports an error (error_overlay.rs).
 *
 * In development a non-fatal error shows a toast at the bottom of the window
 * and a fatal one a full panel with the message, the source around the
 * failing line and the call stack. In production nothing technical is shown:
 * a fatal error reloads the application a few times and then offers a "try
 * again" screen. The overlay is host chrome drawn with synthetic nodes, so
 * it works even when PHP never produced a frame. */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_chrome_controllers.h"
#include "pd_i18n.h"
#include "pd_json.h"
#include "pd_keys.h"

#define MAX_QUEUE 50
#define MAX_MESSAGE_CHARS 12000
#define MAX_FRAMES 128
/* Automatic reloads of a production application before the fallback. */
#define RECOVERY_ATTEMPTS 3
#define HEADER_HEIGHT 52.0f
#define FOOTER_HEIGHT 64.0f
#define MARGIN 20.0f

typedef struct stack_frame {
    bool has_file;
    pd_string file;
    int64_t line;
    pd_string call;
    bool app;
} stack_frame;

typedef struct snippet {
    int64_t start;
    int64_t line;
    pd_string *lines;
    size_t line_count;
} snippet;

typedef struct report {
    pd_string kind;
    pd_string message;
    pd_string file;
    int64_t line;
    pd_string phase;
    bool fatal;
    stack_frame *frames;
    size_t frame_count;
    bool has_app_frame;
    size_t app_frame;
    bool has_snippet;
    snippet snippet;
    pd_string fingerprint;
    uint32_t count;
} report;

/* Development: the PHP worker ended while the window stays open. */
static const char WORKER_STOPPED[] =
    "PAMERR1\n{\"version\":2,\"type\":\"WorkerStopped\","
    "\"message\":\"The PHP worker stopped. What it printed last is in the terminal that runs "
    "pam-desktop dev. Save a file or press Reload to start it again.\",\"file\":\"\",\"line\":0,"
    "\"phase\":\"worker\",\"fatal\":true,\"frames\":[],\"fingerprint\":\"worker-stopped\"}";

typedef enum view { VIEW_HIDDEN = 0, VIEW_TOAST, VIEW_PANEL, VIEW_FALLBACK } view;

typedef struct palette {
    int64_t background, surface, text, muted, border, accent, accent_text, highlight, code;
} palette;

static palette palette_of(bool dark) {
    if (dark) {
        palette p = {0xFF121214, 0xFF1C1C20, 0xFFF4F4F5, 0xFFA1A1AA, 0xFF34343A,
                     0xFFB3261E, 0xFFFF8A80, 0xFF4A1C1A, 0xFF0B0B0D};
        return p;
    }
    palette p = {0xFFFFFFFF, 0xFFF4F4F5, 0xFF18181B, 0xFF52525B, 0xFFE4E4E7,
                 0xFFB3261E, 0xFFB3261E, 0xFFFCE1DE, 0xFFF7F7F8};
    return p;
}

typedef struct overlay {
    bool development; /* development shows details; production recovers silently */
    report *queue;
    size_t queue_len, queue_cap;
    pd_string *suppressed; /* fingerprints dismissed since the last reload */
    size_t suppressed_len, suppressed_cap;
    size_t current;
    view view;
    bool expanded; /* framework frames of the call stack are listed */
    pd_node_id roots[1];
    size_t root_count;
    uint32_t attempts; /* reloads tried since the last committed frame (production) */
} overlay;

/* ---- reports ------------------------------------------------------------------------- */

static void string_set(pd_string *out, pd_str text) {
    *out = (pd_string){0};
    pd_string_push_str(out, text);
}

/* `text.chars().take(limit).collect()` */
static void string_take(pd_string *out, pd_str text, size_t limit) {
    size_t end = 0, seen = 0;
    while (end < text.len) {
        if (((unsigned char)text.ptr[end] & 0xC0) != 0x80) {
            if (seen == limit) {
                break;
            }
            seen++;
        }
        end++;
    }
    string_set(out, pd_str_make(text.ptr, end));
}

static pd_str view_of(const pd_string *s) { return pd_string_view(s); }

static void report_free(report *r) {
    pd_string_free(&r->kind);
    pd_string_free(&r->message);
    pd_string_free(&r->file);
    pd_string_free(&r->phase);
    pd_string_free(&r->fingerprint);
    for (size_t i = 0; i < r->frame_count; i++) {
        pd_string_free(&r->frames[i].file);
        pd_string_free(&r->frames[i].call);
    }
    free(r->frames);
    for (size_t i = 0; i < r->snippet.line_count; i++) {
        pd_string_free(&r->snippet.lines[i]);
    }
    free(r->snippet.lines);
}

static pd_str json_text(const pd_json *value, const char *key) {
    pd_str text;
    return pd_json_as_str(pd_json_get(value, key), &text) ? text : pd_str_make("", 0);
}

static int64_t json_i64(const pd_json *value, const char *key, int64_t fallback) {
    int64_t number;
    return pd_json_as_i64(pd_json_get(value, key), &number) ? number : fallback;
}

static report plain(pd_str message) {
    report r = {0};
    string_set(&r.kind, pd_str_c("NativeRuntimeError"));
    string_take(&r.message, message, MAX_MESSAGE_CHARS);
    string_set(&r.file, pd_str_c("Native runtime"));
    string_set(&r.phase, pd_str_c("native"));
    r.fatal = true;
    string_take(&r.fingerprint, message, 256);
    r.count = 1;
    return r;
}

/* Parses a `PAMERR1\n<json>` report; anything else is a fatal native error. */
static report report_parse(pd_str raw) {
    static const char PREFIX[] = "PAMERR1\n";
    if (raw.len < 8 || memcmp(raw.ptr, PREFIX, 8) != 0) {
        return plain(raw);
    }
    pd_str json = pd_str_make(raw.ptr + 8, raw.len - 8);
    pd_json value;
    if (!pd_json_parse(json, &value)) {
        return plain(json);
    }
    report r = {0};
    pd_str phase = json_text(&value, "phase");
    const pd_json *frames = pd_json_get(&value, "frames");
    if (pd_json_is_array(frames)) {
        size_t count = frames->u.array.len < MAX_FRAMES ? frames->u.array.len : MAX_FRAMES;
        r.frames = pd_xcalloc(count ? count : 1, sizeof(stack_frame));
        r.frame_count = count;
        for (size_t i = 0; i < count; i++) {
            const pd_json *item = &frames->u.array.items[i];
            stack_frame *f = &r.frames[i];
            pd_str file;
            if (pd_json_as_str(pd_json_get(item, "file"), &file)) {
                f->has_file = true;
                string_set(&f->file, file);
            }
            f->line = json_i64(item, "line", 0);
            string_set(&f->call, json_text(item, "call"));
            pd_str kind;
            f->app = pd_json_as_str(pd_json_get(item, "kind"), &kind) && pd_str_eq_c(kind, "app");
        }
    }
    const pd_json *snip = pd_json_get(&value, "snippet");
    if (pd_json_is_object(snip)) {
        r.has_snippet = true;
        r.snippet.start = json_i64(snip, "start", 1);
        r.snippet.line = json_i64(snip, "line", 0);
        const pd_json *lines = pd_json_get(snip, "lines");
        if (pd_json_is_array(lines)) {
            size_t count = lines->u.array.len < 16 ? lines->u.array.len : 16;
            r.snippet.lines = pd_xcalloc(count ? count : 1, sizeof(pd_string));
            r.snippet.line_count = count;
            for (size_t i = 0; i < count; i++) {
                pd_str text;
                if (!pd_json_as_str(&lines->u.array.items[i], &text)) {
                    text = pd_str_make("", 0);
                }
                string_set(&r.snippet.lines[i], text);
            }
        }
    }
    string_take(&r.message, json_text(&value, "message"), MAX_MESSAGE_CHARS);
    pd_str fingerprint = json_text(&value, "fingerprint");
    if (fingerprint.len > 0) {
        string_set(&r.fingerprint, fingerprint);
    } else {
        pd_string_push_str(&r.fingerprint, json_text(&value, "type"));
        pd_string_push(&r.fingerprint, "|", 1);
        pd_string_push_str(&r.fingerprint, json_text(&value, "file"));
        pd_string_push(&r.fingerprint, "|", 1);
        pd_string_push_str(&r.fingerprint, view_of(&r.message));
    }
    string_set(&r.kind, json_text(&value, "type"));
    string_set(&r.file, json_text(&value, "file"));
    r.line = json_i64(&value, "line", 0);
    /* Version 1 reports carry no phase and count as fatal. */
    const pd_json *fatal = pd_json_get(&value, "fatal");
    r.fatal = fatal && fatal->kind == PD_JSON_BOOL ? fatal->u.boolean : phase.len == 0;
    string_set(&r.phase, phase);
    const pd_json *app_frame = pd_json_get(&value, "appFrame");
    if (app_frame && app_frame->kind == PD_JSON_POSINT && app_frame->u.posint < r.frame_count) {
        r.has_app_frame = true;
        r.app_frame = (size_t)app_frame->u.posint;
    }
    r.count = 1;
    pd_json_free(&value);
    return r;
}

static pd_str short_kind(const report *r) {
    pd_str kind = view_of(&r->kind);
    size_t start = kind.len;
    while (start > 0 && kind.ptr[start - 1] != '\\') {
        start--;
    }
    return pd_str_make(kind.ptr + start, kind.len - start);
}

static const char *phase_label(const report *r) {
    /* Source that does not compile, whatever phase loaded it. */
    pd_str kind = short_kind(r);
    if (pd_str_eq_c(kind, "TemplateException")) {
        return "Template error";
    }
    if (pd_str_eq_c(kind, "ParseError") || pd_str_eq_c(kind, "CompileError")) {
        return "Syntax error";
    }
    pd_str phase = view_of(&r->phase);
    static const char *const LABELS[][2] = {
        {"boot", "Boot error"},
        {"render", "Render error"},
        {"event", "Event handler error"},
        {"module", "Module callback error"},
        {"promise", "Unhandled promise rejection"},
        {"hot-reload", "Hot reload error"},
        {"native", "Native runtime error"},
        {"worker", "PHP worker stopped"},
    };
    for (size_t i = 0; i < sizeof LABELS / sizeof LABELS[0]; i++) {
        if (pd_str_eq_c(phase, LABELS[i][0])) {
            return LABELS[i][1];
        }
    }
    return "Uncaught error";
}

static void push_i64(pd_string *out, const char *format, int64_t value) {
    char buffer[48];
    snprintf(buffer, sizeof buffer, format, value);
    pd_string_push(out, buffer, strlen(buffer));
}

/* Where the application's own code failed. */
static void location(const report *r, pd_string *out) {
    if (r->has_app_frame && r->frames[r->app_frame].has_file) {
        const stack_frame *f = &r->frames[r->app_frame];
        pd_string_push_str(out, view_of(&f->file));
        push_i64(out, ":%" PRId64, f->line);
    } else if (r->line > 0) {
        pd_string_push_str(out, view_of(&r->file));
        push_i64(out, ":%" PRId64, r->line);
    } else {
        pd_string_push_str(out, view_of(&r->file));
    }
}

/* The plain-text report the Copy button puts on the clipboard. */
static void copy_text(const report *r, pd_string *out) {
    pd_string_push_str(out, view_of(&r->kind));
    pd_string_push(out, ": ", 2);
    pd_string_push_str(out, view_of(&r->message));
    pd_string_push(out, "\n  at ", 6);
    location(r, out);
    pd_string_push(out, " (", 2);
    pd_string_push_str(out, view_of(&r->phase));
    if (r->fatal) {
        pd_string_push(out, ", fatal", 7);
    }
    pd_string_push(out, ")\n", 2);
    if (r->has_snippet) {
        pd_string_push(out, "\n", 1);
        for (size_t i = 0; i < r->snippet.line_count; i++) {
            int64_t number = r->snippet.start + (int64_t)i;
            pd_string_push(out, number == r->snippet.line ? ">" : " ", 1);
            push_i64(out, " %5" PRId64 " | ", number);
            pd_string_push_str(out, view_of(&r->snippet.lines[i]));
            pd_string_push(out, "\n", 1);
        }
    }
    if (r->frame_count > 0) {
        pd_string_push(out, "\n", 1);
        for (size_t i = 0; i < r->frame_count; i++) {
            const stack_frame *f = &r->frames[i];
            push_i64(out, "#%" PRId64 " ", (int64_t)i);
            if (f->has_file) {
                pd_string_push_str(out, view_of(&f->file));
            } else {
                pd_string_push(out, "[internal]", 10);
            }
            push_i64(out, "(%" PRId64 "): ", f->line);
            pd_string_push_str(out, view_of(&f->call));
            pd_string_push(out, "\n", 1);
        }
    }
}

/* ---- state ---------------------------------------------------------------------------- */

pd_controller *pd_error_overlay_new(const pd_controller_env *env) {
    overlay *o = pd_xcalloc(1, sizeof *o);
    o->development = env ? env->development : false;
    return (pd_controller *)o;
}

static void clear_queue(overlay *o) {
    for (size_t i = 0; i < o->queue_len; i++) {
        report_free(&o->queue[i]);
    }
    o->queue_len = 0;
}

static void clear_suppressed(overlay *o) {
    for (size_t i = 0; i < o->suppressed_len; i++) {
        pd_string_free(&o->suppressed[i]);
    }
    o->suppressed_len = 0;
}

void pd_error_overlay_free(pd_controller *self) {
    overlay *o = (overlay *)self;
    clear_queue(o);
    clear_suppressed(o);
    free(o->queue);
    free(o->suppressed);
    free(o);
}

bool pd_error_overlay_is_visible(const pd_controller *self) { return ((const overlay *)self)->view != VIEW_HIDDEN; }

bool pd_error_overlay_is_blocking(const pd_controller *self) {
    view v = ((const overlay *)self)->view;
    return v == VIEW_PANEL || v == VIEW_FALLBACK;
}

static bool is_suppressed(const overlay *o, pd_str fingerprint) {
    for (size_t i = 0; i < o->suppressed_len; i++) {
        if (pd_str_eq(view_of(&o->suppressed[i]), fingerprint)) {
            return true;
        }
    }
    return false;
}

/* Takes the fingerprint. */
static void suppress(overlay *o, pd_string fingerprint) {
    if (is_suppressed(o, view_of(&fingerprint))) {
        pd_string_free(&fingerprint);
        return;
    }
    PD_VEC_PUSH(o->suppressed, o->suppressed_len, o->suppressed_cap, fingerprint);
}

/* `Vec::remove(index)` */
static report queue_remove(overlay *o, size_t index) {
    report r = o->queue[index];
    memmove(&o->queue[index], &o->queue[index + 1], sizeof(report) * (o->queue_len - index - 1));
    o->queue_len--;
    return r;
}

bool pd_error_overlay_report(pd_controller *self, const char *message, size_t len, uint32_t *delay) {
    overlay *o = (overlay *)self;
    report r = report_parse(pd_str_make(message, len));
    if (!o->development) {
        bool fatal = r.fatal;
        report_free(&r);
        if (!fatal) {
            return false;
        }
        if (o->attempts < RECOVERY_ATTEMPTS) {
            o->attempts++;
            /* 250 ms, 500 ms, 1 s. */
            uint32_t shift = o->attempts - 1 < 3 ? o->attempts - 1 : 3;
            *delay = 250u << shift;
            return true;
        }
        o->view = VIEW_FALLBACK;
        return false;
    }
    if (is_suppressed(o, view_of(&r.fingerprint))) {
        report_free(&r);
        return false;
    }
    bool fatal = r.fatal;
    size_t found = o->queue_len;
    for (size_t i = 0; i < o->queue_len; i++) {
        if (pd_str_eq(view_of(&o->queue[i].fingerprint), view_of(&r.fingerprint))) {
            found = i;
            break;
        }
    }
    if (found < o->queue_len) {
        o->queue[found].count++;
        if (fatal) {
            o->current = found;
        }
        report_free(&r);
    } else {
        if (o->queue_len == MAX_QUEUE) {
            report first = queue_remove(o, 0);
            report_free(&first);
            o->current = o->current > 0 ? o->current - 1 : 0;
        }
        PD_VEC_PUSH(o->queue, o->queue_len, o->queue_cap, r);
        if (fatal || o->view == VIEW_HIDDEN) {
            o->current = o->queue_len - 1;
        }
    }
    if (fatal) {
        o->view = VIEW_PANEL;
    } else if (o->view == VIEW_HIDDEN) {
        o->view = VIEW_TOAST;
    }
    return false;
}

void pd_error_overlay_worker_stopped(pd_controller *self) {
    overlay *o = (overlay *)self;
    for (size_t i = 0; i < o->queue_len; i++) {
        if (pd_str_eq_c(view_of(&o->queue[i].phase), "worker")) {
            return;
        }
    }
    uint32_t ignored;
    pd_error_overlay_report(self, WORKER_STOPPED, sizeof WORKER_STOPPED - 1, &ignored);
}

bool pd_error_overlay_frame_committed(pd_controller *self) {
    overlay *o = (overlay *)self;
    o->attempts = 0;
    if (o->view == VIEW_FALLBACK) {
        o->view = VIEW_HIDDEN;
        return true;
    }
    return false;
}

void pd_error_overlay_reset(pd_controller *self) {
    overlay *o = (overlay *)self;
    clear_queue(o);
    clear_suppressed(o);
    o->current = 0;
    o->expanded = false;
    if (o->view != VIEW_FALLBACK) {
        o->view = VIEW_HIDDEN;
    }
}

static size_t last_index(const overlay *o) { return o->queue_len > 0 ? o->queue_len - 1 : 0; }

pd_overlay_effect pd_error_overlay_run(pd_controller *self, uint16_t command) {
    overlay *o = (overlay *)self;
    pd_overlay_effect effect = {PD_OVERLAY_EFFECT_NONE, NULL, 0};
    switch (command) {
    case PD_OVERLAY_OPEN:
        o->view = VIEW_PANEL;
        break;
    case PD_OVERLAY_MINIMIZE:
        if (o->current < o->queue_len && !o->queue[o->current].fatal) {
            o->view = VIEW_TOAST;
        }
        break;
    case PD_OVERLAY_DISMISS_ALL:
        for (size_t i = 0; i < o->queue_len; i++) {
            suppress(o, o->queue[i].fingerprint);
            o->queue[i].fingerprint = (pd_string){0};
            report_free(&o->queue[i]);
        }
        o->queue_len = 0;
        o->current = 0;
        o->view = VIEW_HIDDEN;
        break;
    case PD_OVERLAY_DISMISS:
        if (o->current < o->queue_len) {
            report r = queue_remove(o, o->current);
            suppress(o, r.fingerprint);
            r.fingerprint = (pd_string){0};
            report_free(&r);
        }
        o->current = o->current < last_index(o) ? o->current : last_index(o);
        o->expanded = false;
        if (o->queue_len == 0) {
            o->view = VIEW_HIDDEN;
        }
        break;
    case PD_OVERLAY_PREVIOUS:
        o->current = o->current > 0 ? o->current - 1 : 0;
        o->expanded = false;
        break;
    case PD_OVERLAY_NEXT:
        o->current = o->current + 1 < last_index(o) ? o->current + 1 : last_index(o);
        o->expanded = false;
        break;
    case PD_OVERLAY_TOGGLE_FRAMES:
        o->expanded = !o->expanded;
        break;
    case PD_OVERLAY_COPY:
        if (o->current < o->queue_len) {
            pd_string text = {0};
            copy_text(&o->queue[o->current], &text);
            effect.kind = PD_OVERLAY_EFFECT_COPY;
            effect.text_len = text.len;
            effect.text = pd_string_finish(&text);
        }
        break;
    case PD_OVERLAY_RELOAD:
        o->attempts = 0;
        effect.kind = PD_OVERLAY_EFFECT_RELOAD;
        break;
    default:
        break;
    }
    return effect;
}

bool pd_error_overlay_escape(pd_controller *self) {
    overlay *o = (overlay *)self;
    if (o->view == VIEW_PANEL) {
        pd_error_overlay_run(self, PD_OVERLAY_DISMISS_ALL);
        return true;
    }
    return false;
}

const uint64_t *pd_error_overlay_roots(const pd_controller *self, size_t *count) {
    const overlay *o = (const overlay *)self;
    *count = o->root_count;
    return o->roots;
}

/* ---- drawing ------------------------------------------------------------------------- */

static pd_node_id draw_toast(pd_builder *b, const report *r, size_t queued, pam_desktop_size viewport,
                             const palette *colors) {
    float width = viewport.width - 24.0f;
    width = width < 160.0f ? 160.0f : width > 560.0f ? 560.0f : width;
    float height = 76.0f;
    pd_rect box = pd_rect_new((viewport.width - width) / 2.0f, viewport.height - height - 12.0f, width, height);
    pd_propmap props = {0};
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, colors->surface);
    pd_props_put_float(&props, PD_KEY_BORDER_RADIUS, 14.0);
    pd_props_put_float(&props, PD_KEY_BORDER_WIDTH, 1.0);
    pd_props_put_int(&props, PD_KEY_BORDER_COLOR, colors->border);
    pd_props_put_str(&props, PD_KEY_BOX_SHADOWS, pd_str_c("[[0,6,24,0,855638016,0]]"));
    pd_props_put_str(&props, PD_KEY_CURSOR, pd_str_c("pointer"));
    pd_node_id root = pd_builder_view(b, 0, PD_KIND_VIEW, box, &props, PD_OVERLAY_OPEN);
    pd_rect badge = pd_rect_new(box.x + 14.0f, box.y + (height - 28.0f) / 2.0f, 28.0f, 28.0f);
    char count[32];
    if (queued > 1) {
        snprintf(count, sizeof count, "%zu", queued);
    } else {
        strcpy(count, "!");
    }
    pd_propmap badge_props = {0};
    pd_props_put_str(&badge_props, PD_KEY_TEXT, pd_str_c(count));
    pd_props_put_float(&badge_props, PD_KEY_FONT_SIZE, 14.0);
    pd_props_put_int(&badge_props, PD_KEY_FONT_WEIGHT, 700);
    pd_props_put_int(&badge_props, PD_KEY_TEXT_COLOR, 0xFFFFFFFF);
    pd_props_put_int(&badge_props, PD_KEY_TEXT_ALIGN, 2);
    pd_props_put_int(&badge_props, PD_KEY_BACKGROUND_COLOR, colors->accent);
    pd_props_put_float(&badge_props, PD_KEY_BORDER_RADIUS, 14.0);
    pd_props_put_int(&badge_props, PD_KEY_POINTER_EVENTS, 2);
    pd_builder_view(b, root, PD_KIND_TEXT, badge, &badge_props, -1);
    float text_x = pd_rect_right(badge) + 12.0f;
    float text_width = fmaxf(pd_rect_right(box) - 52.0f - text_x, 40.0f);
    pd_string title = {0};
    pd_string_push_str(&title, short_kind(r));
    if (r->count > 1) {
        push_i64(&title, "  x%" PRId64, (int64_t)r->count);
    }
    pd_text_style title_style = pd_text_style_lines(pd_text_style_new(14.0f, 700, colors->text), 1);
    float title_height = pd_builder_text(b, root, text_x, box.y + 12.0f, text_width, view_of(&title), &title_style);
    pd_string_free(&title);
    pd_text_style message_style = pd_text_style_lines(pd_text_style_new(13.0f, 400, colors->muted), 2);
    pd_builder_text(b, root, text_x, box.y + 12.0f + title_height + 2.0f, text_width, view_of(&r->message),
                    &message_style);
    pd_builder_button(b, root, pd_rect_new(pd_rect_right(box) - 46.0f, box.y + (height - 36.0f) / 2.0f, 36.0f, 36.0f),
                      pd_str_c("\xC3\x97"), 0, colors->muted, false, 0, PD_OVERLAY_DISMISS_ALL);
    return root;
}

static pd_node_id draw_panel(pd_builder *b, const report *r, size_t index, size_t queued, bool expanded,
                             pam_desktop_size viewport, const palette *colors) {
    float width = viewport.width, height = viewport.height;
    pd_propmap props = {0};
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, colors->background);
    pd_node_id root = pd_builder_view(b, 0, PD_KIND_VIEW, pd_rect_new(0.0f, 0.0f, width, height), &props, -1);

    /* Header. */
    pd_propmap header = {0};
    pd_props_put_int(&header, PD_KEY_BACKGROUND_COLOR, colors->accent);
    pd_builder_view(b, root, PD_KIND_VIEW, pd_rect_new(0.0f, 0.0f, width, HEADER_HEIGHT), &header, -1);
    pd_text_style label_style = pd_text_style_lines(pd_text_style_new(15.0f, 700, 0xFFFFFFFF), 1);
    pd_builder_text(b, root, MARGIN, 16.0f, fmaxf(width - 260.0f, 80.0f), pd_str_c(phase_label(r)), &label_style);
    float right = width - MARGIN;
    if (!r->fatal) {
        right -= 92.0f;
        pd_builder_button(b, root, pd_rect_new(right, 10.0f, 92.0f, 32.0f), pd_str_c("Minimize"), 0x33FFFFFF,
                          0xFFFFFFFF, false, 0, PD_OVERLAY_MINIMIZE);
        right -= 12.0f;
    }
    if (queued > 1) {
        right -= 32.0f;
        pd_builder_button(b, root, pd_rect_new(right, 10.0f, 32.0f, 32.0f), pd_str_c("\xE2\x80\xBA"), 0x33FFFFFF,
                          0xFFFFFFFF, false, 0, PD_OVERLAY_NEXT);
        right -= 56.0f;
        char position[64];
        snprintf(position, sizeof position, "%zu / %zu", index + 1, queued);
        pd_text_style position_style =
            pd_text_style_centered(pd_text_style_lines(pd_text_style_new(13.0f, 600, 0xFFFFFFFF), 1));
        pd_builder_text(b, root, right, 17.0f, 56.0f, pd_str_c(position), &position_style);
        right -= 32.0f;
        pd_builder_button(b, root, pd_rect_new(right, 10.0f, 32.0f, 32.0f), pd_str_c("\xE2\x80\xB9"), 0x33FFFFFF,
                          0xFFFFFFFF, false, 0, PD_OVERLAY_PREVIOUS);
    }

    /* Body. */
    float body_height = fmaxf(height - HEADER_HEIGHT - FOOTER_HEIGHT, 0.0f);
    pd_propmap empty = {0};
    pd_node_id body =
        pd_builder_view(b, root, PD_KIND_SCROLL, pd_rect_new(0.0f, HEADER_HEIGHT, width, body_height), &empty, -1);
    float content_width = fmaxf(width - MARGIN * 2.0f, 80.0f);
    float y = HEADER_HEIGHT + MARGIN;
    pd_string kind = {0};
    pd_string_push_str(&kind, view_of(&r->kind));
    if (r->count > 1) {
        push_i64(&kind, "  x%" PRId64, (int64_t)r->count);
    }
    pd_text_style kind_style = pd_text_style_new(13.0f, 700, colors->accent_text);
    y += pd_builder_text(b, body, MARGIN, y, content_width, view_of(&kind), &kind_style) + 6.0f;
    pd_string_free(&kind);
    pd_text_style message_style = pd_text_style_new(20.0f, 600, colors->text);
    y += pd_builder_text(b, body, MARGIN, y, content_width, view_of(&r->message), &message_style) + 10.0f;
    pd_string where = {0};
    location(r, &where);
    pd_text_style where_style = pd_text_style_mono(pd_text_style_new(13.0f, 400, colors->muted));
    y += pd_builder_text(b, body, MARGIN, y, content_width, view_of(&where), &where_style) + 18.0f;
    pd_string_free(&where);

    pd_text_style section = pd_text_style_new(11.0f, 700, colors->muted);
    if (r->has_snippet && r->snippet.line_count > 0) {
        y += pd_builder_text(b, body, MARGIN, y, content_width, pd_str_c("SOURCE"), &section) + 8.0f;
        float top = y;
        float line_height = 20.0f;
        pd_propmap block_props = {0};
        pd_props_put_int(&block_props, PD_KEY_BACKGROUND_COLOR, colors->code);
        pd_props_put_float(&block_props, PD_KEY_BORDER_RADIUS, 10.0);
        pd_props_put_int(&block_props, PD_KEY_OVERFLOW, 2);
        pd_node_id block = pd_builder_view(
            b, body, PD_KIND_VIEW,
            pd_rect_new(MARGIN, top, content_width, (float)r->snippet.line_count * line_height + 16.0f), &block_props, -1);
        y += 8.0f;
        for (size_t i = 0; i < r->snippet.line_count; i++) {
            int64_t number = r->snippet.start + (int64_t)i;
            bool failing = number == r->snippet.line;
            if (failing) {
                pd_propmap highlight = {0};
                pd_props_put_int(&highlight, PD_KEY_BACKGROUND_COLOR, colors->highlight);
                pd_builder_view(b, block, PD_KIND_VIEW, pd_rect_new(MARGIN, y, content_width, line_height), &highlight,
                                -1);
            }
            pd_string text = {0};
            push_i64(&text, "%4" PRId64 "  ", number);
            pd_string_push_str(&text, view_of(&r->snippet.lines[i]));
            pd_text_style style = pd_text_style_lines(
                pd_text_style_mono(pd_text_style_new(12.5f, failing ? 600 : 400, failing ? colors->text : colors->muted)),
                1);
            pd_builder_text(b, block, MARGIN + 12.0f, y + 2.0f, content_width - 24.0f, view_of(&text), &style);
            pd_string_free(&text);
            y += line_height;
        }
        y += 8.0f + 18.0f;
    }

    if (r->frame_count > 0) {
        y += pd_builder_text(b, body, MARGIN, y, content_width, pd_str_c("CALL STACK"), &section) + 8.0f;
        size_t index_frame = 0;
        while (index_frame < r->frame_count) {
            const stack_frame *f = &r->frames[index_frame];
            if (f->app || expanded) {
                bool tinted = r->has_app_frame && r->app_frame == index_frame;
                float top = y;
                pd_propmap row_props = {0};
                pd_props_put_int(&row_props, PD_KEY_BACKGROUND_COLOR, tinted ? colors->highlight : 0);
                pd_props_put_float(&row_props, PD_KEY_BORDER_RADIUS, 8.0);
                pd_node_id row =
                    pd_builder_view(b, body, PD_KIND_VIEW, pd_rect_new(MARGIN, top, content_width, 44.0f), &row_props, -1);
                pd_text_style call_style = pd_text_style_lines(
                    pd_text_style_mono(pd_text_style_new(13.0f, f->app ? 600 : 400, f->app ? colors->text : colors->muted)),
                    1);
                float call_height =
                    pd_builder_text(b, row, MARGIN + 10.0f, top + 6.0f, content_width - 20.0f, view_of(&f->call), &call_style);
                pd_string place = {0};
                if (f->has_file) {
                    pd_string_push_str(&place, view_of(&f->file));
                } else {
                    pd_string_push(&place, "[internal]", 10);
                }
                push_i64(&place, ":%" PRId64, f->line);
                pd_text_style place_style = pd_text_style_lines(pd_text_style_mono(pd_text_style_new(12.0f, 400, colors->muted)), 1);
                float place_height = pd_builder_text(b, row, MARGIN + 10.0f, top + 6.0f + call_height + 1.0f,
                                                     content_width - 20.0f, view_of(&place), &place_style);
                pd_string_free(&place);
                float row_height = 12.0f + call_height + 1.0f + place_height;
                pd_builder_set_frame(b, row, pd_rect_new(MARGIN, top, content_width, row_height));
                y += row_height + 2.0f;
                index_frame++;
                continue;
            }
            /* Consecutive frames outside the application collapse into one row. */
            size_t hidden = 0;
            while (index_frame + hidden < r->frame_count && !r->frames[index_frame + hidden].app) {
                hidden++;
            }
            char label[96];
            snprintf(label, sizeof label, "\xE2\x96\xB8 %zu framework frame%s", hidden, hidden == 1 ? "" : "s");
            pd_builder_button(b, body, pd_rect_new(MARGIN, y, fminf(content_width, 260.0f), 30.0f), pd_str_c(label),
                              colors->surface, colors->muted, false, 0, PD_OVERLAY_TOGGLE_FRAMES);
            y += 34.0f;
            index_frame += hidden;
        }
        bool any_framework = false;
        for (size_t i = 0; i < r->frame_count; i++) {
            any_framework = any_framework || !r->frames[i].app;
        }
        if (expanded && any_framework) {
            pd_builder_button(b, body, pd_rect_new(MARGIN, y, fminf(content_width, 260.0f), 30.0f),
                              pd_str_c("\xE2\x96\xBE Hide framework frames"), colors->surface, colors->muted, false, 0,
                              PD_OVERLAY_TOGGLE_FRAMES);
            y += 34.0f;
        }
    }
    /* Bottom padding of the scrolled content. */
    pd_propmap padding = {0};
    pd_builder_view(b, body, PD_KIND_VIEW, pd_rect_new(0.0f, y, 1.0f, MARGIN), &padding, -1);

    /* Footer. */
    float footer_top = height - FOOTER_HEIGHT;
    pd_propmap footer = {0};
    pd_props_put_int(&footer, PD_KEY_BACKGROUND_COLOR, colors->background);
    pd_props_put_float(&footer, PD_KEY_BORDER_TOP_WIDTH, 1.0);
    pd_props_put_int(&footer, PD_KEY_BORDER_COLOR, colors->border);
    pd_builder_view(b, root, PD_KIND_VIEW, pd_rect_new(0.0f, footer_top, width, FOOTER_HEIGHT), &footer, -1);
    float button_top = footer_top + 14.0f;
    pd_builder_button(b, root, pd_rect_new(MARGIN, button_top, 96.0f, 36.0f), pd_str_c("Dismiss"), colors->surface,
                      colors->text, true, colors->border, PD_OVERLAY_DISMISS);
    pd_builder_button(b, root, pd_rect_new(MARGIN + 106.0f, button_top, 84.0f, 36.0f), pd_str_c("Copy"),
                      colors->surface, colors->text, true, colors->border, PD_OVERLAY_COPY);
    pd_builder_button(b, root, pd_rect_new(width - MARGIN - 104.0f, button_top, 104.0f, 36.0f), pd_str_c("Reload"),
                      colors->accent, 0xFFFFFFFF, false, 0, PD_OVERLAY_RELOAD);
    return root;
}

static pd_node_id draw_fallback(pd_builder *b, pam_desktop_size viewport, const palette *colors) {
    pd_str title = pd_str_c(pd_i18n_text(PAM_DESKTOP_TEXT_ERROR_TITLE));
    pd_str message = pd_str_c(pd_i18n_text(PAM_DESKTOP_TEXT_ERROR_MESSAGE));
    pd_str action = pd_str_c(pd_i18n_text(PAM_DESKTOP_TEXT_TRY_AGAIN));
    float width = viewport.width, height = viewport.height;
    pd_propmap props = {0};
    pd_props_put_int(&props, PD_KEY_BACKGROUND_COLOR, colors->background);
    pd_node_id root = pd_builder_view(b, 0, PD_KIND_VIEW, pd_rect_new(0.0f, 0.0f, width, height), &props, -1);
    float column = width - 64.0f;
    column = column < 160.0f ? 160.0f : column > 420.0f ? 420.0f : column;
    float left = (width - column) / 2.0f;
    float y = fmaxf(height / 2.0f - 110.0f, 24.0f);
    pd_propmap mark = {0};
    pd_props_put_str(&mark, PD_KEY_TEXT, pd_str_c("!"));
    pd_props_put_float(&mark, PD_KEY_FONT_SIZE, 28.0);
    pd_props_put_int(&mark, PD_KEY_FONT_WEIGHT, 700);
    pd_props_put_int(&mark, PD_KEY_TEXT_COLOR, 0xFFFFFFFF);
    pd_props_put_int(&mark, PD_KEY_TEXT_ALIGN, 2);
    pd_props_put_int(&mark, PD_KEY_BACKGROUND_COLOR, colors->accent);
    pd_props_put_float(&mark, PD_KEY_BORDER_RADIUS, 28.0);
    pd_builder_view(b, root, PD_KIND_TEXT, pd_rect_new((width - 56.0f) / 2.0f, y, 56.0f, 56.0f), &mark, -1);
    y += 76.0f;
    pd_text_style title_style = pd_text_style_centered(pd_text_style_new(20.0f, 700, colors->text));
    y += pd_builder_text(b, root, left, y, column, title, &title_style) + 8.0f;
    pd_text_style message_style = pd_text_style_centered(pd_text_style_new(14.0f, 400, colors->muted));
    y += pd_builder_text(b, root, left, y, column, message, &message_style) + 24.0f;
    pd_builder_button(b, root, pd_rect_new((width - 180.0f) / 2.0f, y, 180.0f, 42.0f), action, colors->accent,
                      0xFFFFFFFF, false, 0, PD_OVERLAY_RELOAD);
    return root;
}

void pd_error_overlay_rebuild(pd_controller *self, pd_ctx *ctx, pd_measure *measure, bool dark) {
    overlay *o = (overlay *)self;
    for (size_t i = 0; i < o->root_count; i++) {
        pd_scene_remove_synthetic(ctx->scene, o->roots[i]);
    }
    o->root_count = 0;
    pam_desktop_size viewport = ctx->viewport;
    palette colors = palette_of(dark);
    pd_builder builder;
    pd_builder_init(&builder, ctx, measure);
    bool has_root = false;
    pd_node_id root = 0;
    switch (o->view) {
    case VIEW_TOAST:
        if (o->current < o->queue_len) {
            root = draw_toast(&builder, &o->queue[o->current], o->queue_len, viewport, &colors);
            has_root = true;
        }
        break;
    case VIEW_PANEL:
        if (o->current < o->queue_len) {
            root = draw_panel(&builder, &o->queue[o->current], o->current, o->queue_len, o->expanded, viewport,
                              &colors);
            has_root = true;
        }
        break;
    case VIEW_FALLBACK:
        root = draw_fallback(&builder, viewport, &colors);
        has_root = true;
        break;
    default:
        break;
    }
    if (has_root) {
        o->roots[0] = root;
        o->root_count = 1;
    }
}

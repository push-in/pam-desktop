/* drawing.rs and canvas_path.rs: canvas command decoding and the freehand
 * drawing controller. */
#include "pd_drawing.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media_util.h"
#include "pd_backend_view.h"
#include "pd_hash.h"
#include "pd_json.h"
#include "pd_keys.h"
#include "pd_props.h"
#include "pd_wiremap.h"

#define MAX_COMMANDS 10000
#define MAX_STROKES 256
#define MAX_POINTS 2048
#define MIN_NORMAL_WIDTH 0.0005f
#define MAX_NORMAL_WIDTH 0.25f
/* 6 px on a 360 px image. */
#define DEFAULT_NORMAL_WIDTH (6.0f / 360.0f)
#define MIN_SAMPLE_DISTANCE 1.25f
#define MAX_EVENT_BYTES ((size_t)1024 * 1024)

/* ---- draw lists ---------------------------------------------------------------------- */

void pd_draw_command_free(pam_desktop_draw_command *c) {
    switch (c->kind) {
    case PAM_DESKTOP_DRAW_PATH: free((void *)c->u.path.segments); break;
    case PAM_DESKTOP_DRAW_TEXT:
        free((void *)c->u.text.text.ptr);
        free((void *)c->u.text.font.family.ptr);
        free((void *)c->u.text.font.features.ptr);
        break;
    case PAM_DESKTOP_DRAW_STROKE: free((void *)c->u.stroke.points); break;
    default: break;
    }
    memset(c, 0, sizeof *c);
}

void pd_draw_list_free(pd_draw_list *list) {
    for (size_t i = 0; i < list->len; i++) {
        pd_draw_command_free(&list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->len = list->cap = 0;
}

static void list_push(pd_draw_list *list, pam_desktop_draw_command command) {
    PD_VEC_PUSH(list->items, list->len, list->cap, command);
}

static pam_desktop_point abi_point(float x, float y) {
    pam_desktop_point p = {x, y};
    return p;
}

static pam_desktop_color abi_color(pd_color c) {
    pam_desktop_color out = {c.r, c.g, c.b, c.a};
    return out;
}

/* ---- canvas_path.rs -------------------------------------------------------------------- */

typedef struct tokens {
    const char *p, *end;
} tokens;

/* `split_whitespace` over the ASCII expansion. */
static bool next_token(tokens *t, pd_str *out) {
    while (t->p < t->end && (*t->p == ' ' || *t->p == '\t' || *t->p == '\n' || *t->p == '\r')) {
        t->p++;
    }
    if (t->p == t->end) {
        return false;
    }
    const char *start = t->p;
    while (t->p < t->end && !(*t->p == ' ' || *t->p == '\t' || *t->p == '\n' || *t->p == '\r')) {
        t->p++;
    }
    *out = pd_str_make(start, (size_t)(t->p - start));
    return true;
}

static bool path_number(tokens *t, float *out) {
    pd_str token;
    float value;
    if (!next_token(t, &token) || !pd_parse_f32(token, &value)) {
        return false;
    }
    if (!(isfinite(value) && fabsf(value) <= 10000000.0f)) {
        return false;
    }
    *out = value;
    return true;
}

static bool path_point(tokens *t, pam_desktop_point *out) {
    float x, y;
    if (!path_number(t, &x) || !path_number(t, &y)) {
        return false;
    }
    *out = abi_point(x, y);
    return true;
}

bool pd_canvas_path_parse(pd_str spec, pam_desktop_path_segment **segments_out, size_t *count_out) {
    *segments_out = NULL;
    *count_out = 0;
    if (spec.len == 0 || spec.len > 4096) {
        return false;
    }
    for (size_t i = 0; i < spec.len; i++) {
        if ((unsigned char)spec.ptr[i] >= 0x80) {
            return false;
        }
    }
    pd_string expanded = {NULL, 0, 0};
    for (size_t i = 0; i < spec.len; i++) {
        char c = spec.ptr[i];
        if (c && strchr("MLCQZ", c)) {
            char three[3] = {' ', c, ' '};
            pd_string_push(&expanded, three, 3);
        } else if ((c >= '0' && c <= '9') || (c && strchr(" .+-eE\t\n\r", c))) {
            pd_string_push(&expanded, &c, 1);
        } else {
            pd_string_free(&expanded);
            return false;
        }
    }
    tokens t = {expanded.ptr, expanded.ptr + expanded.len};
    pam_desktop_path_segment *result = NULL;
    size_t len = 0, cap = 0;
    pam_desktop_point current = {0.0f, 0.0f}, start = current;
    pd_str verb;
    bool ok = true;
    while (next_token(&t, &verb)) {
        if (len == 0 && !pd_str_eq_c(verb, "M")) {
            ok = false;
            break;
        }
        pam_desktop_path_segment segment;
        memset(&segment, 0, sizeof segment);
        if (pd_str_eq_c(verb, "M") || pd_str_eq_c(verb, "L")) {
            pam_desktop_point point;
            if (!path_point(&t, &point)) {
                ok = false;
                break;
            }
            current = point;
            if (verb.ptr[0] == 'M') {
                start = point;
                segment.kind = PAM_DESKTOP_SEGMENT_MOVE;
            } else {
                segment.kind = PAM_DESKTOP_SEGMENT_LINE;
            }
            segment.points[0] = point;
        } else if (pd_str_eq_c(verb, "C")) {
            pam_desktop_point c1, c2, to;
            if (!path_point(&t, &c1) || !path_point(&t, &c2) || !path_point(&t, &to)) {
                ok = false;
                break;
            }
            current = to;
            segment.kind = PAM_DESKTOP_SEGMENT_CUBIC;
            segment.points[0] = c1;
            segment.points[1] = c2;
            segment.points[2] = to;
        } else if (pd_str_eq_c(verb, "Q")) {
            pam_desktop_point control, to;
            if (!path_point(&t, &control) || !path_point(&t, &to)) {
                ok = false;
                break;
            }
            segment.kind = PAM_DESKTOP_SEGMENT_CUBIC;
            segment.points[0] = abi_point(current.x + (control.x - current.x) * 2.0f / 3.0f,
                                          current.y + (control.y - current.y) * 2.0f / 3.0f);
            segment.points[1] =
                abi_point(to.x + (control.x - to.x) * 2.0f / 3.0f, to.y + (control.y - to.y) * 2.0f / 3.0f);
            segment.points[2] = to;
            current = to;
        } else if (pd_str_eq_c(verb, "Z")) {
            current = start;
            segment.kind = PAM_DESKTOP_SEGMENT_CLOSE;
        } else {
            ok = false;
            break;
        }
        PD_VEC_PUSH(result, len, cap, segment);
    }
    pd_string_free(&expanded);
    if (!ok || len == 0) {
        free(result);
        return false;
    }
    *segments_out = result;
    *count_out = len;
    return true;
}

/* ---- drawing.rs: JSON helpers ---------------------------------------------------------- */

/* `number(value)`: finite and within ±1e7, else 0. */
static float json_number(const pd_json *value) {
    double number;
    if (!value || !pd_json_as_f64(value, &number)) {
        return 0.0f;
    }
    float f = (float)number;
    return isfinite(f) && fabsf(f) <= 10000000.0f ? f : 0.0f;
}

/* `color(value)`: as_i64, or as_u64 as i64, or as_f64 as i64; then as u32. */
static bool json_color(const pd_json *value, pd_color *out) {
    if (!value) {
        return false;
    }
    int64_t bits;
    switch (value->kind) {
    case PD_JSON_POSINT: bits = (int64_t)value->u.posint; break;
    case PD_JSON_NEGINT: bits = value->u.negint; break;
    case PD_JSON_FLOAT: bits = pd_f64_as_i64(value->u.number); break;
    default: return false;
    }
    *out = pd_color_from_argb((uint32_t)bits);
    return true;
}

static bool json_text(const pd_json *value, pd_str *out) { return value && pd_json_as_str(value, out); }

static pam_desktop_str owned_abi_str(pd_str text) {
    pam_desktop_str s = {pd_mu_dup(text), text.len};
    return s;
}

pd_draw_list pd_parse_canvas(pd_str json) {
    pd_draw_list list = {NULL, 0, 0};
    if (json.len > 1000000) {
        return list;
    }
    pd_json root;
    if (!pd_json_parse(json, &root)) {
        return list;
    }
    if (root.kind != PD_JSON_ARRAY) {
        pd_json_free(&root);
        return list;
    }
    size_t limit = root.u.array.len < MAX_COMMANDS ? root.u.array.len : MAX_COMMANDS;
    for (size_t i = 0; i < limit; i++) {
        const pd_json *object = &root.u.array.items[i];
        if (object->kind != PD_JSON_OBJECT) {
            continue;
        }
#define FIELD(name) json_number(pd_json_get(object, name))
        pd_color paint;
        if (!json_color(pd_json_get(object, "color"), &paint)) {
            paint = pd_color_from_argb(0);
        }
        int64_t kind = 0;
        double kind_number;
        const pd_json *kind_value = pd_json_get(object, "kind");
        if (kind_value && pd_json_as_f64(kind_value, &kind_number)) {
            kind = pd_f64_as_i64(kind_number);
        }
        pam_desktop_draw_command command;
        memset(&command, 0, sizeof command);
        if (kind == 1 || kind == 2) {
            pd_rect rect = pd_rect_new(FIELD("x"), FIELD("y"), FIELD("width"), FIELD("height"));
            if (rect.width <= 0.0f || rect.height <= 0.0f) {
                continue;
            }
            float radius = kind == 2 ? pd_clampf(FIELD("radius"), 0.0f, pd_minf(rect.width, rect.height) / 2.0f) : 0.0f;
            command.kind = PAM_DESKTOP_DRAW_RECT;
            command.u.rect.rect = pd_view_rect(rect);
            command.u.rect.radius = radius;
            command.u.rect.color = abi_color(paint);
        } else if (kind == 3) {
            command.kind = PAM_DESKTOP_DRAW_CIRCLE;
            command.u.circle.center = abi_point(FIELD("centerX"), FIELD("centerY"));
            command.u.circle.radius = pd_maxf(FIELD("radius"), 0.0f);
            command.u.circle.color = abi_color(paint);
        } else if (kind == 4) {
            command.kind = PAM_DESKTOP_DRAW_LINE;
            command.u.line.from = abi_point(FIELD("startX"), FIELD("startY"));
            command.u.line.to = abi_point(FIELD("endX"), FIELD("endY"));
            command.u.line.width = pd_maxf(FIELD("width"), 0.0f);
            command.u.line.color = abi_color(paint);
        } else if (kind == 5) {
            pd_str spec;
            pam_desktop_path_segment *segments;
            size_t segment_count;
            if (!json_text(pd_json_get(object, "path"), &spec) ||
                !pd_canvas_path_parse(spec, &segments, &segment_count)) {
                continue;
            }
            command.kind = PAM_DESKTOP_DRAW_PATH;
            const pd_json *gradient = pd_json_get(object, "gradient");
            if (gradient && gradient->kind == PD_JSON_OBJECT) {
                pd_color start, end;
                if (!json_color(pd_json_get(gradient, "start"), &start) ||
                    !json_color(pd_json_get(gradient, "end"), &end)) {
                    free(segments);
                    continue;
                }
                command.u.path.has_fill = true;
                command.u.path.fill.kind = PAM_DESKTOP_PAINT_LINEAR_GRADIENT;
                command.u.path.fill.from =
                    abi_point(json_number(pd_json_get(gradient, "x0")), json_number(pd_json_get(gradient, "y0")));
                command.u.path.fill.to =
                    abi_point(json_number(pd_json_get(gradient, "x1")), json_number(pd_json_get(gradient, "y1")));
                command.u.path.fill.start = abi_color(start);
                command.u.path.fill.end = abi_color(end);
            } else {
                pd_color fill;
                if (json_color(pd_json_get(object, "fill"), &fill)) {
                    command.u.path.has_fill = true;
                    command.u.path.fill.kind = PAM_DESKTOP_PAINT_SOLID;
                    command.u.path.fill.start = abi_color(fill);
                }
            }
            pd_color stroke;
            if (json_color(pd_json_get(object, "stroke"), &stroke)) {
                command.u.path.has_stroke = true;
                command.u.path.stroke = abi_color(stroke);
            }
            command.u.path.segments = segments;
            command.u.path.segment_count = segment_count;
            command.u.path.width = pd_clampf(FIELD("width"), 0.0f, 4096.0f);
        } else if (kind == 6) {
            pd_str text;
            if (!json_text(pd_json_get(object, "text"), &text)) {
                continue;
            }
            if (text.len > 4096 || memchr(text.ptr, '\0', text.len)) {
                continue;
            }
            pd_str family = pd_str_make("", 0);
            json_text(pd_json_get(object, "family"), &family);
            if (family.len > 256) {
                continue;
            }
            command.kind = PAM_DESKTOP_DRAW_TEXT;
            command.u.text.text = owned_abi_str(text);
            command.u.text.baseline = abi_point(FIELD("x"), FIELD("y"));
            command.u.text.color = abi_color(paint);
            command.u.text.font.family = owned_abi_str(family);
            command.u.text.font.size = pd_clampf(FIELD("size"), 1.0f, 512.0f);
            float weight = pd_clampf(FIELD("weight"), 1.0f, 1000.0f);
            command.u.text.font.weight = (uint16_t)weight;
            command.u.text.font.italic = false;
            command.u.text.font.features = owned_abi_str(pd_str_make("", 0));
            int32_t align = (int32_t)FIELD("align");
            command.u.text.align = align == 2   ? PAM_DESKTOP_TEXT_ALIGN_CENTER
                                   : align == 3 ? PAM_DESKTOP_TEXT_ALIGN_END
                                                : PAM_DESKTOP_TEXT_ALIGN_START;
        } else {
            continue;
        }
#undef FIELD
        list_push(&list, command);
    }
    pd_json_free(&root);
    return list;
}

/* ---- strokes --------------------------------------------------------------------------- */

typedef struct stroke {
    uint32_t color;
    float width; /* fraction of the content width */
    bool erase;
    pd_point *points;
    size_t len;
} stroke;

typedef struct strokes {
    stroke *items;
    size_t len, cap;
} strokes;

static void strokes_clear(strokes *list) {
    for (size_t i = 0; i < list->len; i++) {
        free(list->items[i].points);
    }
    list->len = 0;
}

static void strokes_free(strokes *list) {
    strokes_clear(list);
    free(list->items);
    list->items = NULL;
    list->cap = 0;
}

static strokes decode_strokes(pd_str json) {
    strokes out = {NULL, 0, 0};
    pd_json root;
    if (!pd_json_parse(json, &root)) {
        return out;
    }
    const pd_json *entries = root.kind == PD_JSON_OBJECT ? pd_json_get(&root, "strokes") : NULL;
    if (!pd_json_is_array(entries)) {
        pd_json_free(&root);
        return out;
    }
    size_t limit = entries->u.array.len < MAX_STROKES ? entries->u.array.len : MAX_STROKES;
    for (size_t i = 0; i < limit; i++) {
        const pd_json *entry = &entries->u.array.items[i];
        const pd_json *values = pd_json_get(entry, "points");
        if (!pd_json_is_array(values)) {
            continue;
        }
        size_t count = values->u.array.len;
        double *numbers = pd_xmalloc(sizeof(double) * (count ? count : 1));
        bool valid = true;
        for (size_t k = 0; k < count && valid; k++) {
            valid = pd_json_as_f64(&values->u.array.items[k], &numbers[k]) && isfinite(numbers[k]);
        }
        if (!valid) {
            free(numbers);
            continue;
        }
        size_t pairs = count / 2;
        if (pairs > MAX_POINTS) {
            pairs = MAX_POINTS;
        }
        if (pairs == 0) {
            free(numbers);
            continue;
        }
        pd_point *points = pd_xmalloc(sizeof(pd_point) * pairs);
        for (size_t k = 0; k < pairs; k++) {
            points[k] = pd_point_new(pd_clampf((float)numbers[2 * k], 0.0f, 1.0f),
                                     pd_clampf((float)numbers[2 * k + 1], 0.0f, 1.0f));
        }
        free(numbers);
        float width = DEFAULT_NORMAL_WIDTH;
        double width_number;
        const pd_json *width_value = pd_json_get(entry, "width");
        if (width_value && pd_json_as_f64(width_value, &width_number)) {
            width = (float)width_number;
        }
        pd_color color;
        uint32_t argb = json_color(pd_json_get(entry, "color"), &color) ? pd_color_to_argb(color) : 0xFFFFFFFFu;
        int64_t mode;
        const pd_json *mode_value = pd_json_get(entry, "mode");
        bool erase = mode_value && pd_json_as_i64(mode_value, &mode) && mode == 2;
        stroke s = {argb, isfinite(width) ? pd_clampf(width, MIN_NORMAL_WIDTH, MAX_NORMAL_WIDTH) : DEFAULT_NORMAL_WIDTH,
                    erase, points, pairs};
        PD_VEC_PUSH(out.items, out.len, out.cap, s);
    }
    pd_json_free(&root);
    return out;
}

/* `compact(value)`: six decimals, no trailing zeros. */
static void compact(pd_string *out, float value) {
    char text[64];
    pd_mu_fixed6(value, text);
    size_t len = strlen(text);
    while (len > 0 && text[len - 1] == '0') {
        len--;
    }
    while (len > 0 && text[len - 1] == '.') {
        len--;
    }
    if (len == 0 || (len == 2 && text[0] == '-' && text[1] == '0')) {
        pd_string_push(out, "0", 1);
    } else {
        pd_string_push(out, text, len);
    }
}

static void encode_strokes(const strokes *list, pd_string *json) {
    json->len = 0;
    pd_string_push(json, "{\"version\":1,\"strokes\":[", 24);
    size_t first = list->len > MAX_STROKES ? list->len - MAX_STROKES : 0;
    for (size_t index = first; index < list->len; index++) {
        const stroke *s = &list->items[index];
        if (index > first) {
            pd_string_push(json, ",", 1);
        }
        char head[64];
        int n = snprintf(head, sizeof head, "{\"color\":%u,\"width\":", (unsigned)s->color);
        pd_string_push(json, head, (size_t)n);
        compact(json, s->width);
        n = snprintf(head, sizeof head, ",\"mode\":%d,\"points\":[", s->erase ? 2 : 1);
        pd_string_push(json, head, (size_t)n);
        for (size_t k = 0; k < s->len; k++) {
            if (k > 0) {
                pd_string_push(json, ",", 1);
            }
            compact(json, s->points[k].x);
            pd_string_push(json, ",", 1);
            compact(json, s->points[k].y);
        }
        pd_string_push(json, "]}", 2);
    }
    pd_string_push(json, "]}", 2);
}

/* ---- geometry -------------------------------------------------------------------------- */

typedef struct bitmap_space {
    pd_size size;
    float scale_x, scale_y;
} bitmap_space;

static bitmap_space make_bitmap_space(pd_rect frame, float scale) {
    if (!(isfinite(scale) && scale > 0.0f)) {
        scale = 1.0f;
    }
    pd_rect snapped = pd_rect_snapped(frame, scale);
    float width = pd_maxf(floorf(frame.width * scale) / scale, 1.0f / scale);
    float height = pd_maxf(floorf(frame.height * scale) / scale, 1.0f / scale);
    bitmap_space b = {pd_size_new(width, height), snapped.width / width, snapped.height / height};
    return b;
}

static bool bitmap_eq(const bitmap_space *a, const bitmap_space *b) {
    return a->size.width == b->size.width && a->size.height == b->size.height && a->scale_x == b->scale_x &&
           a->scale_y == b->scale_y;
}

static pd_rect content_rect(pd_size view, bool has_natural, pd_size natural) {
    if (has_natural && natural.width > 0.0f && natural.height > 0.0f) {
        float scale = pd_minf(view.width / natural.width, view.height / natural.height);
        float width = natural.width * scale, height = natural.height * scale;
        return pd_rect_new((view.width - width) / 2.0f, (view.height - height) / 2.0f, width, height);
    }
    return pd_rect_from_size(view);
}

/* ---- the controller -------------------------------------------------------------------- */

typedef struct sketch {
    strokes strokes;
    bool has_active;
    pd_point *active;
    size_t active_len, active_cap;
    pd_string encoded;
    int64_t clear_token, undo_token;
    bool has_natural;
    pd_size natural;
    bool mounted;
    bool dirty;
} sketch;

typedef struct drawings {
    pd_idmap canvases; /* bool */
    pd_idmap bitmaps;  /* bitmap_space */
    pd_idmap sketches; /* sketch * */
    bool has_capture;
    uint64_t capture;
    bool has_hovered;
    uint64_t hovered;
    bool has_move;
    uint64_t move_id;
    uint8_t *move_payload;
    size_t move_len;
    bool dirty;
} drawings;

static void sketch_free(sketch *s) {
    if (!s) {
        return;
    }
    strokes_free(&s->strokes);
    free(s->active);
    pd_string_free(&s->encoded);
    free(s);
}

static sketch *find_sketch(drawings *d, uint64_t id) {
    sketch **slot = pd_idmap_get(&d->sketches, id);
    return slot ? *slot : NULL;
}

pd_controller *pd_drawings_new(const pd_controller_env *env) {
    (void)env;
    drawings *d = pd_xcalloc(1, sizeof *d);
    pd_idmap_init(&d->canvases, sizeof(bool));
    pd_idmap_init(&d->bitmaps, sizeof(bitmap_space));
    pd_idmap_init(&d->sketches, sizeof(sketch *));
    return (pd_controller *)d;
}

void pd_drawings_free(pd_controller *self) {
    drawings *d = (drawings *)self;
    if (!d) {
        return;
    }
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&d->sketches, &position, &key, &value)) {
        sketch_free(*(sketch **)value);
    }
    pd_idmap_free(&d->canvases);
    pd_idmap_free(&d->bitmaps);
    pd_idmap_free(&d->sketches);
    free(d->move_payload);
    free(d);
}

static void clear_move(drawings *d) {
    free(d->move_payload);
    d->move_payload = NULL;
    d->move_len = 0;
    d->has_move = false;
}

static void apply_set_drawing(pam_desktop_backend *backend, const pd_host_command *command) {
    const pd_draw_list *list = command->payload;
    backend->vtable->set_drawing(backend->self, command->id, list->items, list->len);
}

static void free_draw_payload(void *payload) {
    pd_draw_list_free(payload);
    free(payload);
}

/* `HostCommand::SetDrawing { id, commands }` (takes the list). */
static void push_drawing(pd_ctx *ctx, uint64_t id, pd_draw_list list) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_SET_DRAWING;
    command.has_id = true;
    command.id = id;
    pd_draw_list *payload = pd_xmalloc(sizeof *payload);
    *payload = list;
    command.payload = payload;
    command.apply = apply_set_drawing;
    command.free_payload = free_draw_payload;
    pd_host_commands_push(ctx->commands, &command);
}

void pd_drawings_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    (void)ctx;
    drawings *d = (drawings *)self;
    uint64_t id = change->id;
    if (change->kind == PD_CHANGE_CREATED && change->node_kind == PD_KIND_CANVAS) {
        bool dirty = true;
        pd_idmap_insert(&d->canvases, id, &dirty, NULL);
        d->dirty = true;
    } else if (change->kind == PD_CHANGE_CREATED && change->node_kind == PD_KIND_DRAWING_CANVAS) {
        sketch *s = pd_xcalloc(1, sizeof *s);
        s->dirty = true;
        sketch *previous;
        if (pd_idmap_insert(&d->sketches, id, &s, &previous)) {
            sketch_free(previous);
        }
        d->dirty = true;
    } else if (change->kind == PD_CHANGE_REMOVED && change->node_kind == PD_KIND_CANVAS) {
        pd_idmap_remove(&d->canvases, id, NULL);
        pd_idmap_remove(&d->bitmaps, id, NULL);
        if (d->has_hovered && d->hovered == id) {
            d->has_hovered = false;
        }
        if (d->has_move && d->move_id == id) {
            clear_move(d);
        }
    } else if (change->kind == PD_CHANGE_REMOVED && change->node_kind == PD_KIND_DRAWING_CANVAS) {
        sketch *removed;
        if (pd_idmap_remove(&d->sketches, id, &removed)) {
            sketch_free(removed);
        }
        if (d->has_capture && d->capture == id) {
            d->has_capture = false;
        }
    } else if (change->kind == PD_CHANGE_UPDATED && change->key == PD_KEY_CANVAS_COMMANDS) {
        bool *dirty = pd_idmap_get(&d->canvases, id);
        if (dirty) {
            *dirty = true;
            d->dirty = true;
        }
    } else if ((change->kind == PD_CHANGE_UPDATED && change->key == PD_KEY_CANVAS_BITMAP) &&
               pd_idmap_contains(&d->canvases, id)) {
        d->dirty = true;
    } else if (change->kind == PD_CHANGE_FRAME && pd_idmap_contains(&d->canvases, id)) {
        d->dirty = true;
    } else if (change->kind == PD_CHANGE_UPDATED || change->kind == PD_CHANGE_FRAME) {
        sketch *s = find_sketch(d, id);
        if (s) {
            s->dirty = true;
            d->dirty = true;
        }
    }
}

static bool content(drawings *d, const pd_ctx *ctx, uint64_t id, pd_rect *out) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    sketch *s = find_sketch(d, id);
    if (!node || !s) {
        return false;
    }
    *out = content_rect(pd_rect_size(node->frame), s->has_natural, s->natural);
    return true;
}

static void brush(const pd_ctx *ctx, uint64_t id, pd_rect area, uint32_t *color, float *width, bool *erase) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        *color = 0xFFFFFFFFu;
        *width = DEFAULT_NORMAL_WIDTH;
        *erase = false;
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t integer;
    *color = pd_props_integer(props, PD_KEY_DRAWING_COLOR, &integer) ? (uint32_t)integer : 0xFFFFFFFFu;
    float pixels = pd_clampf(pd_props_number_or(props, PD_KEY_DRAWING_WIDTH, 6.0f), 1.0f, 64.0f);
    *width = pd_clampf(pixels / pd_maxf(area.width, 1.0f), MIN_NORMAL_WIDTH, MAX_NORMAL_WIDTH);
    *erase = pd_props_integer_or(props, PD_KEY_DRAWING_MODE, 1) == 2;
}

static pam_desktop_draw_command stroke_command(const pd_point *points, size_t count, pd_rect area, float width,
                                               uint32_t color, bool erase) {
    pam_desktop_draw_command c;
    memset(&c, 0, sizeof c);
    c.kind = PAM_DESKTOP_DRAW_STROKE;
    pam_desktop_point *view = pd_xmalloc(sizeof *view * (count ? count : 1));
    for (size_t i = 0; i < count; i++) {
        view[i] = abi_point(area.x + points[i].x * area.width, area.y + points[i].y * area.height);
    }
    c.u.stroke.points = view;
    c.u.stroke.point_count = count;
    c.u.stroke.width = pd_maxf(width * area.width, 1.0f);
    c.u.stroke.color = abi_color(pd_color_from_argb(color));
    c.u.stroke.erase = erase;
    return c;
}

/* Rebuilds the draw list of a sketch. */
static void paint(drawings *d, pd_ctx *ctx, uint64_t id) {
    pd_rect area;
    if (!content(d, ctx, id, &area)) {
        return;
    }
    sketch *s = find_sketch(d, id);
    pd_draw_list list = {NULL, 0, 0};
    pam_desktop_draw_command group;
    memset(&group, 0, sizeof group);
    group.kind = PAM_DESKTOP_DRAW_PUSH_GROUP;
    group.u.push_group.clip = pd_view_rect(area);
    list_push(&list, group);
    for (size_t i = 0; i < s->strokes.len; i++) {
        const stroke *k = &s->strokes.items[i];
        list_push(&list, stroke_command(k->points, k->len, area, k->width, k->color, k->erase));
    }
    if (s->has_active) {
        uint32_t color;
        float width;
        bool erase;
        brush(ctx, id, area, &color, &width, &erase);
        list_push(&list, stroke_command(s->active, s->active_len, area, width, color, erase));
    }
    pam_desktop_draw_command pop;
    memset(&pop, 0, sizeof pop);
    pop.kind = PAM_DESKTOP_DRAW_POP_GROUP;
    list_push(&list, pop);
    push_drawing(ctx, id, list);
}

static void emit(drawings *d, pd_ctx *ctx, uint64_t id) {
    sketch *s = find_sketch(d, id);
    if (!s) {
        return;
    }
    encode_strokes(&s->strokes, &s->encoded);
    if (s->encoded.len > MAX_EVENT_BYTES) {
        fprintf(stderr,
                "[pam-desktop] drawing %llu exceeds the one MiB event limit; the change was not reported\n",
                (unsigned long long)id);
        return;
    }
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_CHANGE, PD_EVENT_CHANGE, (const uint8_t *)s->encoded.ptr, s->encoded.len);
}

/* Applies the properties of a sketch: the document and the clear and undo tokens. */
static void sync(drawings *d, pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_str value = pd_props_text_or_empty(props, PD_KEY_VALUE);
    int64_t clear = pd_props_integer_or(props, PD_KEY_DRAWING_CLEAR_REQUEST, 0);
    int64_t undo = pd_props_integer_or(props, PD_KEY_DRAWING_UNDO_REQUEST, 0);
    sketch *s = find_sketch(d, id);
    if (!s) {
        return;
    }
    s->dirty = false;
    if (!pd_str_eq(value, pd_string_view(&s->encoded))) {
        strokes_free(&s->strokes);
        s->strokes = decode_strokes(value);
        s->has_active = false;
        s->active_len = 0;
        if (d->has_capture && d->capture == id) {
            d->has_capture = false;
        }
        s->encoded.len = 0;
        pd_string_push_str(&s->encoded, value);
    }
    bool changed = false;
    if (!s->mounted) {
        /* Tokens present at mount are the baseline. */
        s->mounted = true;
        s->clear_token = clear;
        s->undo_token = undo;
    } else {
        if (clear != s->clear_token) {
            s->clear_token = clear;
            if (clear > 0 && (s->strokes.len > 0 || s->has_active)) {
                strokes_clear(&s->strokes);
                s->has_active = false;
                s->active_len = 0;
                changed = true;
            }
        }
        if (undo != s->undo_token) {
            s->undo_token = undo;
            if (undo > 0 && s->strokes.len > 0) {
                free(s->strokes.items[--s->strokes.len].points);
                changed = true;
            }
        }
    }
    if (changed) {
        emit(d, ctx, id);
    }
    paint(d, ctx, id);
}

void pd_drawings_after_commit(pd_controller *self, pd_ctx *ctx) {
    drawings *d = (drawings *)self;
    if (!d->dirty) {
        return;
    }
    d->dirty = false;
    float scale = ctx->scene->environment.scale;
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&d->canvases, &position, &id, &value)) {
        bool *dirty = value;
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        bool has_bitmap = node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_CANVAS_BITMAP, false);
        bitmap_space bitmap;
        if (has_bitmap) {
            bitmap = make_bitmap_space(node->frame, scale);
        }
        bitmap_space *previous = pd_idmap_get(&d->bitmaps, id);
        bool moved = has_bitmap ? !(previous && bitmap_eq(previous, &bitmap)) : previous != NULL;
        bool was_dirty = *dirty;
        *dirty = false;
        if (!was_dirty && !moved) {
            continue;
        }
        pd_draw_list commands = {NULL, 0, 0};
        if (node) {
            commands = pd_parse_canvas(pd_props_text_or_empty(pd_scene_node_props(node), PD_KEY_CANVAS_COMMANDS));
        }
        if (has_bitmap) {
            pam_desktop_draw_command first;
            memset(&first, 0, sizeof first);
            first.kind = PAM_DESKTOP_DRAW_BITMAP;
            first.u.bitmap.size.width = bitmap.size.width;
            first.u.bitmap.size.height = bitmap.size.height;
            first.u.bitmap.scale_x = bitmap.scale_x;
            first.u.bitmap.scale_y = bitmap.scale_y;
            list_push(&commands, first);
            memmove(&commands.items[1], &commands.items[0], sizeof(commands.items[0]) * (commands.len - 1));
            commands.items[0] = first;
            pd_idmap_insert(&d->bitmaps, id, &bitmap, NULL);
        } else {
            pd_idmap_remove(&d->bitmaps, id, NULL);
        }
        push_drawing(ctx, id, commands);
    }
    /* The sketches marked dirty, in map order, synced one by one. */
    size_t count = 0;
    uint64_t *dirty_ids = pd_xmalloc(sizeof(uint64_t) * (pd_idmap_len(&d->sketches) + 1));
    position = 0;
    while (pd_idmap_next(&d->sketches, &position, &id, &value)) {
        if ((*(sketch **)value)->dirty) {
            dirty_ids[count++] = id;
        }
    }
    for (size_t i = 0; i < count; i++) {
        sync(d, ctx, dirty_ids[i]);
    }
    free(dirty_ids);
}

void pd_drawings_set_natural_size(pd_controller *self, pd_ctx *ctx, uint64_t id, bool has_size, pd_size size) {
    drawings *d = (drawings *)self;
    sketch *s = find_sketch(d, id);
    if (!s) {
        return;
    }
    bool same = s->has_natural == has_size &&
                (!has_size || (s->natural.width == size.width && s->natural.height == size.height));
    if (!same) {
        s->has_natural = has_size;
        s->natural = has_size ? size : pd_size_new(0.0f, 0.0f);
        paint(d, ctx, id);
    }
}

/* Appends a pointer sample to the active stroke, unless it is too close to
 * the previous one. */
static void sample(drawings *d, uint64_t id, pd_rect area, pd_point local) {
    sketch *s = find_sketch(d, id);
    if (!s || !s->has_active || s->active_len >= MAX_POINTS) {
        return;
    }
    pd_point normal = pd_point_new(pd_clampf((local.x - area.x) / pd_maxf(area.width, 1.0f), 0.0f, 1.0f),
                                   pd_clampf((local.y - area.y) / pd_maxf(area.height, 1.0f), 0.0f, 1.0f));
    if (s->active_len > 0) {
        pd_point last = s->active[s->active_len - 1];
        float dx = (normal.x - last.x) * area.width, dy = (normal.y - last.y) * area.height;
        if (hypotf(dx, dy) < MIN_SAMPLE_DISTANCE) {
            return;
        }
    }
    PD_VEC_PUSH(s->active, s->active_len, s->active_cap, normal);
}

static void emit_native(pd_ctx *ctx, uint64_t id, bool conditional, int64_t event, float x, float y) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_integer(&map, "event", event);
    pd_wiremap_insert_float(&map, "x", (double)x);
    pd_wiremap_insert_float(&map, "y", (double)y);
    size_t len;
    uint8_t *payload = pd_wiremap_encode(&map, &len);
    if (conditional) {
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_NATIVE_EVENT, PD_EVENT_NATIVE, payload, len);
    } else {
        pd_ctx_emit(ctx, id, PD_EVENT_NATIVE, payload, len);
    }
    free(payload);
    pd_wiremap_free(&map);
}

void pd_drawings_flush(pd_controller *self, pd_ctx *ctx) {
    drawings *d = (drawings *)self;
    if (d->has_move) {
        uint64_t id = d->move_id;
        uint8_t *payload = d->move_payload;
        size_t len = d->move_len;
        d->move_payload = NULL;
        d->has_move = false;
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_NATIVE_EVENT, PD_EVENT_NATIVE, payload, len);
        free(payload);
    }
}

/* Native canvas hover/press events. Motion is coalesced per runtime drain. */
static void canvas_pointer(drawings *d, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    bool has_hit = false;
    uint64_t hit = 0;
    if (pointer->phase != PAM_DESKTOP_POINTER_CANCEL) {
        pd_node_id found;
        if (pd_scene_hit_test(ctx->scene, pd_point_new(pointer->position.x, pointer->position.y), &found) &&
            pd_idmap_contains(&d->canvases, found)) {
            const pd_scene_node *node = pd_scene_node_get(ctx->scene, found);
            if (node && pd_scene_node_handles(node, PD_KEY_ON_NATIVE_EVENT) &&
                pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true)) {
                has_hit = true;
                hit = found;
            }
        }
    }
    if (d->has_hovered != has_hit || (has_hit && d->hovered != hit)) {
        clear_move(d);
        if (d->has_hovered) {
            emit_native(ctx, d->hovered, true, 4, 0.0f, 0.0f);
        }
        d->has_hovered = has_hit;
        d->hovered = hit;
    }
    if (!has_hit) {
        return;
    }
    int64_t kind;
    if (pointer->phase == PAM_DESKTOP_POINTER_DOWN && pointer->button == PAM_DESKTOP_POINTER_PRIMARY) {
        kind = 1;
    } else if (pointer->phase == PAM_DESKTOP_POINTER_MOVE) {
        kind = 2;
    } else if (pointer->phase == PAM_DESKTOP_POINTER_UP && pointer->button == PAM_DESKTOP_POINTER_PRIMARY) {
        kind = 3;
    } else {
        return;
    }
    pd_point origin = pd_scene_window_origin(ctx->scene, hit);
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_integer(&map, "event", kind);
    pd_wiremap_insert_float(&map, "x", (double)(pointer->position.x - origin.x));
    pd_wiremap_insert_float(&map, "y", (double)(pointer->position.y - origin.y));
    size_t len;
    uint8_t *payload = pd_wiremap_encode(&map, &len);
    pd_wiremap_free(&map);
    if (pointer->phase == PAM_DESKTOP_POINTER_MOVE) {
        clear_move(d);
        d->has_move = true;
        d->move_id = hit;
        d->move_payload = payload;
        d->move_len = len;
    } else {
        pd_drawings_flush((pd_controller *)d, ctx);
        pd_ctx_emit(ctx, hit, PD_EVENT_NATIVE, payload, len);
        free(payload);
    }
}

bool pd_drawings_cancel(pd_controller *self, pd_ctx *ctx) {
    drawings *d = (drawings *)self;
    clear_move(d);
    if (d->has_hovered) {
        d->has_hovered = false;
        emit_native(ctx, d->hovered, true, 4, 0.0f, 0.0f);
    }
    if (!d->has_capture) {
        return false;
    }
    d->has_capture = false;
    uint64_t id = d->capture;
    sketch *s = find_sketch(d, id);
    if (s) {
        s->has_active = false;
        s->active_len = 0;
    }
    paint(d, ctx, id);
    return true;
}

bool pd_drawings_on_pointer(pd_controller *self, pd_ctx *ctx, const pam_desktop_pointer_event *pointer) {
    drawings *d = (drawings *)self;
    canvas_pointer(d, ctx, pointer);
    pd_point position = pd_point_new(pointer->position.x, pointer->position.y);
    if (d->has_capture) {
        uint64_t id = d->capture;
        pd_rect area;
        if (!content(d, ctx, id, &area)) {
            d->has_capture = false;
            return false;
        }
        pd_point origin = pd_scene_window_origin(ctx->scene, id);
        pd_point local = pd_point_new(position.x - origin.x, position.y - origin.y);
        if (pointer->phase == PAM_DESKTOP_POINTER_MOVE) {
            sample(d, id, area, local);
            paint(d, ctx, id);
        } else if (pointer->phase == PAM_DESKTOP_POINTER_UP && pointer->button == PAM_DESKTOP_POINTER_PRIMARY) {
            d->has_capture = false;
            sample(d, id, area, local);
            uint32_t color;
            float width;
            bool erase;
            brush(ctx, id, area, &color, &width, &erase);
            sketch *s = find_sketch(d, id);
            if (s && s->has_active) {
                stroke k = {color, width, erase, s->active, s->active_len};
                s->has_active = false;
                s->active = NULL;
                s->active_len = s->active_cap = 0;
                PD_VEC_PUSH(s->strokes.items, s->strokes.len, s->strokes.cap, k);
                if (s->strokes.len > MAX_STROKES) {
                    free(s->strokes.items[0].points);
                    memmove(&s->strokes.items[0], &s->strokes.items[1], sizeof(stroke) * (s->strokes.len - 1));
                    s->strokes.len--;
                }
            }
            emit(d, ctx, id);
            paint(d, ctx, id);
        } else if (pointer->phase == PAM_DESKTOP_POINTER_CANCEL) {
            /* Leaving the window keeps the stroke: the button is still held. */
            pd_drawings_cancel(self, ctx);
        }
        return true;
    }
    if (pointer->phase != PAM_DESKTOP_POINTER_DOWN || pointer->button != PAM_DESKTOP_POINTER_PRIMARY) {
        return false;
    }
    pd_node_id id;
    if (!pd_scene_hit_test(ctx->scene, position, &id)) {
        return false;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!find_sketch(d, id) || !(node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_ENABLED, true))) {
        return false;
    }
    pd_rect area;
    if (!content(d, ctx, id, &area)) {
        return false;
    }
    pd_point origin = pd_scene_window_origin(ctx->scene, id);
    pd_point local = pd_point_new(position.x - origin.x, position.y - origin.y);
    bool inside = local.x >= area.x && local.x <= pd_rect_right(area) && local.y >= area.y &&
                  local.y <= pd_rect_bottom(area);
    if (!inside) {
        return false;
    }
    sketch *s = find_sketch(d, id);
    s->has_active = true;
    s->active_len = 0;
    d->has_capture = true;
    d->capture = id;
    sample(d, id, area, local);
    paint(d, ctx, id);
    return true;
}

void pd_drawing_bitmap_space(pd_rect frame, float scale, pd_size *size, float *scale_x, float *scale_y) {
    bitmap_space space = make_bitmap_space(frame, scale);
    *size = space.size;
    *scale_x = space.scale_x;
    *scale_y = space.scale_y;
}

pd_rect pd_drawing_content_rect(pd_size view, bool has_natural, pd_size natural) {
    return content_rect(view, has_natural, natural);
}

void pd_drawing_normalize_strokes(pd_str json, pd_string *out) {
    strokes list = decode_strokes(json);
    encode_strokes(&list, out);
    strokes_free(&list);
}

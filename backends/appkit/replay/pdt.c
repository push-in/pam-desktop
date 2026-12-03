/* AppKit copy: from pam-desktop-s9-win32 backends/win32/replay/pdt.c (stage 9, commit 5907ac0),
   unchanged. The lead keeps one copy at merge time. */
/* Copied from pam-desktop-s6-gtk backends/gtk/replay/pdt.c (stage 6, commit 02302ad),
   unchanged but for the include lines (GLib replaced by glib_compat.h). */
/* `.pdt` reading for the C replay: the tokenizer of trace/codec.rs and the
   readers of the backend values of trace/types.rs, into the ABI structs of
   pam_desktop_backend.h. Everything read for one line lives in the reader's
   arena, freed with it. Also the event line writer (BackendEvent). */
#include "pdt.h"

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { T_OPEN, T_CLOSE, T_ATOM, T_STR } TokenKind;

typedef struct {
    TokenKind kind;
    char bracket;
    char *text; /* atom or decoded string, NUL-terminated (arena) */
    size_t len;
} Token;

struct PdtReader {
    GArray *tokens;
    guint at;
    GPtrArray *arena;
    char *error;
};

void *pdt_alloc(PdtReader *r, size_t size)
{
    void *memory = g_malloc0(size ? size : 1);
    g_ptr_array_add(r->arena, memory);
    return memory;
}

static bool fail(PdtReader *r, const char *format, ...) G_GNUC_PRINTF(2, 3);
static bool fail(PdtReader *r, const char *format, ...)
{
    if (!r->error) {
        va_list args;
        va_start(args, format);
        r->error = g_strdup_vprintf(format, args);
        va_end(args);
    }
    return false;
}

const char *pdt_error(const PdtReader *r) { return r->error ? r->error : "no error"; }

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

PdtReader *pdt_reader_new(const char *text, size_t len)
{
    PdtReader *r = g_new0(PdtReader, 1);
    r->tokens = g_array_new(FALSE, TRUE, sizeof(Token));
    r->arena = g_ptr_array_new_with_free_func(g_free);
    size_t i = 0;
    while (i < len) {
        char c = text[i];
        Token token = {0};
        if (c == ' ') {
            i++;
            continue;
        } else if (c == '{' || c == '[') {
            token.kind = T_OPEN;
            token.bracket = c;
            i++;
        } else if (c == '}' || c == ']') {
            token.kind = T_CLOSE;
            token.bracket = c;
            i++;
        } else if (c == '"') {
            i++;
            GString *value = g_string_new(NULL);
            bool closed = false;
            while (i < len) {
                char byte = text[i++];
                if (byte == '"') {
                    closed = true;
                    break;
                }
                if (byte != '\\') {
                    g_string_append_c(value, byte);
                    continue;
                }
                if (i >= len) {
                    break;
                }
                char escape = text[i++];
                switch (escape) {
                case '"': g_string_append_c(value, '"'); break;
                case '\\': g_string_append_c(value, '\\'); break;
                case 'n': g_string_append_c(value, '\n'); break;
                case 't': g_string_append_c(value, '\t'); break;
                case 'r': g_string_append_c(value, '\r'); break;
                case 'x': {
                    int high = i < len ? hex_digit(text[i]) : -1, low = i + 1 < len ? hex_digit(text[i + 1]) : -1;
                    if (high < 0 || low < 0) {
                        fail(r, "bad \\x escape");
                        break;
                    }
                    g_string_append_c(value, (char)(high * 16 + low));
                    i += 2;
                    break;
                }
                default: fail(r, "bad escape \\%c", escape); break;
                }
            }
            if (!closed)
                fail(r, "unterminated string");
            token.kind = T_STR;
            token.len = value->len;
            token.text = g_string_free(value, FALSE);
            g_ptr_array_add(r->arena, token.text);
        } else {
            size_t start = i;
            while (i < len && text[i] != ' ' && text[i] != '{' && text[i] != '}' && text[i] != '[' && text[i] != ']')
                i++;
            token.kind = T_ATOM;
            token.len = i - start;
            token.text = g_strndup(text + start, token.len);
            g_ptr_array_add(r->arena, token.text);
        }
        g_array_append_val(r->tokens, token);
    }
    return r;
}

void pdt_reader_free(PdtReader *r)
{
    if (!r)
        return;
    g_array_unref(r->tokens);
    g_ptr_array_unref(r->arena);
    g_free(r->error);
    g_free(r);
}

static Token *peek(PdtReader *r) { return r->at < r->tokens->len ? &g_array_index(r->tokens, Token, r->at) : NULL; }

static Token *next(PdtReader *r)
{
    Token *token = peek(r);
    if (!token) {
        fail(r, "unexpected end of line");
        return NULL;
    }
    r->at++;
    return token;
}

bool pdt_at_end(PdtReader *r) { return r->at >= r->tokens->len; }

bool pdt_open(PdtReader *r, char bracket)
{
    Token *token = next(r);
    if (!token)
        return false;
    if (token->kind != T_OPEN || token->bracket != bracket)
        return fail(r, "expected %c", bracket);
    return true;
}

bool pdt_close(PdtReader *r, char bracket)
{
    Token *token = next(r);
    if (!token)
        return false;
    if (token->kind != T_CLOSE || token->bracket != bracket)
        return fail(r, "expected %c", bracket);
    return true;
}

bool pdt_at_close(PdtReader *r)
{
    Token *token = peek(r);
    return !token || token->kind == T_CLOSE;
}

const char *pdt_peek_atom(PdtReader *r)
{
    Token *token = peek(r);
    return token && token->kind == T_ATOM ? token->text : NULL;
}

bool pdt_peek_none(PdtReader *r)
{
    const char *atom = pdt_peek_atom(r);
    return atom && strcmp(atom, "-") == 0;
}

/* Consumes a `-` when present: true when the value is None. */
static bool take_none(PdtReader *r)
{
    if (!pdt_peek_none(r))
        return false;
    r->at++;
    return true;
}

bool pdt_atom(PdtReader *r, const char **out)
{
    Token *token = next(r);
    if (!token)
        return false;
    if (token->kind != T_ATOM)
        return fail(r, "expected an atom");
    *out = token->text;
    return true;
}

#define TRY(x)                                                                                                 \
    do {                                                                                                       \
        if (!(x))                                                                                              \
            return false;                                                                                      \
    } while (0)

bool pdt_u64(PdtReader *r, uint64_t *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    char *end;
    errno = 0;
    unsigned long long value = strtoull(atom, &end, 10);
    if (*end || errno || atom[0] == '-')
        return fail(r, "bad unsigned %s", atom);
    *out = value;
    return true;
}

bool pdt_i64(PdtReader *r, int64_t *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    char *end;
    errno = 0;
    long long value = strtoll(atom, &end, 10);
    if (*end || errno)
        return fail(r, "bad integer %s", atom);
    *out = value;
    return true;
}

bool pdt_u32(PdtReader *r, uint32_t *out)
{
    uint64_t value;
    TRY(pdt_u64(r, &value));
    if (value > UINT32_MAX)
        return fail(r, "u32 out of range");
    *out = (uint32_t)value;
    return true;
}

static bool get_usize(PdtReader *r, size_t *out)
{
    uint64_t value;
    TRY(pdt_u64(r, &value));
    *out = (size_t)value;
    return true;
}

bool pdt_bool(PdtReader *r, bool *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    if (strcmp(atom, "1") == 0)
        *out = true;
    else if (strcmp(atom, "0") == 0)
        *out = false;
    else
        return fail(r, "bad bool %s", atom);
    return true;
}

bool pdt_f32(PdtReader *r, float *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    if (atom[0] != '#' || strlen(atom) != 9)
        return fail(r, "bad f32 %s", atom);
    uint32_t bits = (uint32_t)strtoul(atom + 1, NULL, 16);
    memcpy(out, &bits, sizeof bits);
    return true;
}

bool pdt_f64(PdtReader *r, double *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    if (strncmp(atom, "##", 2) != 0 || strlen(atom) != 18)
        return fail(r, "bad f64 %s", atom);
    uint64_t bits = (uint64_t)strtoull(atom + 2, NULL, 16);
    memcpy(out, &bits, sizeof bits);
    return true;
}

bool pdt_color(PdtReader *r, pam_desktop_color *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    if (atom[0] != '%' || strlen(atom) != 9)
        return fail(r, "bad color %s", atom);
    uint32_t value = (uint32_t)strtoul(atom + 1, NULL, 16);
    *out = (pam_desktop_color){(uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value};
    return true;
}

bool pdt_str(PdtReader *r, pam_desktop_str *out)
{
    Token *token = next(r);
    if (!token)
        return false;
    if (token->kind != T_STR)
        return fail(r, "expected a string");
    *out = (pam_desktop_str){token->text, token->len};
    return true;
}

bool pdt_hex(PdtReader *r, uint8_t **out, size_t *len)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    size_t digits = strlen(atom);
    if (atom[0] != 'x' || (digits - 1) % 2)
        return fail(r, "bad bytes");
    *len = (digits - 1) / 2;
    uint8_t *bytes = g_malloc(*len ? *len : 1);
    for (size_t i = 0; i < *len; i++) {
        int high = hex_digit(atom[1 + 2 * i]), low = hex_digit(atom[2 + 2 * i]);
        if (high < 0 || low < 0) {
            g_free(bytes);
            return fail(r, "bad bytes");
        }
        bytes[i] = (uint8_t)(high * 16 + low);
    }
    *out = bytes; /* owned by the caller (g_free) */
    return true;
}

static bool option_color(PdtReader *r, bool *has, pam_desktop_color *out)
{
    *has = !take_none(r);
    return !*has || pdt_color(r, out);
}

static bool option_f32(PdtReader *r, bool *has, float *out)
{
    *has = !take_none(r);
    return !*has || pdt_f32(r, out);
}

static bool option_u32(PdtReader *r, bool *has, uint32_t *out)
{
    *has = !take_none(r);
    return !*has || pdt_u32(r, out);
}

static bool option_bool(PdtReader *r, int8_t *out)
{
    if (take_none(r)) {
        *out = PAM_DESKTOP_UNSET;
        return true;
    }
    bool value;
    TRY(pdt_bool(r, &value));
    *out = value ? 1 : 0;
    return true;
}

/* An enum written as one of `names` (in the C enum's order). */
static bool name_of(PdtReader *r, const char *const *names, size_t count, const char *what, int *out)
{
    const char *atom;
    TRY(pdt_atom(r, &atom));
    for (size_t i = 0; i < count; i++)
        if (strcmp(names[i], atom) == 0) {
            *out = (int)i;
            return true;
        }
    return fail(r, "bad %s %s", what, atom);
}

#define ENUM(r, names, what, out)                                                                              \
    do {                                                                                                       \
        int value_;                                                                                            \
        TRY(name_of(r, names, G_N_ELEMENTS(names), what, &value_));                                            \
        *(out) = value_;                                                                                       \
    } while (0)

typedef bool (*Getter)(PdtReader *r, void *out);

/* `[a b c]` into an arena array of `size`-byte elements. */
static bool list(PdtReader *r, size_t size, Getter get, const void **items, size_t *count)
{
    TRY(pdt_open(r, '['));
    GArray *values = g_array_new(FALSE, TRUE, (guint)size);
    while (!pdt_at_close(r)) {
        g_array_set_size(values, values->len + 1);
        if (!get(r, values->data + (size_t)(values->len - 1) * size)) {
            g_array_unref(values);
            return false;
        }
    }
    *count = values->len;
    void *data = pdt_alloc(r, size * (values->len + 1));
    if (values->len)
        memcpy(data, values->data, size * values->len);
    g_array_unref(values);
    *items = data;
    return pdt_close(r, ']');
}

/* ---- geometry --------------------------------------------------------------- */

bool pdt_point(PdtReader *r, pam_desktop_point *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->x) && pdt_f32(r, &out->y) && pdt_close(r, '}');
}

bool pdt_size(PdtReader *r, pam_desktop_size *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->width) && pdt_f32(r, &out->height) && pdt_close(r, '}');
}

bool pdt_rect(PdtReader *r, pam_desktop_rect *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->x) && pdt_f32(r, &out->y) && pdt_f32(r, &out->width) &&
           pdt_f32(r, &out->height) && pdt_close(r, '}');
}

static bool insets(PdtReader *r, pam_desktop_insets *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->left) && pdt_f32(r, &out->top) && pdt_f32(r, &out->right) &&
           pdt_f32(r, &out->bottom) && pdt_close(r, '}');
}

static bool affine(PdtReader *r, pam_desktop_affine *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->a) && pdt_f32(r, &out->b) && pdt_f32(r, &out->c) &&
           pdt_f32(r, &out->d) && pdt_f32(r, &out->tx) && pdt_f32(r, &out->ty) && pdt_close(r, '}');
}

static bool modifiers(PdtReader *r, pam_desktop_modifiers *out)
{
    return pdt_open(r, '{') && pdt_bool(r, &out->shift) && pdt_bool(r, &out->control) && pdt_bool(r, &out->alt) &&
           pdt_bool(r, &out->meta) && pdt_close(r, '}');
}

static bool f32_array(PdtReader *r, float *out, size_t count)
{
    TRY(pdt_open(r, '['));
    for (size_t i = 0; i < count; i++)
        TRY(pdt_f32(r, &out[i]));
    return pdt_close(r, ']');
}

static const char *const VIEW_CLASSES[] = {"box", "scroll", "input", "text-area", "surface", "media", "web-view"};
static const char *const VERTICAL[] = {"top", "center", "bottom"};
static const char *const BORDER_STYLES[] = {"solid", "dashed", "dotted"};
static const char *const TEXT_ALIGN[] = {"start", "center", "end", "justify"};
static const char *const TEXT_WRAP[] = {"word", "word-char", "char"};
static const char *const ELLIPSIZE[] = {"tail", "head", "middle", "clip"};
static const char *const PURPOSES[] = {"text", "email", "number", "decimal", "phone", "url", "search"};
static const char *const CAPITALIZATION[] = {"none", "sentences", "words", "characters"};
static const char *const ROLES[] = {"generic",      "button",      "text-input", "image",        "switch",
                                    "slider",       "alert",       "checkbox",   "combo-box",    "heading",
                                    "link",         "menu",        "menu-bar",   "menu-item",    "progress-bar",
                                    "radio",        "radio-group", "scroll-bar", "search",       "spin-button",
                                    "summary",      "tab",         "tab-list",   "text",         "timer",
                                    "toggle-button", "toolbar",    "grid",       "list",         "list-item",
                                    "dialog"};
static const char *const CHECKED[] = {"unchecked", "checked", "mixed"};
static const char *const LIVE[] = {"off", "polite", "assertive"};
static const char *const IMAGE_FIT[] = {"cover", "contain", "fill", "center", "repeat"};
static const char *const MENU_ROLES[] = {"quit",          "about",       "preferences", "undo",     "redo",
                                         "cut",           "copy",        "paste",       "select-all", "minimize",
                                         "zoom",          "toggle-full-screen", "close-window", "hide",
                                         "hide-others",   "show-all"};
static const char *const CURSORS[] = {"default", "pointer", "text", "grab", "grabbing", "not-allowed",
                                      "crosshair", "wait", "move", "resize-horizontal", "resize-vertical"};

bool pdt_view_class(PdtReader *r, pam_desktop_view_class *out)
{
    ENUM(r, VIEW_CLASSES, "view class", out);
    return true;
}

bool pdt_cursor(PdtReader *r, pam_desktop_cursor *out)
{
    ENUM(r, CURSORS, "cursor", out);
    return true;
}

/* ---- style ------------------------------------------------------------------ */

static bool radii(PdtReader *r, pam_desktop_radii *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->top_left) && pdt_f32(r, &out->top_right) &&
           pdt_f32(r, &out->bottom_right) && pdt_f32(r, &out->bottom_left) && pdt_close(r, '}');
}

static bool border(PdtReader *r, pam_desktop_border *out)
{
    TRY(pdt_open(r, '{'));
    TRY(f32_array(r, out->widths, 4));
    TRY(pdt_open(r, '['));
    for (int i = 0; i < 4; i++)
        TRY(pdt_color(r, &out->colors[i]));
    TRY(pdt_close(r, ']'));
    ENUM(r, BORDER_STYLES, "border style", &out->style);
    return pdt_close(r, '}');
}

static bool gradient_stop(PdtReader *r, void *out)
{
    pam_desktop_gradient_stop *stop = out;
    return pdt_open(r, '{') && pdt_color(r, &stop->color) && pdt_f32(r, &stop->offset) && pdt_close(r, '}');
}

static bool length(PdtReader *r, float *value, bool *fraction)
{
    return pdt_open(r, '{') && pdt_f32(r, value) && pdt_bool(r, fraction) && pdt_close(r, '}');
}

static bool radial_extent(PdtReader *r, pam_desktop_gradient *g)
{
    const char *atom = pdt_peek_atom(r);
    if (!atom) {
        TRY(pdt_open(r, '{'));
        TRY(pdt_atom(r, &atom));
        if (strcmp(atom, "explicit") != 0)
            return fail(r, "bad radial extent %s", atom);
        g->extent = PAM_DESKTOP_RADIAL_EXPLICIT;
        TRY(length(r, &g->explicit_horizontal, &g->explicit_horizontal_fraction));
        TRY(length(r, &g->explicit_vertical, &g->explicit_vertical_fraction));
        return pdt_close(r, '}');
    }
    static const char *const EXTENTS[] = {"closest-side", "closest-corner", "farthest-side", "farthest-corner"};
    ENUM(r, EXTENTS, "radial extent", &g->extent);
    return true;
}

static bool gradient(PdtReader *r, void *out)
{
    pam_desktop_gradient *g = out;
    TRY(pdt_open(r, '{'));
    TRY(pdt_open(r, '{'));
    const char *shape;
    TRY(pdt_atom(r, &shape));
    if (strcmp(shape, "linear") == 0) {
        g->shape = PAM_DESKTOP_GRADIENT_LINEAR;
        TRY(pdt_f32(r, &g->angle));
    } else if (strcmp(shape, "linear-points") == 0) {
        g->shape = PAM_DESKTOP_GRADIENT_LINEAR_POINTS;
        TRY(pdt_point(r, &g->start) && pdt_point(r, &g->end));
    } else if (strcmp(shape, "radial") == 0) {
        g->shape = PAM_DESKTOP_GRADIENT_RADIAL;
        TRY(pdt_point(r, &g->center) && pdt_bool(r, &g->circle) && radial_extent(r, g));
    } else if (strcmp(shape, "conic") == 0) {
        g->shape = PAM_DESKTOP_GRADIENT_CONIC;
        TRY(pdt_point(r, &g->center) && pdt_f32(r, &g->angle));
    } else {
        return fail(r, "bad gradient shape %s", shape);
    }
    TRY(pdt_close(r, '}'));
    TRY(list(r, sizeof(pam_desktop_gradient_stop), gradient_stop, (const void **)&g->stops, &g->stop_count));
    TRY(pdt_bool(r, &g->repeating));
    return pdt_close(r, '}');
}

static bool shadow(PdtReader *r, void *out)
{
    pam_desktop_shadow *s = out;
    return pdt_open(r, '{') && pdt_point(r, &s->offset) && pdt_f32(r, &s->blur) && pdt_f32(r, &s->spread) &&
           pdt_color(r, &s->color) && pdt_bool(r, &s->inset) && pdt_close(r, '}');
}

static bool backdrop_box(PdtReader *r, void *out)
{
    pam_desktop_backdrop_box *b = out;
    TRY(pdt_open(r, '{'));
    TRY(pdt_rect(r, &b->rect) && radii(r, &b->radii));
    b->has_shadow = !take_none(r);
    if (b->has_shadow)
        TRY(shadow(r, &b->shadow));
    TRY(option_color(r, &b->has_fill, &b->fill));
    b->has_clip = !take_none(r);
    if (b->has_clip)
        TRY(pdt_rect(r, &b->clip));
    return pdt_close(r, '}');
}

bool pdt_decoration(PdtReader *r, pam_desktop_decoration *d)
{
    memset(d, 0, sizeof *d);
    TRY(pdt_open(r, '{'));
    TRY(pdt_color(r, &d->background));
    TRY(list(r, sizeof(pam_desktop_gradient), gradient, (const void **)&d->gradients, &d->gradient_count));
    TRY(radii(r, &d->radii) && border(r, &d->border));
    if (!take_none(r)) {
        pam_desktop_gradient *g = pdt_alloc(r, sizeof *g);
        TRY(gradient(r, g));
        d->border_gradient = g;
    }
    TRY(list(r, sizeof(pam_desktop_shadow), shadow, (const void **)&d->shadows, &d->shadow_count));
    TRY(pdt_bool(r, &d->clip) && pdt_f32(r, &d->blur));
    d->has_color_matrix = !take_none(r);
    if (d->has_color_matrix)
        TRY(f32_array(r, d->color_matrix, 20));
    TRY(pdt_f32(r, &d->backdrop_blur));
    TRY(list(r, sizeof(pam_desktop_backdrop_box), backdrop_box, (const void **)&d->backdrop_boxes,
             &d->backdrop_box_count));
    TRY(pdt_bool(r, &d->fill_composited));
    return pdt_close(r, '}');
}

bool pdt_layer(PdtReader *r, pam_desktop_layer_state *out)
{
    return pdt_open(r, '{') && pdt_f32(r, &out->opacity) && affine(r, &out->transform) &&
           pdt_bool(r, &out->visible) && pdt_close(r, '}');
}

/* ---- text ------------------------------------------------------------------- */

static bool font_spec(PdtReader *r, pam_desktop_font_spec *f)
{
    uint32_t weight;
    TRY(pdt_open(r, '{') && pdt_str(r, &f->family) && pdt_f32(r, &f->size) && pdt_u32(r, &weight) &&
        pdt_bool(r, &f->italic) && pdt_str(r, &f->features));
    f->weight = (uint16_t)weight;
    return pdt_close(r, '}');
}

static bool text_run(PdtReader *r, void *out)
{
    pam_desktop_text_run *run = out;
    TRY(pdt_open(r, '{') && pdt_str(r, &run->text) && font_spec(r, &run->font));
    TRY(option_color(r, &run->has_color, &run->color) && option_color(r, &run->has_background, &run->background));
    TRY(pdt_bool(r, &run->underline) && pdt_bool(r, &run->strikethrough) && pdt_f32(r, &run->letter_spacing));
    TRY(option_u32(r, &run->has_press, &run->press));
    return pdt_close(r, '}');
}

static bool inline_box(PdtReader *r, void *out)
{
    pam_desktop_inline_box *b = out;
    TRY(pdt_open(r, '{'));
    TRY(pdt_open(r, '{') && get_usize(r, &b->run_start) && get_usize(r, &b->run_end) && pdt_close(r, '}'));
    TRY(f32_array(r, b->padding, 4) && f32_array(r, b->border, 4));
    TRY(option_color(r, &b->has_border_color, &b->border_color) && pdt_f32(r, &b->radius));
    TRY(option_color(r, &b->has_background, &b->background));
    TRY(pdt_f32(r, &b->line_height) && pdt_bool(r, &b->inline_block));
    return pdt_close(r, '}');
}

bool pdt_text_block(PdtReader *r, pam_desktop_text_block *b)
{
    memset(b, 0, sizeof *b);
    TRY(pdt_open(r, '{'));
    TRY(list(r, sizeof(pam_desktop_text_run), text_run, (const void **)&b->runs, &b->run_count));
    TRY(list(r, sizeof(pam_desktop_inline_box), inline_box, (const void **)&b->boxes, &b->box_count));
    ENUM(r, TEXT_WRAP, "text wrap", &b->wrap);
    TRY(pdt_bool(r, &b->hyphens));
    ENUM(r, TEXT_ALIGN, "text align", &b->align);
    bool has_max_lines;
    TRY(option_u32(r, &has_max_lines, &b->max_lines));
    if (!has_max_lines)
        b->max_lines = 0;
    ENUM(r, ELLIPSIZE, "ellipsize", &b->ellipsize);
    TRY(pdt_f32(r, &b->line_height));
    b->has_shadow = !take_none(r);
    if (b->has_shadow)
        TRY(pdt_open(r, '{') && pdt_point(r, &b->shadow.offset) && pdt_f32(r, &b->shadow.radius) &&
            pdt_color(r, &b->shadow.color) && pdt_close(r, '}'));
    TRY(pdt_bool(r, &b->selectable) && pdt_bool(r, &b->antialiased));
    return pdt_close(r, '}');
}

bool pdt_text_content(PdtReader *r, pam_desktop_text_content *c)
{
    memset(c, 0, sizeof *c);
    TRY(pdt_open(r, '{') && pdt_text_block(r, &c->block) && insets(r, &c->insets));
    ENUM(r, VERTICAL, "vertical align", &c->vertical);
    TRY(pdt_bool(r, &c->is_inline));
    return pdt_close(r, '}');
}

bool pdt_text_geometry(PdtReader *r, pam_desktop_text_geometry *g)
{
    return pdt_open(r, '{') && pdt_f32(r, &g->wrap_width) && pdt_f32(r, &g->offset_x) && pdt_f32(r, &g->offset_y) &&
           pdt_f32(r, &g->height) && pdt_close(r, '}');
}

bool pdt_input_config(PdtReader *r, pam_desktop_input_config *c)
{
    memset(c, 0, sizeof *c);
    TRY(pdt_open(r, '{') && pdt_str(r, &c->placeholder));
    TRY(option_color(r, &c->has_placeholder_color, &c->placeholder_color) && font_spec(r, &c->font));
    TRY(option_color(r, &c->has_color, &c->color));
    ENUM(r, TEXT_ALIGN, "text align", &c->align);
    ENUM(r, VERTICAL, "vertical align", &c->vertical);
    TRY(insets(r, &c->insets) && pdt_f32(r, &c->letter_spacing));
    TRY(option_f32(r, &c->has_line_height, &c->line_height));
    TRY(pdt_bool(r, &c->antialiased) && pdt_bool(r, &c->secure) && pdt_bool(r, &c->editable) &&
        pdt_bool(r, &c->enabled));
    TRY(option_u32(r, &c->has_max_length, &c->max_length));
    ENUM(r, PURPOSES, "input purpose", &c->purpose);
    ENUM(r, CAPITALIZATION, "capitalization", &c->capitalization);
    TRY(pdt_bool(r, &c->spellcheck));
    TRY(option_color(r, &c->has_selection_color, &c->selection_color));
    TRY(option_color(r, &c->has_caret_color, &c->caret_color));
    TRY(pdt_bool(r, &c->caret_hidden) && pdt_bool(r, &c->context_menu_hidden) && pdt_bool(r, &c->select_on_focus) &&
        pdt_bool(r, &c->submit_on_enter));
    return pdt_close(r, '}');
}

static bool action(PdtReader *r, void *out)
{
    pam_desktop_accessibility_action *a = out;
    return pdt_open(r, '{') && pdt_str(r, &a->name) && pdt_str(r, &a->label) && pdt_close(r, '}');
}

bool pdt_accessibility(PdtReader *r, pam_desktop_accessibility *a)
{
    memset(a, 0, sizeof *a);
    TRY(pdt_open(r, '{'));
    ENUM(r, ROLES, "role", &a->role);
    TRY(pdt_bool(r, &a->hidden) && pdt_bool(r, &a->hide_descendants));
    TRY(pdt_str(r, &a->label) && pdt_str(r, &a->hint) && pdt_str(r, &a->identifier) && pdt_str(r, &a->value_text));
    a->has_range = !take_none(r);
    if (a->has_range)
        TRY(pdt_open(r, '{') && pdt_f32(r, &a->range[0]) && pdt_f32(r, &a->range[1]) && pdt_f32(r, &a->range[2]) &&
            pdt_close(r, '}'));
    if (take_none(r)) {
        a->checked = PAM_DESKTOP_UNSET;
    } else {
        int checked;
        TRY(name_of(r, CHECKED, G_N_ELEMENTS(CHECKED), "checked", &checked));
        a->checked = (int8_t)checked;
    }
    TRY(option_bool(r, &a->selected) && option_bool(r, &a->expanded));
    TRY(pdt_bool(r, &a->disabled) && pdt_bool(r, &a->busy));
    ENUM(r, LIVE, "live region", &a->live);
    TRY(list(r, sizeof(pam_desktop_accessibility_action), action, (const void **)&a->actions, &a->action_count));
    return pdt_close(r, '}');
}

/* ---- images, media, web -------------------------------------------------------- */

static void release_bytes(void *owner) { g_free(owner); }

bool pdt_image_source(PdtReader *r, pam_desktop_image_source *s)
{
    memset(s, 0, sizeof *s);
    const char *kind;
    TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
    if (strcmp(kind, "bytes") == 0) {
        uint8_t *bytes;
        size_t len;
        TRY(pdt_hex(r, &bytes, &len));
        s->kind = PAM_DESKTOP_IMAGE_SOURCE_BYTES;
        s->bytes = (pam_desktop_bytes){bytes, len, bytes, release_bytes};
        s->path = (pam_desktop_str){"", 0};
    } else if (strcmp(kind, "file") == 0) {
        s->kind = PAM_DESKTOP_IMAGE_SOURCE_FILE;
        TRY(pdt_str(r, &s->path));
    } else {
        return fail(r, "bad image source %s", kind);
    }
    return pdt_close(r, '}');
}

bool pdt_image_content(PdtReader *r, pam_desktop_image_content *c)
{
    memset(c, 0, sizeof *c);
    TRY(pdt_open(r, '{') && pdt_u64(r, &c->key));
    ENUM(r, IMAGE_FIT, "image fit", &c->fit);
    TRY(option_color(r, &c->has_tint, &c->tint) && option_color(r, &c->has_overlay, &c->overlay));
    TRY(insets(r, &c->insets) && pdt_f32(r, &c->opacity));
    return pdt_close(r, '}');
}

bool pdt_media_state(PdtReader *r, pam_desktop_media_state *s)
{
    memset(s, 0, sizeof *s);
    TRY(pdt_open(r, '{'));
    s->source = (pam_desktop_str){"", 0};
    if (!take_none(r)) {
        const char *kind;
        TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
        if (strcmp(kind, "url") == 0)
            s->source_kind = PAM_DESKTOP_MEDIA_SOURCE_URL;
        else if (strcmp(kind, "file") == 0)
            s->source_kind = PAM_DESKTOP_MEDIA_SOURCE_FILE;
        else
            return fail(r, "bad media source %s", kind);
        TRY(pdt_str(r, &s->source) && pdt_close(r, '}'));
    }
    TRY(pdt_bool(r, &s->playing));
    TRY(pdt_open(r, '{') && pdt_u32(r, &s->seek_serial) && pdt_f64(r, &s->seek_position) && pdt_close(r, '}'));
    TRY(pdt_bool(r, &s->controls) && pdt_bool(r, &s->looping) && pdt_bool(r, &s->muted));
    TRY(pdt_f32(r, &s->volume) && pdt_f32(r, &s->rate));
    ENUM(r, IMAGE_FIT, "image fit", &s->fit);
    return pdt_close(r, '}');
}

static bool get_str(PdtReader *r, void *out) { return pdt_str(r, out); }

bool pdt_web_view_state(PdtReader *r, pam_desktop_web_view_state *s)
{
    memset(s, 0, sizeof *s);
    TRY(pdt_open(r, '{'));
    s->source = (pam_desktop_str){"", 0};
    const char *atom = pdt_peek_atom(r);
    if (atom && strcmp(atom, "none") == 0) {
        r->at++;
        s->source_kind = PAM_DESKTOP_WEB_SOURCE_NONE;
    } else {
        const char *kind;
        TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
        if (strcmp(kind, "url") == 0)
            s->source_kind = PAM_DESKTOP_WEB_SOURCE_URL;
        else if (strcmp(kind, "html") == 0)
            s->source_kind = PAM_DESKTOP_WEB_SOURCE_HTML;
        else
            return fail(r, "bad web source %s", kind);
        TRY(pdt_str(r, &s->source) && pdt_close(r, '}'));
    }
    TRY(pdt_u32(r, &s->stop) && pdt_bool(r, &s->javascript) && pdt_bool(r, &s->dom_storage));
    TRY(pdt_str(r, &s->user_agent) && pdt_str(r, &s->injected_script) && pdt_bool(r, &s->inline_media));
    TRY(list(r, sizeof(pam_desktop_str), get_str, (const void **)&s->allowed_hosts.items, &s->allowed_hosts.count));
    TRY(pdt_bool(r, &s->scroll_enabled));
    return pdt_close(r, '}');
}

/* ---- drawings ------------------------------------------------------------------ */

static bool segment(PdtReader *r, void *out)
{
    pam_desktop_path_segment *s = out;
    const char *kind;
    TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
    if (strcmp(kind, "move") == 0) {
        s->kind = PAM_DESKTOP_SEGMENT_MOVE;
        TRY(pdt_point(r, &s->points[0]));
    } else if (strcmp(kind, "line") == 0) {
        s->kind = PAM_DESKTOP_SEGMENT_LINE;
        TRY(pdt_point(r, &s->points[0]));
    } else if (strcmp(kind, "cubic") == 0) {
        s->kind = PAM_DESKTOP_SEGMENT_CUBIC;
        TRY(pdt_point(r, &s->points[0]) && pdt_point(r, &s->points[1]) && pdt_point(r, &s->points[2]));
    } else if (strcmp(kind, "close") == 0) {
        s->kind = PAM_DESKTOP_SEGMENT_CLOSE;
    } else {
        return fail(r, "bad path segment %s", kind);
    }
    return pdt_close(r, '}');
}

static bool paint(PdtReader *r, pam_desktop_paint *p)
{
    const char *kind;
    TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
    if (strcmp(kind, "solid") == 0) {
        p->kind = PAM_DESKTOP_PAINT_SOLID;
        TRY(pdt_color(r, &p->start));
    } else if (strcmp(kind, "linear-gradient") == 0) {
        p->kind = PAM_DESKTOP_PAINT_LINEAR_GRADIENT;
        TRY(pdt_point(r, &p->from) && pdt_point(r, &p->to) && pdt_color(r, &p->start) && pdt_color(r, &p->end));
    } else {
        return fail(r, "bad paint %s", kind);
    }
    return pdt_close(r, '}');
}

static bool get_point(PdtReader *r, void *out) { return pdt_point(r, out); }

/* Called through Getter: a cast of pdt_u64 is undefined behaviour
   (-fsanitize=function). */
static bool get_u64(PdtReader *r, void *out) { return pdt_u64(r, out); }

static bool draw_command(PdtReader *r, void *out)
{
    pam_desktop_draw_command *c = out;
    const char *kind;
    TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
    if (strcmp(kind, "path") == 0) {
        c->kind = PAM_DESKTOP_DRAW_PATH;
        TRY(list(r, sizeof(pam_desktop_path_segment), segment, (const void **)&c->u.path.segments,
                 &c->u.path.segment_count));
        c->u.path.has_fill = !take_none(r);
        if (c->u.path.has_fill)
            TRY(paint(r, &c->u.path.fill));
        TRY(option_color(r, &c->u.path.has_stroke, &c->u.path.stroke) && pdt_f32(r, &c->u.path.width));
    } else if (strcmp(kind, "text") == 0) {
        c->kind = PAM_DESKTOP_DRAW_TEXT;
        TRY(pdt_str(r, &c->u.text.text) && pdt_point(r, &c->u.text.baseline) && font_spec(r, &c->u.text.font) &&
            pdt_color(r, &c->u.text.color));
        ENUM(r, TEXT_ALIGN, "text align", &c->u.text.align);
    } else if (strcmp(kind, "rect") == 0) {
        c->kind = PAM_DESKTOP_DRAW_RECT;
        TRY(pdt_rect(r, &c->u.rect.rect) && pdt_f32(r, &c->u.rect.radius) && pdt_color(r, &c->u.rect.color));
    } else if (strcmp(kind, "circle") == 0) {
        c->kind = PAM_DESKTOP_DRAW_CIRCLE;
        TRY(pdt_point(r, &c->u.circle.center) && pdt_f32(r, &c->u.circle.radius) &&
            pdt_color(r, &c->u.circle.color));
    } else if (strcmp(kind, "line") == 0) {
        c->kind = PAM_DESKTOP_DRAW_LINE;
        TRY(pdt_point(r, &c->u.line.from) && pdt_point(r, &c->u.line.to) && pdt_f32(r, &c->u.line.width) &&
            pdt_color(r, &c->u.line.color));
    } else if (strcmp(kind, "stroke") == 0) {
        c->kind = PAM_DESKTOP_DRAW_STROKE;
        TRY(list(r, sizeof(pam_desktop_point), get_point, (const void **)&c->u.stroke.points,
                 &c->u.stroke.point_count));
        TRY(pdt_f32(r, &c->u.stroke.width) && pdt_color(r, &c->u.stroke.color) && pdt_bool(r, &c->u.stroke.erase));
    } else if (strcmp(kind, "push-group") == 0) {
        c->kind = PAM_DESKTOP_DRAW_PUSH_GROUP;
        TRY(pdt_rect(r, &c->u.push_group.clip));
    } else if (strcmp(kind, "pop-group") == 0) {
        c->kind = PAM_DESKTOP_DRAW_POP_GROUP;
    } else if (strcmp(kind, "bitmap") == 0) {
        c->kind = PAM_DESKTOP_DRAW_BITMAP;
        TRY(pdt_size(r, &c->u.bitmap.size) && pdt_f32(r, &c->u.bitmap.scale_x) && pdt_f32(r, &c->u.bitmap.scale_y));
    } else {
        return fail(r, "bad draw command %s", kind);
    }
    return pdt_close(r, '}');
}

bool pdt_draw_commands(PdtReader *r, const pam_desktop_draw_command **out, size_t *count)
{
    return list(r, sizeof(pam_desktop_draw_command), draw_command, (const void **)out, count);
}

/* ---- scroll, windows, shell ------------------------------------------------------ */

bool pdt_scroll_config(PdtReader *r, pam_desktop_scroll_config *c)
{
    memset(c, 0, sizeof *c);
    TRY(pdt_open(r, '{') && pdt_bool(r, &c->horizontal) && pdt_bool(r, &c->both) && pdt_bool(r, &c->enabled) &&
        pdt_bool(r, &c->shows_indicators));
    TRY(option_f32(r, &c->has_scrollbar_thickness, &c->scrollbar_thickness));
    TRY(option_color(r, &c->has_scrollbar_color, &c->scrollbar_color));
    TRY(option_color(r, &c->has_scrollbar_track, &c->scrollbar_track));
    TRY(pdt_bool(r, &c->reserved_gutter) && pdt_f32(r, &c->thumb_inset));
    return pdt_close(r, '}');
}

bool pdt_window_config(PdtReader *r, pam_desktop_window_config *c)
{
    memset(c, 0, sizeof *c);
    TRY(pdt_open(r, '{') && pdt_str(r, &c->title) && pdt_size(r, &c->size));
    c->has_min_size = !take_none(r);
    if (c->has_min_size)
        TRY(pdt_size(r, &c->min_size));
    TRY(pdt_bool(r, &c->resizable) && pdt_bool(r, &c->decorated));
    TRY(option_u32(r, &c->has_parent, &c->parent));
    TRY(pdt_bool(r, &c->modal) && pdt_bool(r, &c->remember));
    return pdt_close(r, '}');
}

static bool accelerator(PdtReader *r, pam_desktop_accelerator *a)
{
    return pdt_open(r, '{') && modifiers(r, &a->modifiers) && pdt_str(r, &a->key) && pdt_close(r, '}');
}

static bool menu_node(PdtReader *r, void *out)
{
    pam_desktop_menu_node *n = out;
    const char *atom = pdt_peek_atom(r);
    n->id = n->label = (pam_desktop_str){"", 0};
    n->checked = n->role = PAM_DESKTOP_UNSET;
    if (atom && strcmp(atom, "separator") == 0) {
        r->at++;
        n->kind = PAM_DESKTOP_MENU_SEPARATOR;
        return true;
    }
    const char *kind;
    TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
    if (strcmp(kind, "item") == 0) {
        n->kind = PAM_DESKTOP_MENU_ITEM;
        TRY(pdt_str(r, &n->id) && pdt_str(r, &n->label));
        n->has_accelerator = !take_none(r);
        if (n->has_accelerator)
            TRY(accelerator(r, &n->accelerator));
        TRY(pdt_bool(r, &n->enabled) && option_bool(r, &n->checked));
        if (!take_none(r)) {
            int role;
            TRY(name_of(r, MENU_ROLES, G_N_ELEMENTS(MENU_ROLES), "menu role", &role));
            n->role = (int8_t)role;
        }
        TRY(pdt_bool(r, &n->destructive));
    } else if (strcmp(kind, "submenu") == 0) {
        n->kind = PAM_DESKTOP_MENU_SUBMENU;
        TRY(pdt_str(r, &n->label) && pdt_bool(r, &n->enabled));
        TRY(list(r, sizeof(pam_desktop_menu_node), menu_node, (const void **)&n->children, &n->child_count));
    } else {
        return fail(r, "bad menu node %s", kind);
    }
    return pdt_close(r, '}');
}

bool pdt_menu(PdtReader *r, pam_desktop_menu *out)
{
    return list(r, sizeof(pam_desktop_menu_node), menu_node, (const void **)&out->nodes, &out->count);
}

bool pdt_tray(PdtReader *r, pam_desktop_tray_config *t)
{
    memset(t, 0, sizeof *t);
    t->icon = (pam_desktop_str){"", 0};
    TRY(pdt_open(r, '{'));
    t->has_icon = !take_none(r);
    if (t->has_icon)
        TRY(pdt_str(r, &t->icon));
    TRY(pdt_str(r, &t->tooltip) && pdt_menu(r, &t->menu));
    return pdt_close(r, '}');
}

static bool shortcut(PdtReader *r, void *out)
{
    pam_desktop_shortcut *s = out;
    return pdt_open(r, '{') && pdt_str(r, &s->id) && accelerator(r, &s->accelerator) && pdt_bool(r, &s->global) &&
           pdt_close(r, '}');
}

bool pdt_shortcuts(PdtReader *r, const pam_desktop_shortcut **out, size_t *count)
{
    return list(r, sizeof(pam_desktop_shortcut), shortcut, (const void **)out, count);
}

bool pdt_window_command(PdtReader *r, pam_desktop_window_command *c)
{
    memset(c, 0, sizeof *c);
    c->text = (pam_desktop_str){"", 0};
    const char *atom = pdt_peek_atom(r);
    if (atom) {
        static const struct {
            const char *name;
            pam_desktop_window_command_kind kind;
        } UNITS[] = {{"minimize", PAM_DESKTOP_WINDOW_MINIMIZE}, {"maximize", PAM_DESKTOP_WINDOW_MAXIMIZE},
                     {"restore", PAM_DESKTOP_WINDOW_RESTORE},   {"focus", PAM_DESKTOP_WINDOW_FOCUS},
                     {"center", PAM_DESKTOP_WINDOW_CENTER},     {"show", PAM_DESKTOP_WINDOW_SHOW},
                     {"hide", PAM_DESKTOP_WINDOW_HIDE},         {"close", PAM_DESKTOP_WINDOW_CLOSE}};
        for (size_t i = 0; i < G_N_ELEMENTS(UNITS); i++)
            if (strcmp(UNITS[i].name, atom) == 0) {
                r->at++;
                c->kind = UNITS[i].kind;
                return true;
            }
        return fail(r, "bad window command %s", atom);
    }
    const char *kind;
    TRY(pdt_open(r, '{') && pdt_atom(r, &kind));
    if (strcmp(kind, "set-title") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_TITLE;
        TRY(pdt_str(r, &c->text));
    } else if (strcmp(kind, "set-size") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_SIZE;
        TRY(pdt_size(r, &c->size));
    } else if (strcmp(kind, "set-min-size") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_MIN_SIZE;
        TRY(pdt_size(r, &c->size));
    } else if (strcmp(kind, "set-resizable") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_RESIZABLE;
        TRY(pdt_bool(r, &c->flag));
    } else if (strcmp(kind, "set-full-screen") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_FULL_SCREEN;
        TRY(pdt_bool(r, &c->flag));
    } else if (strcmp(kind, "set-always-on-top") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_ALWAYS_ON_TOP;
        TRY(pdt_bool(r, &c->flag));
    } else if (strcmp(kind, "set-progress") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_PROGRESS;
        TRY(option_f32(r, &c->has_value, &c->progress));
    } else if (strcmp(kind, "set-badge") == 0) {
        c->kind = PAM_DESKTOP_WINDOW_SET_BADGE;
        TRY(option_u32(r, &c->has_value, &c->badge));
    } else {
        return fail(r, "bad window command %s", kind);
    }
    return pdt_close(r, '}');
}

bool pdt_ids(PdtReader *r, const pam_desktop_node_id **out, size_t *count)
{
    return list(r, sizeof(pam_desktop_node_id), get_u64, (const void **)out, count);
}

bool pdt_option_str(PdtReader *r, bool *has, pam_desktop_str *out)
{
    *has = !take_none(r);
    return !*has || pdt_str(r, out);
}

bool pdt_option_u64(PdtReader *r, bool *has, uint64_t *out)
{
    *has = !take_none(r);
    return !*has || pdt_u64(r, out);
}

bool pdt_option_u32(PdtReader *r, bool *has, uint32_t *out) { return option_u32(r, has, out); }

bool pdt_option_bool(PdtReader *r, int8_t *out) { return option_bool(r, out); }

bool pdt_option_pair_u32(PdtReader *r, bool *has, uint32_t *a, uint32_t *b)
{
    *has = !take_none(r);
    return !*has || (pdt_open(r, '{') && pdt_u32(r, a) && pdt_u32(r, b) && pdt_close(r, '}'));
}

bool pdt_take_none(PdtReader *r) { return take_none(r); }

/* ---- event writer (BackendEvent) ---------------------------------------------- */

static void space(GString *out)
{
    if (out->len && out->str[out->len - 1] != '{' && out->str[out->len - 1] != '[')
        g_string_append_c(out, ' ');
}

static void w_atom(GString *out, const char *atom)
{
    space(out);
    g_string_append(out, atom);
}

static void w_open(GString *out, char bracket)
{
    space(out);
    g_string_append_c(out, bracket);
}

static void w_close(GString *out, char bracket) { g_string_append_c(out, bracket); }

static void w_u64(GString *out, uint64_t value)
{
    space(out);
    g_string_append_printf(out, "%" PRIu64, value);
}

static void w_bool(GString *out, bool value) { w_atom(out, value ? "1" : "0"); }

static void w_f32(GString *out, float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    space(out);
    g_string_append_printf(out, "#%08x", bits);
}

static void w_f64(GString *out, double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    space(out);
    g_string_append_printf(out, "##%016" PRIx64, bits);
}

static void w_str(GString *out, pam_desktop_str text)
{
    space(out);
    g_string_append_c(out, '"');
    const char *p = text.ptr, *end = text.ptr + text.len;
    while (p < end) {
        const char *bad;
        if (g_utf8_validate(p, end - p, &bad)) {
            bad = end;
        }
        for (const char *c = p; c < bad; c++) {
            unsigned char byte = (unsigned char)*c;
            if (byte == '"')
                g_string_append(out, "\\\"");
            else if (byte == '\\')
                g_string_append(out, "\\\\");
            else if (byte == '\n')
                g_string_append(out, "\\n");
            else if (byte == '\t')
                g_string_append(out, "\\t");
            else if (byte == '\r')
                g_string_append(out, "\\r");
            else if (byte < 0x20 || byte == 0x7f)
                g_string_append_printf(out, "\\x%02x", byte);
            else
                g_string_append_c(out, (char)byte);
        }
        if (bad < end) {
            /* One invalid byte at a time, like the Rust writer. */
            g_string_append_printf(out, "\\x%02x", (unsigned char)*bad);
            p = bad + 1;
        } else {
            p = end;
        }
    }
    g_string_append_c(out, '"');
}

static void w_point(GString *out, pam_desktop_point p)
{
    w_open(out, '{');
    w_f32(out, p.x);
    w_f32(out, p.y);
    w_close(out, '}');
}

static void w_size(GString *out, pam_desktop_size s)
{
    w_open(out, '{');
    w_f32(out, s.width);
    w_f32(out, s.height);
    w_close(out, '}');
}

static void w_modifiers(GString *out, pam_desktop_modifiers m)
{
    w_open(out, '{');
    w_bool(out, m.shift);
    w_bool(out, m.control);
    w_bool(out, m.alt);
    w_bool(out, m.meta);
    w_close(out, '}');
}

static const char *const PHASES[] = {"begin", "update", "end", "cancel"};
static const char *const POINTER_PHASES[] = {"down", "up", "move", "cancel", "leave"};
static const char *const BUTTONS[] = {"primary", "secondary", "middle"};

char *pdt_event_line(const pam_desktop_backend_event *e)
{
    GString *out = g_string_new("< event");
    const typeof(e->u) *u = &e->u;
    switch (e->kind) {
    case PAM_DESKTOP_EVENT_POINTER:
        w_atom(out, "pointer");
        w_open(out, '{');
        w_u64(out, u->pointer.window);
        w_atom(out, POINTER_PHASES[u->pointer.phase]);
        w_point(out, u->pointer.position);
        w_atom(out, BUTTONS[u->pointer.button]);
        w_modifiers(out, u->pointer.modifiers);
        w_u64(out, u->pointer.click_count);
        w_u64(out, u->pointer.time_ms);
        w_close(out, '}');
        break;
    case PAM_DESKTOP_EVENT_KEY:
        w_atom(out, "key");
        w_open(out, '{');
        w_u64(out, u->key.window);
        w_bool(out, u->key.pressed);
        w_str(out, u->key.key);
        w_modifiers(out, u->key.modifiers);
        w_bool(out, u->key.repeat);
        w_close(out, '}');
        break;
    case PAM_DESKTOP_EVENT_BACK_REQUESTED:
        w_atom(out, "back-requested");
        w_u64(out, u->back_requested.window);
        break;
    case PAM_DESKTOP_EVENT_FOCUS_CHANGED:
        w_atom(out, "focus-changed");
        w_u64(out, u->focus_changed.id);
        w_bool(out, u->focus_changed.focused);
        break;
    case PAM_DESKTOP_EVENT_INPUT: {
        const pam_desktop_input_event *i = &u->input.event;
        w_atom(out, "input");
        w_u64(out, u->input.id);
        w_open(out, '{');
        switch (i->kind) {
        case PAM_DESKTOP_INPUT_EDITED:
            w_atom(out, "edited");
            w_str(out, i->text);
            w_open(out, '{');
            w_u64(out, i->start);
            w_u64(out, i->end);
            w_close(out, '}');
            break;
        case PAM_DESKTOP_INPUT_SELECTION_CHANGED:
            w_atom(out, "selection-changed");
            w_u64(out, i->start);
            w_u64(out, i->end);
            break;
        case PAM_DESKTOP_INPUT_KEY_PRESSED:
            w_atom(out, "key-pressed");
            w_str(out, i->text);
            break;
        case PAM_DESKTOP_INPUT_SUBMITTED: w_atom(out, "submitted"); break;
        case PAM_DESKTOP_INPUT_CONTENT_SIZE_CHANGED:
            w_atom(out, "content-size-changed");
            w_size(out, i->size);
            break;
        }
        w_close(out, '}');
        break;
    }
    case PAM_DESKTOP_EVENT_TEXT_COMMITTED:
        w_atom(out, "text-committed");
        w_u64(out, u->text_committed.id);
        w_str(out, u->text_committed.text);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_RESIZED:
        w_atom(out, "window-resized");
        w_u64(out, u->window_resized.window);
        w_size(out, u->window_resized.size);
        w_f32(out, u->window_resized.scale);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED:
        w_atom(out, "window-close-requested");
        w_u64(out, u->window_close_requested.window);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED:
        w_atom(out, "window-focus-changed");
        w_u64(out, u->window_focus_changed.window);
        w_bool(out, u->window_focus_changed.focused);
        break;
    case PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED: {
        const pam_desktop_window_state *s = &u->window_state_changed.state;
        w_atom(out, "window-state-changed");
        w_u64(out, u->window_state_changed.window);
        w_open(out, '{');
        w_bool(out, s->maximized);
        w_bool(out, s->minimized);
        w_bool(out, s->full_screen);
        w_bool(out, s->focused);
        w_close(out, '}');
        break;
    }
    case PAM_DESKTOP_EVENT_APPEARANCE_CHANGED:
        w_atom(out, "appearance-changed");
        w_bool(out, u->appearance_changed.dark);
        break;
    case PAM_DESKTOP_EVENT_METRICS_CHANGED: w_atom(out, "metrics-changed"); break;
    case PAM_DESKTOP_EVENT_FRAME:
        w_atom(out, "frame");
        w_u64(out, u->frame.time_ms);
        break;
    case PAM_DESKTOP_EVENT_WAKE: w_atom(out, "wake"); break;
    case PAM_DESKTOP_EVENT_SCROLL_CHANGED:
        w_atom(out, "scroll-changed");
        w_u64(out, u->scroll_changed.id);
        w_point(out, u->scroll_changed.offset);
        break;
    case PAM_DESKTOP_EVENT_WHEEL:
        w_atom(out, "wheel");
        w_u64(out, u->wheel.window);
        w_point(out, u->wheel.position);
        w_point(out, u->wheel.delta);
        w_modifiers(out, u->wheel.modifiers);
        break;
    case PAM_DESKTOP_EVENT_MAGNIFY:
    case PAM_DESKTOP_EVENT_ROTATE:
        w_atom(out, e->kind == PAM_DESKTOP_EVENT_MAGNIFY ? "magnify" : "rotate");
        w_u64(out, u->magnify.window);
        w_point(out, u->magnify.position);
        w_atom(out, PHASES[u->magnify.phase]);
        w_f32(out, u->magnify.value);
        break;
    case PAM_DESKTOP_EVENT_DRAG_FINISHED:
        w_atom(out, "drag-finished");
        w_u64(out, u->drag_finished.source);
        w_bool(out, u->drag_finished.dropped);
        break;
    case PAM_DESKTOP_EVENT_MEDIA: {
        const pam_desktop_media_event *m = &u->media.event;
        w_atom(out, "media");
        w_u64(out, u->media.id);
        w_open(out, '{');
        switch (m->kind) {
        case PAM_DESKTOP_MEDIA_READY:
            w_atom(out, "ready");
            w_u64(out, m->width);
            w_u64(out, m->height);
            w_f64(out, m->duration);
            break;
        case PAM_DESKTOP_MEDIA_RENDERED: w_atom(out, "rendered"); break;
        case PAM_DESKTOP_MEDIA_BUFFERING:
            w_atom(out, "buffering");
            w_bool(out, m->flag);
            break;
        case PAM_DESKTOP_MEDIA_ENDED: w_atom(out, "ended"); break;
        case PAM_DESKTOP_MEDIA_FAILED:
            w_atom(out, "failed");
            w_str(out, m->message);
            break;
        case PAM_DESKTOP_MEDIA_PLAYING:
            w_atom(out, "playing");
            w_bool(out, m->flag);
            break;
        }
        w_close(out, '}');
        break;
    }
    case PAM_DESKTOP_EVENT_WEB_VIEW: {
        const pam_desktop_web_view_event *v = &u->web_view.event;
        w_atom(out, "web-view");
        w_u64(out, u->web_view.id);
        w_open(out, '{');
        switch (v->kind) {
        case PAM_DESKTOP_WEB_VIEW_LOADED:
            w_atom(out, "loaded");
            w_str(out, v->url);
            break;
        case PAM_DESKTOP_WEB_VIEW_FAILED:
            w_atom(out, "failed");
            w_str(out, v->message);
            break;
        case PAM_DESKTOP_WEB_VIEW_BLOCKED:
            w_atom(out, "blocked");
            w_str(out, v->url);
            break;
        case PAM_DESKTOP_WEB_VIEW_MESSAGE:
            w_atom(out, "message");
            w_str(out, v->message);
            w_str(out, v->url);
            break;
        }
        w_close(out, '}');
        break;
    }
    case PAM_DESKTOP_EVENT_IMAGE_LOADED:
        w_atom(out, "image-loaded");
        w_u64(out, u->image_loaded.key);
        w_size(out, u->image_loaded.size);
        break;
    case PAM_DESKTOP_EVENT_IMAGE_FAILED:
        w_atom(out, "image-failed");
        w_u64(out, u->image_failed.key);
        w_str(out, u->image_failed.message);
        break;
    default:
        /* Input-driven kinds a replay without input does not produce. */
        g_string_append_printf(out, " # kind %d", (int)e->kind);
        break;
    }
    return g_string_free(out, FALSE);
}

/* AppKit copy: from pam-desktop-s9-win32 backends/win32/replay/glib_compat.h (stage 9, commit 5907ac0),
   unchanged. The lead keeps one copy at merge time. */
/* The few GLib calls of the GTK replay's pdt.c (stage 6), in plain C, so
 * the same reader builds with mingw-w64 without GLib. */
#ifndef PW32_GLIB_COMPAT_H
#define PW32_GLIB_COMPAT_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int guint;
typedef size_t gsize;
typedef char gchar;
typedef int gboolean;
#ifndef FALSE
#define FALSE 0
#define TRUE 1
#define G_N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))
#define G_GNUC_PRINTF(a, b) __attribute__((format(printf, a, b)))

#endif

#define g_free free
static inline void *g_malloc(size_t n) { return malloc(n ? n : 1); }
static inline void *g_malloc0(size_t n) { return calloc(1, n ? n : 1); }
#define g_new0(type, n) ((type *)calloc((n), sizeof(type)))
#define g_new(type, n) ((type *)malloc((n) * sizeof(type)))

static inline char *g_strndup(const char *s, size_t n)
{
    char *out = malloc(n + 1);
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

static inline char *g_strdup(const char *s) { return s ? g_strndup(s, strlen(s)) : NULL; }

static inline char *g_strdup_vprintf(const char *format, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    char *out = malloc((size_t)(n < 0 ? 0 : n) + 1);
    vsnprintf(out, (size_t)(n < 0 ? 0 : n) + 1, format, args);
    return out;
}

static inline char *g_strdup_printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    char *out = g_strdup_vprintf(format, args);
    va_end(args);
    return out;
}

static inline bool g_str_has_prefix(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* ---- GString ---- */
typedef struct GString {
    char *str;
    size_t len, cap;
} GString;

static inline void g_string_reserve_(GString *s, size_t extra)
{
    if (s->len + extra + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 32;
        while (cap < s->len + extra + 1)
            cap *= 2;
        s->str = realloc(s->str, cap);
        s->cap = cap;
    }
}

static inline GString *g_string_append_len(GString *s, const char *text, size_t n)
{
    g_string_reserve_(s, n);
    memcpy(s->str + s->len, text, n);
    s->len += n;
    s->str[s->len] = 0;
    return s;
}

static inline GString *g_string_append(GString *s, const char *text) { return g_string_append_len(s, text, strlen(text)); }

static inline GString *g_string_append_c(GString *s, char c) { return g_string_append_len(s, &c, 1); }

static inline GString *g_string_new(const char *init)
{
    GString *s = calloc(1, sizeof *s);
    g_string_reserve_(s, 0);
    s->str[0] = 0;
    if (init)
        g_string_append(s, init);
    return s;
}

static inline void g_string_append_printf(GString *s, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    char *text = g_strdup_vprintf(format, args);
    va_end(args);
    g_string_append(s, text);
    free(text);
}

static inline char *g_string_free(GString *s, bool free_segment)
{
    char *out = s->str;
    free(s);
    if (free_segment) {
        free(out);
        return NULL;
    }
    return out;
}

/* ---- GArray (zero-terminated FALSE, clear TRUE only) ---- */
typedef struct GArray {
    char *data;
    guint len;
    size_t element, cap;
} GArray;

static inline GArray *g_array_new(bool zero_terminated, bool clear, guint element)
{
    (void)zero_terminated;
    (void)clear;
    GArray *a = calloc(1, sizeof *a);
    a->element = element;
    return a;
}

static inline void g_array_set_size(GArray *a, guint len)
{
    if (len > a->cap) {
        size_t cap = a->cap ? a->cap : 8;
        while (cap < len)
            cap *= 2;
        a->data = realloc(a->data, cap * a->element);
        memset(a->data + a->cap * a->element, 0, (cap - a->cap) * a->element);
        a->cap = cap;
    }
    if (len > a->len)
        memset(a->data + (size_t)a->len * a->element, 0, (size_t)(len - a->len) * a->element);
    a->len = len;
}

#define g_array_append_val(a, v)                                                                                 \
    do {                                                                                                         \
        g_array_set_size((a), (a)->len + 1);                                                                     \
        memcpy((a)->data + (size_t)((a)->len - 1) * (a)->element, &(v), (a)->element);                           \
    } while (0)
#define g_array_index(a, type, i) (((type *)(void *)(a)->data)[(i)])

static inline void g_array_unref(GArray *a)
{
    free(a->data);
    free(a);
}

/* ---- GPtrArray ---- */
typedef struct GPtrArray {
    void **pdata;
    guint len;
    size_t cap;
    void (*free_func)(void *);
} GPtrArray;

static inline GPtrArray *g_ptr_array_new_with_free_func(void (*free_func)(void *))
{
    GPtrArray *a = calloc(1, sizeof *a);
    a->free_func = free_func;
    return a;
}

static inline void g_ptr_array_add(GPtrArray *a, void *p)
{
    if (a->len == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 16;
        a->pdata = realloc(a->pdata, a->cap * sizeof(void *));
    }
    a->pdata[a->len++] = p;
}

static inline void g_ptr_array_unref(GPtrArray *a)
{
    for (guint i = 0; i < a->len; i++)
        if (a->free_func)
            a->free_func(a->pdata[i]);
    free(a->pdata);
    free(a);
}

/* g_utf8_validate: false at the first invalid sequence (`*end` there). */
static inline bool g_utf8_validate(const char *text, ptrdiff_t max_len, const char **end)
{
    const unsigned char *s = (const unsigned char *)text, *stop = s + max_len;
    while (s < stop) {
        unsigned c = *s;
        size_t n;
        unsigned cp, min;
        if (c < 0x80) {
            s++;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            n = 2, cp = c & 0x1F, min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            n = 3, cp = c & 0x0F, min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            n = 4, cp = c & 0x07, min = 0x10000;
        } else {
            break;
        }
        if ((size_t)(stop - s) < n)
            break;
        size_t k = 1;
        for (; k < n; k++) {
            if ((s[k] & 0xC0) != 0x80)
                break;
            cp = (cp << 6) | (s[k] & 0x3F);
        }
        if (k < n || cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            break;
        s += n;
    }
    if (end)
        *end = (const char *)s;
    return s == stop;
}

#define G_N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))
#define G_GNUC_PRINTF(a, b) __attribute__((format(printf, a, b)))

#endif

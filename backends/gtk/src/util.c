/* Small helpers shared by the backend's modules. */
#include "gtk_backend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Positional notation of a value printed as "d.ddde[+-]x" digits. */
static char *positional(const char *scientific, char buffer[64])
{
    const char *p = scientific;
    bool negative = *p == '-';
    if (negative)
        p++;
    char digits[40];
    size_t n = 0;
    for (; *p && *p != 'e'; p++)
        if (*p >= '0' && *p <= '9' && n < sizeof digits - 1)
            digits[n++] = *p;
    digits[n] = 0;
    int exponent = *p == 'e' ? atoi(p + 1) : 0;
    while (n > 1 && digits[n - 1] == '0')
        digits[--n] = 0;
    char *out = buffer;
    if (negative)
        *out++ = '-';
    int point = exponent + 1; /* digits before the point */
    if (point <= 0) {
        *out++ = '0';
        *out++ = '.';
        for (int i = 0; i < -point; i++)
            *out++ = '0';
        memcpy(out, digits, n);
        out += n;
    } else if ((size_t)point >= n) {
        memcpy(out, digits, n);
        out += n;
        for (size_t i = n; i < (size_t)point; i++)
            *out++ = '0';
    } else {
        memcpy(out, digits, (size_t)point);
        out += point;
        *out++ = '.';
        memcpy(out, digits + point, n - (size_t)point);
        out += n - (size_t)point;
    }
    *out = 0;
    return buffer;
}

char *pgtk_fmt_f32(float value, char buffer[64])
{
    if (isnan(value))
        return strcpy(buffer, "NaN");
    if (isinf(value))
        return strcpy(buffer, value < 0 ? "-inf" : "inf");
    if (value == 0.0f)
        return strcpy(buffer, signbit(value) ? "-0" : "0");
    char scientific[64];
    for (int precision = 0; precision < 12; precision++) {
        snprintf(scientific, sizeof scientific, "%.*e", precision, (double)value);
        if (strtof(scientific, NULL) == value)
            break;
    }
    return positional(scientific, buffer);
}

char *pgtk_fmt_f64(double value, char buffer[64])
{
    if (isnan(value))
        return strcpy(buffer, "NaN");
    if (isinf(value))
        return strcpy(buffer, value < 0 ? "-inf" : "inf");
    if (value == 0.0)
        return strcpy(buffer, signbit(value) ? "-0" : "0");
    char scientific[64];
    for (int precision = 0; precision < 20; precision++) {
        snprintf(scientific, sizeof scientific, "%.*e", precision, value);
        if (strtod(scientific, NULL) == value)
            break;
    }
    return positional(scientific, buffer);
}

char *pgtk_trim_dup(const char *text)
{
    /* Rust str::trim: Unicode White_Space; ASCII covers what the backend
       trims (CSS lists, names). */
    return g_strstrip(g_strdup(text));
}

typedef struct {
    void (*function)(gpointer data);
    gpointer data;
    GDestroyNotify destroy;
} Once;

static gboolean run_once(gpointer data)
{
    Once *once = data;
    once->function(once->data);
    return G_SOURCE_REMOVE;
}

static void once_free(gpointer data)
{
    Once *once = data;
    if (once->destroy)
        once->destroy(once->data);
    g_free(once);
}

static Once *once_new(void (*function)(gpointer data), gpointer data, GDestroyNotify destroy)
{
    Once *once = g_new(Once, 1);
    once->function = function;
    once->data = data;
    once->destroy = destroy;
    return once;
}

guint pgtk_timeout_once(guint ms, void (*function)(gpointer data), gpointer data)
{
    return g_timeout_add_full(G_PRIORITY_DEFAULT, ms, run_once, once_new(function, data, NULL), once_free);
}

guint pgtk_timeout_once_full(guint ms, void (*function)(gpointer data), gpointer data, GDestroyNotify destroy)
{
    return g_timeout_add_full(G_PRIORITY_DEFAULT, ms, run_once, once_new(function, data, destroy), once_free);
}

guint pgtk_idle_once(gint priority, void (*function)(gpointer data), gpointer data)
{
    return g_idle_add_full(priority, run_once, once_new(function, data, NULL), once_free);
}

guint pgtk_idle_once_full(gint priority, void (*function)(gpointer data), gpointer data, GDestroyNotify destroy)
{
    return g_idle_add_full(priority, run_once, once_new(function, data, destroy), once_free);
}

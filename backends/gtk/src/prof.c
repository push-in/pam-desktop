/* Time spent in backend calls between two painted frames
   (PAM_DESKTOP_PROFILE=1). Port of crates/pam-desktop-gtk/src/prof.rs. */
#include "gtk_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    gint64 spent_us;
    guint32 calls;
} Total;

static Total *spent;
static size_t spent_len, spent_cap;

bool pgtk_prof_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("PAM_DESKTOP_PROFILE");
        enabled = value && strcmp(value, "1") == 0;
    }
    return enabled;
}

PgtkSpan pgtk_span_new(const char *name)
{
    PgtkSpan span = {NULL, 0};
    if (pgtk_prof_enabled()) {
        span.name = name;
        span.started = g_get_monotonic_time();
    }
    return span;
}

void pgtk_span_drop(PgtkSpan *span)
{
    if (!span->name)
        return;
    gint64 elapsed = g_get_monotonic_time() - span->started;
    for (size_t i = 0; i < spent_len; i++) {
        if (spent[i].name == span->name) {
            spent[i].spent_us += elapsed;
            spent[i].calls += 1;
            span->name = NULL;
            return;
        }
    }
    if (spent_len == spent_cap) {
        spent_cap = spent_cap ? spent_cap * 2 : 16;
        spent = g_realloc_n(spent, spent_cap, sizeof *spent);
    }
    spent[spent_len++] = (Total){span->name, elapsed, 1};
    span->name = NULL;
}

static int heaviest_first(const void *a, const void *b)
{
    gint64 x = ((const Total *)a)->spent_us, y = ((const Total *)b)->spent_us;
    return (x < y) - (x > y);
}

char *pgtk_prof_report(void)
{
    Total *totals = spent;
    size_t len = spent_len;
    spent = NULL;
    spent_len = spent_cap = 0;
    gint64 total = 0;
    for (size_t i = 0; i < len; i++)
        total += totals[i].spent_us;
    if (total < 2000) {
        g_free(totals);
        return NULL;
    }
    /* Rust's sort_by_key is stable: keep insertion order among equals. */
    for (size_t i = 1; i < len; i++) {
        Total item = totals[i];
        size_t j = i;
        while (j > 0 && heaviest_first(&totals[j - 1], &item) > 0) {
            totals[j] = totals[j - 1];
            j--;
        }
        totals[j] = item;
    }
    GString *out = g_string_new(NULL);
    char number[G_ASCII_DTOSTR_BUF_SIZE];
    g_string_append_printf(out, "%s ms: ", g_ascii_formatd(number, sizeof number, "%.1f", (double)total / 1000.0));
    for (size_t i = 0; i < len && i < 8; i++) {
        if (i)
            g_string_append(out, ", ");
        g_string_append_printf(out, "%s %s\xC3\x97%u", totals[i].name,
                               g_ascii_formatd(number, sizeof number, "%.1f", (double)totals[i].spent_us / 1000.0),
                               totals[i].calls);
    }
    g_free(totals);
    return g_string_free(out, FALSE);
}

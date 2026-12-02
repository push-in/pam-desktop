/* Development frame dump (frame_dump.rs). */
#include "pd_frame_dump.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_names.h"
#include "pd_scene.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

/* Characters of text kept per node: enough to match it with the DOM. */
#define TEXT_LIMIT 120

/* ---- JSON output as serde_json writes it ------------------------------------- */

void pd_json_write_str(pd_string *out, pd_str text) {
    static const char hex[] = "0123456789abcdef";
    pd_string_push(out, "\"", 1);
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        const char *escape = NULL;
        char unicode[6];
        switch (c) {
        case '"': escape = "\\\""; break;
        case '\\': escape = "\\\\"; break;
        case '\b': escape = "\\b"; break;
        case '\f': escape = "\\f"; break;
        case '\n': escape = "\\n"; break;
        case '\r': escape = "\\r"; break;
        case '\t': escape = "\\t"; break;
        default:
            if (c < 0x20) {
                unicode[0] = '\\';
                unicode[1] = 'u';
                unicode[2] = '0';
                unicode[3] = '0';
                unicode[4] = hex[c >> 4];
                unicode[5] = hex[c & 0xF];
            }
            break;
        }
        if (escape || c < 0x20) {
            pd_string_push(out, text.ptr + start, i - start);
            if (escape) {
                pd_string_push(out, escape, strlen(escape));
            } else {
                pd_string_push(out, unicode, 6);
            }
            start = i + 1;
        }
    }
    pd_string_push(out, text.ptr + start, text.len - start);
    pd_string_push(out, "\"", 1);
}

/* Whether "d.ddd" × 10^exp10 parses back to `value`. */
static bool round_trips(const char *digits, size_t n, int exp10, double value) {
    char rebuilt[64];
    size_t r = 0;
    rebuilt[r++] = digits[0];
    if (n > 1) {
        rebuilt[r++] = '.';
        memcpy(rebuilt + r, digits + 1, n - 1);
        r += n - 1;
    }
    r += (size_t)snprintf(rebuilt + r, sizeof rebuilt - r, "e%d", exp10);
    double back;
    return pd_parse_f64(pd_str_make(rebuilt, r), &back) && back == value;
}

/* The n-digit neighbour one unit in the last place up or down. */
static void neighbour(const char *digits, size_t n, int exp10, int step, char *out, int *out_exp) {
    memcpy(out, digits, n);
    *out_exp = exp10;
    size_t i = n;
    if (step > 0) {
        while (i > 0 && out[i - 1] == '9') {
            out[--i] = '0';
        }
        if (i == 0) { /* 9.99 -> 1.00e+1 */
            out[0] = '1';
            *out_exp = exp10 + 1;
        } else {
            out[i - 1]++;
        }
    } else {
        while (i > 0 && out[i - 1] == '0') {
            out[--i] = '9';
        }
        out[i - 1]--;
        if (out[0] == '0') { /* 1.00 -> 9.90e-1 */
            memmove(out, out + 1, n - 1);
            out[n - 1] = '0';
            *out_exp = exp10 - 1;
        }
    }
}

/* Shortest digits that round-trip (`digits`, no leading zeros) and the
 * decimal exponent of the first digit, like Schubfach (zmij): among the
 * shortest candidates inside the rounding interval, the one closest to the
 * exact value. printf's correctly rounded candidate is the closest; when it
 * falls outside the interval (asymmetric at powers of two, e.g. 2^-24 is
 * 5.960464477539063e-8, not ...062) a neighbour may still be inside. */
static size_t shortest_digits(double value, char digits[24], int *exponent) {
    char buffer[64];
    for (int precision = 1; precision <= 17; precision++) {
        snprintf(buffer, sizeof buffer, "%.*e", precision - 1, value);
        /* Digits and exponent, whatever the locale's decimal point. */
        size_t n = 0;
        const char *p = buffer;
        while (*p && *p != 'e' && *p != 'E') {
            if (*p >= '0' && *p <= '9') {
                digits[n++] = *p;
            }
            p++;
        }
        int exp10 = *p ? atoi(p + 1) : 0;
        bool found = round_trips(digits, n, exp10, value);
        for (int step = 1; !found && step >= -1; step -= 2) {
            char other[24];
            int other_exp;
            neighbour(digits, n, exp10, step, other, &other_exp);
            if (round_trips(other, n, other_exp, value)) {
                memcpy(digits, other, n);
                exp10 = other_exp;
                found = true;
            }
        }
        if (found) {
            while (n > 1 && digits[n - 1] == '0') {
                n--;
            }
            digits[n] = '\0';
            *exponent = exp10;
            return n;
        }
    }
    digits[0] = '0';
    digits[1] = '\0';
    *exponent = 0;
    return 1;
}

void pd_json_write_f64(pd_string *out, double value) {
    if (!isfinite(value)) {
        pd_string_push(out, "null", 4);
        return;
    }
    if (signbit(value)) {
        pd_string_push(out, "-", 1);
        value = -value;
    }
    if (value == 0.0) {
        pd_string_push(out, "0.0", 3);
        return;
    }
    char digits[24];
    int first;
    size_t length = shortest_digits(value, digits, &first);
    /* serde_json 1.0.154 formats with zmij: value = digits × 10^k, the point
     * after `kk` digits; scientific beyond -5..=15 with a signed exponent. */
    int k = first - (int)length + 1;
    int kk = (int)length + k;
    char buffer[64];
    if (0 <= k && kk <= 16) {
        pd_string_push(out, digits, length);
        for (int i = 0; i < k; i++) {
            pd_string_push(out, "0", 1);
        }
        pd_string_push(out, ".0", 2);
    } else if (0 < kk && kk <= 16) {
        pd_string_push(out, digits, (size_t)kk);
        pd_string_push(out, ".", 1);
        pd_string_push(out, digits + kk, length - (size_t)kk);
    } else if (-5 < kk && kk <= 0) {
        pd_string_push(out, "0.", 2);
        for (int i = 0; i < -kk; i++) {
            pd_string_push(out, "0", 1);
        }
        pd_string_push(out, digits, length);
    } else if (length == 1) {
        int n = snprintf(buffer, sizeof buffer, "%ce%+d", digits[0], kk - 1);
        pd_string_push(out, buffer, (size_t)n);
    } else {
        pd_string_push(out, digits, 1);
        pd_string_push(out, ".", 1);
        pd_string_push(out, digits + 1, length - 1);
        int n = snprintf(buffer, sizeof buffer, "e%+d", kk - 1);
        pd_string_push(out, buffer, (size_t)n);
    }
}

static void write_u64(pd_string *out, uint64_t value) {
    char buffer[24];
    int n = snprintf(buffer, sizeof buffer, "%llu", (unsigned long long)value);
    pd_string_push(out, buffer, (size_t)n);
}

static void write_floats(pd_string *out, const float *values, size_t count) {
    pd_string_push(out, "[", 1);
    for (size_t i = 0; i < count; i++) {
        if (i) {
            pd_string_push(out, ",", 1);
        }
        pd_json_write_f64(out, (double)values[i]);
    }
    pd_string_push(out, "]", 1);
}

static void write_rect(pd_string *out, pd_rect r) {
    float values[4] = {r.x, r.y, r.width, r.height};
    write_floats(out, values, 4);
}

#define KEY(out, name) pd_string_push((out), "\"" name "\":", sizeof(name) + 2)

/* serde_json without `preserve_order` keeps object keys sorted. */
void pd_frame_dump_document(const pd_scene *scene, uint64_t window, pd_string *out) {
    float scale = scene->environment.scale;
    size_t count;
    pd_node_id *order = pd_scene_nodes_in_order(scene, &count);
    pd_string_push(out, "{", 1);
    KEY(out, "nodes");
    pd_string_push(out, "[", 1);
    bool first = true;
    for (size_t i = 0; i < count; i++) {
        pd_node_id id = order[i];
        const pd_scene_node *node = pd_scene_node_get(scene, id);
        if (!node) {
            continue;
        }
        if (!first) {
            pd_string_push(out, ",", 1);
        }
        first = false;
        pd_point origin = pd_scene_window_origin(scene, id);
        pd_rect layout = pd_rect_new(origin.x, origin.y, node->frame.width, node->frame.height);
        pd_props props = pd_scene_node_props(node);
        pd_insets insets;
        bool has_content = pd_scene_text_insets(scene, id, &insets);
        pd_decoration decoration = pd_decoration_resolve(node->kind, props);
        pd_radii radii = decoration.radii;
        pd_decoration_free(&decoration);

        pd_string_push(out, "{", 1);
        KEY(out, "content");
        if (has_content) {
            write_rect(out, pd_rect_new(layout.x + insets.left, layout.y + insets.top,
                                        pd_maxf(layout.width - pd_insets_horizontal(insets), 0.0f),
                                        pd_maxf(layout.height - pd_insets_vertical(insets), 0.0f)));
        } else {
            pd_string_push(out, "null", 4);
        }
        pd_string_push(out, ",", 1);
        KEY(out, "id");
        write_u64(out, id);
        pd_string_push(out, ",", 1);
        KEY(out, "kind");
        const char *kind = pd_node_kind_name(node->kind);
        pd_json_write_str(out, pd_str_c(kind ? kind : "Unknown"));
        pd_string_push(out, ",", 1);
        KEY(out, "label");
        pd_json_write_str(out, pd_props_text_or_empty(props, PD_KEY_ACCESSIBILITY_LABEL));
        pd_string_push(out, ",", 1);
        KEY(out, "layout");
        write_rect(out, layout);
        pd_string_push(out, ",", 1);
        KEY(out, "painted");
        write_rect(out, pd_rect_snapped(layout, scale));
        pd_string_push(out, ",", 1);
        KEY(out, "parent");
        write_u64(out, node->parent);
        pd_string_push(out, ",", 1);
        KEY(out, "radius");
        float corners[4] = {radii.top_left, radii.top_right, radii.bottom_right, radii.bottom_left};
        write_floats(out, corners, 4);
        pd_string_push(out, ",", 1);
        KEY(out, "testId");
        pd_json_write_str(out, pd_props_text_or_empty(props, PD_KEY_TEST_ID));
        pd_string_push(out, ",", 1);
        KEY(out, "text");
        pd_string text = {NULL, 0, 0};
        if (pd_scene_plain_text(scene, id, &text)) {
            size_t offset = 0, characters = 0;
            while (offset < text.len && characters < TEXT_LIMIT) {
                pd_utf8_next(text.ptr, text.len, &offset);
                characters++;
            }
            pd_json_write_str(out, pd_str_make(text.ptr ? text.ptr : "", offset));
        } else {
            pd_string_push(out, "null", 4);
        }
        pd_string_free(&text);
        pd_string_push(out, "}", 1);
    }
    free(order);
    pd_string_push(out, "],", 2);
    KEY(out, "scale");
    pd_json_write_f64(out, (double)scale);
    pd_string_push(out, ",", 1);
    KEY(out, "window");
    write_u64(out, window);
    pd_string_push(out, "}", 1);
}

/* ---- target ------------------------------------------------------------------ */

static char *target_path;

static void read_target(void) {
#if defined(_WIN32)
    /* Wide environment, converted to UTF-8 (paths are UTF-8 on Windows). */
    DWORD size = GetEnvironmentVariableW(L"PAM_DESKTOP_DUMP_FRAMES", NULL, 0);
    if (size > 1) {
        wchar_t *wide = pd_xmalloc(sizeof(wchar_t) * size);
        GetEnvironmentVariableW(L"PAM_DESKTOP_DUMP_FRAMES", wide, size);
        int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
        if (bytes > 1) {
            target_path = pd_xmalloc((size_t)bytes);
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, target_path, bytes, NULL, NULL);
        }
        free(wide);
    }
#else
    const char *value = getenv("PAM_DESKTOP_DUMP_FRAMES");
    if (value && *value) {
        target_path = pd_xstrndup(value, strlen(value));
    }
#endif
}

#if defined(_WIN32)
static INIT_ONCE target_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK read_target_once(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once;
    (void)parameter;
    (void)context;
    read_target();
    return TRUE;
}
static const char *target(void) {
    InitOnceExecuteOnce(&target_once, read_target_once, NULL, NULL);
    return target_path;
}
#else
static pthread_once_t target_once = PTHREAD_ONCE_INIT;
static const char *target(void) {
    pthread_once(&target_once, read_target);
    return target_path;
}
#endif

bool pd_frame_dump_enabled(void) { return target() != NULL; }

/* Rust `Path::with_extension("tmp")`. */
static void with_extension(pd_str path, pd_string *out) {
    size_t name = path.len;
    while (name > 0 && path.ptr[name - 1] != '/'
#if defined(_WIN32)
           && path.ptr[name - 1] != '\\'
#endif
    ) {
        name--;
    }
    size_t end = path.len;
    size_t dot = end;
    for (size_t i = end; i > name; i--) {
        if (path.ptr[i - 1] == '.') {
            dot = i - 1;
            break;
        }
    }
    /* A leading dot (".profile") is not an extension; "a." has an empty one. */
    if (dot == end || dot == name) {
        pd_string_push(out, path.ptr, path.len);
    } else {
        pd_string_push(out, path.ptr, dot);
    }
    pd_string_push(out, ".tmp", 4);
}

void pd_frame_dump_write(const pd_scene *scene, uint64_t window) {
    const char *raw = target();
    if (!raw) {
        return;
    }
    static bool reported;
    pd_string path = {NULL, 0, 0};
    char number[24];
    snprintf(number, sizeof number, "%llu", (unsigned long long)window);
    for (const char *p = raw; *p;) {
        if (strncmp(p, "{window}", 8) == 0) {
            pd_string_push(&path, number, strlen(number));
            p += 8;
        } else {
            pd_string_push(&path, p, 1);
            p++;
        }
    }
    pd_string temporary = {NULL, 0, 0};
    with_extension(pd_string_view(&path), &temporary);
    pd_string document = {NULL, 0, 0};
    pd_frame_dump_document(scene, window, &document);
    bool ok = false;
    FILE *file = fopen(pd_string_view(&temporary).ptr, "wb");
    if (file) {
        ok = fwrite(document.ptr, 1, document.len, file) == document.len;
        ok = fclose(file) == 0 && ok;
    }
#if defined(_WIN32)
    if (ok) {
        ok = MoveFileExA(temporary.ptr, path.ptr, MOVEFILE_REPLACE_EXISTING) != 0;
    }
#else
    if (ok) {
        ok = rename(temporary.ptr, path.ptr) == 0;
    }
#endif
    if (!ok && !reported) {
        reported = true;
        fprintf(stderr, "PAM_DESKTOP_DUMP_FRAMES: cannot write %s: %s\n", pd_string_view(&path).ptr, strerror(errno));
    }
    pd_string_free(&document);
    pd_string_free(&temporary);
    pd_string_free(&path);
}

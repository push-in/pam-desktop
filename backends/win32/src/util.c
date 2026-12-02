/* util.rs: small conversions between the core's types and Win32 / Direct2D
 * ones, plus the geometry of pam-desktop-ui (geometry.rs) the backend uses,
 * strings, growable arrays and an id map. */
#include "w32.h"

#include <stdarg.h>

/* ---- geometry.rs ---------------------------------------------------------- */

float point_distance(point a, point b) { return hypotf(a.x - b.x, a.y - b.y); }

bool rect_contains(rect r, point p)
{
    return p.x >= r.x && p.y >= r.y && p.x < rect_right(r) && p.y < rect_bottom(r);
}

rect rect_translate(rect r, float dx, float dy) { return rc(r.x + dx, r.y + dy, r.width, r.height); }

rect rect_outset(rect r, float amount)
{
    return rc(r.x - amount, r.y - amount, maxf(r.width + amount * 2.0f, 0.0f), maxf(r.height + amount * 2.0f, 0.0f));
}

bool rect_intersect(rect a, rect b, rect *out)
{
    float x = maxf(a.x, b.x), y = maxf(a.y, b.y);
    float right = minf(rect_right(a), rect_right(b)), bottom = minf(rect_bottom(a), rect_bottom(b));
    if (!(right > x && bottom > y))
        return false;
    if (out)
        *out = rc(x, y, right - x, bottom - y);
    return true;
}

bool rect_intersects(rect a, rect b) { return rect_intersect(a, b, NULL); }

rect rect_union(rect a, rect b)
{
    if (rect_is_empty(a))
        return b;
    if (rect_is_empty(b))
        return a;
    float x = minf(a.x, b.x), y = minf(a.y, b.y);
    return rc(x, y, maxf(rect_right(a), rect_right(b)) - x, maxf(rect_bottom(a), rect_bottom(b)) - y);
}

const affine AFFINE_IDENTITY = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};

affine affine_translation(float tx, float ty) { return (affine){1.0f, 0.0f, 0.0f, 1.0f, tx, ty}; }

bool affine_is_identity(const affine *a)
{
    return a->a == 1.0f && a->b == 0.0f && a->c == 0.0f && a->d == 1.0f && a->tx == 0.0f && a->ty == 0.0f;
}

affine affine_then(const affine *self, const affine *next)
{
    return (affine){
        next->a * self->a + next->c * self->b,
        next->b * self->a + next->d * self->b,
        next->a * self->c + next->c * self->d,
        next->b * self->c + next->d * self->d,
        next->a * self->tx + next->c * self->ty + next->tx,
        next->b * self->tx + next->d * self->ty + next->ty,
    };
}

point affine_apply(const affine *a, point p)
{
    return pt(a->a * p.x + a->c * p.y + a->tx, a->b * p.x + a->d * p.y + a->ty);
}

bool affine_invert(const affine *s, affine *out)
{
    float det = s->a * s->d - s->b * s->c;
    if (!isfinite(det) || fabsf(det) < 1e-9f)
        return false;
    float a = s->d / det, b = -s->b / det, c = -s->c / det, d = s->a / det;
    *out = (affine){a, b, c, d, -(a * s->tx + c * s->ty), -(b * s->tx + d * s->ty)};
    return true;
}

rect affine_bounds(const affine *a, rect r)
{
    point corners[4] = {
        affine_apply(a, pt(r.x, r.y)),
        affine_apply(a, pt(rect_right(r), r.y)),
        affine_apply(a, pt(rect_right(r), rect_bottom(r))),
        affine_apply(a, pt(r.x, rect_bottom(r))),
    };
    float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
    for (int i = 0; i < 4; i++) {
        min_x = minf(min_x, corners[i].x);
        min_y = minf(min_y, corners[i].y);
        max_x = maxf(max_x, corners[i].x);
        max_y = maxf(max_y, corners[i].y);
    }
    return rc(min_x, min_y, max_x - min_x, max_y - min_y);
}

/* Rust `as` from floats: NaN is 0, out of range saturates. */
int32_t sat_i32(float v)
{
    if (isnan(v))
        return 0;
    if (v <= -2147483648.0f)
        return INT32_MIN;
    if (v >= 2147483648.0f)
        return INT32_MAX;
    return (int32_t)v;
}

uint32_t sat_u32(float v)
{
    if (isnan(v) || v <= 0.0f)
        return 0;
    if (v >= 4294967296.0f)
        return UINT32_MAX;
    return (uint32_t)v;
}

int32_t sat_i32_d(double v)
{
    if (isnan(v))
        return 0;
    if (v <= -2147483648.0)
        return INT32_MIN;
    if (v >= 2147483647.0)
        return INT32_MAX;
    return (int32_t)v;
}

uint32_t sat_u32_d(double v)
{
    if (isnan(v) || v <= 0.0)
        return 0;
    if (v >= 4294967295.0)
        return UINT32_MAX;
    return (uint32_t)v;
}

/* ---- util.rs ---------------------------------------------------------------- */

D2D1_COLOR_F color_f(color c)
{
    return (D2D1_COLOR_F){(float)c.r / 255.0f, (float)c.g / 255.0f, (float)c.b / 255.0f, (float)c.a / 255.0f};
}

COLORREF colorref(color c) { return (COLORREF)(c.r | ((uint32_t)c.g << 8) | ((uint32_t)c.b << 16)); }

color from_colorref(uint32_t value)
{
    return (color){(uint8_t)(value & 0xFF), (uint8_t)((value >> 8) & 0xFF), (uint8_t)((value >> 16) & 0xFF), 255};
}

D2D1_RECT_F rect_f(rect r) { return (D2D1_RECT_F){r.x, r.y, r.x + r.width, r.y + r.height}; }

D2D1_POINT_2F vec2(float x, float y) { return (D2D1_POINT_2F){x, y}; }

D2D1_POINT_2F point_vec(point p) { return (D2D1_POINT_2F){p.x, p.y}; }

D2D1_MATRIX_3X2_F matrix_of(const affine *a)
{
    D2D1_MATRIX_3X2_F m;
    m._11 = a->a;
    m._12 = a->b;
    m._21 = a->c;
    m._22 = a->d;
    m._31 = a->tx;
    m._32 = a->ty;
    return m;
}

RECT pixel_rect(rect r, float scale)
{
    return (RECT){sat_i32(floorf(r.x * scale)), sat_i32(floorf(r.y * scale)), sat_i32(ceilf(rect_right(r) * scale)),
                  sat_i32(ceilf(rect_bottom(r) * scale))};
}

RECT pixel_rect_nearest(rect r, float scale)
{
    return (RECT){sat_i32(roundf(r.x * scale)), sat_i32(roundf(r.y * scale)), sat_i32(roundf(rect_right(r) * scale)),
                  sat_i32(roundf(rect_bottom(r) * scale))};
}

D2D1_MATRIX_3X2_F m3x2_identity(void) { return m3x2_translation(0.0f, 0.0f); }

D2D1_MATRIX_3X2_F m3x2_translation(float x, float y)
{
    D2D1_MATRIX_3X2_F m;
    m._11 = 1.0f;
    m._12 = 0.0f;
    m._21 = 0.0f;
    m._22 = 1.0f;
    m._31 = x;
    m._32 = y;
    return m;
}

D2D1_MATRIX_3X2_F m3x2_scale(float x, float y)
{
    D2D1_MATRIX_3X2_F m = m3x2_identity();
    m._11 = x;
    m._22 = y;
    return m;
}

/* windows-numerics `Matrix3x2 * Matrix3x2` (row vectors: `a` first). */
D2D1_MATRIX_3X2_F m3x2_mul(D2D1_MATRIX_3X2_F a, D2D1_MATRIX_3X2_F b)
{
    D2D1_MATRIX_3X2_F m;
    m._11 = a._11 * b._11 + a._12 * b._21;
    m._12 = a._11 * b._12 + a._12 * b._22;
    m._21 = a._21 * b._11 + a._22 * b._21;
    m._22 = a._21 * b._12 + a._22 * b._22;
    m._31 = a._31 * b._11 + a._32 * b._21 + b._31;
    m._32 = a._31 * b._12 + a._32 * b._22 + b._32;
    return m;
}

/* ---- strings ------------------------------------------------------------------ */

/* Decodes one UTF-8 scalar (invalid bytes give U+FFFD, one byte each). */
static uint32_t next_utf8(const unsigned char *s, size_t len, size_t *at)
{
    size_t i = *at;
    unsigned char c = s[i];
    uint32_t cp;
    size_t n;
    if (c < 0x80) {
        *at = i + 1;
        return c;
    } else if ((c & 0xE0) == 0xC0) {
        cp = c & 0x1F;
        n = 1;
    } else if ((c & 0xF0) == 0xE0) {
        cp = c & 0x0F;
        n = 2;
    } else if ((c & 0xF8) == 0xF0) {
        cp = c & 0x07;
        n = 3;
    } else {
        *at = i + 1;
        return 0xFFFD;
    }
    if (i + n >= len) {
        *at = i + 1;
        return 0xFFFD;
    }
    for (size_t k = 1; k <= n; k++) {
        if ((s[i + k] & 0xC0) != 0x80) {
            *at = i + 1;
            return 0xFFFD;
        }
        cp = (cp << 6) | (s[i + k] & 0x3F);
    }
    *at = i + n + 1;
    return cp;
}

void u16_push(w32_u16 *b, WCHAR unit)
{
    if (b->len + 2 > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 32;
        while (b->len + 2 > b->cap)
            b->cap *= 2;
        b->data = realloc(b->data, b->cap * sizeof(WCHAR));
    }
    b->data[b->len++] = unit;
    b->data[b->len] = 0;
}

void u16_push_utf8(w32_u16 *b, const char *text, size_t len)
{
    const unsigned char *s = (const unsigned char *)text;
    size_t i = 0;
    if (!b->data)
        u16_push(b, 0), b->len = 0;
    while (i < len) {
        uint32_t cp = next_utf8(s, len, &i);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            u16_push(b, (WCHAR)(0xD800 + (cp >> 10)));
            u16_push(b, (WCHAR)(0xDC00 + (cp & 0x3FF)));
        } else {
            u16_push(b, (WCHAR)cp);
        }
    }
}

void u16_free(w32_u16 *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

WCHAR *wide_n(const char *text, size_t len)
{
    w32_u16 b = {0};
    u16_push_utf8(&b, text ? text : "", text ? len : 0);
    return b.data;
}

WCHAR *wide(const char *text) { return wide_n(text, text ? strlen(text) : 0); }

uint32_t utf16_len(const char *text, size_t len)
{
    const unsigned char *s = (const unsigned char *)text;
    size_t i = 0;
    uint32_t count = 0;
    while (i < len) {
        uint32_t cp = next_utf8(s, len, &i);
        count += cp >= 0x10000 ? 2 : 1;
    }
    return count;
}

static void put_utf8(w32_str *out, uint32_t cp)
{
    char buffer[4];
    size_t n;
    if (cp < 0x80) {
        buffer[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        buffer[0] = (char)(0xC0 | (cp >> 6));
        buffer[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        buffer[0] = (char)(0xE0 | (cp >> 12));
        buffer[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buffer[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        buffer[0] = (char)(0xF0 | (cp >> 18));
        buffer[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buffer[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buffer[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    str_push(out, buffer, n);
}

char *from_wide(const WCHAR *text, ptrdiff_t len)
{
    w32_str out = {0};
    str_push(&out, "", 0);
    if (!text)
        return out.data;
    size_t n = 0;
    if (len < 0)
        while (text[n])
            n++;
    else
        n = (size_t)len;
    for (size_t i = 0; i < n; i++) {
        uint32_t unit = text[i];
        if (unit >= 0xD800 && unit < 0xDC00 && i + 1 < n && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000) {
            put_utf8(&out, 0x10000 + ((unit - 0xD800) << 10) + (text[i + 1] - 0xDC00));
            i++;
        } else if (unit >= 0xD800 && unit < 0xE000) {
            put_utf8(&out, 0xFFFD);
        } else {
            put_utf8(&out, unit);
        }
    }
    return out.data;
}

void str_push(w32_str *s, const char *text, size_t len)
{
    if (s->len + len + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 32;
        while (s->len + len + 1 > cap)
            cap *= 2;
        s->data = realloc(s->data, cap);
        s->cap = cap;
    }
    if (len)
        memcpy(s->data + s->len, text, len);
    s->len += len;
    s->data[s->len] = 0;
}

void str_cat(w32_str *s, const char *text) { str_push(s, text, strlen(text)); }

void str_printf(w32_str *s, const char *format, ...)
{
    char buffer[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    if (n < 0)
        return;
    if ((size_t)n < sizeof buffer) {
        str_push(s, buffer, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    va_start(args, format);
    vsnprintf(big, (size_t)n + 1, format, args);
    va_end(args);
    str_push(s, big, (size_t)n);
    free(big);
}

void str_free(w32_str *s)
{
    free(s->data);
    s->data = NULL;
    s->len = s->cap = 0;
}

char *hresult_message(HRESULT hr)
{
    WCHAR *message = NULL;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD code = (DWORD)hr;
    HMODULE module = NULL;
    if ((code & 0x10000000u) == 0x10000000u) {
        code ^= 0x10000000u;
        flags |= FORMAT_MESSAGE_FROM_HMODULE;
        module = LoadLibraryExA("ntdll.dll", NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    }
    DWORD size = FormatMessageW(flags, module, code, 0, (LPWSTR)&message, 0, NULL);
    char *text;
    if (size && message) {
        while (size > 0 && (message[size - 1] == 32 || (message[size - 1] >= 9 && message[size - 1] <= 13)))
            size--;
        text = from_wide(message, (ptrdiff_t)size);
    } else {
        text = from_wide(NULL, 0);
    }
    if (message)
        LocalFree(message);
    if (module)
        FreeLibrary(module);
    return text;
}

/* ---- arrays and maps -------------------------------------------------------- */

bool node_vec_contains(const node_vec *v, node_id id)
{
    for (size_t i = 0; i < v->len; i++)
        if (v->data[i] == id)
            return true;
    return false;
}

void node_vec_remove(node_vec *v, node_id id)
{
    size_t kept = 0;
    for (size_t i = 0; i < v->len; i++)
        if (v->data[i] != id)
            v->data[kept++] = v->data[i];
    v->len = kept;
}

/* Keys: 0 is empty, 1 a tombstone; real keys 0 and 1 are stored shifted
 * into a side flag table instead (ids are arbitrary u64). */
#define MAP_EMPTY 0
#define MAP_TOMB 1

static uint64_t mix(uint64_t key)
{
    key ^= key >> 33;
    key *= 0xff51afd7ed558ccdULL;
    key ^= key >> 33;
    key *= 0xc4ceb9fe1a85ec53ULL;
    key ^= key >> 33;
    return key;
}

/* Stored key: key + 2 (wrapping), so 0 and 1 stay free for the markers;
 * keys UINT64_MAX-1 and UINT64_MAX become 0 and 1 and are kept in `spill`. */
typedef struct spill {
    bool used[2];
    void *value[2];
} spill;

static spill *map_spill(const w32_map *map) { return (spill *)(map->keys ? (void *)(map->keys + map->cap) : NULL); }

static void map_grow(w32_map *map)
{
    size_t cap = map->cap ? map->cap * 2 : 16;
    if (map->count * 4 < map->cap)
        cap = map->cap; /* only tombstones: rehash in place size */
    uint64_t *keys = calloc(1, cap * sizeof(uint64_t) + sizeof(spill));
    void **values = calloc(cap, sizeof(void *));
    spill *old_spill = map_spill(map);
    spill *new_spill = (spill *)(keys + cap);
    if (old_spill)
        *new_spill = *old_spill;
    for (size_t i = 0; i < map->cap; i++) {
        uint64_t stored = map->keys[i];
        if (stored == MAP_EMPTY || stored == MAP_TOMB)
            continue;
        size_t at = (size_t)(mix(stored) & (cap - 1));
        while (keys[at] != MAP_EMPTY)
            at = (at + 1) & (cap - 1);
        keys[at] = stored;
        values[at] = map->values[i];
    }
    free(map->keys);
    free(map->values);
    map->keys = keys;
    map->values = values;
    map->cap = cap;
    map->tombs = 0;
}

void *map_get(const w32_map *map, uint64_t key)
{
    if (!map->cap)
        return NULL;
    uint64_t stored = key + 2;
    if (stored < 2) {
        spill *s = map_spill(map);
        return s->used[stored] ? s->value[stored] : NULL;
    }
    size_t at = (size_t)(mix(stored) & (map->cap - 1));
    for (size_t probes = 0; probes < map->cap; probes++) {
        uint64_t k = map->keys[at];
        if (k == MAP_EMPTY)
            return NULL;
        if (k == stored)
            return map->values[at];
        at = (at + 1) & (map->cap - 1);
    }
    return NULL;
}

void map_put(w32_map *map, uint64_t key, void *value)
{
    if ((map->count + map->tombs + 1) * 4 >= map->cap * 3)
        map_grow(map);
    uint64_t stored = key + 2;
    if (stored < 2) {
        spill *s = map_spill(map);
        if (!s->used[stored])
            map->count++;
        s->used[stored] = true;
        s->value[stored] = value;
        return;
    }
    size_t at = (size_t)(mix(stored) & (map->cap - 1));
    size_t tomb = SIZE_MAX;
    for (;;) {
        uint64_t k = map->keys[at];
        if (k == stored) {
            map->values[at] = value;
            return;
        }
        if (k == MAP_TOMB && tomb == SIZE_MAX)
            tomb = at;
        if (k == MAP_EMPTY)
            break;
        at = (at + 1) & (map->cap - 1);
    }
    if (tomb != SIZE_MAX) {
        at = tomb;
        map->tombs--;
    }
    map->keys[at] = stored;
    map->values[at] = value;
    map->count++;
}

void *map_remove(w32_map *map, uint64_t key)
{
    if (!map->cap)
        return NULL;
    uint64_t stored = key + 2;
    if (stored < 2) {
        spill *s = map_spill(map);
        if (!s->used[stored])
            return NULL;
        s->used[stored] = false;
        map->count--;
        return s->value[stored];
    }
    size_t at = (size_t)(mix(stored) & (map->cap - 1));
    for (size_t probes = 0; probes < map->cap; probes++) {
        uint64_t k = map->keys[at];
        if (k == MAP_EMPTY)
            return NULL;
        if (k == stored) {
            void *value = map->values[at];
            map->keys[at] = MAP_TOMB;
            map->values[at] = NULL;
            map->count--;
            map->tombs++;
            return value;
        }
        at = (at + 1) & (map->cap - 1);
    }
    return NULL;
}

bool map_next(const w32_map *map, size_t *at, uint64_t *key, void **value)
{
    while (*at < map->cap) {
        size_t i = (*at)++;
        uint64_t k = map->keys[i];
        if (k != MAP_EMPTY && k != MAP_TOMB) {
            *key = k - 2;
            *value = map->values[i];
            return true;
        }
    }
    if (map->cap) {
        spill *s = map_spill(map);
        while (*at < map->cap + 2) {
            size_t i = (*at)++ - map->cap;
            if (s->used[i]) {
                *key = (uint64_t)i - 2;
                *value = s->value[i];
                return true;
            }
        }
    }
    return false;
}

void map_free(w32_map *map)
{
    free(map->keys);
    free(map->values);
    memset(map, 0, sizeof *map);
}

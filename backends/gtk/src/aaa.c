/* Skia's analytic anti-aliased path filler (SkScan_AAAPath.cpp, Chromium
   138) reduced to glyph masks: closed paths of lines and quadratics filled
   with the non-zero rule into an A8 mask. Port of
   crates/pam-desktop-gtk/src/aaa.rs, integer step by integer step (16.16
   fixed point, Rust's wrapping and saturating operations made explicit). */
#include "aaa.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t Fixed;
typedef int32_t FDot6;

#define FIXED1 (1 << 16)
#define FIXED_HALF (1 << 15)
#define MAX_S32 INT32_MAX
#define MIN_S32 (-INT32_MAX)
#define ACCURACY 2
#define INVERSE_TABLE_SIZE 1024
#define MAX_COEFF_SHIFT 6
#define NONE SIZE_MAX

/* ---- Rust integer semantics ------------------------------------------ */

static inline int32_t wadd(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }
static inline int32_t wsub(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)b); }
static inline int32_t wmul(int32_t a, int32_t b) { return (int32_t)((uint32_t)a * (uint32_t)b); }
static inline int32_t wshl(int32_t a, int s) { return (int32_t)((uint32_t)a << (s & 31)); }
static inline int32_t wabs(int32_t a) { return a == INT32_MIN ? a : (a < 0 ? -a : a); }
static inline int32_t sadd(int32_t a, int32_t b)
{
    int64_t s = (int64_t)a + b;
    return s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s;
}
static inline int32_t ssub(int32_t a, int32_t b)
{
    int64_t s = (int64_t)a - b;
    return s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s;
}
static inline uint8_t u8_sat_add(uint8_t a, uint8_t b) { return a + b > 255 ? 255 : (uint8_t)(a + b); }
static inline uint8_t u8_sat_sub(uint8_t a, uint8_t b) { return a > b ? (uint8_t)(a - b) : 0; }
static inline int32_t imax(int32_t a, int32_t b) { return a > b ? a : b; }
static inline int32_t imin(int32_t a, int32_t b) { return a < b ? a : b; }
/* Rust `f32 as i32`: saturating, NaN to 0. */
static inline int32_t f2i(float v)
{
    if (v != v)
        return 0;
    if (v >= 2147483647.0f)
        return INT32_MAX;
    if (v <= -2147483648.0f)
        return INT32_MIN;
    return (int32_t)v;
}
/* Rust `f32 as u8`. */
static inline uint8_t f2u8(float v)
{
    if (v != v || v <= 0.0f)
        return 0;
    if (v >= 255.0f)
        return 255;
    return (uint8_t)v;
}

static Fixed fixed_mul(Fixed a, Fixed b) { return (Fixed)(((int64_t)a * (int64_t)b) >> 16); }

static Fixed fixed_div(int32_t numer, int32_t denom)
{
    int64_t q = ((int64_t)numer * 65536) / (int64_t)denom;
    if (q < MIN_S32)
        q = MIN_S32;
    if (q > MAX_S32)
        q = MAX_S32;
    return (Fixed)q;
}

static Fixed fdot6_div(FDot6 a, FDot6 b)
{
    if (a >= INT16_MIN && a <= INT16_MAX)
        return wshl(a, 16) / b;
    return fixed_div(a, b);
}

static Fixed fdot6_to_fixed(FDot6 x) { return wshl(x, 10); }
static FDot6 fixed_to_fdot6(Fixed x) { return x >> 10; }
static int32_t fixed_round_to_int(Fixed x) { return wadd(x, FIXED_HALF) >> 16; }
static int32_t fixed_ceil_to_int(Fixed x) { return wadd(x, FIXED1 - 1) >> 16; }
static int32_t fixed_floor_to_int(Fixed x) { return x >> 16; }
static Fixed fixed_round_to_fixed(Fixed x) { return (int32_t)((uint32_t)wadd(x, FIXED_HALF) & 0xFFFF0000u); }
static Fixed fixed_ceil_to_fixed(Fixed x) { return (int32_t)((uint32_t)wadd(x, FIXED1 - 1) & 0xFFFF0000u); }
static Fixed fixed_floor_to_fixed(Fixed x) { return (int32_t)((uint32_t)x & 0xFFFF0000u); }

static Fixed snap_y(Fixed y)
{
    const int shift = 16 - ACCURACY;
    return (int32_t)((((uint32_t)y + (uint32_t)(FIXED1 >> (ACCURACY + 1))) >> shift) << shift);
}

static Fixed quick_inverse(FDot6 x)
{
    if (x == 0)
        return 0;
    if (x > 0)
        return (1 << 22) / x;
    return -((1 << 22) / -x);
}

static Fixed quick_div(FDot6 a, FDot6 b)
{
    const int MIN_BITS = 3;
    const int32_t MAX_ABS_A = 1 << (31 - (22 - 3));
    int32_t abs_a = wabs(a), abs_b = wabs(b);
    if (abs_b >= (1 << MIN_BITS) && abs_b < INVERSE_TABLE_SIZE && abs_a < MAX_ABS_A)
        return wmul(a, quick_inverse(b)) >> 6;
    return fdot6_div(a, b);
}

static FDot6 scalar_to_fdot6(float value) { return f2i(value * 64.0f); }

typedef enum { KIND_LINE, KIND_QUAD } Kind;

typedef struct {
    size_t prev, next;
    Fixed x, dx, upper_x, y, upper_y, lower_y, dy;
    Kind kind;
    int8_t curve_count;
    uint8_t curve_shift;
    int8_t winding;
    Fixed qx, qy, qdx, qdy, qddx, qddy, qlast_x, qlast_y, snapped_x, snapped_y;
} Edge;

static Edge edge_sentinel(Fixed x, Fixed y)
{
    Edge e;
    memset(&e, 0, sizeof e);
    e.prev = NONE;
    e.next = NONE;
    e.x = x;
    e.upper_x = x;
    e.upper_y = y;
    e.lower_y = y;
    e.dy = MAX_S32;
    e.kind = KIND_LINE;
    e.winding = 1;
    return e;
}

static bool edge_set_line(float p0x, float p0y, float p1x, float p1y, Edge *out)
{
    const float multiplier = (float)(1 << ACCURACY);
    Fixed x0 = fdot6_to_fixed(scalar_to_fdot6(p0x * multiplier)) >> ACCURACY;
    Fixed y0 = snap_y(fdot6_to_fixed(scalar_to_fdot6(p0y * multiplier)) >> ACCURACY);
    Fixed x1 = fdot6_to_fixed(scalar_to_fdot6(p1x * multiplier)) >> ACCURACY;
    Fixed y1 = snap_y(fdot6_to_fixed(scalar_to_fdot6(p1y * multiplier)) >> ACCURACY);
    int8_t winding = 1;
    if (y0 > y1) {
        Fixed t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
        winding = -1;
    }
    FDot6 dy = fixed_to_fdot6(wsub(y1, y0));
    if (dy == 0)
        return false;
    FDot6 dx = fixed_to_fdot6(wsub(x1, x0));
    Fixed slope = quick_div(dx, dy);
    Fixed abs_slope = wabs(slope);
    Edge e = edge_sentinel(x0, y0);
    e.dx = slope;
    e.y = y0;
    e.lower_y = y1;
    if (dx == 0 || slope == 0)
        e.dy = MAX_S32;
    else if (abs_slope < INVERSE_TABLE_SIZE)
        e.dy = quick_inverse(abs_slope);
    else
        e.dy = wabs(quick_div(dy, dx));
    e.winding = winding;
    *out = e;
    return true;
}

static bool edge_update_line(Edge *e, Fixed x0, Fixed y0, Fixed x1, Fixed y1, Fixed slope)
{
    if (y0 > y1) {
        Fixed t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
        e->winding = (int8_t)-e->winding;
    }
    FDot6 dx = fixed_to_fdot6(wsub(x1, x0));
    FDot6 dy = fixed_to_fdot6(wsub(y1, y0));
    if (dy == 0)
        return false;
    Fixed abs_slope = wabs(fixed_to_fdot6(slope));
    e->x = x0;
    e->dx = slope;
    e->upper_x = x0;
    e->y = y0;
    e->upper_y = y0;
    e->lower_y = y1;
    if (dx == 0 || slope == 0)
        e->dy = MAX_S32;
    else if (abs_slope < INVERSE_TABLE_SIZE)
        e->dy = quick_inverse(abs_slope);
    else
        e->dy = wabs(quick_div(dy, dx));
    return true;
}

static FDot6 cheap_distance(FDot6 dx, FDot6 dy)
{
    dx = wabs(dx);
    dy = wabs(dy);
    return dx > dy ? wadd(dx, dy >> 1) : wadd(dy, dx >> 1);
}

static int32_t diff_to_shift(FDot6 dx, FDot6 dy, int shift_aa)
{
    FDot6 dist = cheap_distance(dx, dy);
    dist = wadd(dist, 1 << (2 + shift_aa)) >> (3 + shift_aa);
    uint32_t u = (uint32_t)dist;
    int lz = u == 0 ? 32 : __builtin_clz(u);
    return (32 - lz) >> 1;
}

static bool edge_update_quadratic(Edge *e)
{
    bool success = false;
    int32_t count = e->curve_count;
    Fixed oldx = e->qx, oldy = e->qy;
    Fixed dx = e->qdx, dy = e->qdy;
    int shift = e->curve_shift;
    Fixed newx, newy, new_snapped_x, new_snapped_y;
    for (;;) {
        Fixed slope;
        count -= 1;
        if (count > 0) {
            newx = oldx + (dx >> shift);
            newy = oldy + (dy >> shift);
            if (wabs(dy >> shift) >= FIXED1 * 2 &&
                ((int64_t)wabs(dy) << 6) > (int64_t)wabs(dx)) {
                FDot6 diff_y = fixed_to_fdot6(newy - e->snapped_y);
                slope = diff_y == 0 ? MAX_S32 : quick_div(fixed_to_fdot6(newx - e->snapped_x), diff_y);
                new_snapped_y = imin(e->qlast_y, fixed_round_to_fixed(newy));
                new_snapped_x = newx - fixed_mul(slope, newy - new_snapped_y);
            } else {
                new_snapped_y = imin(e->qlast_y, snap_y(newy));
                new_snapped_x = newx;
                FDot6 diff_y = fixed_to_fdot6(new_snapped_y - e->snapped_y);
                slope = diff_y == 0 ? MAX_S32 : quick_div(fixed_to_fdot6(newx - e->snapped_x), diff_y);
            }
            dx += e->qddx;
            dy += e->qddy;
        } else {
            newx = e->qlast_x;
            newy = e->qlast_y;
            new_snapped_y = newy;
            new_snapped_x = newx;
            FDot6 diff_y = fixed_to_fdot6(newy - e->snapped_y);
            slope = diff_y == 0 ? MAX_S32 : quick_div(fixed_to_fdot6(newx - e->snapped_x), diff_y);
        }
        if (slope < MAX_S32)
            success = edge_update_line(e, e->snapped_x, e->snapped_y, new_snapped_x, new_snapped_y, slope);
        oldx = newx;
        oldy = newy;
        if (count <= 0 || success)
            break;
    }
    e->qx = newx;
    e->qy = newy;
    e->qdx = dx;
    e->qdy = dy;
    e->snapped_x = new_snapped_x;
    e->snapped_y = new_snapped_y;
    e->curve_count = (int8_t)count;
    return success;
}

static bool edge_set_quadratic(const float pts[6], Edge *out)
{
    const float scale = (float)(1 << (ACCURACY + 6));
    FDot6 x0 = f2i(pts[0] * scale), y0 = f2i(pts[1] * scale);
    FDot6 x1 = f2i(pts[2] * scale), y1 = f2i(pts[3] * scale);
    FDot6 x2 = f2i(pts[4] * scale), y2 = f2i(pts[5] * scale);
    int8_t winding = 1;
    if (y0 > y2) {
        FDot6 t = x0; x0 = x2; x2 = t;
        t = y0; y0 = y2; y2 = t;
        winding = -1;
    }
    int32_t top = wadd(y0, 32) >> 6;
    int32_t bottom = wadd(y2, 32) >> 6;
    if (top == bottom)
        return false;
    int32_t shift;
    {
        FDot6 dx = wsub(wsub(wshl(x1, 1), x0), x2) >> 2;
        FDot6 dy = wsub(wsub(wshl(y1, 1), y0), y2) >> 2;
        shift = diff_to_shift(dx, dy, ACCURACY);
    }
    if (shift == 0)
        shift = 1;
    else if (shift > MAX_COEFF_SHIFT)
        shift = MAX_COEFF_SHIFT;
#define DIV2(v) wshl((v), 16 - 6 - 1)
    Edge e = edge_sentinel(0, 0);
    e.winding = winding;
    e.kind = KIND_QUAD;
    e.curve_count = (int8_t)(1 << shift);
    e.curve_shift = (uint8_t)(shift - 1);
    Fixed a = DIV2(x0 - x1 - x1 + x2);
    Fixed b = fdot6_to_fixed(x1 - x0);
    e.qx = fdot6_to_fixed(x0);
    e.qdx = b + (a >> shift);
    e.qddx = a >> (shift - 1);
    a = DIV2(y0 - y1 - y1 + y2);
    b = fdot6_to_fixed(y1 - y0);
    e.qy = fdot6_to_fixed(y0);
    e.qdy = b + (a >> shift);
    e.qddy = a >> (shift - 1);
#undef DIV2
    e.qlast_x = fdot6_to_fixed(x2);
    e.qlast_y = fdot6_to_fixed(y2);
    e.qx >>= ACCURACY;
    e.qy >>= ACCURACY;
    e.qdx >>= ACCURACY;
    e.qdy >>= ACCURACY;
    e.qddx >>= ACCURACY;
    e.qddy >>= ACCURACY;
    e.qlast_x >>= ACCURACY;
    e.qlast_y >>= ACCURACY;
    e.qy = snap_y(e.qy);
    e.qlast_y = snap_y(e.qlast_y);
    e.snapped_x = e.qx;
    e.snapped_y = e.qy;
    if (!edge_update_quadratic(&e))
        return false;
    *out = e;
    return true;
}

static bool edge_update(Edge *e) { return e->curve_count > 0 && edge_update_quadratic(e); }

static void edge_keep_continuous(Edge *e)
{
    e->snapped_x = e->x;
    e->snapped_y = e->y;
}

static void edge_go_y(Edge *e, Fixed y)
{
    if (y == wadd(e->y, FIXED1)) {
        e->x = wadd(e->x, e->dx);
        e->y = y;
    } else if (y != e->y) {
        e->x = wadd(e->upper_x, fixed_mul(e->dx, wsub(y, e->upper_y)));
        e->y = y;
    }
}

static void edge_go_y_shift(Edge *e, Fixed y, int shift)
{
    e->y = y;
    e->x = wadd(e->x, e->dx >> shift);
}

/* ---- the mask ---------------------------------------------------------- */

typedef struct {
    int32_t left, top, width, height;
    uint8_t *data;
} Coverage;

static bool cov_index(const Coverage *m, int32_t x, int32_t y, size_t *index)
{
    x -= m->left;
    y -= m->top;
    if (x >= 0 && y >= 0 && x < m->width && y < m->height) {
        *index = (size_t)(y * m->width + x);
        return true;
    }
    return false;
}

static void cov_add(Coverage *m, int32_t x, int32_t y, uint8_t delta)
{
    size_t i;
    if (cov_index(m, x, y, &i)) {
        uint32_t sum = (uint32_t)m->data[i] + delta;
        m->data[i] = (uint8_t)(sum - (sum >> 8));
    }
}

static void cov_add_saturating(Coverage *m, int32_t x, int32_t y, uint8_t delta)
{
    size_t i;
    if (cov_index(m, x, y, &i))
        m->data[i] = u8_sat_add(m->data[i], delta);
}

static void cov_set(Coverage *m, int32_t x, int32_t y, uint8_t alpha)
{
    size_t i;
    if (cov_index(m, x, y, &i))
        m->data[i] = alpha;
}

static void blit_anti_h(Coverage *m, int32_t x, int32_t y, int32_t width, uint8_t alpha)
{
    for (int32_t i = 0; i < width; i++)
        cov_add(m, x + i, y, alpha);
}

static void blit_v(Coverage *m, int32_t x, int32_t y, int32_t height, uint8_t alpha)
{
    if (alpha == 0)
        return;
    for (int32_t i = 0; i < height; i++)
        cov_set(m, x, y + i, alpha);
}

static void blit_rect(Coverage *m, int32_t x, int32_t y, int32_t width, int32_t height)
{
    for (int32_t j = 0; j < height; j++)
        for (int32_t i = 0; i < width; i++)
            cov_set(m, x + i, y + j, 0xFF);
}

static void blit_anti_rect(Coverage *m, int32_t x, int32_t y, int32_t width, int32_t height,
                           uint8_t left, uint8_t right)
{
    blit_v(m, x, y, height, left);
    blit_v(m, x + 1 + width, y, height, right);
    blit_rect(m, x + 1, y, width, height);
}

static uint8_t trapezoid_to_alpha(Fixed l1, Fixed l2) { return (uint8_t)((wadd(l1, l2) / 2) >> 8); }

static uint8_t partial_triangle_to_alpha(Fixed a, Fixed b)
{
    int32_t area = wmul(wmul(a >> 11, a >> 11), b >> 11);
    return (uint8_t)((area >> 8) & 0xFF);
}

static uint8_t partial_alpha_fixed(uint8_t alpha, Fixed height)
{
    return (uint8_t)fixed_round_to_int(wmul((int32_t)alpha, height));
}

static uint8_t partial_alpha(uint8_t alpha, uint8_t full)
{
    return (uint8_t)(((uint32_t)alpha * (uint32_t)full) >> 8);
}

static uint8_t fixed_to_alpha(Fixed f) { return partial_alpha_fixed(0xFF, f); }

static Fixed approximate_intersection(Fixed l1, Fixed r1, Fixed l2, Fixed r2)
{
    if (l1 > r1) { Fixed t = l1; l1 = r1; r1 = t; }
    if (l2 > r2) { Fixed t = l2; l2 = r2; r2 = t; }
    return wadd(imax(l1, l2), imin(r1, r2)) / 2;
}

static void compute_alpha_above_line(uint8_t *alphas, size_t len, Fixed l, Fixed r, Fixed dy, uint8_t full)
{
    int32_t big_r = fixed_ceil_to_int(r);
    if (big_r == 0) {
    } else if (big_r == 1) {
        alphas[0] = partial_alpha((uint8_t)((((big_r << 17) - l - r) >> 9)), full);
    } else {
        Fixed first = FIXED1 - l;
        Fixed last = r - ((big_r - 1) << 16);
        Fixed first_h = fixed_mul(first, dy);
        alphas[0] = (uint8_t)(fixed_mul(first, first_h) >> 9);
        Fixed alpha16 = sadd(first_h, dy >> 1);
        for (int32_t i = 1; i < big_r - 1 && (size_t)i < len; i++) {
            alphas[i] = (uint8_t)(alpha16 >> 8);
            alpha16 = sadd(alpha16, dy);
        }
        alphas[big_r - 1] = (uint8_t)(full - partial_triangle_to_alpha(last, dy));
    }
}

static void compute_alpha_below_line(uint8_t *alphas, Fixed l, Fixed r, Fixed dy, uint8_t full)
{
    int32_t big_r = fixed_ceil_to_int(r);
    if (big_r == 0) {
    } else if (big_r == 1) {
        alphas[0] = partial_alpha(trapezoid_to_alpha(l, r), full);
    } else {
        Fixed first = FIXED1 - l;
        Fixed last = r - ((big_r - 1) << 16);
        Fixed last_h = fixed_mul(last, dy);
        alphas[big_r - 1] = (uint8_t)(fixed_mul(last, last_h) >> 9);
        Fixed alpha16 = sadd(last_h, dy >> 1);
        int32_t i = big_r - 2;
        while (i > 0) {
            alphas[i] = (uint8_t)((alpha16 >> 8) & 0xFF);
            alpha16 = sadd(alpha16, dy);
            i -= 1;
        }
        alphas[0] = (uint8_t)(full - partial_triangle_to_alpha(first, dy));
    }
}

static void blit_single_alpha(Coverage *m, int32_t y, int32_t x, uint8_t alpha, uint8_t full, bool no_real)
{
    if (full == 0xFF && !no_real)
        cov_set(m, x, y, alpha);
    else
        cov_add_saturating(m, x, y, partial_alpha(alpha, full));
}

static void blit_two_alphas(Coverage *m, int32_t y, int32_t x, uint8_t a1, uint8_t a2)
{
    cov_add_saturating(m, x, y, a1);
    cov_add_saturating(m, x + 1, y, a2);
}

static void blit_full_alpha(Coverage *m, int32_t y, int32_t x, int32_t len, uint8_t full)
{
    for (int32_t i = 0; i < len; i++)
        cov_add_saturating(m, x + i, y, full);
}

static void blit_aaa_trapezoid_row(Coverage *m, int32_t y, Fixed ul, Fixed ur, Fixed ll, Fixed lr,
                                   Fixed l_dy, Fixed r_dy, uint8_t full, bool no_real)
{
    int32_t big_l = fixed_floor_to_int(ul);
    int32_t big_r = fixed_ceil_to_int(lr);
    int32_t len = big_r - big_l;
    if (len == 1) {
        uint8_t alpha = trapezoid_to_alpha(ur - ul, lr - ll);
        blit_single_alpha(m, y, big_l, alpha, full, no_real);
        return;
    }
    if (len <= 0)
        return;
    size_t len_u = (size_t)len;
    uint8_t *alphas = malloc(len_u + 1);
    uint8_t *temp = calloc(len_u + 2, 1);
    if (!alphas || !temp) {
        free(alphas);
        free(temp);
        return;
    }
    memset(alphas, full, len_u + 1);
    int32_t u_l = fixed_floor_to_int(ul);
    int32_t l_l = fixed_ceil_to_int(ll);
    if (u_l + 2 == l_l) {
        Fixed first = (u_l << 16) + FIXED1 - ul;
        Fixed second = ll - ul - first;
        uint8_t a1 = (uint8_t)(full - partial_triangle_to_alpha(first, l_dy));
        uint8_t a2 = partial_triangle_to_alpha(second, l_dy);
        alphas[0] = u8_sat_sub(alphas[0], a1);
        alphas[1] = u8_sat_sub(alphas[1], a2);
    } else {
        size_t start = (size_t)(u_l - big_l);
        compute_alpha_below_line(temp + start, ul - (u_l << 16), ll - (u_l << 16), l_dy, full);
        for (int32_t i = u_l; i < l_l; i++) {
            size_t index = (size_t)(i - big_l);
            if (index < len_u)
                alphas[index] = u8_sat_sub(alphas[index], temp[index]);
        }
    }
    int32_t u_r = fixed_floor_to_int(ur);
    int32_t l_r = fixed_ceil_to_int(lr);
    if (u_r + 2 == l_r) {
        Fixed first = (u_r << 16) + FIXED1 - ur;
        Fixed second = lr - ur - first;
        uint8_t a1 = partial_triangle_to_alpha(first, r_dy);
        uint8_t a2 = (uint8_t)(full - partial_triangle_to_alpha(second, r_dy));
        alphas[len_u - 2] = u8_sat_sub(alphas[len_u - 2], a1);
        alphas[len_u - 1] = u8_sat_sub(alphas[len_u - 1], a2);
    } else {
        memset(temp, 0, len_u + 2);
        size_t start = (size_t)(u_r - big_l);
        if (start < len_u + 2)
            compute_alpha_above_line(temp + start, len_u + 2 - start, ur - (u_r << 16),
                                     lr - (u_r << 16), r_dy, full);
        for (int32_t i = u_r; i < l_r; i++) {
            size_t index = (size_t)(i - big_l);
            if (index < len_u)
                alphas[index] = u8_sat_sub(alphas[index], temp[index]);
        }
    }
    for (size_t i = 0; i < len_u; i++)
        cov_add_saturating(m, big_l + (int32_t)i, y, alphas[i]);
    free(alphas);
    free(temp);
}

static void blit_trapezoid_row(Coverage *m, int32_t y, Fixed ul, Fixed ur, Fixed ll, Fixed lr,
                               Fixed l_dy, Fixed r_dy, uint8_t full, bool no_real)
{
    if (ul > ur)
        return;
    if (ll > lr) {
        Fixed x = approximate_intersection(ul, ll, ur, lr);
        ll = x;
        lr = x;
    }
    if (ul == ur && ll == lr)
        return;
    if (ul > ll) { Fixed t = ul; ul = ll; ll = t; }
    if (ur > lr) { Fixed t = ur; ur = lr; lr = t; }
    Fixed join_left = fixed_ceil_to_fixed(ll);
    Fixed join_rite = fixed_floor_to_fixed(ur);
    if (join_left <= join_rite) {
        if (ul < join_left) {
            int32_t len = fixed_ceil_to_int(join_left - ul);
            if (len == 1) {
                uint8_t alpha = trapezoid_to_alpha(join_left - ul, join_left - ll);
                blit_single_alpha(m, y, ul >> 16, alpha, full, no_real);
            } else if (len == 2) {
                Fixed first = join_left - FIXED1 - ul;
                Fixed second = ll - ul - first;
                uint8_t a1 = partial_triangle_to_alpha(first, l_dy);
                uint8_t a2 = (uint8_t)(full - partial_triangle_to_alpha(second, l_dy));
                blit_two_alphas(m, y, ul >> 16, a1, a2);
            } else {
                blit_aaa_trapezoid_row(m, y, ul, join_left, ll, join_left, l_dy, MAX_S32, full, no_real);
            }
        }
        if (join_left < join_rite)
            blit_full_alpha(m, y, fixed_floor_to_int(join_left), fixed_floor_to_int(join_rite - join_left), full);
        if (lr > join_rite) {
            int32_t len = fixed_ceil_to_int(lr - join_rite);
            if (len == 1) {
                uint8_t alpha = trapezoid_to_alpha(ur - join_rite, lr - join_rite);
                blit_single_alpha(m, y, join_rite >> 16, alpha, full, no_real);
            } else if (len == 2) {
                Fixed first = join_rite + FIXED1 - ur;
                Fixed second = lr - ur - first;
                uint8_t a1 = (uint8_t)(full - partial_triangle_to_alpha(first, r_dy));
                uint8_t a2 = partial_triangle_to_alpha(second, r_dy);
                blit_two_alphas(m, y, join_rite >> 16, a1, a2);
            } else {
                blit_aaa_trapezoid_row(m, y, join_rite, ur, join_rite, lr, MAX_S32, r_dy, full, no_real);
            }
        }
    } else {
        blit_aaa_trapezoid_row(m, y, ul, ur, ll, lr, l_dy, r_dy, full, no_real);
    }
}

/* ---- the edge list: index 0 is the head sentinel, 1 the tail ---------- */

#define HEAD 0
#define TAIL 1

typedef struct {
    Edge *list;
    size_t len;
} Edges;

static void edges_remove(Edges *es, size_t edge)
{
    size_t prev = es->list[edge].prev, next = es->list[edge].next;
    es->list[prev].next = next;
    es->list[next].prev = prev;
}

static void edges_insert_after(Edges *es, size_t edge, size_t after)
{
    size_t next = es->list[after].next;
    es->list[edge].prev = after;
    es->list[edge].next = next;
    es->list[next].prev = edge;
    es->list[after].next = edge;
}

static void edges_backward_insert_based_on_x(Edges *es, size_t edge)
{
    Fixed x = es->list[edge].x;
    size_t prev = es->list[edge].prev;
    while (es->list[prev].prev != NONE && es->list[prev].x > x)
        prev = es->list[prev].prev;
    if (es->list[prev].next != edge) {
        edges_remove(es, edge);
        edges_insert_after(es, edge, prev);
    }
}

static size_t edges_backward_insert_start(const Edges *es, size_t prev, Fixed x)
{
    while (es->list[prev].prev != NONE && es->list[prev].x > x)
        prev = es->list[prev].prev;
    return prev;
}

static void update_next_next_y(Fixed y, Fixed next_y, Fixed *next_next_y)
{
    if (y > next_y && y < *next_next_y)
        *next_next_y = y;
}

static void edges_check_intersection(const Edges *es, size_t edge, Fixed next_y, Fixed *next_next_y)
{
    const Edge *e = &es->list[edge];
    const Edge *p = &es->list[e->prev];
    if (p->prev != NONE && wadd(p->x, p->dx) > wadd(e->x, e->dx))
        *next_next_y = next_y + (FIXED1 >> ACCURACY);
}

static void edges_check_intersection_fwd(const Edges *es, size_t edge, Fixed next_y, Fixed *next_next_y)
{
    const Edge *e = &es->list[edge];
    const Edge *n = &es->list[e->next];
    if (n->next != NONE && wadd(e->x, e->dx) > wadd(n->x, n->dx))
        *next_next_y = next_y + (FIXED1 >> ACCURACY);
}

static void edges_insert_new_edges(Edges *es, size_t new_edge, Fixed y, Fixed *next_next_y)
{
    if (es->list[new_edge].upper_y > y) {
        update_next_next_y(es->list[new_edge].upper_y, y, next_next_y);
        return;
    }
    size_t prev = es->list[new_edge].prev;
    if (es->list[prev].x <= es->list[new_edge].x) {
        while (es->list[new_edge].upper_y <= y) {
            edges_check_intersection(es, new_edge, y, next_next_y);
            update_next_next_y(es->list[new_edge].lower_y, y, next_next_y);
            new_edge = es->list[new_edge].next;
        }
        update_next_next_y(es->list[new_edge].upper_y, y, next_next_y);
        return;
    }
    size_t start = edges_backward_insert_start(es, prev, es->list[new_edge].x);
    for (;;) {
        size_t next = es->list[new_edge].next;
        bool in_place = false;
        for (;;) {
            if (es->list[start].next == new_edge) {
                in_place = true;
                break;
            }
            size_t after = es->list[start].next;
            if (es->list[after].x >= es->list[new_edge].x)
                break;
            start = after;
        }
        if (!in_place) {
            edges_remove(es, new_edge);
            edges_insert_after(es, new_edge, start);
        }
        edges_check_intersection(es, new_edge, y, next_next_y);
        edges_check_intersection_fwd(es, new_edge, y, next_next_y);
        update_next_next_y(es->list[new_edge].lower_y, y, next_next_y);
        start = new_edge;
        new_edge = next;
        if (es->list[new_edge].upper_y > y)
            break;
    }
    update_next_next_y(es->list[new_edge].upper_y, y, next_next_y);
}

static bool edges_too_close(const Edges *es, size_t prev, size_t next, Fixed lower_y)
{
    if (prev == NONE || next == NONE)
        return false;
    const Edge *p = &es->list[prev], *n = &es->list[next];
    return n->upper_y < lower_y && sadd(p->x, FIXED1) >= wsub(n->x, wabs(n->dx));
}

static bool is_smooth_enough_one(const Edges *es, size_t this_, size_t next)
{
    const Edge *e = &es->list[this_];
    if (e->curve_count > 0)
        return (wabs(e->qdx) >> 1) >= wabs(e->qddx) && (wabs(e->qdy) >> 1) >= wabs(e->qddy) &&
               ((e->qdy - e->qddy) >> e->curve_shift) >= FIXED1;
    const Edge *n = &es->list[next];
    return wabs(ssub(n->dx, e->dx)) <= FIXED1 && wsub(n->lower_y, n->upper_y) >= FIXED1;
}

static bool is_smooth_enough(const Edges *es, size_t left, size_t rite, size_t curr, int32_t stop_y)
{
    if (es->list[curr].upper_y >= wshl(stop_y, 16))
        return false;
    const Edge *l = &es->list[left], *r = &es->list[rite];
    if (sadd(l->lower_y, FIXED1) < r->lower_y)
        return is_smooth_enough_one(es, left, curr);
    else if (l->lower_y > sadd(r->lower_y, FIXED1))
        return is_smooth_enough_one(es, rite, curr);
    size_t next_curr = es->list[curr].next;
    if (next_curr == NONE || es->list[next_curr].upper_y >= wshl(stop_y, 16))
        return false;
    if (es->list[next_curr].upper_x < es->list[curr].upper_x) {
        size_t t = curr;
        curr = next_curr;
        next_curr = t;
    }
    return is_smooth_enough_one(es, left, curr) && is_smooth_enough_one(es, rite, next_curr);
}

static bool edges_too_close_rite(int32_t prev_rite, Fixed ul, Fixed ll)
{
    return prev_rite > fixed_floor_to_int(ul) || prev_rite > fixed_floor_to_int(ll);
}

static void walk_edges(Edges *es, Coverage *m, int32_t start_y, int32_t stop_y, Fixed left_clip,
                       Fixed right_clip, bool skip_intersect)
{
    Edge *L = es->list;
    L[HEAD].x = left_clip;
    L[HEAD].upper_x = left_clip;
    L[TAIL].x = right_clip;
    L[TAIL].upper_x = right_clip;
    size_t first = L[HEAD].next;
    Fixed y = imax(L[first].upper_y, start_y << 16);
    Fixed next_next_y = MAX_S32;
    {
        size_t edge = first;
        while (L[edge].upper_y <= y) {
            edge_go_y(&L[edge], y);
            update_next_next_y(L[edge].lower_y, y, &next_next_y);
            edge = L[edge].next;
        }
        update_next_next_y(L[edge].upper_y, y, &next_next_y);
    }
    for (;;) {
        int32_t w = 0;
        bool in_interval = false;
        Fixed prev_x = L[HEAD].x;
        Fixed next_y = imin(next_next_y, fixed_ceil_to_fixed(y + 1));
        size_t curr = L[HEAD].next;
        size_t left_e = HEAD;
        Fixed left = left_clip;
        Fixed left_dy = 0;
        int32_t prev_rite = fixed_floor_to_int(left_clip);
        next_next_y = MAX_S32;
        int y_shift = 0;
        if ((next_y - y) & (FIXED1 >> 2)) {
            y_shift = 2;
            next_y = y + (FIXED1 >> 2);
        } else if ((next_y - y) & (FIXED1 >> 1)) {
            y_shift = 1;
        }
        uint8_t full = fixed_to_alpha(next_y - y);
        while (L[curr].upper_y <= y) {
            w += L[curr].winding;
            bool prev_in_interval = in_interval;
            in_interval = w != 0;
            bool is_left = in_interval && !prev_in_interval;
            bool is_rite = !in_interval && prev_in_interval;
            if (is_rite) {
                Fixed rite = L[curr].x;
                edge_go_y_shift(&L[curr], next_y, y_shift);
                Fixed next_left = imax(left_clip, L[left_e].x);
                rite = imin(right_clip, rite);
                Fixed next_rite = imin(right_clip, L[curr].x);
                bool no_real = full == 0xFF && (edges_too_close_rite(prev_rite, left, L[left_e].x) ||
                                                edges_too_close(es, curr, L[curr].next, next_y));
                blit_trapezoid_row(m, y >> 16, left, rite, next_left, next_rite, left_dy, L[curr].dy,
                                   full, no_real);
                prev_rite = fixed_ceil_to_int(imax(rite, L[curr].x));
            } else {
                if (is_left) {
                    left = imax(L[curr].x, left_clip);
                    left_dy = L[curr].dy;
                    left_e = curr;
                }
                edge_go_y_shift(&L[curr], next_y, y_shift);
            }
            size_t next = L[curr].next;
            while (L[curr].lower_y <= next_y) {
                if (L[curr].curve_count > 0) {
                    edge_keep_continuous(&L[curr]);
                    if (!edge_update_quadratic(&L[curr]))
                        break;
                } else {
                    break;
                }
            }
            if (L[curr].lower_y <= next_y) {
                edges_remove(es, curr);
            } else {
                update_next_next_y(L[curr].lower_y, next_y, &next_next_y);
                Fixed new_x = L[curr].x;
                if (new_x < prev_x)
                    edges_backward_insert_based_on_x(es, curr);
                else
                    prev_x = new_x;
                if (!skip_intersect)
                    edges_check_intersection(es, curr, next_y, &next_next_y);
            }
            curr = next;
        }
        if (in_interval) {
            bool no_real = full == 0xFF && edges_too_close(es, L[left_e].prev, left_e, next_y);
            Fixed next_left = imax(left_clip, L[left_e].x);
            blit_trapezoid_row(m, y >> 16, left, right_clip, next_left, right_clip, left_dy, 0, full, no_real);
        }
        y = next_y;
        if (y >= stop_y << 16)
            break;
        edges_insert_new_edges(es, curr, y, &next_next_y);
    }
}

static void walk_convex_edges(Edges *es, Coverage *m, int32_t stop_y, Fixed left_bound, Fixed rite_bound)
{
    Edge *L = es->list;
    size_t left_e = L[HEAD].next;
    size_t rite_e = L[left_e].next;
    size_t curr = L[rite_e].next;
    Fixed y = imax(L[left_e].upper_y, L[rite_e].upper_y);
    for (;;) {
        while (L[left_e].lower_y <= y) {
            if (!edge_update(&L[left_e])) {
                if (fixed_floor_to_int(L[curr].upper_y) >= stop_y)
                    return;
                left_e = curr;
                curr = L[curr].next;
            }
        }
        while (L[rite_e].lower_y <= y) {
            if (!edge_update(&L[rite_e])) {
                if (fixed_floor_to_int(L[curr].upper_y) >= stop_y)
                    return;
                rite_e = curr;
                curr = L[curr].next;
            }
        }
        if (fixed_floor_to_int(y) >= stop_y)
            return;
        edge_go_y(&L[left_e], y);
        edge_go_y(&L[rite_e], y);
        {
            const Edge *l = &L[left_e], *r = &L[rite_e];
            if (l->x > r->x || (l->x == r->x && l->dx > r->dx)) {
                size_t t = left_e;
                left_e = rite_e;
                rite_e = t;
            }
        }
        Fixed local_bot = imin(L[left_e].lower_y, L[rite_e].lower_y);
        if (is_smooth_enough(es, left_e, rite_e, curr, stop_y))
            local_bot = fixed_ceil_to_fixed(local_bot);
        local_bot = imin(local_bot, stop_y << 16);
        Fixed left = imax(left_bound, L[left_e].x);
        Fixed d_left = L[left_e].dx;
        Fixed rite = imin(rite_bound, L[rite_e].x);
        Fixed d_rite = L[rite_e].dx;
        if ((d_left | d_rite) == 0) {
            int32_t full_left = fixed_ceil_to_int(left);
            int32_t full_rite = fixed_floor_to_int(rite);
            Fixed partial_left = (full_left << 16) - left;
            Fixed partial_rite = rite - (full_rite << 16);
            int32_t full_top = fixed_ceil_to_int(y);
            int32_t full_bot = fixed_floor_to_int(local_bot);
            Fixed partial_top = (full_top << 16) - y;
            Fixed partial_bot = local_bot - (full_bot << 16);
            if (full_top > full_bot) {
                partial_top -= FIXED1 - partial_bot;
                partial_bot = 0;
            }
            if (full_rite >= full_left) {
                if (partial_top > 0) {
                    if (partial_left > 0)
                        blit_anti_h(m, full_left - 1, full_top - 1, 1,
                                    fixed_to_alpha(fixed_mul(partial_top, partial_left)));
                    blit_anti_h(m, full_left, full_top - 1, full_rite - full_left, fixed_to_alpha(partial_top));
                    if (partial_rite > 0)
                        blit_anti_h(m, full_rite, full_top - 1, 1,
                                    fixed_to_alpha(fixed_mul(partial_top, partial_rite)));
                }
                if (full_bot > full_top &&
                    (full_rite > full_left || fixed_to_alpha(partial_left) > 0 ||
                     fixed_to_alpha(partial_rite) > 0))
                    blit_anti_rect(m, full_left - 1, full_top, full_rite - full_left, full_bot - full_top,
                                   fixed_to_alpha(partial_left), fixed_to_alpha(partial_rite));
                if (partial_bot > 0) {
                    if (partial_left > 0)
                        blit_anti_h(m, full_left - 1, full_bot, 1,
                                    fixed_to_alpha(fixed_mul(partial_bot, partial_left)));
                    blit_anti_h(m, full_left, full_bot, full_rite - full_left, fixed_to_alpha(partial_bot));
                    if (partial_rite > 0)
                        blit_anti_h(m, full_rite, full_bot, 1,
                                    fixed_to_alpha(fixed_mul(partial_bot, partial_rite)));
                }
            } else {
                Fixed width = rite - left;
                if (width > 0) {
                    if (partial_top > 0)
                        blit_anti_h(m, full_left - 1, full_top - 1, 1,
                                    fixed_to_alpha(fixed_mul(partial_top, width)));
                    if (full_bot > full_top)
                        blit_v(m, full_left - 1, full_top, full_bot - full_top, fixed_to_alpha(width));
                    if (partial_bot > 0)
                        blit_anti_h(m, full_left - 1, full_bot, 1,
                                    fixed_to_alpha(fixed_mul(partial_bot, width)));
                }
            }
            y = local_bot;
        } else {
            const Fixed SNAP_DIGIT = FIXED1 >> 4;
            const Fixed SNAP_HALF = SNAP_DIGIT >> 1;
            const Fixed SNAP_MASK = -1 ^ (SNAP_DIGIT - 1);
            left += SNAP_HALF;
            rite += SNAP_HALF;
            int32_t count = fixed_ceil_to_int(local_bot) - fixed_floor_to_int(y);
            Fixed l_dy = L[left_e].dy, r_dy = L[rite_e].dy;
            if (count > 1) {
                if ((int32_t)((uint32_t)y & 0xFFFF0000u) != y) {
                    count -= 1;
                    Fixed next_y = fixed_ceil_to_fixed(y + 1);
                    Fixed dy = next_y - y;
                    Fixed next_left = left + fixed_mul(d_left, dy);
                    Fixed next_rite = rite + fixed_mul(d_rite, dy);
                    blit_trapezoid_row(m, y >> 16, left & SNAP_MASK, rite & SNAP_MASK,
                                       next_left & SNAP_MASK, next_rite & SNAP_MASK, l_dy, r_dy,
                                       partial_alpha_fixed(0xFF, dy), false);
                    left = next_left;
                    rite = next_rite;
                    y = next_y;
                }
                while (count > 1) {
                    count -= 1;
                    Fixed next_y = y + FIXED1;
                    Fixed next_left = left + d_left;
                    Fixed next_rite = rite + d_rite;
                    blit_trapezoid_row(m, y >> 16, left & SNAP_MASK, rite & SNAP_MASK,
                                       next_left & SNAP_MASK, next_rite & SNAP_MASK, l_dy, r_dy, 0xFF, false);
                    left = next_left;
                    rite = next_rite;
                    y = next_y;
                }
            }
            Fixed dy = local_bot - y;
            Fixed next_left = imax(left + fixed_mul(d_left, dy), left_bound + SNAP_HALF);
            Fixed next_rite = imin(rite + fixed_mul(d_rite, dy), rite_bound + SNAP_HALF);
            blit_trapezoid_row(m, y >> 16, left & SNAP_MASK, rite & SNAP_MASK, next_left & SNAP_MASK,
                               next_rite & SNAP_MASK, l_dy, r_dy, partial_alpha_fixed(0xFF, dy), false);
            left = next_left - SNAP_HALF;
            rite = next_rite - SNAP_HALF;
            y = local_bot;
        }
        L[left_e].x = left;
        L[rite_e].x = rite;
        L[left_e].y = y;
        L[rite_e].y = y;
    }
}

/* ---- path preparation -------------------------------------------------- */

typedef struct { float x, y; } P;

typedef struct {
    bool quad;
    P p0, c, p2; /* lines use p0 and p2 */
} Segment;

typedef struct {
    Segment *items;
    size_t len, cap;
} Contour;

typedef struct {
    Contour *items;
    size_t len, cap;
} Contours;

#define PUSH(vec, value)                                                         \
    do {                                                                         \
        if ((vec).len == (vec).cap) {                                            \
            (vec).cap = (vec).cap ? (vec).cap * 2 : 8;                           \
            (vec).items = realloc((vec).items, (vec).cap * sizeof *(vec).items); \
        }                                                                        \
        (vec).items[(vec).len++] = (value);                                      \
    } while (0)

static bool p_eq(P a, P b) { return a.x == b.x && a.y == b.y; }

/* SkChopQuadAtYExtrema: one or two y-monotonic quads; the count. */
static int chop_quad_at_y_extrema(const P src[3], P out[2][3])
{
    float a = src[0].y, b = src[1].y, c = src[2].y;
    float ab = a - b;
    float bc = ab < 0.0f ? -(b - c) : b - c;
    if (ab == 0.0f || bc < 0.0f) {
        float numer = a - b, denom = a - b - b + c;
        if (numer < 0.0f) {
            numer = -numer;
            denom = -denom;
        }
        if (denom != 0.0f && numer != 0.0f && numer < denom) {
            float t = numer / denom;
            if (isfinite(t) && t != 0.0f) {
#define LERP(p, q) ((P){(p).x + ((q).x - (p).x) * t, (p).y + ((q).y - (p).y) * t})
                P p01 = LERP(src[0], src[1]);
                P p12 = LERP(src[1], src[2]);
                P mid = LERP(p01, p12);
#undef LERP
                out[0][0] = src[0];
                out[0][1] = (P){p01.x, mid.y};
                out[0][2] = mid;
                out[1][0] = mid;
                out[1][1] = (P){p12.x, mid.y};
                out[1][2] = src[2];
                return 2;
            }
        }
        b = fabsf(a - b) < fabsf(b - c) ? a : c;
    }
    out[0][0] = src[0];
    out[0][1] = (P){src[1].x, b};
    out[0][2] = src[2];
    return 1;
}

static bool as_rect(const Contours *contours, float rect[4])
{
    if (contours->len != 1)
        return false;
    const Contour *contour = &contours->items[0];
    P *points = malloc((contour->len + 1) * sizeof *points);
    size_t n = 0;
    bool result = false;
    for (size_t i = 0; i < contour->len; i++) {
        if (contour->items[i].quad)
            goto out;
        P p1 = contour->items[i].p2;
        if (n == 0 || !p_eq(points[n - 1], p1))
            points[n++] = p1;
    }
    if (n > 1 && p_eq(points[0], points[n - 1]))
        n--;
    P corners[4];
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        P p = points[(i + n - 1) % n], q = points[i], r = points[(i + 1) % n];
        float cross = (q.x - p.x) * (r.y - q.y) - (q.y - p.y) * (r.x - q.x);
        if (cross != 0.0f) {
            if (count == 4) {
                count = 5;
                break;
            }
            corners[count++] = q;
        }
    }
    if (count != 4)
        goto out;
    for (size_t i = 0; i < 4; i++) {
        P p = corners[i], q = corners[(i + 1) % 4];
        if (p.x != q.x && p.y != q.y)
            goto out;
    }
    float left = FLT_MAX, right = -FLT_MAX, top = FLT_MAX, bottom = -FLT_MAX;
    for (size_t i = 0; i < 4; i++) {
        left = fminf(left, corners[i].x);
        right = fmaxf(right, corners[i].x);
        top = fminf(top, corners[i].y);
        bottom = fmaxf(bottom, corners[i].y);
    }
    rect[0] = left;
    rect[1] = top;
    rect[2] = right;
    rect[3] = bottom;
    result = true;
out:
    free(points);
    return result;
}

static float signumf(float v)
{
    /* Rust f32::signum: 1.0 for +0.0 and positives, -1.0 for -0.0 and
       negatives, NaN for NaN. */
    if (v != v)
        return v;
    return signbit(v) ? -1.0f : 1.0f;
}

static bool is_convex(const Contours *contours)
{
    if (contours->len != 1)
        return false;
    const Contour *contour = &contours->items[0];
    P *points = malloc((contour->len * 2 + 1) * sizeof *points);
    size_t n = 0;
    for (size_t i = 0; i < contour->len; i++) {
        const Segment *s = &contour->items[i];
        if (s->quad && (n == 0 || !p_eq(points[n - 1], s->c)))
            points[n++] = s->c;
        if (n == 0 || !p_eq(points[n - 1], s->p2))
            points[n++] = s->p2;
    }
    if (n > 1 && p_eq(points[0], points[n - 1]))
        n--;
    if (n <= 3) {
        free(points);
        return true;
    }
    P *vectors = malloc(n * sizeof *vectors);
    for (size_t i = 0; i < n; i++)
        vectors[i] = (P){points[(i + 1) % n].x - points[i].x, points[(i + 1) % n].y - points[i].y};
    float sign = 0.0f;
    int x_changes = 0, y_changes = 0;
    float last_x = 0.0f, last_y = 0.0f;
    bool convex = true;
    for (size_t i = 0; i < n; i++) {
        P a = vectors[(i + n - 1) % n], b = vectors[i];
        float cross = a.x * b.y - a.y * b.x;
        if (cross == 0.0f) {
            if (a.x * b.x + a.y * b.y < 0.0f) {
                convex = false;
                break;
            }
        } else if (sign == 0.0f) {
            sign = signumf(cross);
        } else if (signumf(cross) != sign) {
            convex = false;
            break;
        }
        if (b.x != 0.0f) {
            if (last_x != 0.0f && signumf(b.x) != last_x)
                x_changes++;
            last_x = signumf(b.x);
        }
        if (b.y != 0.0f) {
            if (last_y != 0.0f && signumf(b.y) != last_y)
                y_changes++;
            last_y = signumf(b.y);
        }
    }
    free(points);
    free(vectors);
    return convex && x_changes <= 3 && y_changes <= 3;
}

static void close_contour(Contour *current, Contours *all, P last, P start)
{
    if (!p_eq(last, start)) {
        Segment s = {false, last, {0, 0}, start};
        PUSH(*current, s);
    }
    if (current->len) {
        PUSH(*all, *current);
        *current = (Contour){NULL, 0, 0};
    }
}

static size_t build_contours(const AaaVerb *path, size_t len, Contours *all)
{
    size_t points = 0;
    Contour current = {NULL, 0, 0};
    P start = {0, 0}, last = {0, 0};
    bool open = false;
    for (size_t i = 0; i < len; i++) {
        const AaaVerb *v = &path[i];
        switch (v->kind) {
        case AAA_MOVE:
            if (open)
                close_contour(&current, all, last, start);
            start = (P){v->x, v->y};
            last = start;
            open = true;
            points += 1;
            break;
        case AAA_LINE: {
            Segment s = {false, last, {0, 0}, {v->x, v->y}};
            PUSH(current, s);
            last = (P){v->x, v->y};
            points += 1;
            break;
        }
        case AAA_QUAD: {
            Segment s = {true, last, {v->cx, v->cy}, {v->x, v->y}};
            PUSH(current, s);
            last = (P){v->x, v->y};
            points += 2;
            break;
        }
        case AAA_CLOSE:
            if (open) {
                close_contour(&current, all, last, start);
                last = start;
                open = false;
            }
            break;
        }
    }
    if (open)
        close_contour(&current, all, last, start);
    free(current.items);
    return points;
}

static uint8_t fat_alpha(float a)
{
    uint8_t alpha = f2u8(a * 255.0f);
    if (alpha > 247)
        return 0xFF;
    if (alpha < 8)
        return 0;
    return alpha;
}

static void fat_row(Coverage *m, int32_t left, int32_t right, int32_t y, float partial, float partial_l,
                    float partial_r)
{
    cov_set(m, left, y, fat_alpha(partial_l * partial));
    for (int32_t x = left + 1; x < right - 1; x++)
        cov_set(m, x, y, fat_alpha(partial));
    cov_set(m, right - 1, y, fat_alpha(partial_r * partial));
}

static void fat_rect(Coverage *m, const float rect[4])
{
    int32_t left = f2i(floorf(rect[0])), top = f2i(floorf(rect[1]));
    int32_t right = f2i(ceilf(rect[2])), bottom = f2i(ceilf(rect[3]));
    int32_t width = right - left, height = bottom - top;
    if (height == 0)
        return;
    float partial_l = (float)(left + 1) - rect[0];
    float partial_r = rect[2] - (float)(right - 1);
    float partial_t = (float)(top + 1) - rect[1];
    float partial_b = rect[3] - (float)(bottom - 1);
    if (height == 1)
        partial_t = rect[3] - rect[1];
    fat_row(m, left, right, top, partial_t, partial_l, partial_r);
    if (height > 2)
        blit_anti_rect(m, left, top + 1, width - 2, height - 2, fat_alpha(partial_l), fat_alpha(partial_r));
    if (height > 1)
        fat_row(m, left, right, bottom - 1, partial_b, partial_l, partial_r);
}

/* combineVertical: a vertical line continuing or cancelling the previous. */
static void push_edge(Edge **list, size_t *len, size_t *cap, Edge edge)
{
    if (edge.kind == KIND_LINE && edge.dx == 0 && *len > 2) {
        Edge *last = &(*list)[*len - 1];
        if (last->kind == KIND_LINE && last->dx == 0 && edge.x == last->x) {
#define CLOSE(a, b) (abs((int32_t)((a) - (b))) < 0x100)
            if (edge.winding == last->winding) {
                if (edge.lower_y == last->upper_y) {
                    last->upper_y = edge.upper_y;
                    last->y = last->upper_y;
                    return;
                }
                if (CLOSE(edge.upper_y, last->lower_y)) {
                    last->lower_y = edge.lower_y;
                    return;
                }
            } else if (CLOSE(edge.upper_y, last->upper_y)) {
                if (CLOSE(edge.lower_y, last->lower_y)) {
                    (*len)--;
                    return;
                }
                if (edge.lower_y < last->lower_y) {
                    last->upper_y = edge.lower_y;
                    last->y = last->upper_y;
                    return;
                }
                last->upper_y = last->lower_y;
                last->y = last->upper_y;
                last->lower_y = edge.lower_y;
                last->winding = edge.winding;
                return;
            } else if (CLOSE(edge.lower_y, last->lower_y)) {
                if (edge.upper_y > last->upper_y) {
                    last->lower_y = edge.upper_y;
                    return;
                }
                last->lower_y = last->upper_y;
                last->upper_y = edge.upper_y;
                last->y = last->upper_y;
                last->winding = edge.winding;
                return;
            }
#undef CLOSE
        }
    }
    if (*len == *cap) {
        *cap *= 2;
        *list = realloc(*list, *cap * sizeof **list);
    }
    (*list)[(*len)++] = edge;
}

static int edge_order(const Edge *a, const Edge *b)
{
    if (a->upper_y != b->upper_y)
        return a->upper_y < b->upper_y ? -1 : 1;
    if (a->x != b->x)
        return a->x < b->x ? -1 : 1;
    if (a->dx != b->dx)
        return a->dx < b->dx ? -1 : 1;
    return 0;
}

static void free_contours(Contours *contours)
{
    for (size_t i = 0; i < contours->len; i++)
        free(contours->items[i].items);
    free(contours->items);
}

bool aaa_fill(const AaaVerb *path, size_t len, AaaMask *out)
{
    memset(out, 0, sizeof *out);
    Contours contours = {NULL, 0, 0};
    size_t point_count = build_contours(path, len, &contours);
    float b0 = FLT_MAX, b1 = FLT_MAX, b2 = -FLT_MAX, b3 = -FLT_MAX;
    for (size_t i = 0; i < contours.len; i++) {
        for (size_t j = 0; j < contours.items[i].len; j++) {
            const Segment *s = &contours.items[i].items[j];
            P pts[3] = {s->p0, s->quad ? s->c : s->p2, s->p2};
            for (int k = 0; k < (s->quad ? 3 : 2); k++) {
                P p = k == 1 && !s->quad ? s->p2 : pts[k];
                b0 = fminf(b0, p.x);
                b1 = fminf(b1, p.y);
                b2 = fmaxf(b2, p.x);
                b3 = fmaxf(b3, p.y);
            }
        }
    }
    if (!(b0 < b2 && b1 < b3) || !isfinite(b0) || !isfinite(b3)) {
        free_contours(&contours);
        return false;
    }
    int32_t left = f2i(floorf(b0)), top = f2i(floorf(b1));
    int32_t right = f2i(ceilf(b2)), bottom = f2i(ceilf(b3));
    int32_t width = wsub(right, left), height = wsub(bottom, top);
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        free_contours(&contours);
        return false;
    }
    Coverage mask = {0, 0, width, height, calloc((size_t)width * (size_t)height, 1)};
    /* Mask-local coordinates, like GenerateImageFromPath. */
    for (size_t i = 0; i < contours.len; i++) {
        for (size_t j = 0; j < contours.items[i].len; j++) {
            Segment *s = &contours.items[i].items[j];
            s->p0.x -= (float)left;
            s->p0.y -= (float)top;
            s->c.x -= (float)left;
            s->c.y -= (float)top;
            s->p2.x -= (float)left;
            s->p2.y -= (float)top;
        }
    }
    out->left = left;
    out->top = top;
    out->width = (size_t)width;
    out->height = (size_t)height;
    out->data = mask.data;
    bool small = width <= 32 && ((width + 3) & ~3) * height <= 1024;
    float rect[4];
    if (small && as_rect(&contours, rect) && f2i(ceilf(rect[2]) - floorf(rect[0])) >= 3) {
        fat_rect(&mask, rect);
        free_contours(&contours);
        return true;
    }
    size_t cap = 16, count = 2;
    Edge *list = malloc(cap * sizeof *list);
    list[0] = edge_sentinel(MIN_S32, MIN_S32);
    list[1] = edge_sentinel(MAX_S32, MAX_S32);
    for (size_t i = 0; i < contours.len; i++) {
        for (size_t j = 0; j < contours.items[i].len; j++) {
            const Segment *s = &contours.items[i].items[j];
            Edge edge;
            if (!s->quad) {
                if (edge_set_line(s->p0.x, s->p0.y, s->p2.x, s->p2.y, &edge))
                    push_edge(&list, &count, &cap, edge);
            } else {
                P src[3] = {s->p0, s->c, s->p2}, quads[2][3];
                int n = chop_quad_at_y_extrema(src, quads);
                for (int q = 0; q < n; q++) {
                    float pts[6] = {quads[q][0].x, quads[q][0].y, quads[q][1].x,
                                    quads[q][1].y, quads[q][2].x, quads[q][2].y};
                    if (edge_set_quadratic(pts, &edge)) {
                        if (count == cap) {
                            cap *= 2;
                            list = realloc(list, cap * sizeof *list);
                        }
                        list[count++] = edge;
                    }
                }
            }
        }
    }
    size_t edges_count = count - 2;
    if (edges_count == 0) {
        free(list);
        free_contours(&contours);
        return true;
    }
    /* Rust sort_unstable_by (insertion sort below 21 elements, which is
       stable): a stable insertion sort gives the same order whenever the
       keys differ, and Rust's order for short lists. */
    size_t *order = malloc(edges_count * sizeof *order);
    for (size_t i = 0; i < edges_count; i++)
        order[i] = i + 2;
    for (size_t i = 1; i < edges_count; i++) {
        size_t item = order[i], j = i;
        while (j > 0 && edge_order(&list[order[j - 1]], &list[item]) > 0) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = item;
    }
    size_t prev = HEAD;
    for (size_t i = 0; i < edges_count; i++) {
        list[prev].next = order[i];
        list[order[i]].prev = prev;
        prev = order[i];
    }
    list[prev].next = TAIL;
    list[TAIL].prev = prev;
    free(order);
    Edges es = {list, count};
    Fixed left_bound = 0, right_bound = width << 16;
    if (is_convex(&contours) && edges_count >= 2) {
        walk_convex_edges(&es, &mask, height, left_bound, right_bound);
    } else {
        bool skip_intersect = point_count > (size_t)height * 2;
        walk_edges(&es, &mask, 0, height, left_bound, right_bound, skip_intersect);
    }
    free(es.list);
    free_contours(&contours);
    return true;
}

void aaa_mask_free(AaaMask *mask)
{
    free(mask->data);
    mask->data = NULL;
}

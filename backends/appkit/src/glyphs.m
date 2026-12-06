/* glyphs.rs: glyphs drawn like Chromium on macOS (opt-in with
 * PAM_DESKTOP_TEXT_GAMMA=1).
 *
 * Chromium does not let Core Graphics draw text into the page: Skia's
 * SkScalerContext_Mac rasterizes each glyph once into an offscreen RGB
 * bitmap (black on white, Core Graphics' own subpixel quantization off) at
 * one of four horizontal quarter-pixel phases, turns it into an 8-bit
 * coverage mask, corrects it and blends the mask in the text colour at a
 * whole device pixel. This module reproduces that pipeline for the layout
 * manager (text.m PABGlyphPlacer). Masks live in one cache per process:
 * least recently used first above BUDGET bytes, released whole when no
 * window is visible. */
#import "appkit.h"
#import "glyphs.h"

#include <float.h>

/* Bytes of masks kept before the least recently used are dropped. */
#define BUDGET (512 * 1024)
/* Largest run buffer kept between draws. */
#define RUN_BUFFER (64 * 1024)
/* Bookkeeping per cached glyph (map entry, vector). */
#define ENTRY_OVERHEAD 64
/* Glyphs larger than this (device pixels) are left to Core Graphics. */
#define MAX_SIDE 256

typedef struct glyph_key {
    size_t font;
    CGGlyph glyph;
    /* Quarter-pixel phase, 0-3. */
    uint8_t phase;
    /* Smoothed (`auto`) masks also depend on the text luminance level. */
    bool smooth;
    uint8_t level;
} glyph_key;

typedef struct mask {
    glyph_key key;
    /* 8-bit coverage, width x height; NULL for a glyph without ink. */
    uint8_t *coverage;
    size_t capacity;
    /* Offset of the mask's top-left pixel from the glyph origin, in device
       pixels, y down. */
    int32_t left, top, width, height;
    uint64_t used;
    bool occupied;
} mask;

typedef enum smoothing {
    /* Smoothing changes nothing. */
    SMOOTHING_NONE,
    /* Smoothing dilates glyphs (macOS 10.14+). */
    SMOOTHING_SOME,
    /* Smoothing draws subpixel (LCD) coverage. */
    SMOOTHING_SUBPIXEL,
    SMOOTHING_UNKNOWN
} smoothing;

/* An open-addressing table of masks. */
static struct {
    mask *slots;
    size_t capacity, count;
    /* Fonts by id, kept alive so that an address seen again is the same font. */
    NSMutableDictionary<NSNumber *, NSFont *> *fonts;
    size_t next_font;
    size_t bytes;
    uint64_t clock;
    /* The coverage of the run being drawn (reused). */
    uint8_t *run;
    size_t run_capacity;
    /* The offscreen RGB bitmap glyphs are drawn into, grown as needed. */
    CGContextRef offscreen;
    size_t offscreen_width, offscreen_height;
    /* Skia's sRGB correcting tables, one per luminance level. */
    uint8_t (*tables)[256];
    smoothing smooth_behavior;
    bool busy;
} CACHE = {.smooth_behavior = SMOOTHING_UNKNOWN};

bool glyphs_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("PAM_DESKTOP_TEXT_GAMMA");
        enabled = value && strcmp(value, "1") == 0;
    }
    return enabled;
}

static bool key_eq(glyph_key a, glyph_key b)
{
    return a.font == b.font && a.glyph == b.glyph && a.phase == b.phase && a.smooth == b.smooth &&
           a.level == b.level;
}

static size_t key_hash(glyph_key k)
{
    uint64_t h = (uint64_t)k.font * 0x9E3779B97F4A7C15ull;
    h ^= ((uint64_t)k.glyph << 8 | (uint64_t)k.phase << 4 | (uint64_t)k.smooth << 3 | k.level) * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 29;
    return (size_t)h;
}

static mask *find(glyph_key key)
{
    if (!CACHE.capacity)
        return NULL;
    for (size_t i = key_hash(key) & (CACHE.capacity - 1);; i = (i + 1) & (CACHE.capacity - 1)) {
        if (!CACHE.slots[i].occupied)
            return NULL;
        if (key_eq(CACHE.slots[i].key, key))
            return &CACHE.slots[i];
    }
}

static void insert_slot(mask m)
{
    for (size_t i = key_hash(m.key) & (CACHE.capacity - 1);; i = (i + 1) & (CACHE.capacity - 1)) {
        if (!CACHE.slots[i].occupied) {
            CACHE.slots[i] = m;
            CACHE.slots[i].occupied = true;
            return;
        }
    }
}

static void rehash(size_t capacity)
{
    mask *old = CACHE.slots;
    size_t old_capacity = CACHE.capacity;
    CACHE.slots = calloc(capacity, sizeof(mask));
    CACHE.capacity = capacity;
    for (size_t i = 0; i < old_capacity; i++)
        if (old[i].occupied)
            insert_slot(old[i]);
    free(old);
}

static mask *insert(mask m)
{
    if ((CACHE.count + 1) * 2 > CACHE.capacity)
        rehash(CACHE.capacity ? CACHE.capacity * 2 : 64);
    insert_slot(m);
    CACHE.count++;
    return find(m.key);
}

static size_t mask_bytes(const mask *m) { return ENTRY_OVERHEAD + m->capacity; }

/* Removes every occupied slot `drop` selects, then rebuilds the table. */
static void remove_where(bool (*drop)(const mask *, void *), void *data)
{
    mask *old = CACHE.slots;
    size_t old_capacity = CACHE.capacity;
    CACHE.slots = old_capacity ? calloc(old_capacity, sizeof(mask)) : NULL;
    CACHE.count = 0;
    for (size_t i = 0; i < old_capacity; i++) {
        if (!old[i].occupied)
            continue;
        if (drop(&old[i], data)) {
            CACHE.bytes -= mask_bytes(&old[i]);
            free(old[i].coverage);
        } else {
            insert_slot(old[i]);
            CACHE.count++;
        }
    }
    free(old);
}

static bool drop_all(const mask *m, void *data) { return true; }

/* Drops every cached mask, font and buffer (no window is visible). */
void glyphs_release(void)
{
    if (CACHE.busy)
        return;
    smoothing behavior = CACHE.smooth_behavior;
    remove_where(drop_all, NULL);
    free(CACHE.slots);
    CACHE.slots = NULL;
    CACHE.capacity = 0;
    CACHE.fonts = nil;
    CACHE.next_font = 0;
    CACHE.bytes = 0;
    CACHE.clock = 0;
    free(CACHE.run);
    CACHE.run = NULL;
    CACHE.run_capacity = 0;
    if (CACHE.offscreen)
        CGContextRelease(CACHE.offscreen);
    CACHE.offscreen = NULL;
    CACHE.offscreen_width = CACHE.offscreen_height = 0;
    free(CACHE.tables);
    CACHE.tables = NULL;
    CACHE.smooth_behavior = behavior;
}

/* `sk_pow2_table`: undoes Core Graphics' 2.0 smoothing gamma. */
uint32_t glyphs_pow2(uint32_t value) { return (value * value + 128) / 255; }

/* `SkComputeLuminance`. */
static uint32_t luminance(uint32_t r, uint32_t g, uint32_t b) { return (r * 54 + g * 183 + b * 19) >> 8; }

static float srgb_to_linear(float value)
{
    return value <= 0.04045f ? value / 12.92f : powf((value + 0.055f) / 1.055f, 2.4f);
}

static float linear_to_srgb(float value)
{
    return value <= 0.0031308f ? value * 12.92f : 1.055f * powf(value, 1.0f / 2.4f) - 0.055f;
}

/* `SkTMaskGamma_build_correcting_lut` with contrast 0 and sRGB gamma. */
void glyphs_correcting_table(uint8_t table[256], uint32_t source)
{
    float src = (float)source / 255.0f;
    float lin_src = srgb_to_linear(src);
    float dst = 1.0f - src;
    float lin_dst = srgb_to_linear(dst);
    if (fabsf(src - dst) < 1.0f / 256.0f) {
        for (int i = 0; i < 256; i++)
            table[i] = pab_u8(roundf(255.0f * ((float)i / 255.0f)));
        return;
    }
    for (int i = 0; i < 256; i++) {
        float srca = (float)i / 255.0f;
        float lin_out = lin_src * srca + (1.0f - srca) * lin_dst;
        float out = linear_to_srgb(lin_out);
        float result = (out - dst) / (src - dst);
        table[i] = pab_u8(pab_clampf(roundf(255.0f * result), 0.0f, 255.0f));
    }
}

/* Skia's `SkTMaskGamma<3,3,3>` correcting tables for gamma sRGB, contrast
   0 (`SK_GAMMA_SRGB`, `SK_GAMMA_CONTRAST=0.0` on macOS). */
static uint8_t (*tables(void))[256]
{
    if (!CACHE.tables) {
        CACHE.tables = calloc(8, 256);
        for (uint32_t level = 0; level < 8; level++)
            glyphs_correcting_table(CACHE.tables[level], (level << 5) | (level << 2) | (level >> 1));
    }
    return CACHE.tables;
}

/* `SkCTFontGetSmoothBehavior`: draws a glyph with and without smoothing. */
static smoothing smoothing_behavior(void)
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    if (!space)
        return SMOOTHING_NONE;
    NSFont *font = [NSFont systemFontOfSize:16.0];
    CTFontRef ct = (__bridge CTFontRef)font;
    CGGlyph glyph = 0;
    UniChar character = 'W';
    CTFontGetGlyphsForCharacters(ct, &character, &glyph, 1);
    uint32_t pixels[2][24 * 24];
    bool drawn[2] = {false, false};
    for (int smooth = 0; smooth < 2; smooth++) {
        uint32_t info = kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst;
        CGContextRef context = CGBitmapContextCreate(NULL, 24, 24, 8, 24 * 4, space, info);
        if (!context)
            continue;
        CGContextSetShouldSmoothFonts(context, smooth);
        CGContextSetShouldAntialias(context, true);
        CGContextSetTextDrawingMode(context, kCGTextFill);
        CGContextSetGrayFillColor(context, 1.0, 1.0);
        CGPoint point = CGPointMake(2.0, 5.0);
        CTFontDrawGlyphs(ct, &glyph, &point, 1, context);
        CGContextFlush(context);
        const uint32_t *data = CGBitmapContextGetData(context);
        if (data) {
            memcpy(pixels[smooth], data, sizeof pixels[smooth]);
            drawn[smooth] = true;
        }
        CGContextRelease(context);
    }
    CGColorSpaceRelease(space);
    if (!drawn[0] || !drawn[1])
        return SMOOTHING_NONE;
    smoothing behavior = SMOOTHING_NONE;
    for (int i = 0; i < 24 * 24; i++) {
        uint32_t a = pixels[0][i], b = pixels[1][i];
        uint32_t r = (b >> 16) & 0xFF, g = (b >> 8) & 0xFF, bl = b & 0xFF;
        if (r != g || r != bl)
            return SMOOTHING_SUBPIXEL;
        if (a != b)
            behavior = SMOOTHING_SOME;
    }
    return behavior;
}

static smoothing cache_smoothing(void)
{
    if (CACHE.smooth_behavior == SMOOTHING_UNKNOWN)
        CACHE.smooth_behavior = smoothing_behavior();
    return CACHE.smooth_behavior;
}

/* The luminance level (3 bits) of the text colour Skia picks the mask gamma
   with, after `SkTypeface_Mac::onFilterRec` scales the colour for Core
   Graphics' smoothing. */
static uint8_t luminance_level(NSColor *_Nullable color, smoothing smooth)
{
    uint32_t r = 0, g = 0, b = 0;
    NSColor *srgb = [color colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    if (srgb) {
#define CHANNEL(v) pab_u32(round(pab_clamp((v), 0.0, 1.0) * 255.0))
        r = CHANNEL(srgb.redComponent);
        g = CHANNEL(srgb.greenComponent);
        b = CHANNEL(srgb.blueComponent);
#undef CHANNEL
    }
    if (smooth == SMOOTHING_SUBPIXEL) {
        r = r * 3 / 4;
        g = g * 3 / 4;
        b = b * 3 / 4;
    } else {
        r /= 2;
        g /= 2;
        b /= 2;
    }
    return (uint8_t)(luminance(r, g, b) >> 5);
}

/* The cache's id for `font`. */
static size_t font_id(NSFont *font)
{
    if (!CACHE.fonts)
        CACHE.fonts = [NSMutableDictionary new];
    __block NSNumber *found = nil;
    [CACHE.fonts enumerateKeysAndObjectsUsingBlock:^(NSNumber *id, NSFont *kept, BOOL *stop) {
      if (kept == font) {
          found = id;
          *stop = YES;
      }
    }];
    if (found)
        return found.unsignedLongValue;
    size_t id = CACHE.next_font++;
    CACHE.fonts[@(id)] = font;
    return id;
}

static size_t next_power_of_two(size_t v)
{
    size_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

/* `SkScalerContext_Mac::Offscreen::getCG`: the glyph drawn black on white
   into a device RGB bitmap; returns its pixels and row stride. */
static const uint32_t *draw_offscreen(CTFontRef font, CGGlyph glyph, glyph_key key, int32_t left, int32_t top,
                                      int32_t width_i, int32_t height_i, double scale, size_t *stride_out)
{
    size_t width = (size_t)width_i, height = (size_t)height_i;
    bool grow = !CACHE.offscreen || CACHE.offscreen_width < width || CACHE.offscreen_height < height;
    if (grow) {
        size_t w = CACHE.offscreen ? CACHE.offscreen_width : 0, h = CACHE.offscreen ? CACHE.offscreen_height : 0;
        w = next_power_of_two(w > width ? w : width);
        h = next_power_of_two(h > height ? h : height);
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        if (!space)
            return NULL;
        uint32_t info = kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst;
        CGContextRef context = CGBitmapContextCreate(NULL, w, h, 8, w * 4, space, info);
        CGColorSpaceRelease(space);
        if (!context)
            return NULL;
        /* Skia does quantization and subpixel positioning itself. */
        CGContextSetAllowsFontSubpixelQuantization(context, false);
        CGContextSetShouldSubpixelQuantizeFonts(context, false);
        CGContextSetAllowsFontSubpixelPositioning(context, true);
        CGContextSetShouldSubpixelPositionFonts(context, true);
        CGContextSetTextDrawingMode(context, kCGTextFill);
        CGContextSetGrayFillColor(context, 0.0, 1.0);
        CGContextSetShouldAntialias(context, true);
        if (CACHE.offscreen)
            CGContextRelease(CACHE.offscreen);
        CACHE.offscreen = context;
        CACHE.offscreen_width = w;
        CACHE.offscreen_height = h;
    }
    CGContextRef context = CACHE.offscreen;
    size_t stride = CACHE.offscreen_width, rows = CACHE.offscreen_height;
    CGContextSetShouldSmoothFonts(context, key.smooth);
    CGContextSetTextMatrix(context, CGAffineTransformMake(scale, 0, 0, scale, 0, 0));
    uint32_t *pixels = CGBitmapContextGetData(context);
    if (!pixels)
        return NULL;
    /* White, only where the glyph goes (rows from the top of the bitmap). */
    for (size_t y = 0; y < height && y < rows; y++)
        for (size_t x = 0; x < width; x++)
            pixels[y * stride + x] = 0xFFFFFFFFu;
    /* The bitmap's y axis points up from its bottom row: the glyph's box
       occupies its top `height` rows. Positions are scaled by the text
       matrix. */
    CGPoint point = CGPointMake(((double)(-left) + (double)key.phase / 4.0) / scale, ((double)rows + (double)top) / scale);
    CTFontDrawGlyphs(font, &glyph, &point, 1, context);
    CGContextFlush(context);
    *stride_out = stride;
    return pixels;
}

static int32_t sat_i32(double v)
{
    return v != v ? 0 : v <= -2147483648.0 ? INT32_MIN : v >= 2147483647.0 ? INT32_MAX : (int32_t)v;
}

/* `SkScalerContext_Mac::generateMetrics` + `generateImage`. Fonts keep their
   size (and optical size); a device scale goes into the text matrix, as
   Skia's `fTransform`. */
static mask rasterize(glyph_key key, CTFontRef font, double scale)
{
    CGGlyph glyph = key.glyph;
    CGRect bounds = CGRectZero;
    CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, &glyph, &bounds, 1);
    mask empty = {.key = key};
    if (bounds.size.width <= 0.0 || bounds.size.height <= 0.0)
        return empty;
    double sub_x = (double)key.phase / 4.0;
    /* Device pixels, y down from the baseline; the right edge grows by the
       phase, the box is rounded out and outset by one pixel. */
    int32_t left = sat_i32(floor(bounds.origin.x * scale)) - 1;
    int32_t top = sat_i32(floor(-(bounds.origin.y + bounds.size.height) * scale)) - 1;
    int32_t right = sat_i32(ceil((bounds.origin.x + bounds.size.width) * scale + sub_x)) + 1;
    int32_t bottom = sat_i32(ceil(-bounds.origin.y * scale)) + 1;
    int32_t width = right - left, height = bottom - top;
    if (width > MAX_SIDE || height > MAX_SIDE) {
        empty.width = width;
        empty.height = height;
        return empty;
    }
    const uint8_t *table = key.smooth ? tables()[key.level] : NULL;
    size_t stride = 0;
    const uint32_t *pixels = draw_offscreen(font, glyph, key, left, top, width, height, scale, &stride);
    if (!pixels)
        return empty;
    size_t w = (size_t)width, h = (size_t)height;
    uint8_t *coverage = malloc(w * h ? w * h : 1);
    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            uint32_t pixel = pixels[y * stride + x];
            uint32_t r = (pixel >> 16) & 0xFF, g = (pixel >> 8) & 0xFF, b = pixel & 0xFF;
            if (key.smooth) {
                /* Core Graphics smooths with a 2.0 coverage gamma. */
                r = glyphs_pow2(r);
                g = glyphs_pow2(g);
                b = glyphs_pow2(b);
            }
            uint32_t value = luminance(0xFF - r, 0xFF - g, 0xFF - b);
            if (table)
                value = table[value];
            coverage[y * w + x] = (uint8_t)value;
        }
    }
    /* Only the inked box is kept (Skia's box has a one-pixel outset). */
    long y0 = -1, y1 = -1;
    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            if (coverage[y * w + x]) {
                if (y0 < 0)
                    y0 = (long)y;
                y1 = (long)y;
                break;
            }
        }
    }
    if (y0 < 0) {
        free(coverage);
        return empty;
    }
    size_t x0 = 0, x1 = w - 1;
    bool found = false;
    for (size_t x = 0; x < w && !found; x++)
        for (long y = y0; y <= y1; y++)
            if (coverage[(size_t)y * w + x]) {
                x0 = x;
                found = true;
                break;
            }
    found = false;
    for (size_t x = w; x-- > 0 && !found;)
        for (long y = y0; y <= y1; y++)
            if (coverage[(size_t)y * w + x]) {
                x1 = x;
                found = true;
                break;
            }
    size_t kw = x1 - x0 + 1, kh = (size_t)(y1 - y0 + 1);
    uint8_t *kept = malloc(kw * kh);
    for (size_t y = 0; y < kh; y++)
        memcpy(kept + y * kw, coverage + ((size_t)y0 + y) * w + x0, kw);
    free(coverage);
    mask out = {.key = key,
                .coverage = kept,
                .capacity = kw * kh,
                .left = left + (int32_t)x0,
                .top = top + (int32_t)y0,
                .width = (int32_t)kw,
                .height = (int32_t)kh};
    return out;
}

/* Rasterizes `key` unless cached. false when the glyph is too large. */
static bool ensure(glyph_key key, CTFontRef font, double scale)
{
    mask *cached = find(key);
    if (cached)
        return cached->width <= MAX_SIDE && cached->height <= MAX_SIDE;
    mask m = rasterize(key, font, scale);
    bool fits = m.width <= MAX_SIDE && m.height <= MAX_SIDE;
    CACHE.bytes += mask_bytes(&m);
    insert(m);
    return fits;
}

typedef struct age {
    uint64_t used;
    glyph_key key;
} age;

static int by_age(const void *a, const void *b)
{
    uint64_t x = ((const age *)a)->used, y = ((const age *)b)->used;
    return x < y ? -1 : x > y;
}

typedef struct dropping {
    const age *ages;
    size_t count;
} dropping;

static bool drop_listed(const mask *m, void *data)
{
    const dropping *d = data;
    for (size_t i = 0; i < d->count; i++)
        if (key_eq(d->ages[i].key, m->key))
            return true;
    return false;
}

/* Drops the least recently used masks while over budget. */
static void trim(void)
{
    if (CACHE.bytes <= BUDGET)
        return;
    age *ages = malloc(CACHE.count * sizeof *ages);
    size_t n = 0;
    for (size_t i = 0; i < CACHE.capacity; i++)
        if (CACHE.slots[i].occupied)
            ages[n++] = (age){CACHE.slots[i].used, CACHE.slots[i].key};
    qsort(ages, n, sizeof *ages, by_age);
    size_t target = BUDGET * 3 / 4, bytes = CACHE.bytes, drop = 0;
    for (; drop < n && bytes > target; drop++) {
        mask *m = find(ages[drop].key);
        bytes -= mask_bytes(m);
    }
    dropping d = {ages, drop};
    remove_where(drop_listed, &d);
    free(ages);
    NSMutableSet<NSNumber *> *used = [NSMutableSet new];
    for (size_t i = 0; i < CACHE.capacity; i++)
        if (CACHE.slots[i].occupied)
            [used addObject:@(CACHE.slots[i].key.font)];
    for (NSNumber *id in CACHE.fonts.allKeys)
        if (![used containsObject:id])
            [CACHE.fonts removeObjectForKey:id];
}

typedef struct placed {
    glyph_key key;
    double column, row;
} placed;

bool glyphs_draw(CGContextRef context, NSFont *font, const CGGlyph *glyphs, const CGPoint *positions, size_t count,
                 NSColor *_Nullable color, bool smooth)
{
    CGAffineTransform device = CGContextGetUserSpaceToDeviceSpaceTransform(context);
    /* Device pixels must be a plain scale of user space (either y
       direction: layer contexts flip in the CTM or in the device transform). */
    if (device.b != 0.0 || device.c != 0.0 || device.a <= 0.0 || device.d == 0.0)
        return false;
    if (fabs(device.a - fabs(device.d)) > DBL_EPSILON)
        return false;
    CTFontRef ct = (__bridge CTFontRef)font;
    if (CTFontGetSymbolicTraits(ct) & kCTFontTraitColorGlyphs)
        return false;
    double scale = device.a;
    if (CACHE.busy)
        return false;
    CACHE.busy = true;
    smooth = smooth && cache_smoothing() != SMOOTHING_NONE;
    uint8_t level = smooth ? luminance_level(color, cache_smoothing()) : 0;
    size_t id = font_id(font);
    placed *all = malloc((count ? count : 1) * sizeof *all);
    /* Device pixels counted downwards, like Skia's. */
    double flip = device.d > 0 ? 1.0 : device.d < 0 ? -1.0 : device.d;
    double scale_y = fabs(device.d), offset_y = flip * device.ty;
    for (size_t i = 0; i < count; i++) {
        double x = device.a * positions[i].x + device.tx;
        double y = scale_y * positions[i].y + offset_y;
        /* Skia's subpixel rounding: x to the nearest quarter, y to the
           nearest pixel. */
        double quarters = floor((x + 0.125) * 4.0);
        double column = floor(quarters / 4.0);
        uint8_t phase = pab_u8(quarters - column * 4.0);
        double row = floor(y + 0.5);
        glyph_key key = {id, glyphs[i], phase, smooth, level};
        if (!ensure(key, ct, scale)) {
            free(all);
            CACHE.busy = false;
            return false;
        }
        all[i] = (placed){key, column, row};
    }
    uint64_t clock = ++CACHE.clock;
    /* The run's glyphs are blended into one coverage buffer (two overlapping
       edges cover a + b - ab, as two separate blends in one colour would)
       and drawn with a single image mask. */
    int64_t x0 = INT64_MAX, y0 = INT64_MAX, x1 = INT64_MIN, y1 = INT64_MIN;
    for (size_t i = 0; i < count; i++) {
        mask *m = find(all[i].key);
        if (!m)
            continue;
        m->used = clock;
        if (!m->coverage)
            continue;
        int64_t left = pab_i64(all[i].column) + m->left, top = pab_i64(all[i].row) + m->top;
        if (left < x0) x0 = left;
        if (top < y0) y0 = top;
        if (left + m->width > x1) x1 = left + m->width;
        if (top + m->height > y1) y1 = top + m->height;
    }
    if (x0 >= x1 || y0 >= y1) {
        free(all);
        trim();
        CACHE.busy = false;
        return true;
    }
    size_t width = (size_t)(x1 - x0), height = (size_t)(y1 - y0);
    size_t needed = width * height;
    if (CACHE.run_capacity < needed) {
        free(CACHE.run);
        CACHE.run = malloc(needed);
        CACHE.run_capacity = needed;
    }
    uint8_t *coverage = CACHE.run;
    memset(coverage, 0, needed);
    for (size_t i = 0; i < count; i++) {
        mask *m = find(all[i].key);
        if (!m || !m->coverage)
            continue;
        size_t left = (size_t)(pab_i64(all[i].column) + m->left - x0);
        size_t top = (size_t)(pab_i64(all[i].row) + m->top - y0);
        for (int32_t y = 0; y < m->height; y++) {
            uint8_t *target = coverage + (top + (size_t)y) * width + left;
            const uint8_t *source = m->coverage + (size_t)y * (size_t)m->width;
            for (int32_t x = 0; x < m->width; x++) {
                uint32_t a = target[x], b = source[x];
                target[x] = (uint8_t)(a + b - (a * b + 127) / 255);
            }
        }
    }
    free(all);
    /* Image-mask samples: 0 paints, 255 leaves the destination. */
    for (size_t i = 0; i < needed; i++)
        coverage[i] = 0xFF - coverage[i];
    /* The image reads the run buffer in place: it is drawn and released
       before the buffer is touched again. */
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, coverage, needed, NULL);
    CGImageRef image = provider ? CGImageMaskCreate(width, height, 8, 8, width, provider, NULL, false) : NULL;
    if (image) {
        CGContextSaveGState(context);
        if (color)
            CGContextSetFillColorWithColor(context, color.CGColor);
        CGContextSetInterpolationQuality(context, kCGInterpolationNone);
        /* Images are drawn bottom row first from the rect's origin: in a
           y-down space they would be upside down. */
        CGContextScaleCTM(context, 1.0, -1.0);
        double left = ((double)x0 - device.tx) / device.a;
        double top = ((double)y0 - offset_y) / scale_y;
        CGSize size = CGSizeMake((double)width / device.a, (double)height / scale_y);
        CGContextDrawImage(context, CGRectMake(left, -(top + size.height), size.width, size.height), image);
        CGContextRestoreGState(context);
        CGImageRelease(image);
    }
    CGDataProviderRelease(provider);
    /* Keep the buffer for the next run unless one long run grew it. */
    if (CACHE.run_capacity > RUN_BUFFER) {
        free(CACHE.run);
        CACHE.run = NULL;
        CACHE.run_capacity = 0;
    }
    trim();
    CACHE.busy = false;
    return true;
}

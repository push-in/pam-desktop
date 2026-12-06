/* text.rs: paragraph typesetting with TextKit, shared by measurement,
 * drawing, hit testing and selection so that all four always agree.
 *
 * One layout manager serves every paragraph: a view keeps only its
 * attributed string and the paragraph is laid out again when it is
 * measured, painted or hit tested. Views cache their pixels in their layer,
 * so this happens when the text or the box changes, not on every frame. */
#import "appkit.h"
#import "fonts.h"
#import "glyphs.h"
#import "paint.h"
#import "text.h"

/* Stands for "no width limit": far wider than any line of text. */
static const CGFloat UNBOUNDED = 10000000.0;
/* Fonts kept resolved; the cache is dropped whole when it outgrows this. */
#define FONT_CACHE_LIMIT 256
/* Measured paragraphs kept for the next measurement of the same text. */
#define MEASURE_CACHE_LIMIT 32
/* Closes an inline box in the laid-out string. Like the shared SPACER_CLOSE
   (WORD JOINER) it never breaks from the text on either side, but it is a
   real glyph, so TextKit applies its kern. */
#define LAYOUT_SPACER_CLOSE 0x00A0u

/* Set while a paragraph draws its glyphs as Chromium's masks: -1 none,
   else whether they are smoothed (`-webkit-font-smoothing: auto`). */
static int PLACE_GLYPHS = -1;

/* Rust `char::is_whitespace` of one UTF-16 unit (surrogates are not chars). */
static bool is_whitespace(unichar u)
{
    return (u >= 0x09 && u <= 0x0D) || u == 0x20 || u == 0x85 || u == 0xA0 || u == 0x1680 ||
           (u >= 0x2000 && u <= 0x200A) || u == 0x2028 || u == 0x2029 || u == 0x202F || u == 0x205F || u == 0x3000;
}

static bool is_break_after(unichar u) { return u == 0x2d || u == 0x2f || u == 0x2010 || u == 0x2013 || u == 0x2014; }

/* The unbreakable run starting at `index`: up to the next space, or just
   past the next hyphen or slash (where browsers may break too). */
static NSRange word_at(NSString *text, NSUInteger index)
{
    NSUInteger length = text.length, end = index;
    while (end < length) {
        unichar unit = [text characterAtIndex:end];
        if (is_whitespace(unit))
            break;
        end++;
        if (is_break_after(unit))
            break;
    }
    return NSMakeRange(index, end - index);
}

/* Lines of a paragraph that holds inline-blocks: the paragraph style makes
   every line as tall as the tallest box, while CSS grows only the lines a
   box sits on. */
@interface PABLineRule : NSObject {
  @public
    /* The height of a line without a box (the block's line height). */
    CGFloat base;
    /* Plain lines' baseline minus the boxed lines' one, below the top. */
    CGFloat baseline;
    /* Laid-out character ranges of the inline-blocks. */
    NSRange *boxes;
    size_t box_count;
}
@end

@implementation PABLineRule
- (void)dealloc { free(boxes); }
@end

/* CSS `overflow-wrap: normal`: a word wider than the column is never
   broken. TextKit breaks it between characters, so while the loaded
   paragraph has such a word, a line that starts with one is made as wide as
   the word: it overflows the column alone, like a browser. */
@interface PABWordContainer : NSTextContainer {
  @public
    bool wide;
}
@end

@implementation PABWordContainer
- (NSRect)lineFragmentRectForProposedRect:(NSRect)proposed
                                  atIndex:(NSUInteger)index
                         writingDirection:(NSWritingDirection)direction
                            remainingRect:(NSRect *)remaining
{
    NSRect rect = [super lineFragmentRectForProposedRect:proposed
                                                 atIndex:index
                                        writingDirection:direction
                                           remainingRect:remaining];
    NSTextStorage *storage = wide ? self.layoutManager.textStorage : nil;
    if (storage) {
        NSRange word = word_at(storage.string, index);
        if (word.length > 0) {
            CGFloat width = ceil([storage attributedSubstringFromRange:word].size.width);
            if (width > rect.size.width)
                rect.size.width = width;
        }
    }
    return rect;
}

- (BOOL)isSimpleRectangularTextContainer { return !wide; }
@end

@interface PABLineHeights : NSObject <NSLayoutManagerDelegate> {
  @public
    PABLineRule *rule;
}
@end

@implementation PABLineHeights
- (BOOL)layoutManager:(NSLayoutManager *)manager
    shouldSetLineFragmentRect:(inout NSRect *)rect
         lineFragmentUsedRect:(inout NSRect *)used
               baselineOffset:(inout CGFloat *)baseline
              inTextContainer:(NSTextContainer *)container
                forGlyphRange:(NSRange)glyphs
{
    PABLineRule *r = rule;
    if (!r)
        return NO;
    NSRange characters = [manager characterRangeForGlyphRange:glyphs actualGlyphRange:NULL];
    NSUInteger start = characters.location, end = characters.location + characters.length;
    for (size_t i = 0; i < r->box_count; i++)
        if (r->boxes[i].location < end && start < r->boxes[i].location + r->boxes[i].length)
            return NO;
    rect->size.height = r->base;
    used->size.height = r->base;
    *baseline += r->baseline;
    return YES;
}
@end

/* `positions` (user space) moved so that, in device space, x lands on
   Skia's quarter pixel and y on a whole pixel. false when the user space is
   rotated or skewed (glyphs keep their exact positions). */
static bool quarter_positions(const CGPoint *positions, size_t count, CGAffineTransform device, CGPoint *out)
{
    if (device.b != 0.0 || device.c != 0.0 || device.a == 0.0 || device.d == 0.0)
        return false;
    for (size_t i = 0; i < count; i++) {
        CGPoint point = positions[i];
        double x = device.a * point.x + device.tx;
        double y = device.d * point.y + device.ty;
        double qx = floor((x + 0.125) * 4.0) / 4.0;
        double qy = floor(y + 0.5);
        out[i] = CGPointMake(point.x + (qx - x) / device.a, point.y + (qy - y) / device.d);
    }
    return true;
}

/* While a paragraph draws Chromium's masks (PLACE_GLYPHS), draws the run
   with glyphs_draw. Glyphs that pipeline leaves to Core Graphics are placed
   like Skia's subpixel text: along the baseline on a quarter of a device
   pixel, the baseline on a whole pixel. */
@interface PABGlyphPlacer : NSLayoutManager
@end

@implementation PABGlyphPlacer
- (void)showCGGlyphs:(const CGGlyph *)glyphs
           positions:(const CGPoint *)positions
               count:(NSInteger)count
                font:(NSFont *)font
          textMatrix:(CGAffineTransform)matrix
          attributes:(NSDictionary<NSAttributedStringKey, id> *)attributes
           inContext:(CGContextRef)context
{
    CGPoint *placed = NULL;
    if (PLACE_GLYPHS >= 0 && count > 0 && positions && glyphs) {
        id color = attributes[NSForegroundColorAttributeName];
        NSColor *fill = [color isKindOfClass:NSColor.class] ? color : nil;
        if (glyphs_draw(context, font, glyphs, positions, (size_t)count, fill, PLACE_GLYPHS == 1))
            return;
        CGAffineTransform device = CGContextGetUserSpaceToDeviceSpaceTransform(context);
        placed = malloc((size_t)count * sizeof *placed);
        if (quarter_positions(positions, (size_t)count, device, placed))
            positions = placed;
    }
    [super showCGGlyphs:glyphs
              positions:positions
                  count:count
                   font:font
             textMatrix:matrix
             attributes:attributes
              inContext:context];
    free(placed);
}
@end

/* A cache key: the bytes of what decides the cached value, and their
   hash (FNV-1a), compared without Objective-C messages. */
typedef struct {
    uint8_t *bytes;
    size_t len, cap;
    uint64_t hash;
} pab_key;

static void key_bytes(pab_key *key, const void *bytes, size_t len)
{
    if (key->len + len > key->cap) {
        size_t cap = key->cap ? key->cap : 64;
        while (cap < key->len + len)
            cap *= 2;
        key->bytes = realloc(key->bytes, cap);
        if (!key->bytes)
            abort();
        key->cap = cap;
    }
    memcpy(key->bytes + key->len, bytes, len);
    key->len += len;
}

static void key_str(pab_key *key, pam_desktop_str s)
{
    uint64_t len = s.len;
    key_bytes(key, &len, sizeof len);
    if (s.len)
        key_bytes(key, s.ptr, s.len);
}

static void key_f32(pab_key *key, float v)
{
    uint32_t bits;
    memcpy(&bits, &v, sizeof bits);
    key_bytes(key, &bits, sizeof bits);
}

static void key_finish(pab_key *key)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < key->len; i++)
        hash = (hash ^ key->bytes[i]) * 1099511628211ull;
    key->hash = hash;
}

static bool key_equal(const pab_key *a, const pab_key *b)
{
    return a->hash == b->hash && a->len == b->len && memcmp(a->bytes, b->bytes, a->len) == 0;
}

static void key_free(pab_key *key)
{
    free(key->bytes);
    *key = (pab_key){0};
}

@interface PABTypesetter : NSObject {
  @public
    NSTextStorage *storage;
    NSLayoutManager *manager;
    PABLineHeights *lines;
    PABWordContainer *container;
    /* Fonts by their spec (FONT_CACHE_LIMIT, then all are dropped). */
    pab_key font_keys[FONT_CACHE_LIMIT];
    void *font_values[FONT_CACHE_LIMIT]; /* NSFont, retained */
    size_t font_count;
    /* Paragraph and width the storage currently holds. */
    uint64_t loaded_serial;
    uint32_t loaded_width;
    uint64_t next_serial;
    /* Paragraphs measured lately, by what decides their size. */
    pab_key measured_keys[MEASURE_CACHE_LIMIT];
    NSMutableArray<PABParagraph *> *measured;
}
@end

@implementation PABTypesetter
- (instancetype)init
{
    if ((self = [super init])) {
        storage = [NSTextStorage new];
        manager = [PABGlyphPlacer new];
        container = [[PABWordContainer alloc] initWithSize:NSMakeSize(UNBOUNDED, UNBOUNDED)];
        /* Text starts exactly at the origin the view gives. */
        container.lineFragmentPadding = 0.0;
        [manager addTextContainer:container];
        /* Paragraphs are laid out on demand, never behind our back. */
        manager.backgroundLayoutEnabled = NO;
        manager.usesFontLeading = YES;
        [storage addLayoutManager:manager];
        lines = [PABLineHeights new];
        manager.delegate = lines;
        next_serial = 1;
        measured = [NSMutableArray new];
    }
    return self;
}
@end

/* PAM_DESKTOP_PROFILE=1: how often the typesetter works, printed at exit. */
static struct {
    unsigned long measures, hits, loads, rewraps;
} COUNTS;

static void print_counts(void)
{
    fprintf(stderr, "[pam-desktop profile] text: %lu measures, %lu cached, %lu loads, %lu rewraps\n", COUNTS.measures,
            COUNTS.hits, COUNTS.loads, COUNTS.rewraps);
}

static PABTypesetter *typesetter(void)
{
    static PABTypesetter *shared;
    if (!shared) {
        shared = [PABTypesetter new];
        const char *profile = getenv("PAM_DESKTOP_PROFILE");
        if (profile && !strcmp(profile, "1"))
            atexit(print_counts);
    }
    return shared;
}


/* AppKit's weight scale (-1..1) for a CSS weight. */
static CGFloat system_weight(uint16_t weight)
{
    static const double STOPS[9][2] = {{100.0, -0.8}, {200.0, -0.6}, {300.0, -0.4}, {400.0, 0.0},  {500.0, 0.23},
                                       {600.0, 0.3},  {700.0, 0.4},  {800.0, 0.56}, {900.0, 0.62}};
    double w = pab_clamp((double)weight, 100.0, 900.0);
    for (int i = 0; i < 8; i++) {
        double low = STOPS[i][0], from = STOPS[i][1], high = STOPS[i + 1][0], to = STOPS[i + 1][1];
        if (w <= high)
            return from + (to - from) * (w - low) / (high - low);
    }
    return 0.62;
}

/* The font manager's 0..15 weight scale for a CSS weight. */
static NSInteger manager_weight(uint16_t weight)
{
    return weight <= 149 ? 2 : weight <= 249 ? 3 : weight <= 349 ? 4 : weight <= 449 ? 5 : weight <= 549 ? 6
           : weight <= 649 ? 8 : weight <= 749 ? 9 : weight <= 849 ? 10 : 12;
}

static bool parse_i32(const char *s, size_t len, int32_t *out)
{
    size_t i = 0;
    bool negative = false;
    if (i < len && (s[i] == '+' || s[i] == '-'))
        negative = s[i++] == '-';
    if (i == len)
        return false;
    int64_t value = 0;
    for (; i < len; i++) {
        if (s[i] < '0' || s[i] > '9')
            return false;
        value = value * 10 + (s[i] - '0');
        if (value > (int64_t)INT32_MAX + 1)
            return false;
    }
    if (negative)
        value = -value;
    if (value < INT32_MIN || value > INT32_MAX)
        return false;
    *out = (int32_t)value;
    return true;
}

static bool is_ascii_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

/* `"tnum", "liga" 0` as the font descriptor's feature settings. */
static NSArray *_Nullable feature_settings(pam_desktop_str features)
{
    NSMutableArray *settings = [NSMutableArray new];
    const char *p = features.ptr ? features.ptr : "", *end = p + features.len;
    while (p <= end) {
        const char *comma = memchr(p, ',', (size_t)(end - p));
        const char *stop = comma ? comma : end;
        /* split_whitespace: the first two words. */
        const char *words[2] = {NULL, NULL};
        size_t lens[2] = {0, 0};
        int count = 0;
        for (const char *q = p; q < stop && count < 2;) {
            while (q < stop && is_ascii_space(*q))
                q++;
            if (q >= stop)
                break;
            const char *w = q;
            while (q < stop && !is_ascii_space(*q))
                q++;
            words[count] = w;
            lens[count] = (size_t)(q - w);
            count++;
        }
        p = stop + 1;
        if (count == 0)
            continue;
        const char *tag = words[0];
        size_t tag_len = lens[0];
        while (tag_len && (tag[0] == '"' || tag[0] == '\'')) {
            tag++;
            tag_len--;
        }
        while (tag_len && (tag[tag_len - 1] == '"' || tag[tag_len - 1] == '\''))
            tag_len--;
        bool ascii = true;
        for (size_t i = 0; i < tag_len; i++)
            ascii = ascii && (unsigned char)tag[i] < 0x80;
        if (tag_len != 4 || !ascii)
            continue;
        int32_t value = 1;
        if (count > 1) {
            if (lens[1] == 2 && !memcmp(words[1], "on", 2))
                value = 1;
            else if (lens[1] == 3 && !memcmp(words[1], "off", 3))
                value = 0;
            else if (!parse_i32(words[1], lens[1], &value))
                value = 1;
        }
        NSString *tag_string = [[NSString alloc] initWithBytes:tag length:4 encoding:NSASCIIStringEncoding];
        [settings addObject:@{
            (__bridge NSString *)kCTFontOpenTypeFeatureTag : tag_string,
            (__bridge NSString *)kCTFontOpenTypeFeatureValue : @(value),
        }];
    }
    return settings.count ? settings : nil;
}

/* The system fonts are variable: Chromium sets their `wght` axis to the CSS
   weight itself (900 is wght 900), while AppKit's weight traits pick named
   instances (Black is wght 1000, a wider face). */
static NSFont *css_weight(NSFont *font, uint16_t weight, CGFloat size)
{
    const int32_t WGHT = ('w' << 24) | ('g' << 16) | ('h' << 8) | 't';
    uint16_t clamped = weight < 1 ? 1 : weight > 1000 ? 1000 : weight;
    NSDictionary *variation = @{@(WGHT) : @((double)clamped)};
    NSFontDescriptor *descriptor =
        [font.fontDescriptor fontDescriptorByAddingAttributes:@{NSFontVariationAttribute : variation}];
    return [NSFont fontWithDescriptor:descriptor size:size] ?: font;
}

/* The size of the font that shapes and draws `size` px text: the CSS size
   truncated to 1/64 px, only with Chromium's glyph masks. */
static CGFloat face_size(float size)
{
    CGFloat s = (CGFloat)fmaxf(size, 1.0f);
    return glyphs_enabled() ? floor(s * 64.0) / 64.0 : s;
}

typedef struct family_entry {
    pam_desktop_family_kind kind;
    char *name;
} family_entry;

typedef struct family_list {
    family_entry *items;
    size_t count, capacity;
} family_list;

static void collect_family(void *data, pam_desktop_family_kind kind, const char *name, size_t len)
{
    family_list *list = data;
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? list->capacity * 2 : 4;
        list->items = realloc(list->items, list->capacity * sizeof *list->items);
    }
    char *copy = malloc(len + 1);
    memcpy(copy, name, len);
    copy[len] = 0;
    /* A name with a NUL never names a font (`asset_path` refuses it). */
    list->items[list->count++] = (family_entry){kind, memchr(name, 0, len) ? NULL : copy};
    if (memchr(name, 0, len))
        free(copy);
}

static NSFont *resolve_font(const pam_desktop_font_spec *spec)
{
    CGFloat size = face_size(spec->size);
    CGFloat weight = system_weight(spec->weight);
    NSFont * (^system)(void) = ^{
      return css_weight([NSFont systemFontOfSize:size weight:weight], spec->weight, size);
    };
    NSFont * (^designed)(NSFontDescriptorSystemDesign) = ^NSFont *(NSFontDescriptorSystemDesign design) {
      NSFontDescriptor *descriptor = [system().fontDescriptor fontDescriptorWithDesign:design];
      return descriptor ? [NSFont fontWithDescriptor:descriptor size:size] : nil;
    };
    /* A CSS family list: the first family that exists wins. */
    NSFont *font = nil;
    bool generic_italic = spec->italic;
    char *list = malloc(spec->family.len + 1);
    if (spec->family.len)
        memcpy(list, spec->family.ptr, spec->family.len);
    list[spec->family.len] = 0;
    family_list families = {0};
    pam_desktop_font_families(list, collect_family, &families);
    free(list);
    for (size_t i = 0; i < families.count && !font; i++) {
        family_entry *family = &families.items[i];
        NSFont *candidate = nil;
        switch (family->kind) {
        case PAM_DESKTOP_FAMILY_ASSET:
            candidate = family->name ? fonts_font(family->name, size) : nil;
            break;
        case PAM_DESKTOP_FAMILY_SYSTEM_UI: candidate = system(); break;
        case PAM_DESKTOP_FAMILY_MONOSPACE:
            candidate = css_weight([NSFont monospacedSystemFontOfSize:size weight:weight], spec->weight, size);
            break;
        case PAM_DESKTOP_FAMILY_SERIF: candidate = designed(NSFontDescriptorSystemDesignSerif); break;
        case PAM_DESKTOP_FAMILY_ROUNDED: candidate = designed(NSFontDescriptorSystemDesignRounded); break;
        case PAM_DESKTOP_FAMILY_NAMED:
            if (family->name && NSThread.isMainThread) {
                NSFontManager *manager = NSFontManager.sharedFontManager;
                NSString *name = @(family->name) ?: @"";
                NSInteger w = manager_weight(spec->weight);
                NSFont *italic = spec->italic ? [manager fontWithFamily:name
                                                                  traits:NSItalicFontMask
                                                                  weight:w
                                                                    size:size]
                                              : nil;
                if (italic) {
                    /* The family has an italic face of its own. */
                    generic_italic = false;
                    candidate = italic;
                } else {
                    candidate = [manager fontWithFamily:name traits:0 weight:w size:size];
                }
            }
            break;
        }
        font = candidate;
    }
    for (size_t i = 0; i < families.count; i++)
        free(families.items[i].name);
    free(families.items);
    if (!font)
        font = system();
    if (generic_italic) {
        NSFontDescriptor *descriptor = font.fontDescriptor;
        NSFontDescriptorSymbolicTraits traits = descriptor.symbolicTraits | NSFontDescriptorTraitItalic;
        NSFont *italic = [NSFont fontWithDescriptor:[descriptor fontDescriptorWithSymbolicTraits:traits] size:size];
        if (italic)
            font = italic;
    }
    NSArray *settings = feature_settings(spec->features);
    if (settings) {
        NSFontDescriptor *descriptor =
            [font.fontDescriptor fontDescriptorByAddingAttributes:@{NSFontFeatureSettingsAttribute : settings}];
        NSFont *featured = [NSFont fontWithDescriptor:descriptor size:size];
        if (featured)
            font = featured;
    }
    return font;
}

NSFont *text_font(const pam_desktop_font_spec *spec)
{
    PABTypesetter *t = typesetter();
    pab_key key = {0};
    key_str(&key, spec->family);
    key_f32(&key, spec->size);
    key_bytes(&key, &spec->weight, sizeof spec->weight);
    uint8_t italic = spec->italic;
    key_bytes(&key, &italic, 1);
    key_str(&key, spec->features);
    key_finish(&key);
    for (size_t i = 0; i < t->font_count; i++) {
        if (key_equal(&t->font_keys[i], &key)) {
            key_free(&key);
            return (__bridge NSFont *)t->font_values[i];
        }
    }
    NSFont *font = resolve_font(spec);
    if (t->font_count >= FONT_CACHE_LIMIT) {
        for (size_t i = 0; i < t->font_count; i++) {
            key_free(&t->font_keys[i]);
            CFRelease(t->font_values[i]);
        }
        t->font_count = 0;
    }
    if (!font) {
        key_free(&key);
        return nil;
    }
    t->font_keys[t->font_count] = key;
    t->font_values[t->font_count] = (void *)CFBridgingRetain(font);
    t->font_count++;
    return font;
}

/* Blink's `line-height: normal` for `font`. */
static float normal_line_height(NSFont *font)
{
    return (float)(round(font.ascender) + round(-font.descender) + round(fmax(font.leading, 0.0)));
}

float text_line_height(NSFont *font) { return (float)[typesetter()->manager defaultLineHeightForFont:font]; }

NSTextAlignment text_alignment(pam_desktop_text_align align)
{
    switch (align) {
    case PAM_DESKTOP_TEXT_ALIGN_CENTER: return NSTextAlignmentCenter;
    case PAM_DESKTOP_TEXT_ALIGN_END: return NSTextAlignmentRight;
    case PAM_DESKTOP_TEXT_ALIGN_JUSTIFY: return NSTextAlignmentJustified;
    default: return NSTextAlignmentLeft;
    }
}

/* Advance of one BMP character in a font, in points. */
static CGFloat advance(NSFont *font, uint32_t character)
{
    if (character > 0xFFFF || (character >= 0xD800 && character <= 0xDFFF))
        return 0.0;
    CTFontRef ct = (__bridge CTFontRef)font;
    UniChar unit = (UniChar)character;
    CGGlyph glyph = 0;
    if (!CTFontGetGlyphsForCharacters(ct, &unit, &glyph, 1))
        return 0.0;
    return CTFontGetAdvancesForGlyphs(ct, kCTFontOrientationHorizontal, &glyph, NULL, 1);
}

bool text_control_metrics(const pam_desktop_text_block *block, pam_desktop_char_metrics *out)
{
    if (block->run_count == 0)
        return false;
    NSFont *font = text_font(&block->runs[0].font);
    CTFontRef ct = (__bridge CTFontRef)font;
    UniChar unit = 'x';
    CGGlyph glyph = 0;
    if (!CTFontGetGlyphsForCharacters(ct, &unit, &glyph, 1))
        return false;
    CGFontRef graphics = CTFontCopyGraphicsFont(ct, NULL);
    int units = CGFontGetUnitsPerEm(graphics);
    int glyph_advance = 0;
    bool ok = units > 0 && CGFontGetGlyphAdvances(graphics, &glyph, 1, &glyph_advance);
    CGFontRelease(graphics);
    if (!ok)
        return false;
    float average = (float)glyph_advance / (float)units * (float)font.pointSize;
    float ascent = (float)round(font.ascender);
    float descent = (float)round(-font.descender);
    NSString *family = font.familyName ?: @"";
    if ([family isEqualToString:@"Times"] || [family isEqualToString:@"Helvetica"] ||
        [family isEqualToString:@"Courier"])
        ascent += floorf((ascent + descent) * 0.15f + 0.5f);
    out->average = average;
    out->maximum = ascent;
    return true;
}

static bool breaks_inside_a_word(PABTypesetter *t);
static NSRange glyph_range(PABTypesetter *t);
static void paint_box(CGContextRef context, CGRect rect, const pam_desktop_inline_box *inline_box);

typedef struct box_range {
    NSRange range;
    pam_desktop_inline_box inline_box;
} box_range;

@implementation PABParagraph {
    NSAttributedString *string;
    /* Identifies the paragraph in the layout cache. */
    uint64_t serial;
    uint32_t max_lines;
    pam_desktop_ellipsize ellipsize;
    pam_desktop_text_wrap wrap;
    bool antialiased;
    /* Where Chromium puts the first baseline below the line top. */
    float chromium_baseline;
    bool has_shadow;
    pam_desktop_text_shadow shadow;
    /* UTF-16 length of the authored text. */
    size_t length;
    /* The block had no text: a space stands in, so the line has its height. */
    bool empty;
    /* Paragraph offsets to and from the laid-out string. */
    pam_desktop_spacer_map map;
    /* UTF-16 length of the laid-out string (text plus spacers). */
    size_t layout_length;
    /* Inline boxes: the laid-out range from the opening spacer through the
       closing one, and the font of the box's text. */
    box_range *boxes;
    NSMutableArray<NSFont *> *box_fonts;
    size_t box_count;
    /* Exact minus snapped top in device pixels, and the device scale. */
    double phase, phase_scale;
    /* Inline-blocks taller than the line: which lines keep the base height. */
    PABLineRule *line_rule;
}

- (instancetype)initWithBlock:(const pam_desktop_text_block *)block
{
    if (!(self = [super init]))
        return nil;
    PABTypesetter *t = typesetter();
    NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
    style.alignment = text_alignment(block->align);
    style.lineBreakMode = NSLineBreakByWordWrapping;
    NSMutableArray<NSFont *> *block_fonts = [NSMutableArray arrayWithCapacity:block->run_count];
    for (size_t i = 0; i < block->run_count; i++)
        [block_fonts addObject:text_font(&block->runs[i].font)];
    NSNumber *baseline_shift = nil;
    bool has_tall_lines = false;
    CGFloat tall_lines = 0;
    /* `line-height: normal` is Blink's line spacing: ascent, descent and
       line gap each rounded to whole pixels. */
    float line_height = block->line_height;
    if (!(block->line_height > 0.0f)) {
        line_height = 0.0f;
        for (NSFont *font in block_fonts)
            line_height = fmaxf(line_height, normal_line_height(font));
    }
    if (line_height > 0.0f) {
        /* An inline-block makes its line as tall as its line height plus
           vertical padding and border; TextKit styles whole paragraphs, so
           the paragraph takes the tallest. */
        float tallest = line_height;
        for (size_t i = 0; i < block->box_count; i++)
            if (block->boxes[i].inline_block)
                tallest = fmaxf(tallest, pam_desktop_inline_box_line_box_height(&block->boxes[i]));
        CGFloat height = (CGFloat)tallest;
        style.minimumLineHeight = height;
        style.maximumLineHeight = height;
        if (height > (CGFloat)line_height + 0.001) {
            has_tall_lines = true;
            tall_lines = (CGFloat)line_height;
        }
        /* TextKit puts the extra height above the glyphs; CSS splits it
           evenly above and below. */
        CGFloat natural = 0.0;
        for (NSFont *font in block_fonts)
            natural = fmax(natural, [t->manager defaultLineHeightForFont:font]);
        if (natural > 0.0 && height > natural)
            baseline_shift = @((height - natural) / 2.0);
    }

    empty = text_block_is_empty(block);
    NSMutableAttributedString *text = [NSMutableAttributedString new];
    length = 0;
    pam_desktop_text_run default_run;
    const pam_desktop_text_run *runs;
    size_t run_count;
    NSArray<NSFont *> *fonts;
    if (empty) {
        pam_desktop_font_spec font = {.family = {"", 0}, .size = 14.0f, .weight = 400, .features = {"", 0}};
        if (block->run_count)
            font = block->runs[0].font;
        default_run = (pam_desktop_text_run){.text = {" ", 1}, .font = font};
        runs = &default_run;
        run_count = 1;
        fonts = @[ text_font(&font) ];
    } else {
        runs = block->runs;
        run_count = block->run_count;
        fonts = block_fonts;
    }
    /* Inline box edges are characters of the box text's font (so the line
       never grows), never drawn, whose advance is the edge's padding plus
       border: the line breaker sees them. */
    pam_desktop_spacer *spacers = malloc((block->box_count * 2 + 1) * sizeof *spacers);
    size_t spacer_count = empty ? 0 : pam_desktop_text_block_spacers(block, spacers);
    size_t next_spacer = 0;
    layout_length = 0;
    size_t *box_starts = calloc(block->box_count + 1, sizeof *box_starts);
    boxes = malloc((block->box_count + 1) * sizeof *boxes);
    box_fonts = [NSMutableArray new];
    box_count = 0;
    double shift = baseline_shift ? baseline_shift.doubleValue : 0.0;
    for (size_t index = 0; index <= run_count; index++) {
        /* insert_spacers(index) */
        while (next_spacer < spacer_count && spacers[next_spacer].run == index) {
            const pam_desktop_spacer *spacer = &spacers[next_spacer++];
            const pam_desktop_inline_box *inline_box = &block->boxes[spacer->box_index];
            if (inline_box->run_start >= fonts.count)
                continue;
            NSFont *font = fonts[inline_box->run_start];
            uint32_t character;
            if (spacer->character == PAM_DESKTOP_SPACER_OPEN) {
                box_starts[spacer->box_index] = layout_length;
                character = PAM_DESKTOP_SPACER_OPEN;
            } else {
                size_t start = box_starts[spacer->box_index];
                boxes[box_count++] = (box_range){NSMakeRange(start, layout_length + 1 - start), *inline_box};
                [box_fonts addObject:font];
                character = LAYOUT_SPACER_CLOSE;
            }
            CGFloat kern = (CGFloat)spacer->width - advance(font, character);
            NSMutableDictionary *attributes = [NSMutableDictionary new];
            attributes[NSFontAttributeName] = font;
            attributes[NSParagraphStyleAttributeName] = style;
            attributes[NSForegroundColorAttributeName] = NSColor.clearColor;
            attributes[NSKernAttributeName] = @(kern);
            if (shift != 0.0)
                attributes[NSBaselineOffsetAttributeName] = @(shift);
            unichar unit = (unichar)character;
            NSString *piece = [NSString stringWithCharacters:&unit length:1];
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:piece attributes:attributes]];
            layout_length += 1;
        }
        if (index == run_count)
            break;
        const pam_desktop_text_run *run = &runs[index];
        if (run->text.len == 0)
            continue;
        layout_length += utf16_len(run->text);
        if (!empty)
            length += utf16_len(run->text);
        NSMutableDictionary *attributes = [NSMutableDictionary new];
        attributes[NSFontAttributeName] = fonts[index];
        attributes[NSParagraphStyleAttributeName] = style;
        attributes[NSForegroundColorAttributeName] = run->has_color ? ns_color(run->color) : NSColor.labelColor;
        if (run->has_background)
            attributes[NSBackgroundColorAttributeName] = ns_color(run->background);
        if (run->underline)
            attributes[NSUnderlineStyleAttributeName] = @(1);
        if (run->strikethrough)
            attributes[NSStrikethroughStyleAttributeName] = @(1);
        if (run->letter_spacing != 0.0f)
            attributes[NSKernAttributeName] = @((double)run->letter_spacing);
        if (baseline_shift)
            attributes[NSBaselineOffsetAttributeName] = baseline_shift;
        [text appendAttributedString:[[NSAttributedString alloc] initWithString:ns_string(run->text)
                                                                     attributes:attributes]];
    }
    free(box_starts);
    free(spacers);
    float baseline = 0.0f;
    for (size_t index = 0; index < run_count; index++) {
        if (runs[index].text.len == 0)
            continue;
        NSFont *font = fonts[index];
        /* A run inside a box with its own line height takes that line
           height; an inline-block also holds its top padding and border. */
        float height = block->line_height, edge = 0.0f;
        for (size_t b = block->box_count; b-- > 0;) {
            const pam_desktop_inline_box *inline_box = &block->boxes[b];
            if (index >= inline_box->run_start && index < inline_box->run_end && inline_box->line_height > 0.0f) {
                height = inline_box->line_height;
                edge = pam_desktop_inline_box_edge_above(inline_box);
                break;
            }
        }
        float ascent = (float)round(font.ascender);
        float descent = (float)round(-font.descender);
        if (!(height > 0.0f))
            height = normal_line_height(font);
        float leading = height > 0.0f ? floorf((height - ascent - descent) / 2.0f) : 0.0f;
        baseline = fmaxf(baseline, edge + ascent + leading);
    }
    chromium_baseline = baseline;
    serial = t->next_serial++;
    string = text;
    max_lines = block->max_lines;
    ellipsize = block->ellipsize;
    wrap = block->wrap;
    antialiased = block->antialiased;
    phase = 0.0;
    phase_scale = 1.0;
    has_shadow = block->has_shadow;
    shadow = block->shadow;
    map = empty ? (pam_desktop_spacer_map){NULL, 0} : pam_desktop_text_block_spacer_map(block);
    if (has_tall_lines) {
        /* Chromium's baseline of a line without a box: the block's strut
           (ascent, descent, floored half-leading). */
        CGFloat base = tall_lines, plain = 0.0;
        for (NSFont *font in fonts) {
            CGFloat ascent = round(font.ascender), descent = round(-font.descender);
            plain = fmax(plain, ascent + floor((base - ascent - descent) / 2.0));
        }
        line_rule = [PABLineRule new];
        line_rule->base = base;
        line_rule->baseline = plain - (CGFloat)chromium_baseline;
        line_rule->boxes = malloc((box_count + 1) * sizeof(NSRange));
        for (size_t i = 0; i < box_count; i++)
            if (boxes[i].inline_box.inline_block)
                line_rule->boxes[line_rule->box_count++] = boxes[i].range;
    }
    return self;
}

- (void)dealloc
{
    pam_desktop_spacer_map_free(&map);
    free(boxes);
}

- (uint64_t)serial { return serial; }

/* Lays the paragraph out in a column of `width` (infinite = one line per
   paragraph break). */
- (void)load:(float)width
{
    PABTypesetter *t = typesetter();
    uint32_t bits;
    memcpy(&bits, &width, sizeof bits);
    if (t->loaded_serial == serial && t->loaded_width == bits)
        return;
    COUNTS.loads++;
    CGFloat column = isfinite(width) ? (CGFloat)fmaxf(width, 0.0f) : UNBOUNDED;
    PABWordContainer *container = t->container;
    container.size = NSMakeSize(column, UNBOUNDED);
    container.maximumNumberOfLines = max_lines;
    /* The container's mode decides how its last line is cut. */
    NSLineBreakMode mode = NSLineBreakByWordWrapping;
    if (max_lines != 0) {
        switch (ellipsize) {
        case PAM_DESKTOP_ELLIPSIZE_HEAD: mode = NSLineBreakByTruncatingHead; break;
        case PAM_DESKTOP_ELLIPSIZE_MIDDLE: mode = NSLineBreakByTruncatingMiddle; break;
        case PAM_DESKTOP_ELLIPSIZE_CLIP: mode = NSLineBreakByClipping; break;
        default: mode = NSLineBreakByTruncatingTail; break;
        }
    }
    container.lineBreakMode = mode;
    container.lineBreakMode =
        wrap == PAM_DESKTOP_TEXT_WRAP_CHAR && max_lines == 0 ? NSLineBreakByCharWrapping : container.lineBreakMode;
    container->wide = false;
    t->lines->rule = line_rule;
    [t->storage setAttributedString:string];
    t->loaded_serial = serial;
    t->loaded_width = bits;
    if (wrap == PAM_DESKTOP_TEXT_WRAP_WORD && isfinite(width) && breaks_inside_a_word(t)) {
        container->wide = true;
        COUNTS.rewraps++;
        [t->manager invalidateLayoutForCharacterRange:NSMakeRange(0, t->storage.length) actualCharacterRange:NULL];
    }
}

static NSRange glyph_range(PABTypesetter *t) { return [t->manager glyphRangeForTextContainer:t->container]; }

/* Whether TextKit had to break a line inside a word: neither side of some
   line end is a space, a hyphen or a slash. */
static bool breaks_inside_a_word(PABTypesetter *t)
{
    NSRange glyphs = glyph_range(t);
    NSString *text = t->storage.string;
    NSUInteger end = glyphs.location + glyphs.length, index = glyphs.location;
    while (index < end) {
        NSRange line = NSMakeRange(index, 0);
        [t->manager lineFragmentRectForGlyphAtIndex:index effectiveRange:&line];
        NSUInteger next = line.location + line.length;
        if (next <= index || next >= end)
            break;
        NSRange characters = [t->manager characterRangeForGlyphRange:line actualGlyphRange:NULL];
        NSUInteger cut = characters.location + characters.length;
        if (cut > 0 && cut < text.length) {
            unichar before = [text characterAtIndex:cut - 1], after = [text characterAtIndex:cut];
            if (!(is_whitespace(before) || is_break_after(before)) && !(is_whitespace(after) || is_break_after(after)))
                return true;
        }
        index = next;
    }
    return false;
}

static pam_desktop_text_metrics typesetter_metrics(PABTypesetter *t, bool empty, float max_width)
{
    NSRange glyphs = glyph_range(t);
    NSRect used = [t->manager usedRectForTextContainer:t->container];
    NSUInteger end = glyphs.location + glyphs.length, index = glyphs.location;
    uint32_t line_count = 0;
    float first_baseline = 0.0f;
    while (index < end) {
        NSRange line = NSMakeRange(index, 0);
        NSRect rect = [t->manager lineFragmentRectForGlyphAtIndex:index effectiveRange:&line];
        if (line_count == 0)
            first_baseline = (float)(rect.origin.y + [t->manager locationForGlyphAtIndex:index].y);
        line_count++;
        NSUInteger next = line.location + line.length;
        if (next <= index)
            break;
        index = next;
    }
    /* A trailing line break opens one more, empty, line. */
    if (t->manager.extraLineFragmentRect.size.height > 0.0)
        line_count++;
    /* Round the width up to a Blink LayoutUnit (1/64 px); the height stays
       exact so fractional line heights stack like a browser's line boxes. */
    pam_desktop_text_metrics metrics;
    metrics.width = empty ? 0.0f : fminf((float)(ceil(used.size.width * 64.0) / 64.0), max_width);
    metrics.height = (float)used.size.height;
    metrics.first_baseline = first_baseline;
    metrics.line_count = line_count > 1 ? line_count : 1;
    return metrics;
}

- (pam_desktop_text_metrics)measure:(float)width
{
    [self load:width];
    return typesetter_metrics(typesetter(), empty, width);
}

/* Paints the inline boxes under the text: one fragment per line a box
   spans, as tall as its font's content area (or its own line height) plus
   vertical padding and border, like CSS. The line never grows. */
- (void)drawBoxes:(CGContextRef)context origin:(CGPoint)origin
{
    PABTypesetter *t = typesetter();
    NSLayoutManager *manager = t->manager;
    for (size_t b = 0; b < box_count; b++) {
        const pam_desktop_inline_box *inline_box = &boxes[b].inline_box;
        NSFont *font = box_fonts[b];
        NSRange glyphs = [manager glyphRangeForCharacterRange:boxes[b].range actualCharacterRange:NULL];
        NSUInteger end = glyphs.location + glyphs.length, index = glyphs.location;
        CGFloat ascent = font.ascender, descent = -font.descender, above = ascent, below = descent;
        if (inline_box->line_height > 0.0f) {
            CGFloat leading = ((CGFloat)inline_box->line_height - ascent - descent) / 2.0;
            above = ascent + leading;
            below = descent + leading;
        }
        while (index < end) {
            NSRange line = NSMakeRange(index, 0);
            NSRect fragment = [manager lineFragmentRectForGlyphAtIndex:index effectiveRange:&line];
            NSUInteger line_end = line.location + line.length < end ? line.location + line.length : end;
            if (line.length == 0 || line_end <= index)
                break;
            NSRange piece = NSMakeRange(index, line_end - index);
            NSRect bounds = [manager boundingRectForGlyphRange:piece inTextContainer:t->container];
            /* The glyph location already includes the baseline offset. */
            CGFloat baseline = fragment.origin.y + [manager locationForGlyphAtIndex:index].y;
            CGFloat top = baseline - above - (CGFloat)(inline_box->padding[0] + inline_box->border[0]);
            CGFloat bottom = baseline + below + (CGFloat)(inline_box->padding[2] + inline_box->border[2]);
            CGRect rect = CGRectMake(origin.x + bounds.origin.x, origin.y + top, bounds.size.width, bottom - top);
            paint_box(context, rect, inline_box);
            index = line_end;
        }
    }
}

/* One fragment of an inline box: background under the padding and border,
   then the border, with the box's corner radius. */
static void paint_box(CGContextRef context, CGRect rect, const pam_desktop_inline_box *inline_box)
{
    if (rect.size.width <= 0.0 || rect.size.height <= 0.0)
        return;
    pam_desktop_color color = inline_box->has_border_color ? inline_box->border_color : (pam_desktop_color){0, 0, 0, 0};
    float top = inline_box->border[0], right = inline_box->border[1], bottom = inline_box->border[2],
          left = inline_box->border[3];
    pam_desktop_decoration decoration = {0};
    decoration.background = inline_box->has_background ? inline_box->background : (pam_desktop_color){0, 0, 0, 0};
    float r = inline_box->radius;
    decoration.radii = (pam_desktop_radii){r, r, r, r};
    decoration.border.widths[0] = left;
    decoration.border.widths[1] = top;
    decoration.border.widths[2] = right;
    decoration.border.widths[3] = bottom;
    for (int i = 0; i < 4; i++)
        decoration.border.colors[i] = color;
    pam_desktop_size size = {(float)rect.size.width, (float)rect.size.height};
    CGContextSaveGState(context);
    CGContextTranslateCTM(context, rect.origin.x, rect.origin.y);
    paint_background(context, size, &decoration);
    paint_border(context, size, &decoration);
    CGContextRestoreGState(context);
}

- (float)baselineShift:(float)width
{
    if (chromium_baseline <= 0.0f)
        return 0.0f;
    return chromium_baseline - [self measure:width].first_baseline;
}

- (pam_desktop_size)inkSize:(float)width
{
    [self load:width];
    PABTypesetter *t = typesetter();
    NSRect used = [t->manager usedRectForTextContainer:t->container];
    return (pam_desktop_size){(float)used.size.width, (float)used.size.height};
}

/* The metrics the layout engine receives: the first baseline where Chromium
   puts it, as the view draws it. */
- (pam_desktop_text_metrics)reported:(float)width
{
    pam_desktop_text_metrics metrics = [self measure:width];
    if (chromium_baseline > 0.0f)
        metrics.first_baseline = chromium_baseline;
    return metrics;
}

- (void)setLinePhase:(float)value scale:(float)scale
{
    phase = (double)value;
    phase_scale = (double)fmaxf(scale, 1.0f);
}

/* Each line's glyphs and drawing origin. Blink snaps every line box's top
   on its own (round half up of the exact top). Returns how many. */
- (size_t)snappedLines:(NSRange)glyphs origin:(CGPoint)origin ranges:(NSRange *)ranges points:(CGPoint *)points
{
    PABTypesetter *t = typesetter();
    double scale = phase_scale;
    NSUInteger end = glyphs.location + glyphs.length, index = glyphs.location;
    size_t n = 0;
    while (index < end) {
        NSRange line = NSMakeRange(index, 0);
        NSRect rect = [t->manager lineFragmentRectForGlyphAtIndex:index effectiveRange:&line];
        double top = rect.origin.y * scale;
        double shift = (floor(phase + top + 0.5) - top) / scale;
        NSUInteger next = line.location + line.length < end ? line.location + line.length : end;
        if (next <= index) {
            ranges[n] = NSMakeRange(index, end - index);
            points[n++] = CGPointMake(origin.x, origin.y + shift);
            break;
        }
        ranges[n] = NSMakeRange(index, next - index);
        points[n++] = CGPointMake(origin.x, origin.y + shift);
        index = next;
    }
    return n;
}

- (NSArray<NSNumber *> *)snappedLineTops
{
    [self load:INFINITY];
    PABTypesetter *t = typesetter();
    NSRange glyphs = glyph_range(t);
    NSRange *ranges = malloc((glyphs.length + 1) * sizeof *ranges);
    CGPoint *points = malloc((glyphs.length + 1) * sizeof *points);
    size_t n = [self snappedLines:glyphs origin:CGPointZero ranges:ranges points:points];
    NSMutableArray *tops = [NSMutableArray new];
    for (size_t i = 0; i < n; i++) {
        NSRect rect = [t->manager lineFragmentRectForGlyphAtIndex:ranges[i].location effectiveRange:NULL];
        [tops addObject:@(rect.origin.y + points[i].y)];
    }
    free(ranges);
    free(points);
    return tops;
}

- (void)draw:(CGContextRef)context origin:(CGPoint)origin wrap:(float)width selection:(const uint32_t *)selection
{
    [self drawGlyphs:context origin:origin wrap:width selection:selection place:true];
}

- (void)drawPrinted:(CGContextRef)context origin:(CGPoint)origin wrap:(float)width
{
    [self drawGlyphs:context origin:origin wrap:width selection:NULL place:false];
}

- (void)drawGlyphs:(CGContextRef)context
            origin:(CGPoint)origin
              wrap:(float)width
         selection:(const uint32_t *)selection
             place:(bool)place
{
    [self load:width];
    PABTypesetter *t = typesetter();
    NSRange glyphs = glyph_range(t);
    if (glyphs.length == 0)
        return;
    bool has_selected = false;
    NSRange selected = {0, 0};
    if (selection) {
        uint32_t capped = length > UINT32_MAX ? UINT32_MAX : (uint32_t)length;
        size_t start = pam_desktop_spacer_map_layout_index(&map, selection[0] < capped ? selection[0] : capped, true);
        size_t stop = pam_desktop_spacer_map_layout_index(&map, selection[1] < capped ? selection[1] : capped, false);
        if (start > layout_length)
            start = layout_length;
        if (stop > layout_length)
            stop = layout_length;
        if (!empty && start < stop) {
            has_selected = true;
            selected = NSMakeRange(start, stop - start);
        }
    }
    if (has_selected) {
        /* Temporary attributes never re-layout. */
        [t->manager addTemporaryAttribute:NSBackgroundColorAttributeName
                                    value:NSColor.selectedTextBackgroundColor
                        forCharacterRange:selected];
    }
    [self drawBoxes:context origin:origin];
    /* Chromium's glyph masks (opt-in): TextKit's runs go to PABGlyphPlacer,
       which draws each glyph on Skia's quarter pixel. Not under a shadow,
       which Core Graphics would cast per glyph. */
    bool masks = place && !has_shadow && glyphs_enabled();
    /* Otherwise Core Graphics draws the glyphs at their exact advances in
       quarter pixels; Skia rounds each glyph to the nearest quarter, Core
       Graphics truncates: an eighth of a pixel turns one into the other. */
    CGPoint glyph_origin = masks ? origin : CGPointMake(origin.x + 0.125 / phase_scale, origin.y);
    NSRange *ranges = malloc((glyphs.length + 1) * sizeof *ranges);
    CGPoint *points = malloc((glyphs.length + 1) * sizeof *points);
    size_t lines = [self snappedLines:glyphs origin:glyph_origin ranges:ranges points:points];
    for (size_t i = 0; i < lines; i++)
        [t->manager drawBackgroundForGlyphRange:ranges[i] atPoint:points[i]];
    CGContextSaveGState(context);
    CGContextSetAllowsFontSubpixelPositioning(context, true);
    CGContextSetShouldSubpixelPositionFonts(context, true);
    CGContextSetAllowsFontSubpixelQuantization(context, !masks);
    CGContextSetShouldSubpixelQuantizeFonts(context, !masks);
    int placing = PLACE_GLYPHS;
    PLACE_GLYPHS = masks ? (antialiased ? 0 : 1) : -1;
    if (antialiased) {
        /* `-webkit-font-smoothing: antialiased`: no stem darkening. */
        CGContextSaveGState(context);
        CGContextSetShouldSmoothFonts(context, false);
    }
    if (has_shadow) {
        CGContextSaveGState(context);
        CGColorRef color = cg_color(shadow.color);
        CGContextSetShadowWithColor(context, shadow_offset(shadow.offset), (CGFloat)fmaxf(shadow.radius, 0.0f), color);
        CGColorRelease(color);
        for (size_t i = 0; i < lines; i++)
            [t->manager drawGlyphsForGlyphRange:ranges[i] atPoint:points[i]];
        CGContextRestoreGState(context);
    } else {
        for (size_t i = 0; i < lines; i++)
            [t->manager drawGlyphsForGlyphRange:ranges[i] atPoint:points[i]];
    }
    if (antialiased)
        CGContextRestoreGState(context);
    PLACE_GLYPHS = placing;
    CGContextRestoreGState(context);
    free(ranges);
    free(points);
    if (has_selected)
        [t->manager removeTemporaryAttribute:NSBackgroundColorAttributeName forCharacterRange:selected];
}

- (uint32_t)indexAt:(float)width point:(CGPoint)point
{
    if (empty)
        return 0;
    [self load:width];
    PABTypesetter *t = typesetter();
    if (glyph_range(t).length == 0)
        return 0;
    CGFloat fraction = 0.0;
    NSUInteger index = [t->manager characterIndexForPoint:point
                                          inTextContainer:t->container
                 fractionOfDistanceBetweenInsertionPoints:&fraction];
    NSUInteger offset = index < layout_length ? index : layout_length;
    if (fraction > 0.5 && offset < layout_length) {
        /* Past the middle of a character: the boundary after it, never
           inside a surrogate pair or a composed sequence. */
        NSRange character = [t->storage.string rangeOfComposedCharacterSequenceAtIndex:offset];
        offset = character.location + character.length;
    }
    if (offset > layout_length)
        offset = layout_length;
    uint32_t result = pam_desktop_spacer_map_paragraph_index(&map, (uint32_t)offset);
    uint32_t capped = length > UINT32_MAX ? UINT32_MAX : (uint32_t)length;
    return result < capped ? result : capped;
}
@end

/* Everything that decides the size, whatever the width (`layout_key(0.0)`). */
static pab_key layout_key(const pam_desktop_text_block *block)
{
    pab_key storage = {0}, *key = &storage;
    uint64_t runs = block->run_count;
    key_bytes(key, &runs, sizeof runs);
    for (size_t i = 0; i < block->run_count; i++) {
        const pam_desktop_text_run *run = &block->runs[i];
        key_str(key, run->text);
        key_str(key, run->font.family);
        key_f32(key, run->font.size);
        key_bytes(key, &run->font.weight, sizeof run->font.weight);
        uint8_t italic = run->font.italic;
        key_bytes(key, &italic, 1);
        key_str(key, run->font.features);
        key_f32(key, run->letter_spacing);
    }
    uint64_t box_total = block->box_count;
    key_bytes(key, &box_total, sizeof box_total);
    for (size_t i = 0; i < block->box_count; i++) {
        const pam_desktop_inline_box *b = &block->boxes[i];
        uint64_t range[2] = {b->run_start, b->run_end};
        key_bytes(key, range, sizeof range);
        key_f32(key, pam_desktop_inline_box_leading(b));
        key_f32(key, pam_desktop_inline_box_trailing(b));
    }
    key_bytes(key, &block->max_lines, sizeof block->max_lines);
    uint32_t wrap = block->wrap;
    key_bytes(key, &wrap, sizeof wrap);
    uint8_t flags[2] = {block->hyphens, block->ellipsize == PAM_DESKTOP_ELLIPSIZE_CLIP};
    key_bytes(key, flags, sizeof flags);
    key_f32(key, block->line_height);
    key_f32(key, 0.0f);
    key_finish(key);
    return storage;
}

pam_desktop_text_metrics text_measure(const pam_desktop_text_block *block, float max_width)
{
    PABTypesetter *t = typesetter();
    pab_key key = layout_key(block);
    COUNTS.measures++;
    NSUInteger count = t->measured.count;
    for (NSUInteger i = 0; i < count; i++) {
        if (key_equal(&t->measured_keys[i], &key)) {
            COUNTS.hits++;
            key_free(&key);
            return [t->measured[i] reported:max_width];
        }
    }
    PABParagraph *paragraph = [[PABParagraph alloc] initWithBlock:block];
    pam_desktop_text_metrics metrics = [paragraph reported:max_width];
    if (count >= MEASURE_CACHE_LIMIT) {
        [t->measured removeObjectAtIndex:0];
        key_free(&t->measured_keys[0]);
        memmove(&t->measured_keys[0], &t->measured_keys[1], (MEASURE_CACHE_LIMIT - 1) * sizeof(pab_key));
        count--;
    }
    [t->measured addObject:paragraph];
    t->measured_keys[count] = key;
    return metrics;
}

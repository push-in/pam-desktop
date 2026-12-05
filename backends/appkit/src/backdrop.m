/* backdrop.rs: `backdrop-filter: blur()` on the CPU, for systems without a
 * Metal device (Core Animation's filters render nothing there). What is
 * behind a box is drawn into a bitmap with the box hidden, blurred and
 * composited like Chromium, and shown in a view below the box. */
#import "backdrop.h"
#import "capture.h"
#import "values.h"

/* Shortest time between two refreshes, in seconds. */
static const double INTERVAL = 0.1;

/* A box blurring what is behind it, and the view that shows the result. */
@interface PABBackdrop : NSObject {
  @public
    /* Below the box (and its shadow), same frame. */
    NSView *host;
    /* The box and the views that paint with it (its shadow host). */
    NSArray<NSView *> *covers;
    float radius;
    float corner;
    bool has_fill;
    pam_desktop_color fill;
    pam_desktop_backdrop_box *boxes;
    size_t box_count;
    uint64_t last;
}
@end

@implementation PABBackdrop
- (void)dealloc { free(boxes); }
@end

static NSMutableArray<PABBackdrop *> *BACKDROPS;
static bool SCHEDULED;
static bool HAS_LAST;
static double LAST;

static void refresh(void);

void backdrop_register(NSView *host, NSArray<NSView *> *covers, float radius, float corner, bool has_fill,
                       pam_desktop_color fill, const pam_desktop_backdrop_box *boxes, size_t box_count)
{
    CALayer *layer = host.layer;
    if (layer) {
        CGColorRef color = has_fill ? cg_color(fill) : NULL;
        layer.backgroundColor = color;
        CGColorRelease(color);
        layer.cornerRadius = (CGFloat)fmaxf(corner, 0.0f);
    }
    if (!BACKDROPS)
        BACKDROPS = [NSMutableArray new];
    PABBackdrop *entry = nil;
    for (PABBackdrop *existing in BACKDROPS)
        if (existing->host == host)
            entry = existing;
    if (!entry) {
        entry = [PABBackdrop new];
        entry->host = host;
        [BACKDROPS addObject:entry];
    }
    entry->covers = [covers copy];
    entry->radius = radius;
    entry->corner = corner;
    entry->has_fill = has_fill;
    entry->fill = fill;
    free(entry->boxes);
    entry->boxes = NULL;
    entry->box_count = boxes ? box_count : 0;
    if (entry->box_count) {
        entry->boxes = malloc(box_count * sizeof *boxes);
        memcpy(entry->boxes, boxes, box_count * sizeof *boxes);
    }
    entry->last = 0;
    backdrop_invalidate();
}

void backdrop_unregister(NSView *host)
{
    for (NSUInteger i = BACKDROPS.count; i-- > 0;)
        if (BACKDROPS[i]->host == host)
            [BACKDROPS removeObjectAtIndex:i];
}

/* Something in a window changed: the backdrops are redone soon (no-op
   without any). */
void backdrop_invalidate(void)
{
    if (BACKDROPS.count == 0 || SCHEDULED)
        return;
    SCHEDULED = true;
    double wait = 0.0;
    if (HAS_LAST) {
        double elapsed = CFAbsoluteTimeGetCurrent() - LAST;
        wait = elapsed < INTERVAL ? INTERVAL - elapsed : 0.0;
    }
    NSTimer *timer = [NSTimer timerWithTimeInterval:wait
                                            repeats:NO
                                              block:^(NSTimer *fired) {
                                                SCHEDULED = false;
                                                HAS_LAST = true;
                                                LAST = CFAbsoluteTimeGetCurrent();
                                                refresh();
                                              }];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}

void backdrop_refresh(void) { refresh(); }

/* Hides `view` and everything painted after it in the window, recording the
   layers hidden and their previous state. */
static void hide_from(NSView *view, NSMutableArray<CALayer *> *layers, NSMutableArray<NSNumber *> *was)
{
    for (NSView *current = view; current.superview; current = current.superview) {
        bool after = false;
        for (NSView *sibling in current.superview.subviews) {
            CALayer *layer = sibling.layer;
            if (after && layer) {
                [layers addObject:layer];
                [was addObject:@(layer.hidden)];
                layer.hidden = YES;
            }
            if (sibling == current)
                after = true;
        }
    }
}

/* A digest of the pixels of `rect` (device pixels, top-left origin). */
static uint64_t digest(NSBitmapImageRep *bitmap, CGRect rect)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    unsigned char *data = bitmap.bitmapData;
    size_t row = (size_t)bitmap.bytesPerRow;
    size_t pixel = (size_t)(bitmap.bitsPerPixel / 8);
    if (pixel < 1)
        pixel = 1;
    size_t height = (size_t)bitmap.pixelsHigh;
    if (!data)
        return 0;
    size_t x = pab_usize(rect.origin.x), y = pab_usize(rect.origin.y);
    size_t w = pab_usize(rect.size.width), h = pab_usize(rect.size.height);
    if (x * pixel > row)
        return 1;
    size_t bytes = w * pixel < row - x * pixel ? w * pixel : row - x * pixel;
    for (size_t line = y; line < (y + h < height ? y + h : height); line++) {
        const unsigned char *p = data + line * row + x * pixel;
        for (size_t i = 0; i < bytes; i++) {
            hash ^= p[i];
            hash *= 0x100000001b3ULL;
        }
    }
    return hash ? hash : 1;
}

/* Runs the shared backdrop composite on the pixels of `rect` (device pixels,
   top-left origin) of an 8-bit RGBA bitmap. */
static bool composite(NSBitmapImageRep *bitmap, CGRect rect, float sigma, PABBackdrop *backdrop, float scale)
{
    NSBitmapFormat format = bitmap.bitmapFormat;
    if (bitmap.bitsPerSample != 8 || bitmap.samplesPerPixel != 4 || bitmap.bitsPerPixel != 32 || bitmap.isPlanar ||
        (format & NSBitmapFormatAlphaFirst) || (format & NSBitmapFormatFloatingPointSamples))
        return false;
    unsigned char *data = bitmap.bitmapData;
    if (!data)
        return false;
    size_t row = (size_t)bitmap.bytesPerRow;
    size_t x = pab_usize(rect.origin.x), y = pab_usize(rect.origin.y);
    size_t wide = (size_t)bitmap.pixelsWide, high = (size_t)bitmap.pixelsHigh;
    size_t width = pab_usize(rect.size.width), height = pab_usize(rect.size.height);
    width = width < (wide > x ? wide - x : 0) ? width : (wide > x ? wide - x : 0);
    height = height < (high > y ? high - y : 0) ? height : (high > y ? high - y : 0);
    if (width == 0 || height == 0)
        return false;
    pam_desktop_backdrop_composite(data + y * row + x * 4, width, height, row, sigma,
                                   backdrop->has_fill ? &backdrop->fill : NULL, backdrop->boxes, backdrop->box_count,
                                   scale);
    return true;
}

/* Returns the new digest, or 0 when nothing was redone. */
static uint64_t refresh_one(PABBackdrop *backdrop)
{
    NSView *host = backdrop->host;
    NSWindow *window = host.window;
    if (!window || !window.isVisible)
        return 0;
    NSView *content = window.contentView;
    if (!content)
        return 0;
    [window displayIfNeeded];
    [CATransaction flush];
    NSMutableArray<CALayer *> *layers = [NSMutableArray new];
    NSMutableArray<NSNumber *> *was = [NSMutableArray new];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    NSMutableArray<NSView *> *hidden_views = [NSMutableArray arrayWithObject:host];
    [hidden_views addObjectsFromArray:backdrop->covers];
    for (NSView *view in hidden_views) {
        CALayer *layer = view.layer;
        if (layer) {
            [layers addObject:layer];
            [was addObject:@(layer.hidden)];
            layer.hidden = YES;
        }
    }
    if (backdrop->covers.lastObject)
        hide_from(backdrop->covers.lastObject, layers, was);
    NSBitmapImageRep *bitmap = capture_drawn(window, content);
    for (NSUInteger i = layers.count; i-- > 0;)
        layers[i].hidden = was[i].boolValue;
    [CATransaction commit];
    if (!bitmap)
        return 0;
    NSRect bounds = content.bounds;
    CGFloat scale = (CGFloat)bitmap.pixelsWide / fmax(bounds.size.width, 1.0);
    NSRect rect = [host convertRect:host.bounds toView:content];
    CGFloat top = content.isFlipped ? rect.origin.y : bounds.size.height - rect.origin.y - rect.size.height;
    CGRect pixels = CGRectMake(round(rect.origin.x * scale), round(top * scale), round(rect.size.width * scale),
                               round(rect.size.height * scale));
    if (pixels.size.width < 1.0 || pixels.size.height < 1.0)
        return 0;
    uint64_t hash = digest(bitmap, pixels);
    if (hash == backdrop->last)
        return 0;
    if (!composite(bitmap, pixels, backdrop->radius * (float)scale, backdrop, (float)scale))
        return 0;
    CGImageRef whole = bitmap.CGImage;
    if (!whole)
        return 0;
    CGImageRef blurred = CGImageCreateWithImageInRect(whole, pixels);
    if (!blurred)
        return 0;
    NSImage *image = [[NSImage alloc] initWithCGImage:blurred size:rect.size];
    CGImageRelease(blurred);
    CALayer *root = host.layer;
    if (!root)
        return 0;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    CALayer *layer = root.sublayers.firstObject;
    if (!layer) {
        layer = [CALayer layer];
        [root addSublayer:layer];
    }
    layer.frame = host.bounds;
    layer.contents = image;
    layer.cornerRadius = (CGFloat)fmaxf(backdrop->corner, 0.0f);
    layer.masksToBounds = backdrop->corner > 0.0f;
    [CATransaction commit];
    return hash;
}

static void refresh(void)
{
    for (PABBackdrop *backdrop in [BACKDROPS copy]) {
        uint64_t hash = refresh_one(backdrop);
        if (hash && [BACKDROPS containsObject:backdrop])
            backdrop->last = hash;
    }
}

/* capture.rs: screenshots and scripted input for the reference captures.
 *
 * PAM_DESKTOP_CAPTURE=<file.png> writes the main window after
 * PAM_DESKTOP_CAPTURE_AFTER seconds (3 by default);
 * PAM_DESKTOP_CAPTURE_INPUT replays `click:x,y;sleep:s;move:x,y;
 * scroll:x,y,dy` first, in content coordinates. */
#import "capture.h"

#include <errno.h>
#include <stdlib.h>

static void after(double seconds, void (^job)(void))
{
    NSTimer *timer = [NSTimer timerWithTimeInterval:seconds
                                            repeats:NO
                                              block:^(NSTimer *fired) {
                                                job();
                                              }];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

/* `str::trim` (ASCII whitespace is all the scripts use). */
static void trim(const char **start, const char **end)
{
    while (*start < *end && is_space(**start))
        (*start)++;
    while (*end > *start && is_space((*end)[-1]))
        (*end)--;
}

/* Rust's `f64::from_str` of [start, end): a decimal, `inf` or `nan`. */
static bool parse_f64(const char *start, const char *end, double *out)
{
    size_t len = (size_t)(end - start);
    if (len == 0 || len > 63 || is_space(*start))
        return false;
    char buffer[64];
    memcpy(buffer, start, len);
    buffer[len] = 0;
    for (size_t i = 0; i < len; i++)
        if (buffer[i] == 'x' || buffer[i] == 'X' || buffer[i] == 'p' || buffer[i] == 'P')
            return false;
    char *stop;
    errno = 0;
    double value = strtod(buffer, &stop);
    if (stop != buffer + len)
        return false;
    *out = value;
    return true;
}

static bool parse_point(const char *start, const char *end, double *x, double *y)
{
    const char *comma = memchr(start, ',', (size_t)(end - start));
    if (!comma)
        return false;
    const char *xs = start, *xe = comma, *ys = comma + 1, *ye = end;
    trim(&xs, &xe);
    trim(&ys, &ye);
    return parse_f64(xs, xe, x) && parse_f64(ys, ye, y);
}

size_t capture_parse_input(const char *script, pab_input_step **steps)
{
    size_t count = 0, capacity = 0;
    *steps = NULL;
    const char *p = script, *end = script + strlen(script);
    while (p <= end) {
        const char *semi = memchr(p, ';', (size_t)(end - p));
        const char *stop = semi ? semi : end;
        const char *s = p, *e = stop;
        p = stop + 1;
        trim(&s, &e);
        const char *colon = memchr(s, ':', (size_t)(e - s));
        if (!colon)
            continue;
        size_t kind_len = (size_t)(colon - s);
        const char *v = colon + 1, *ve = e;
        pab_input_step step = {0};
        bool ok = false;
        if (kind_len == 5 && !memcmp(s, "click", 5)) {
            step.kind = PAB_STEP_CLICK;
            ok = parse_point(v, ve, &step.x, &step.y);
        } else if (kind_len == 4 && !memcmp(s, "move", 4)) {
            step.kind = PAB_STEP_MOVE;
            ok = parse_point(v, ve, &step.x, &step.y);
        } else if (kind_len == 6 && !memcmp(s, "scroll", 6)) {
            step.kind = PAB_STEP_SCROLL;
            const char *last = NULL;
            for (const char *q = v; q < ve; q++)
                if (*q == ',')
                    last = q;
            if (last && parse_point(v, last, &step.x, &step.y)) {
                const char *ds = last + 1, *de = ve;
                trim(&ds, &de);
                ok = parse_f64(ds, de, &step.value);
            }
        } else if (kind_len == 5 && !memcmp(s, "sleep", 5)) {
            step.kind = PAB_STEP_SLEEP;
            const char *ds = v, *de = ve;
            trim(&ds, &de);
            ok = parse_f64(ds, de, &step.value);
        }
        if (!ok)
            continue;
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 8;
            *steps = realloc(*steps, capacity * sizeof **steps);
        }
        (*steps)[count++] = step;
    }
    return count;
}

static NSEvent *_Nullable mouse_event(NSWindow *window, NSEventType kind, double x, double y)
{
    NSView *content = window.contentView;
    if (!content)
        return nil;
    double flipped_y = content.isFlipped ? y : content.bounds.size.height - y;
    NSPoint location = [content convertPoint:NSMakePoint(x, flipped_y) toView:nil];
    return [NSEvent mouseEventWithType:kind
                              location:location
                         modifierFlags:0
                             timestamp:NSProcessInfo.processInfo.systemUptime
                          windowNumber:window.windowNumber
                               context:nil
                           eventNumber:0
                            clickCount:1
                              pressure:kind == NSEventTypeLeftMouseDown ? 1.0f : 0.0f];
}

/* A pixel wheel event over content point (x, y) of `window`. */
static NSEvent *_Nullable scroll_event(NSWindow *window, double x, double y, double delta)
{
    NSView *content = window.contentView;
    NSScreen *first = NSScreen.screens.firstObject;
    if (!content || !first)
        return nil;
    double flipped_y = content.isFlipped ? y : content.bounds.size.height - y;
    NSPoint screen = [window convertPointToScreen:[content convertPoint:NSMakePoint(x, flipped_y) toView:nil]];
    double height = first.frame.size.height;
    int32_t amount = delta != delta ? 0 : delta >= 2147483647.0 ? INT32_MAX : delta <= -2147483648.0 ? INT32_MIN : (int32_t)delta;
    CGEventRef event = CGEventCreateScrollWheelEvent2(NULL, kCGScrollEventUnitPixel, 1, amount, 0, 0);
    if (!event)
        return nil;
    CGEventSetLocation(event, CGPointMake(screen.x, height - screen.y));
    CGEventSetIntegerValueField(event, kCGMouseEventWindowUnderMousePointer, window.windowNumber);
    CGEventSetIntegerValueField(event, kCGMouseEventWindowUnderMousePointerThatCanHandleThisEvent,
                                window.windowNumber);
    NSEvent *wrapped = [NSEvent eventWithCGEvent:event];
    CFRelease(event);
    return wrapped;
}

static NSWindow *_Nullable visible_window(void)
{
    for (NSWindow *window in NSApp.windows)
        if (window.isVisible)
            return window;
    return nil;
}

/* Replays `steps[index..]` on `window` (or the first visible one), waiting
   for one every second at most `attempts` times. */
static void replay(NSWindow *_Nullable target, NSArray<NSValue *> *steps, NSUInteger index, unsigned attempts,
                   void (^_Nullable done)(void))
{
    NSWindow *window = target ?: visible_window();
    if (!window) {
        if (attempts > 0)
            after(1.0, ^{
              replay(target, steps, index, attempts - 1, done);
            });
        else if (done)
            done();
        return;
    }
    while (index < steps.count) {
        pab_input_step step;
        [steps[index] getValue:&step];
        index++;
        switch (step.kind) {
        case PAB_STEP_SLEEP: {
            NSUInteger next = index;
            after(step.value, ^{
              replay(target, steps, next, attempts, done);
            });
            return;
        }
        case PAB_STEP_CLICK:
            for (int i = 0; i < 2; i++) {
                NSEvent *event = mouse_event(window, i == 0 ? NSEventTypeLeftMouseDown : NSEventTypeLeftMouseUp,
                                             step.x, step.y);
                if (event)
                    [window sendEvent:event];
            }
            break;
        case PAB_STEP_SCROLL: {
            NSEvent *event = scroll_event(window, step.x, step.y, step.value);
            if (event)
                [window sendEvent:event];
            break;
        }
        case PAB_STEP_MOVE: {
            NSView *content = window.contentView;
            NSEvent *event = mouse_event(window, NSEventTypeMouseMoved, step.x, step.y);
            if (content && event)
                [content mouseMoved:event];
            break;
        }
        }
    }
    if (done)
        done();
}

static NSArray<NSValue *> *boxed(const pab_input_step *steps, size_t count)
{
    NSMutableArray<NSValue *> *array = [NSMutableArray arrayWithCapacity:count];
    for (size_t i = 0; i < count; i++)
        [array addObject:[NSValue valueWithBytes:&steps[i] objCType:@encode(pab_input_step)]];
    return array;
}

void capture_play_input(NSWindow *window, const pab_input_step *steps, size_t count, void (^done)(void))
{
    replay(window, boxed(steps, count), 0, 60, done);
}

NSBitmapImageRep *capture_drawn(NSWindow *window, NSView *content)
{
    NSRect bounds = content.bounds;
    NSBitmapImageRep *bitmap = [content bitmapImageRepForCachingDisplayInRect:bounds];
    if (!bitmap)
        return nil;
    NSGraphicsContext *context = [NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap];
    if (!context)
        return nil;
    NSGraphicsContext *previous = NSGraphicsContext.currentContext;
    NSGraphicsContext.currentContext = context;
    CGContextRef cg = context.CGContext;
    NSColor *background = window.backgroundColor;
    /* The window background, then the layer tree of the content view.
       renderInContext: leaves out what only the window server composites:
       layer shadows, masks and Core Image filters. */
    void (^fill)(void) = ^{
      CGContextSetFillColorWithColor(cg, background.CGColor);
      CGContextFillRect(cg, bounds);
    };
    if (@available(macOS 11.0, *))
        [window.effectiveAppearance performAsCurrentDrawingAppearance:fill];
    else
        fill();
    CALayer *layer = content.layer;
    if (layer) {
        if (content.isFlipped) {
            CGContextTranslateCTM(cg, 0.0, bounds.size.height);
            CGContextScaleCTM(cg, 1.0, -1.0);
        }
        [layer renderInContext:cg];
    }
    [context flushGraphics];
    NSGraphicsContext.currentContext = previous;
    return bitmap;
}

static NSData *_Nullable capture_png(NSWindow *window, uint32_t *_Nullable width, uint32_t *_Nullable height)
{
    NSView *content = window.contentView;
    NSBitmapImageRep *bitmap = content ? capture_drawn(window, content) : nil;
    if (width)
        *width = bitmap ? (uint32_t)bitmap.pixelsWide : 0;
    if (height)
        *height = bitmap ? (uint32_t)bitmap.pixelsHigh : 0;
    return bitmap ? [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}] : nil;
}

bool capture_write_png(NSWindow *window, const char *path, uint32_t *width, uint32_t *height)
{
    NSData *png = capture_png(window, width, height);
    return png && [png writeToFile:@(path) atomically:NO];
}

/* Captures once a window is visible, checking every second at most
   `attempts` times. */
static void attempt(NSString *path, unsigned attempts)
{
    NSWindow *window = visible_window();
    if (!window) {
        if (attempts == 0)
            fprintf(stderr, "pam-desktop: no visible window to capture\n");
        else
            after(1.0, ^{
              attempt(path, attempts - 1);
            });
        return;
    }
    NSData *png = capture_png(window, NULL, NULL);
    NSError *error = nil;
    if (!png)
        fprintf(stderr, "pam-desktop: the window could not be captured\n");
    else if ([png writeToFile:path options:0 error:&error])
        fprintf(stderr, "pam-desktop: captured %s\n", path.UTF8String);
    else
        fprintf(stderr, "pam-desktop: cannot write the capture: %s\n", error.localizedDescription.UTF8String);
}

void capture_schedule(void)
{
    const char *after_value = getenv("PAM_DESKTOP_CAPTURE_AFTER");
    double delay = 3.0;
    if (after_value) {
        double parsed;
        if (parse_f64(after_value, after_value + strlen(after_value), &parsed))
            delay = parsed;
    }
    double replayed = 0.0;
    const char *script = getenv("PAM_DESKTOP_CAPTURE_INPUT");
    if (script) {
        pab_input_step *steps;
        size_t count = capture_parse_input(script, &steps);
        for (size_t i = 0; i < count; i++)
            if (steps[i].kind == PAB_STEP_SLEEP)
                replayed += steps[i].value;
        replayed += 1.0;
        NSArray<NSValue *> *list = boxed(steps, count);
        free(steps);
        after(delay, ^{
          replay(nil, list, 0, 60, nil);
        });
    }
    const char *path = getenv("PAM_DESKTOP_CAPTURE");
    if (!path)
        return;
    NSString *target = [[NSFileManager defaultManager] stringWithFileSystemRepresentation:path length:strlen(path)];
    after(delay + replayed, ^{
      attempt(target, 60);
    });
}

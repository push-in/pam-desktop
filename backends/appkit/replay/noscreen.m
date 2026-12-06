/* Proof helper for headless Macs (no display, NSScreen.screens is empty):
   AppKit then constrains every window it orders front to an empty screen,
   which shrinks it to its minimum size. Loaded into both replays (the Rust
   reference and the C port) with DYLD_INSERT_LIBRARIES, it leaves window
   frames as asked while there is no screen, so the captures keep the size of
   the trace. With a screen, AppKit's own constraint runs unchanged.

   It also hides the text caret in both replays: AppKit blinks it (macOS 14+
   fades an NSTextInsertionIndicator in and out), so whether and how it shows
   in a capture depends on the moment, not on the backend.

       DYLD_INSERT_LIBRARIES=build/libnoscreen.dylib trace_replay ...
*/
#import <AppKit/AppKit.h>
#import <objc/runtime.h>

static IMP original;

static NSRect constrain(id self, SEL command, NSRect frame, NSScreen *screen)
{
    if (NSScreen.screens.count == 0)
        return frame;
    return ((NSRect(*)(id, SEL, NSRect, NSScreen *))original)(self, command, frame, screen);
}

/* Replaces `command` in `cls` only: an inherited method gets an override in
   `cls` instead of a change in its superclass. Returns the previous code. */
static IMP replace(Class cls, SEL command, IMP code)
{
    Method method = cls ? class_getInstanceMethod(cls, command) : NULL;
    if (!method)
        return NULL;
    IMP previous = method_getImplementation(method);
    if (!class_addMethod(cls, command, code, method_getTypeEncoding(method)))
        method_setImplementation(method, code);
    return previous;
}

static IMP original_display_mode;

static void hidden_display_mode(id self, SEL command, NSInteger mode)
{
    (void)mode;
    ((void (*)(id, SEL, NSInteger))original_display_mode)(self, command, 1 /* NSTextInsertionIndicatorDisplayModeHidden */);
}

static IMP original_init;

static id hidden_indicator(id self, SEL command, NSRect frame)
{
    self = ((id (*)(id, SEL, NSRect))original_init)(self, command, frame);
    if (self && original_display_mode)
        ((void (*)(id, SEL, NSInteger))original_display_mode)(self, @selector(setDisplayMode:), 1);
    return self;
}

static void no_insertion_point(id self, SEL command, NSRect rect, NSColor *color, BOOL on) {}

__attribute__((constructor)) static void install(void)
{
    Method method = class_getInstanceMethod(NSWindow.class, @selector(constrainFrameRect:toScreen:));
    original = method_setImplementation(method, (IMP)constrain);
    Class indicator = NSClassFromString(@"NSTextInsertionIndicator");
    original_display_mode = replace(indicator, @selector(setDisplayMode:), (IMP)hidden_display_mode);
    if (original_display_mode)
        original_init = replace(indicator, @selector(initWithFrame:), (IMP)hidden_indicator);
    replace(NSTextView.class, @selector(drawInsertionPointInRect:color:turnedOn:), (IMP)no_insertion_point);
}

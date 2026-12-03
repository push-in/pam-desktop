/* Proof helper for headless Macs (no display, NSScreen.screens is empty):
   AppKit then constrains every window it orders front to an empty screen,
   which shrinks it to its minimum size. Loaded into both replays (the Rust
   reference and the C port) with DYLD_INSERT_LIBRARIES, it leaves window
   frames as asked while there is no screen, so the captures keep the size of
   the trace. With a screen, AppKit's own constraint runs unchanged.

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

__attribute__((constructor)) static void install(void)
{
    Method method = class_getInstanceMethod(NSWindow.class, @selector(constrainFrameRect:toScreen:));
    original = method_setImplementation(method, (IMP)constrain);
}

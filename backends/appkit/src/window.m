/* window.rs: windows, their delegate and their content view. Pointer events
 * are reported from the window's sendEvent: before AppKit dispatches them
 * to native controls. */
#import "window.h"
#import "glyphs.h"
#import "shell.h"

/* Logical units one notch of a mouse wheel scrolls. */
static const double WHEEL_NOTCH = 100.0;

static uint8_t button_bit(pam_desktop_pointer_button button)
{
    switch (button) {
    case PAM_DESKTOP_POINTER_PRIMARY: return 1;
    case PAM_DESKTOP_POINTER_SECONDARY: return 2;
    default: return 4;
    }
}

static pam_desktop_gesture_phase gesture_phase(NSEventPhase phase)
{
    if (phase & (NSEventPhaseBegan | NSEventPhaseMayBegin))
        return PAM_DESKTOP_GESTURE_BEGIN;
    if (phase & NSEventPhaseEnded)
        return PAM_DESKTOP_GESTURE_END;
    if (phase & NSEventPhaseCancelled)
        return PAM_DESKTOP_GESTURE_CANCEL;
    return PAM_DESKTOP_GESTURE_UPDATE;
}

static void push_key(pam_desktop_window_id window, bool pressed, NSEvent *event, bool repeat)
{
    pam_desktop_backend_event key = {.kind = PAM_DESKTOP_EVENT_KEY};
    key.u.key.window = window;
    key.u.key.pressed = pressed;
    key.u.key.key = pab_str(key_name(event));
    key.u.key.modifiers = events_modifiers(event.modifierFlags);
    key.u.key.repeat = repeat;
    events_push(&key);
}

@implementation PABWindow {
    pam_desktop_window_id window_id;
    /* The node whose view contains the first responder. */
    bool has_focused;
    pam_desktop_node_id focused_id;
    __weak PABPamView *focused_view;
    /* Buttons whose press was reported to the core (button_bit). */
    uint8_t pressed;
    /* How the press of the left button was reported: with Control it is a
       secondary click. */
    pam_desktop_pointer_button left_button;
    /* The press being handled, needed to start window and content drags. */
    NSEvent *last_press;
    /* A pointer event is being reported from sendEvent:. */
    bool reporting_pointer;
    /* The core asked to move the window with the press being reported. */
    bool drag_requested;
    /* Totals of the pinch and rotation gestures in progress. */
    float magnification;
    float rotation;
}

- (instancetype)initWithId:(pam_desktop_window_id)windowId content:(NSRect)content style:(NSWindowStyleMask)style
{
    if ((self = [super initWithContentRect:content styleMask:style backing:NSBackingStoreBuffered defer:NO])) {
        window_id = windowId;
        left_button = PAM_DESKTOP_POINTER_PRIMARY;
        self.releasedWhenClosed = NO;
    }
    return self;
}

- (pam_desktop_window_id)windowId { return window_id; }

/* Every event of the window passes here first: pointer events are reported
   to the core, then dispatched to native controls. */
- (void)sendEvent:(NSEvent *)event
{
    NSEventType kind = event.type;
    [self trackFocusVisible:kind];
    if ((kind == NSEventTypeKeyDown || kind == NSEventTypeKeyUp) && [self captureKey:event])
        return;
    if (kind == NSEventTypeLeftMouseDown || kind == NSEventTypeRightMouseDown || kind == NSEventTypeOtherMouseDown)
        [self pamMouseDown:event];
    else if (kind == NSEventTypeLeftMouseUp || kind == NSEventTypeRightMouseUp || kind == NSEventTypeOtherMouseUp)
        [self pamMouseUp:event];
    else if (kind == NSEventTypeLeftMouseDragged || kind == NSEventTypeRightMouseDragged ||
             kind == NSEventTypeOtherMouseDragged)
        [self pamMouseDragged:event];
    else if (kind == NSEventTypeScrollWheel && (event.modifierFlags & NSEventModifierFlagControl))
        [self reportWheel:event];
    else
        [self dispatch:event];
}

/* Every change of first responder passes here: the node that holds keyboard
   focus is tracked for all kinds of views at once. */
- (BOOL)makeFirstResponder:(NSResponder *)responder
{
    BOOL changed = [super makeFirstResponder:responder];
    [self focusMoved];
    return changed;
}

/* Keys no view consumed end here. super is not called: it would only beep. */
- (void)keyDown:(NSEvent *)event
{
    NSString *key = key_name(event);
    pam_desktop_modifiers modifiers = events_modifiers(event.modifierFlags);
    bool tab = [key isEqualToString:@"Tab"] && !modifiers.control && !modifiers.alt && !modifiers.meta;
    push_key(window_id, true, event, event.isARepeat);
    if (tab) {
        if (modifiers.shift)
            [self selectPreviousKeyView:nil];
        else
            [self selectNextKeyView:nil];
    }
}

- (void)keyUp:(NSEvent *)event { push_key(window_id, false, event, false); }

/* A modifier key went down or up. */
- (void)flagsChanged:(NSEvent *)event { push_key(window_id, modifier_pressed(event), event, false); }

/* Scrolling no scroll view consumed. */
- (void)scrollWheel:(NSEvent *)event { [self reportWheel:event]; }

/* A three-finger swipe to the left is the system's "back". */
- (void)swipeWithEvent:(NSEvent *)event
{
    if (event.deltaX > 0.0)
        push_window_event(PAM_DESKTOP_EVENT_BACK_REQUESTED, window_id);
}

- (void)magnifyWithEvent:(NSEvent *)event
{
    pam_desktop_gesture_phase phase = gesture_phase(event.phase);
    if (phase == PAM_DESKTOP_GESTURE_BEGIN)
        magnification = 0.0f;
    magnification = magnification + (float)event.magnification;
    pam_desktop_backend_event gesture = {.kind = PAM_DESKTOP_EVENT_MAGNIFY};
    gesture.u.magnify.window = window_id;
    gesture.u.magnify.position = [self contentPoint:event.locationInWindow];
    gesture.u.magnify.phase = phase;
    gesture.u.magnify.value = fmaxf(1.0f + magnification, 0.01f);
    events_push(&gesture);
}

- (void)rotateWithEvent:(NSEvent *)event
{
    pam_desktop_gesture_phase phase = gesture_phase(event.phase);
    if (phase == PAM_DESKTOP_GESTURE_BEGIN)
        rotation = 0.0f;
    /* f32::to_radians */
    rotation = rotation - (float)event.rotation * (3.14159274f / 180.0f);
    pam_desktop_backend_event gesture = {.kind = PAM_DESKTOP_EVENT_ROTATE};
    gesture.u.rotate.window = window_id;
    gesture.u.rotate.position = [self contentPoint:event.locationInWindow];
    gesture.u.rotate.phase = phase;
    gesture.u.rotate.value = rotation;
    events_push(&gesture);
}

/* The editing shortcuts of text controls come from the Edit menu. An
   application whose menu bar has none still gets them. */
- (BOOL)performKeyEquivalent:(NSEvent *)event
{
    BOOL handled = [super performKeyEquivalent:event];
    return handled || [self performEditShortcut:event];
}

/* Windows without a system title bar still take keyboard focus. */
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }

/* Handles the standard editing chords before the menu bar sees them: the
   first responder gets the matching action, and when nothing native takes
   it the core gets the key. */
- (bool)performEditShortcut:(NSEvent *)event
{
    NSEventModifierFlags flags = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    NSEventModifierFlags chord = flags & (NSEventModifierFlagCommand | NSEventModifierFlagShift |
                                          NSEventModifierFlagControl | NSEventModifierFlagOption);
    bool shift = chord == (NSEventModifierFlagCommand | NSEventModifierFlagShift);
    if (event.type != NSEventTypeKeyDown || !(chord == NSEventModifierFlagCommand || shift))
        return false;
    NSString *key = event.charactersIgnoringModifiers.lowercaseString ?: @"";
    SEL action;
    if ([key isEqualToString:@"c"] && !shift)
        action = @selector(copy:);
    else if ([key isEqualToString:@"v"] && !shift)
        action = @selector(paste:);
    else if ([key isEqualToString:@"x"] && !shift)
        action = @selector(cut:);
    else if ([key isEqualToString:@"a"] && !shift)
        action = @selector(selectAll:);
    else if ([key isEqualToString:@"z"] && !shift)
        action = @selector(undo:);
    else if ([key isEqualToString:@"z"] && shift)
        action = NSSelectorFromString(@"redo:");
    else
        return false;
    if (![NSApp sendAction:action to:nil from:self])
        push_key(window_id, true, event, event.isARepeat);
    return true;
}

- (void)reportWheel:(NSEvent *)event
{
    double unit = event.hasPreciseScrollingDeltas ? 1.0 : WHEEL_NOTCH;
    pam_desktop_point delta = {(float)(-event.scrollingDeltaX * unit), (float)(-event.scrollingDeltaY * unit)};
    if (delta.x != 0.0f || delta.y != 0.0f) {
        pam_desktop_backend_event wheel = {.kind = PAM_DESKTOP_EVENT_WHEEL};
        wheel.u.wheel.window = window_id;
        wheel.u.wheel.position = [self contentPoint:event.locationInWindow];
        wheel.u.wheel.delta = delta;
        wheel.u.wheel.modifiers = events_modifiers(event.modifierFlags);
        events_push(&wheel);
    }
}

- (void)dispatch:(NSEvent *)event { [super sendEvent:event]; }

/* A window location in the content view's coordinates (top-left origin). */
- (pam_desktop_point)contentPoint:(NSPoint)location
{
    NSView *content = self.contentView;
    if (!content)
        return (pam_desktop_point){0.0f, 0.0f};
    return pab_point([content convertPoint:location fromView:nil]);
}

- (bool)insideContent:(pam_desktop_point)point
{
    NSView *content = self.contentView;
    if (!content)
        return false;
    NSRect bounds = content.bounds;
    return point.x >= 0.0f && point.y >= 0.0f && (double)point.x < bounds.size.width &&
           (double)point.y < bounds.size.height;
}

- (void)reportPointer:(pam_desktop_pointer_phase)phase
             position:(pam_desktop_point)position
               button:(pam_desktop_pointer_button)button
                event:(NSEvent *)event
           clickCount:(NSInteger)clicks
{
    reporting_pointer = true;
    pam_desktop_backend_event pointer = {.kind = PAM_DESKTOP_EVENT_POINTER};
    pointer.u.pointer.window = window_id;
    pointer.u.pointer.phase = phase;
    pointer.u.pointer.position = position;
    pointer.u.pointer.button = button;
    pointer.u.pointer.modifiers = events_modifiers(event.modifierFlags);
    pointer.u.pointer.click_count = (uint8_t)(clicks < 1 ? 1 : clicks > 255 ? 255 : clicks);
    pointer.u.pointer.time_ms = events_time_ms(event);
    events_push(&pointer);
    reporting_pointer = false;
}

/* Whether the press lands on a native control that must not open its own
   context menu. */
- (bool)contextMenuHiddenAt:(NSEvent *)event
{
    NSView *content = self.contentView;
    if (!content)
        return false;
    NSView *frame = content.superview;
    NSPoint location = frame ? [frame convertPoint:event.locationInWindow fromView:nil] : event.locationInWindow;
    NSView *hit = [content hitTest:location];
    PABPamView *node = hit ? node_view_of(hit) : nil;
    return node && [node contextMenuHidden];
}

- (void)pamMouseDown:(NSEvent *)event
{
    NSEventType kind = event.type;
    bool left = kind == NSEventTypeLeftMouseDown;
    pam_desktop_pointer_button button;
    if (left)
        button = (event.modifierFlags & NSEventModifierFlagControl) ? PAM_DESKTOP_POINTER_SECONDARY
                                                                     : PAM_DESKTOP_POINTER_PRIMARY;
    else if (kind == NSEventTypeRightMouseDown)
        button = PAM_DESKTOP_POINTER_SECONDARY;
    else if (event.buttonNumber == 2)
        button = PAM_DESKTOP_POINTER_MIDDLE;
    else {
        [self dispatch:event];
        return;
    }
    pam_desktop_point position = [self contentPoint:event.locationInWindow];
    bool inside = [self insideContent:position];
    drag_requested = false;
    if (inside) {
        pressed |= button_bit(button);
        if (left)
            left_button = button;
        last_press = event;
        [self reportPointer:PAM_DESKTOP_POINTER_DOWN position:position button:button event:event clickCount:event.clickCount];
    }
    bool drag = drag_requested;
    drag_requested = false;
    if (drag) {
        [self performWindowDragWithEvent:event];
    } else if (!(inside && button == PAM_DESKTOP_POINTER_SECONDARY && [self contextMenuHiddenAt:event])) {
        EVENTS.dispatching_mouse_down = left;
        [self dispatch:event];
        EVENTS.dispatching_mouse_down = false;
    }
    [self releaseIfSwallowed:button event:event];
}

/* Native tracking loops (text selection, window moves, scrollers) consume
   the release of the button: the core still has to see it. */
- (void)releaseIfSwallowed:(pam_desktop_pointer_button)button event:(NSEvent *)event
{
    bool still_reported = (pressed & button_bit(button)) != 0;
    NSInteger number = event.buttonNumber < 0 ? 0 : event.buttonNumber > 31 ? 31 : event.buttonNumber;
    if (still_reported && (NSEvent.pressedMouseButtons & ((NSUInteger)1 << number)) == 0) {
        pressed &= (uint8_t)~button_bit(button);
        pam_desktop_point position = [self contentPoint:self.mouseLocationOutsideOfEventStream];
        [self reportPointer:PAM_DESKTOP_POINTER_UP position:position button:button event:event clickCount:event.clickCount];
    }
}

/* The button a release or drag event is about, as its press was reported. */
- (bool)reportedButton:(NSEvent *)event button:(pam_desktop_pointer_button *)button
{
    NSEventType kind = event.type;
    if (kind == NSEventTypeLeftMouseUp || kind == NSEventTypeLeftMouseDragged)
        *button = left_button;
    else if (kind == NSEventTypeRightMouseUp || kind == NSEventTypeRightMouseDragged)
        *button = PAM_DESKTOP_POINTER_SECONDARY;
    else if (event.buttonNumber == 2)
        *button = PAM_DESKTOP_POINTER_MIDDLE;
    else
        return false;
    return true;
}

- (void)pamMouseUp:(NSEvent *)event
{
    pam_desktop_pointer_button button;
    if ([self reportedButton:event button:&button]) {
        if (pressed & button_bit(button)) {
            pressed &= (uint8_t)~button_bit(button);
            [self reportPointer:PAM_DESKTOP_POINTER_UP
                       position:[self contentPoint:event.locationInWindow]
                         button:button
                          event:event
                     clickCount:event.clickCount];
        }
    } else if (event.buttonNumber == 3) {
        push_window_event(PAM_DESKTOP_EVENT_BACK_REQUESTED, window_id);
    }
    [self dispatch:event];
}

- (void)pamMouseDragged:(NSEvent *)event
{
    pam_desktop_pointer_button button;
    if ([self reportedButton:event button:&button] && (pressed & button_bit(button))) {
        [self reportPointer:PAM_DESKTOP_POINTER_MOVE
                   position:[self contentPoint:event.locationInWindow]
                     button:button
                      event:event
                 clickCount:1];
        if (drag_requested) {
            drag_requested = false;
            [self performWindowDragWithEvent:event];
            [self releaseIfSwallowed:button event:event];
            return;
        }
    }
    [self dispatch:event];
}

- (void)beginDrag
{
    if (reporting_pointer) {
        drag_requested = true;
        return;
    }
    NSEvent *press = last_press;
    if (!press || pressed == 0)
        return;
    PABWindow *window = self;
    events_defer(^{
      [window performWindowDragWithEvent:press];
      [window releaseIfSwallowed:window->left_button event:press];
    });
}

- (NSEvent *)pressEvent { return last_press; }

/* The keyboard makes the focus ring of a box visible and the pointer hides
   it again, like `:focus-visible` in GTK. */
- (void)trackFocusVisible:(NSEventType)kind
{
    bool visible;
    if (kind == NSEventTypeKeyDown)
        visible = true;
    else if (kind == NSEventTypeLeftMouseDown || kind == NSEventTypeRightMouseDown)
        visible = false;
    else
        return;
    bool previous = EVENTS.focus_visible;
    EVENTS.focus_visible = visible;
    if (previous != visible) {
        NSView *view = responder_view(self.firstResponder);
        [view noteFocusRingMaskChanged];
    }
}

/* A composite's keys must be intercepted before NSTextField/NSTextView
   submits or edits. */
- (bool)captureKey:(NSEvent *)event
{
    pam_desktop_modifiers modifiers = events_modifiers(event.modifierFlags);
    if (modifiers.control || modifiers.alt || modifiers.meta)
        return false;
    NSString *key = key_name(event);
    NSView *start = responder_view(self.firstResponder);
    for (PABPamView *node = start ? node_view_of(start) : nil; node; node = node_view_of(node.superview)) {
        if ([node capturesKey:key]) {
            bool down = event.type == NSEventTypeKeyDown;
            pam_desktop_backend_event captured = {.kind = PAM_DESKTOP_EVENT_KEY};
            captured.u.key.window = window_id;
            captured.u.key.pressed = down;
            captured.u.key.key = pab_str(key);
            captured.u.key.modifiers = modifiers;
            captured.u.key.repeat = down && event.isARepeat;
            events_push(&captured);
            return true;
        }
    }
    return false;
}

- (void)focusMoved
{
    NSView *view = responder_view(self.firstResponder);
    PABPamView *node = view ? node_view_of(view) : nil;
    bool has_next = node != nil;
    pam_desktop_node_id next = node ? node.nodeId : 0;
    if (has_focused == has_next && (!has_next || focused_id == next))
        return;
    bool had = has_focused;
    pam_desktop_node_id previous = focused_id;
    PABPamView *previous_view = focused_view;
    has_focused = has_next;
    focused_id = next;
    focused_view = node;
    if (had) {
        [previous_view notifyFocus:false];
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FOCUS_CHANGED};
        event.u.focus_changed.id = previous;
        event.u.focus_changed.focused = false;
        events_push(&event);
    }
    if (node) {
        [node notifyFocus:true];
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FOCUS_CHANGED};
        event.u.focus_changed.id = next;
        event.u.focus_changed.focused = true;
        events_push(&event);
    }
}
@end

pam_desktop_window_state window_state(NSWindow *window)
{
    bool full_screen = (window.styleMask & NSWindowStyleMaskFullScreen) != 0;
    return (pam_desktop_window_state){
        .maximized = window.isZoomed && !full_screen,
        .minimized = window.isMiniaturized,
        .full_screen = full_screen,
        .focused = window.isKeyWindow,
    };
}

pam_desktop_size content_metrics(NSWindow *window, float *scale)
{
    NSView *content = window.contentView;
    *scale = (float)window.backingScaleFactor;
    return content ? pab_size(content.bounds.size) : (pam_desktop_size){0.0f, 0.0f};
}

static bool window_state_eq(pam_desktop_window_state a, pam_desktop_window_state b)
{
    return a.maximized == b.maximized && a.minimized == b.minimized && a.full_screen == b.full_screen &&
           a.focused == b.focused;
}

@implementation PABWindowDelegate {
    pam_desktop_window_id window_id;
    /* What was last reported, to report each change once. */
    pam_desktop_window_state state;
    pam_desktop_size size;
    float scale;
}

- (instancetype)initWithId:(pam_desktop_window_id)windowId window:(NSWindow *)window
{
    if ((self = [super init])) {
        window_id = windowId;
        state = window_state(window);
        size = content_metrics(window, &scale);
    }
    return self;
}

/* The core decides whether the window closes. */
- (BOOL)windowShouldClose:(NSWindow *)sender
{
    push_window_event(PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED, window_id);
    return NO;
}

- (void)windowDidResize:(NSNotification *)notification { [self report:notification]; }
- (void)windowDidChangeBackingProperties:(NSNotification *)notification { [self report:notification]; }

- (void)focus:(bool)focused
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_FOCUS_CHANGED};
    event.u.window_focus_changed.window = window_id;
    event.u.window_focus_changed.focused = focused;
    events_push(&event);
}

- (void)windowDidBecomeKey:(NSNotification *)notification
{
    [self focus:true];
    [self report:notification];
}

- (void)windowDidResignKey:(NSNotification *)notification
{
    [self focus:false];
    [self report:notification];
}

- (void)windowDidMiniaturize:(NSNotification *)notification { [self report:notification]; }

/* Glyph masks are freed while no window of the process can be seen. */
- (void)windowDidChangeOcclusionState:(NSNotification *)notification
{
    for (NSWindow *window in NSApp.windows)
        if (window.occlusionState & NSWindowOcclusionStateVisible)
            return;
    glyphs_release();
}

- (void)windowDidDeminiaturize:(NSNotification *)notification { [self report:notification]; }
- (void)windowDidEnterFullScreen:(NSNotification *)notification { [self report:notification]; }
- (void)windowDidExitFullScreen:(NSNotification *)notification { [self report:notification]; }

/* Reports whatever changed in the window's size, scale and state. */
- (void)report:(NSNotification *)notification
{
    NSWindow *window = [notification.object isKindOfClass:NSWindow.class] ? notification.object : nil;
    if (!window)
        return;
    float next_scale;
    pam_desktop_size next_size = content_metrics(window, &next_scale);
    if (next_size.width != size.width || next_size.height != size.height || next_scale != scale) {
        size = next_size;
        scale = next_scale;
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_RESIZED};
        event.u.window_resized.window = window_id;
        event.u.window_resized.size = next_size;
        event.u.window_resized.scale = next_scale;
        events_push(&event);
    }
    pam_desktop_window_state next = window_state(window);
    if (!window_state_eq(next, state)) {
        state = next;
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WINDOW_STATE_CHANGED};
        event.u.window_state_changed.window = window_id;
        event.u.window_state_changed.state = next;
        events_push(&event);
    }
}
@end

/* The files of a drag, when it carries any. */
static NSArray<NSString *> *dropped_files(NSPasteboard *pasteboard)
{
    NSArray *objects = [pasteboard readObjectsForClasses:@[ NSURL.class ]
                                                 options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    NSMutableArray<NSString *> *paths = [NSMutableArray new];
    for (id object in objects)
        if ([object isKindOfClass:NSURL.class] && [(NSURL *)object path])
            [paths addObject:[(NSURL *)object path]];
    return paths;
}

static NSArray<NSPasteboardType> *drop_types(void) { return @[ NSPasteboardTypeFileURL, NSPasteboardTypeString ]; }

@implementation PABHostView {
    pam_desktop_window_id window_id;
    /* The node whose text is being dragged out of the window. */
    bool has_drag_source;
    pam_desktop_node_id drag_source;
}

- (instancetype)initWithWindowId:(pam_desktop_window_id)windowId
{
    if (!(self = [super initWithFrame:NSZeroRect]))
        return nil;
    window_id = windowId;
    self.wantsLayer = YES;
    NSTrackingAreaOptions options = NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
                                    NSTrackingActiveAlways | NSTrackingInVisibleRect;
    [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect options:options owner:self userInfo:nil]];
    [self registerForDraggedTypes:drop_types()];
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }

- (void)reportPointer:(pam_desktop_pointer_phase)phase position:(pam_desktop_point)position event:(NSEvent *)event
{
    pam_desktop_backend_event pointer = {.kind = PAM_DESKTOP_EVENT_POINTER};
    pointer.u.pointer.window = window_id;
    pointer.u.pointer.phase = phase;
    pointer.u.pointer.position = position;
    pointer.u.pointer.button = PAM_DESKTOP_POINTER_PRIMARY;
    pointer.u.pointer.modifiers = events_modifiers(event.modifierFlags);
    pointer.u.pointer.click_count = 1;
    pointer.u.pointer.time_ms = events_time_ms(event);
    events_push(&pointer);
}

/* The pointer moved with no button down (drags arrive through the window's
   sendEvent:). */
- (void)mouseMoved:(NSEvent *)event
{
    [self reportPointer:PAM_DESKTOP_POINTER_MOVE
               position:pab_point([self convertPoint:event.locationInWindow fromView:nil])
                  event:event];
}

- (void)mouseExited:(NSEvent *)event
{
    [self reportPointer:PAM_DESKTOP_POINTER_LEAVE position:(pam_desktop_point){0.0f, 0.0f} event:event];
}

/* The system (or the application) switched between light and dark. */
- (void)viewDidChangeEffectiveAppearance
{
    [super viewDidChangeEffectiveAppearance];
    if (!EVENTS.appearance_forced) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_APPEARANCE_CHANGED};
        event.u.appearance_changed.dark = is_dark(self.effectiveAppearance);
        events_push(&event);
    }
}

- (void)pushMotion:(nullable id<NSDraggingInfo>)sender
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_DRAG_MOTION};
    event.u.drag_motion.window = window_id;
    event.u.drag_motion.has_position = sender != nil;
    if (sender)
        event.u.drag_motion.position = pab_point([self convertPoint:sender.draggingLocation fromView:nil]);
    events_push(&event);
}

static NSDragOperation drop_operation(id<NSDraggingInfo> sender)
{
    return [sender.draggingPasteboard availableTypeFromArray:drop_types()] ? NSDragOperationCopy : NSDragOperationNone;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender
{
    [self pushMotion:sender];
    return drop_operation(sender);
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender
{
    [self pushMotion:sender];
    return drop_operation(sender);
}

- (void)draggingExited:(id<NSDraggingInfo>)sender { [self pushMotion:nil]; }

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender
{
    pam_desktop_point position = pab_point([self convertPoint:sender.draggingLocation fromView:nil]);
    NSPasteboard *pasteboard = sender.draggingPasteboard;
    NSArray<NSString *> *paths = dropped_files(pasteboard);
    if (paths.count > 0) {
        pam_desktop_str *items = calloc(paths.count, sizeof *items);
        for (NSUInteger i = 0; i < paths.count; i++)
            items[i] = pab_str(paths[i]);
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FILES_DROPPED};
        event.u.files_dropped.window = window_id;
        event.u.files_dropped.position = position;
        event.u.files_dropped.paths = (pam_desktop_str_list){items, paths.count};
        events_push_later(&event);
        free(items);
        return YES;
    }
    NSString *text = [pasteboard stringForType:NSPasteboardTypeString];
    if (!text)
        return NO;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_TEXT_DROPPED};
    event.u.text_dropped.window = window_id;
    event.u.text_dropped.position = position;
    event.u.text_dropped.text = pab_str(text);
    events_push_later(&event);
    return YES;
}

- (NSDragOperation)draggingSession:(NSDraggingSession *)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context
{
    return NSDragOperationCopy;
}

- (void)draggingSession:(NSDraggingSession *)session
           endedAtPoint:(NSPoint)point
              operation:(NSDragOperation)operation
{
    if (!has_drag_source)
        return;
    has_drag_source = false;
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_DRAG_FINISHED};
    event.u.drag_finished.source = drag_source;
    event.u.drag_finished.dropped = operation != NSDragOperationNone;
    events_push_later(&event);
}

- (void)setDragSource:(pam_desktop_node_id)source
{
    has_drag_source = true;
    drag_source = source;
}
@end

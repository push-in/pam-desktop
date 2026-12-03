/* clock.rs: frame requests on the display's refresh (CADisplayLink, macOS
 * 14+) or a 60 Hz one-shot timer, and the wake-up timer. */
#import "appkit.h"

static const double FALLBACK_FRAME = 1.0 / 60.0;

@class PABFrameClock;

/* The display link and the timer retain their target: it only holds the
   clock weakly. */
@interface PABFrameTarget : NSObject {
  @public
    __weak PABFrameClock *clock;
}
@end

@interface PABFrameClock () {
    bool requested;
    id link; /* CADisplayLink */
    bool timer_pending;
    PABFrameTarget *target;
}
- (void)tick;
- (void)timerFired;
@end

@implementation PABFrameTarget
- (void)displayTick:(id)link { [clock tick]; }
- (void)timerTick:(NSTimer *)timer { [clock timerFired]; }
@end

@implementation PABFrameClock

- (instancetype)init
{
    if ((self = [super init])) {
        target = [PABFrameTarget new];
        target->clock = self;
    }
    return self;
}

- (void)timerFired
{
    timer_pending = false;
    [self tick];
}

- (void)tick
{
    if (requested) {
        requested = false;
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_FRAME};
        event.u.frame.time_ms = events_now_ms();
        events_push(&event);
    }
    if (!requested && link)
        [(CADisplayLink *)link setPaused:YES];
}

/* One FRAME on the next refresh of the display showing `view`. */
- (void)request:(NSView *)view
{
    if (requested)
        return;
    requested = true;
    if (link) {
        [(CADisplayLink *)link setPaused:NO];
        return;
    }
    if (@available(macOS 14.0, *)) {
        if (view && [view respondsToSelector:@selector(displayLinkWithTarget:selector:)]) {
            CADisplayLink *created = [view displayLinkWithTarget:target selector:@selector(displayTick:)];
            [created addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
            link = created;
            return;
        }
    }
    if (!timer_pending) {
        timer_pending = true;
        NSTimer *timer = [NSTimer timerWithTimeInterval:FALLBACK_FRAME
                                                 target:target
                                               selector:@selector(timerTick:)
                                               userInfo:nil
                                                repeats:NO];
        [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
    }
}

/* The link belongs to a window's view: a closed window takes it away. */
- (void)reset
{
    id taken = link;
    link = nil;
    if (taken)
        [(CADisplayLink *)taken invalidate];
    requested = false;
}

- (bool)isRequested { return requested; }

- (void)dealloc
{
    if (link)
        [(CADisplayLink *)link invalidate];
}
@end

@implementation PABWakeTimer {
    NSTimer *timer;
}

- (void)schedule:(uint32_t)delayMs
{
    [self cancel];
    timer = [NSTimer timerWithTimeInterval:(double)delayMs / 1000.0
                                   repeats:NO
                                     block:^(NSTimer *fired) {
                                       pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_WAKE};
                                       events_push(&event);
                                     }];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}

- (void)cancel
{
    NSTimer *taken = timer;
    timer = nil;
    [taken invalidate];
}
@end

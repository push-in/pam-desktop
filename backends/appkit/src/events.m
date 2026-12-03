/* events.rs: how native callbacks reach the runtime: the event queue, the
 * wake-up of the main thread from other threads, and the translation of
 * NSEvents. */
#import "appkit.h"

#include <pthread.h>

pab_events EVENTS;

/* Work other threads hand to the main thread (decoded images…). */
static pthread_mutex_t MAIN_JOBS_LOCK = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray<pab_job> *MAIN_JOBS;
/* A drain of the runtime is already scheduled on the main run loop. */
static bool PUMP_SCHEDULED;
/* Work the main thread postponed to the next turn of its run loop. */
static NSMutableArray<pab_job> *DEFERRED;

@interface PABMainPump : NSObject
- (void)pump:(nullable id)argument;
@end

static PABMainPump *PUMP;

@implementation PABMainPump
/* Runs on the main thread, from the run loop. */
- (void)pump:(id)argument
{
    /* Cleared first: a job may run a nested run loop (a menu), and events
       reported meanwhile must be able to schedule a drain. */
    PUMP_SCHEDULED = false;
    NSArray<pab_job> *jobs = nil;
    pthread_mutex_lock(&MAIN_JOBS_LOCK);
    if (MAIN_JOBS.count) {
        jobs = [MAIN_JOBS copy];
        [MAIN_JOBS removeAllObjects];
    }
    pthread_mutex_unlock(&MAIN_JOBS_LOCK);
    for (pab_job job in jobs)
        job();
    NSArray<pab_job> *deferred = nil;
    if (DEFERRED.count) {
        deferred = [DEFERRED copy];
        [DEFERRED removeAllObjects];
    }
    for (pab_job job in deferred)
        job();
    pam_desktop_pump();
}
@end

static void ensure_pump(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      PUMP = [PABMainPump new];
      MAIN_JOBS = [NSMutableArray new];
      DEFERRED = [NSMutableArray new];
    });
}

void events_install(pam_desktop_event_queue *queue)
{
    ensure_pump();
    EVENTS = (pab_events){.queue = queue};
}

void events_uninstall(void) { EVENTS.queue = NULL; }

void events_set_ready(bool ready) { EVENTS.ready = ready; }

/* Drops the work that was still postponed when the run loop ended, and with
   it the native objects that work kept alive. */
void discard_deferred(void)
{
    ensure_pump();
    [DEFERRED removeAllObjects];
}

/* The wake-up is queued in the common run loop modes, so it also arrives
   while a menu is tracking, a window is being resized or a modal panel is
   open. */
void main_thread_wake(void)
{
    ensure_pump();
    [PUMP performSelectorOnMainThread:@selector(pump:) withObject:nil waitUntilDone:NO];
}

void main_thread_run(pab_job job)
{
    ensure_pump();
    pthread_mutex_lock(&MAIN_JOBS_LOCK);
    [MAIN_JOBS addObject:[job copy]];
    pthread_mutex_unlock(&MAIN_JOBS_LOCK);
    main_thread_wake();
}

static bool is_busy(void) { return !EVENTS.ready || pam_desktop_runtime_busy(); }

static void schedule_pump(void)
{
    if (!PUMP_SCHEDULED) {
        PUMP_SCHEDULED = true;
        main_thread_wake();
    }
}

void events_push(const pam_desktop_backend_event *event)
{
    if (!EVENTS.queue)
        return;
    if (is_busy())
        events_push_later(event);
    else
        pam_desktop_event_queue_push(EVENTS.queue, event);
}

void events_defer(pab_job job)
{
    ensure_pump();
    [DEFERRED addObject:[job copy]];
    schedule_pump();
}

void events_push_later(const pam_desktop_backend_event *event)
{
    if (!EVENTS.queue)
        return;
    pam_desktop_event_queue_push_deferred(EVENTS.queue, event);
    schedule_pump();
}

void push_window_event(pam_desktop_backend_event_kind kind, pam_desktop_window_id window)
{
    pam_desktop_backend_event event = {.kind = kind};
    event.u.back_requested.window = window;
    events_push(&event);
}

pam_desktop_modifiers events_modifiers(NSEventModifierFlags flags)
{
    return (pam_desktop_modifiers){
        .shift = (flags & NSEventModifierFlagShift) != 0,
        .control = (flags & NSEventModifierFlagControl) != 0,
        .alt = (flags & NSEventModifierFlagOption) != 0,
        .meta = (flags & NSEventModifierFlagCommand) != 0,
    };
}

/* NSEvent timestamps are seconds since boot, the clock of CACurrentMediaTime. */
uint64_t events_time_ms(NSEvent *event) { return pab_u64(fmax(event.timestamp, 0.0) * 1000.0); }

uint64_t events_now_ms(void) { return pab_u64(fmax(CACurrentMediaTime(), 0.0) * 1000.0); }

/* The W3C UI Events `key` value of a virtual key that has a name. */
static const char *named_key(unsigned short code)
{
    switch (code) {
    case 36: case 76: return "Enter";
    case 53: return "Escape";
    case 48: return "Tab";
    case 51: return "Backspace";
    case 117: return "Delete";
    case 114: return "Insert";
    case 123: return "ArrowLeft";
    case 124: return "ArrowRight";
    case 125: return "ArrowDown";
    case 126: return "ArrowUp";
    case 115: return "Home";
    case 119: return "End";
    case 116: return "PageUp";
    case 121: return "PageDown";
    case 49: return " ";
    case 56: case 60: return "Shift";
    case 59: case 62: return "Control";
    case 58: case 61: return "Alt";
    case 55: case 54: return "Meta";
    case 57: return "CapsLock";
    case 110: return "ContextMenu";
    case 122: return "F1";
    case 120: return "F2";
    case 99: return "F3";
    case 118: return "F4";
    case 96: return "F5";
    case 97: return "F6";
    case 98: return "F7";
    case 100: return "F8";
    case 101: return "F9";
    case 109: return "F10";
    case 103: return "F11";
    case 111: return "F12";
    case 105: return "F13";
    case 107: return "F14";
    case 113: return "F15";
    case 106: return "F16";
    case 64: return "F17";
    case 79: return "F18";
    case 80: return "F19";
    case 90: return "F20";
    default: return NULL;
    }
}

/* Rust `char::is_control`: the Cc category. */
static bool is_control(uint32_t c) { return c < 0x20 || (c >= 0x7F && c < 0xA0); }

NSString *key_name(NSEvent *event)
{
    const char *named = named_key(event.keyCode);
    if (named)
        return @(named);
    if (event.type == NSEventTypeFlagsChanged)
        return @"Unidentified";
    /* Ignoring Control, Option and Command (but not Shift) gives the letter
       of a chord instead of a control code or an alternate glyph. */
    NSString *text = event.charactersIgnoringModifiers ?: @"";
    NSUInteger length = text.length;
    if (length == 0)
        return @"Unidentified";
    uint32_t character = [text characterAtIndex:0];
    NSUInteger units = 1;
    if (CFStringIsSurrogateHighCharacter((UniChar)character) && length >= 2) {
        UniChar low = [text characterAtIndex:1];
        if (CFStringIsSurrogateLowCharacter(low)) {
            character = (uint32_t)CFStringGetLongCharacterForSurrogatePair((UniChar)character, low);
            units = 2;
        }
    }
    /* Exactly one character; function keys without a W3C name live in a
       private use area. */
    if (units == length && !is_control(character) && !(character >= 0xF700 && character <= 0xF8FF))
        return text;
    return @"Unidentified";
}

bool modifier_pressed(NSEvent *event)
{
    NSEventModifierFlags flags = event.modifierFlags;
    switch (event.keyCode) {
    case 56: case 60: return (flags & NSEventModifierFlagShift) != 0;
    case 59: case 62: return (flags & NSEventModifierFlagControl) != 0;
    case 58: case 61: return (flags & NSEventModifierFlagOption) != 0;
    case 55: case 54: return (flags & NSEventModifierFlagCommand) != 0;
    case 57: return (flags & NSEventModifierFlagCapsLock) != 0;
    default: return false;
    }
}

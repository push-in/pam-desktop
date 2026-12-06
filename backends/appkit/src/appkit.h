/* AppKit backend of PAM Desktop in Objective-C (stage 8 of
 * docs/rustless-plan.md), a port of crates/pam-desktop-appkit. Every scene
 * node is backed by a layer-backed NSView: boxes, text and images are
 * PamViews (painted with Core Graphics and TextKit, or with plain layer
 * properties when a box is simple enough), scrolling uses NSScrollView, text
 * entry NSTextField/NSTextView, media AVFoundation and web pages WKWebView.
 *
 * Each .m file is the Rust module of the same name; functions keep the Rust
 * names (a `fn` of `impl Foo` is a method of the matching class or a
 * `foo_name` C function). Built with ARC. */
#ifndef PAB_APPKIT_H
#define PAB_APPKIT_H

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <CoreText/CoreText.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "../../../include/pam_desktop_backend.h"
#include "../include/backend_assumed.h"
#include "../include/pam_desktop_appkit.h"

NS_ASSUME_NONNULL_BEGIN

/* ---- util.rs ---------------------------------------------------------------- */

/* Rust's saturating `as` casts (NaN is 0). */
static inline uint32_t pab_u32(double v) { return v != v ? 0 : v <= 0 ? 0 : v >= 4294967295.0 ? UINT32_MAX : (uint32_t)v; }
static inline int64_t pab_i64(double v)
{
    return v != v ? 0 : v <= -9223372036854775808.0 ? INT64_MIN : v >= 9223372036854775807.0 ? INT64_MAX : (int64_t)v;
}
static inline uint64_t pab_u64(double v) { return v != v ? 0 : v <= 0 ? 0 : v >= 18446744073709551615.0 ? UINT64_MAX : (uint64_t)v; }
static inline size_t pab_usize(double v) { return (size_t)pab_u64(v); }
static inline uint8_t pab_u8(double v) { return v != v ? 0 : v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)v; }
/* Rust f32::max / f32::min (a NaN operand yields the other one). */
static inline float pab_maxf(float a, float b) { return fmaxf(a, b); }
static inline float pab_minf(float a, float b) { return fminf(a, b); }
static inline float pab_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline double pab_clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

CGFloat pab_finite(float value);
CGPoint cg_point(pam_desktop_point point);
CGSize cg_size(pam_desktop_size size);
CGRect cg_rect(pam_desktop_rect rect);
pam_desktop_point pab_point(CGPoint point);
pam_desktop_size pab_size(CGSize size);
/* `Color::to_f32`. */
void pab_color_f(pam_desktop_color color, CGFloat out[4]);
/* Owned (+1): CGColorRelease. */
CGColorRef cg_color(pam_desktop_color color) CF_RETURNS_RETAINED;
NSColor *ns_color(pam_desktop_color color);
NSString *ns_string(pam_desktop_str text);
NSString *ns_cstring(const char *text);
/* UTF-8 of `text`, valid until the autorelease pool drains. */
pam_desktop_str pab_str(NSString *_Nullable text);
size_t utf16_len(pam_desktop_str text);
bool pab_str_eq(pam_desktop_str a, pam_desktop_str b);
static inline pam_desktop_str pab_lit(const char *text) { return (pam_desktop_str){text, strlen(text)}; }

/* Value helpers of pam_desktop_ui the Rust code calls as methods. */
static inline bool color_is_transparent(pam_desktop_color c) { return c.a == 0; }
static inline bool color_is_opaque(pam_desktop_color c) { return c.a == 255; }
static inline bool color_eq(pam_desktop_color a, pam_desktop_color b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}
static inline bool radii_is_uniform(pam_desktop_radii r)
{
    return r.top_left == r.top_right && r.top_left == r.bottom_right && r.top_left == r.bottom_left;
}
static inline bool radii_is_zero(pam_desktop_radii r)
{
    return r.top_left == 0 && r.top_right == 0 && r.bottom_right == 0 && r.bottom_left == 0;
}
bool border_is_visible(const pam_desktop_border *border);
bool border_is_uniform(const pam_desktop_border *border);
bool border_has_width(const pam_desktop_border *border);
static inline bool affine_is_identity(pam_desktop_affine t)
{
    return t.a == 1 && t.b == 0 && t.c == 0 && t.d == 1 && t.tx == 0 && t.ty == 0;
}
static inline float insets_horizontal(pam_desktop_insets i) { return i.left + i.right; }
static inline float insets_vertical(pam_desktop_insets i) { return i.top + i.bottom; }
static inline bool size_is_empty(pam_desktop_size s) { return s.width <= 0 || s.height <= 0; }
pam_desktop_rect rect_outset(pam_desktop_rect rect, float amount);
bool text_block_is_empty(const pam_desktop_text_block *block);
/* `TextBlock::plain_text`, malloc'ed. */
char *text_block_plain_text(const pam_desktop_text_block *block, size_t *len);

/* ---- events.rs -------------------------------------------------------------- */

typedef void (^pab_job)(void);

/* The backend's side of the runtime's event queue (`Events`). One per
 * process, main thread only. */
typedef struct pab_events {
    pam_desktop_event_queue *queue;
    /* Installed once the runtime exists; until then every event waits. */
    bool ready;
    /* Set while a mouse-down is being dispatched by AppKit: a press must not
       move keyboard focus to a focusable box (only Tab does). */
    bool dispatching_mouse_down;
    /* The last input was the keyboard: only then is the focus ring drawn. */
    bool focus_visible;
    /* The application forces light or dark chrome. */
    bool appearance_forced;
} pab_events;

extern pab_events EVENTS;

void events_install(pam_desktop_event_queue *queue);
void events_uninstall(void);
/* `Events::set_busy_probe`: the runtime exists. */
void events_set_ready(bool ready);
/* Reports an event, draining the runtime at once when it is free. */
void events_push(const pam_desktop_backend_event *event);
/* Reported on the next turn of the run loop. */
void events_push_later(const pam_desktop_backend_event *event);
/* Runs `job` on the next turn of the run loop, outside any backend call. */
void events_defer(pab_job job);
/* `MainThread::wake`, from any thread. */
void main_thread_wake(void);
/* `MainThread::run`: `job` on the main thread (from any thread), then a drain. */
void main_thread_run(pab_job job);
void discard_deferred(void);

pam_desktop_modifiers events_modifiers(NSEventModifierFlags flags);
uint64_t events_time_ms(NSEvent *event);
uint64_t events_now_ms(void);
/* The W3C `key` value of a key-down, key-up or flags-changed event. */
NSString *key_name(NSEvent *event);
bool modifier_pressed(NSEvent *event);

/* Small event builders. */
void push_window_event(pam_desktop_backend_event_kind kind, pam_desktop_window_id window);

/* ---- clock.rs --------------------------------------------------------------- */

@interface PABFrameClock : NSObject
- (void)request:(nullable NSView *)view;
- (void)reset;
- (bool)isRequested;
@end

@interface PABWakeTimer : NSObject
- (void)schedule:(uint32_t)delayMs;
- (void)cancel;
@end

NS_ASSUME_NONNULL_END

#endif

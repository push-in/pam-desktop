/* ASSUMED interfaces of other render core stages, as used by the stage 5e
 * controllers (inputs, selection, text layout). Written against the Rust
 * semantics; to reconcile at merge time with the real ports:
 *
 *   - `Ctx`, `OutEvent`, `HostCommand`, `event_kind` (context.rs): stage 5b
 *     (runtime loop). Only the HostCommand variants the 5e controllers create
 *     carry data here; the kinds keep the Rust declaration order.
 *   - `Timer`, `Timers` (animator.rs): stage 5d. Same: kinds in Rust order,
 *     only node-carrying timers are modelled.
 *   - `Measure` (chrome.rs): stage 5c/5b, a closure measuring a paragraph.
 *
 * Implementation in core/src/ctx_assumed.c (same reconciliation note). */
#ifndef PD_CTX_ASSUMED_H
#define PD_CTX_ASSUMED_H

#include "pd_base.h"
#include "pd_geometry.h"
#include "pd_input_config.h"
#include "pd_scene.h"
#include "pd_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- context.rs `event_kind` -------------------------------------------- */

enum pd_event_kind {
    PD_EVENT_PRESS = 1,
    PD_EVENT_CHANGE = 2,
    PD_EVENT_BACK = 3,
    PD_EVENT_LONG_PRESS = 5,
    PD_EVENT_FOCUS = 6,
    PD_EVENT_BLUR = 7,
    PD_EVENT_SUBMIT = 8,
    PD_EVENT_SCROLL = 9,
    PD_EVENT_REFRESH = 10,
    PD_EVENT_TOGGLE = 11,
    PD_EVENT_END_REACHED = 12,
    PD_EVENT_NATIVE = 15,
    PD_EVENT_APP_STATE = 16,
    PD_EVENT_DIMENSIONS = 17,
    PD_EVENT_MEMORY_PRESSURE = 18,
    PD_EVENT_IMAGE_LOAD_START = 19,
    PD_EVENT_IMAGE_PROGRESS = 20,
    PD_EVENT_IMAGE_LOAD = 21,
    PD_EVENT_IMAGE_ERROR = 22,
    PD_EVENT_IMAGE_LOAD_END = 23,
    PD_EVENT_INPUT_END_EDITING = 24,
    PD_EVENT_INPUT_SELECTION_CHANGE = 25,
    PD_EVENT_INPUT_CONTENT_SIZE_CHANGE = 26,
    PD_EVENT_INPUT_KEY_PRESS = 27,
    PD_EVENT_PRESS_IN = 28,
    PD_EVENT_PRESS_OUT = 29,
    PD_EVENT_PRESS_MOVE = 30,
    PD_EVENT_MODAL_REQUEST_CLOSE = 31,
    PD_EVENT_MODAL_SHOW = 32,
    PD_EVENT_MODAL_DISMISS = 33,
    PD_EVENT_CLICK_OUTSIDE = 35,
    PD_EVENT_INTERSECT = 36,
    PD_EVENT_MUTATE = 37,
    PD_EVENT_RESIZE = 38,
    PD_EVENT_TOUCH_START = 39,
    PD_EVENT_TOUCH_MOVE = 40,
    PD_EVENT_TOUCH_END = 41,
    PD_EVENT_GESTURE_BEGIN = 42,
    PD_EVENT_GESTURE_UPDATE = 43,
    PD_EVENT_GESTURE_END = 44,
    PD_EVENT_GESTURE_CANCEL = 45,
    PD_EVENT_BOTTOM_SHEET_CHANGE = 46,
    PD_EVENT_BOTTOM_SHEET_DISMISS = 47,
    PD_EVENT_WEBVIEW_LOAD = 48,
    PD_EVENT_WEBVIEW_ERROR = 49,
    PD_EVENT_WEBVIEW_MESSAGE = 50,
    PD_EVENT_MEDIA_READY = 51,
    PD_EVENT_MEDIA_PROGRESS = 52,
    PD_EVENT_MEDIA_END = 53,
    PD_EVENT_MEDIA_ERROR = 54,
    PD_EVENT_DRAG_START = 55,
    PD_EVENT_DRAG_END = 56,
    PD_EVENT_DROP = 57,
    PD_EVENT_MENU_ACTION = 58,
    PD_EVENT_MEDIA_CACHE_HIT = 61,
    PD_EVENT_MEDIA_CACHE_MISS = 62,
    PD_EVENT_MEDIA_CACHE_PROGRESS = 63,
    PD_EVENT_MEDIA_CACHE_READY = 64,
    PD_EVENT_MEDIA_BUFFERING = 68,
    PD_EVENT_MEDIA_LOAD_START = 69,
    PD_EVENT_ANIMATION_COMPLETE = 60,
    PD_EVENT_ACCESSIBILITY_ACTION = 65,
    PD_EVENT_SPAN_PRESS = 66,
    PD_EVENT_LAYOUT = 67,
    PD_EVENT_DOUBLE_TAP = 70,
    PD_EVENT_GESTURE_SETTLE = 71,
    PD_EVENT_SCROLL_BEGIN_DRAG = 72,
    PD_EVENT_SCROLL_END_DRAG = 73,
    PD_EVENT_MOMENTUM_SCROLL_END = 74,
    PD_EVENT_TEXT_LAYOUT = 75,
    PD_EVENT_PAGE_CHANGE = 77,
    PD_EVENT_ROUTE_COVERED = 78,
    PD_EVENT_ROUTE_FOCUSED = 79,
    PD_EVENT_LIST_WINDOW = 80,
    PD_EVENT_HOVER_IN = 2001,
    PD_EVENT_HOVER_OUT = 2002,
    PD_EVENT_KEY_DOWN = 2003,
    PD_EVENT_KEY_UP = 2004,
    PD_EVENT_FILES_DROP = 2005,
    PD_EVENT_DRAG_ENTER = 2006,
    PD_EVENT_DRAG_LEAVE = 2007,
    PD_EVENT_TERMINAL_RESIZE = 2008,
    PD_EVENT_TERMINAL_TITLE = 2009,
    PD_EVENT_TERMINAL_EXIT = 2010,
    PD_EVENT_TERMINAL_BELL = 2011
};

/* ---- context.rs `OutEvent` ------------------------------------------------ */

typedef struct pd_out_event {
    pd_node_id node;
    uint16_t kind;
    uint8_t *payload; /* owned (malloc), may be NULL when `length` is 0 */
    size_t length;
} pd_out_event;

typedef struct pd_out_events {
    pd_out_event *items;
    size_t len, cap;
} pd_out_events;

void pd_out_events_clear(pd_out_events *events);
void pd_out_events_free(pd_out_events *events);

/* ---- context.rs `HostCommand` -------------------------------------------- */

typedef enum pd_host_command_kind {
    PD_HOST_FOCUS = 0,         /* has_node, node */
    PD_HOST_SCROLL_TO,
    PD_HOST_INPUT_CONFIG,      /* node, config */
    PD_HOST_INPUT_TEXT,        /* node, text, has_range, start, end */
    PD_HOST_INPUT_SELECTION,   /* node, start, end */
    PD_HOST_BEGIN_WINDOW_DRAG,
    PD_HOST_LOAD_IMAGE,
    PD_HOST_RELEASE_IMAGE,
    PD_HOST_SET_IMAGE,
    PD_HOST_SET_DRAWING,
    PD_HOST_SET_TEXT_SELECTION, /* node, has_range, start, end */
    PD_HOST_BEGIN_TEXT_DRAG,
    PD_HOST_SET_MEDIA,
    PD_HOST_OPEN_WINDOW,
    PD_HOST_SET_WINDOW_ROOT,
    PD_HOST_CLOSE_WINDOW,
    PD_HOST_SET_WEB_VIEW
} pd_host_command_kind;

typedef struct pd_host_command {
    pd_host_command_kind kind;
    bool has_node; /* Focus(None) is false; every other variant here has a node */
    pd_node_id node;
    pd_input_config config; /* INPUT_CONFIG (owned) */
    pd_string text;         /* INPUT_TEXT (owned) */
    bool has_range;         /* `selection` / `range` is Some */
    uint32_t start, end;
} pd_host_command;

typedef struct pd_host_commands {
    pd_host_command *items;
    size_t len, cap;
} pd_host_commands;

void pd_host_command_free(pd_host_command *command);
void pd_host_commands_clear(pd_host_commands *commands);
void pd_host_commands_free(pd_host_commands *commands);

/* ---- animator.rs `Timer` / `Timers` ----------------------------------------- */

typedef enum pd_timer_kind {
    PD_TIMER_DRAG_SCROLL = 0,
    PD_TIMER_LONG_PRESS,
    PD_TIMER_DEFERRED_PRESS,
    PD_TIMER_PRESS_IN,
    PD_TIMER_INPUT_DEBOUNCE,
    PD_TIMER_LIST_WINDOW,
    PD_TIMER_SCROLL_REST,
    PD_TIMER_REFRESH_FALLBACK,
    PD_TIMER_MEDIA_PROGRESS,
    PD_TIMER_MEDIA_RELEASE,
    PD_TIMER_WEB_VIEW_TIMEOUT,
    PD_TIMER_ERROR_RECOVERY,
    PD_TIMER_TOAST_DISMISS,
    PD_TIMER_GESTURE_HOLD,
    PD_TIMER_GESTURE_IDLE,
    PD_TIMER_MARQUEE,
    PD_TIMER_SCRIPT,
    PD_TIMER_TERMINAL_FRAME,
    PD_TIMER_TERMINAL_RESIZE
} pd_timer_kind;

typedef struct pd_timer {
    pd_timer_kind kind;
    pd_node_id node; /* 0 for timers without a node */
} pd_timer;

static inline pd_timer pd_timer_make(pd_timer_kind kind, pd_node_id node) {
    pd_timer t = {kind, node};
    return t;
}

typedef struct pd_timer_entry {
    uint64_t at_ms;
    pd_timer timer;
} pd_timer_entry;

typedef struct pd_timers {
    pd_timer_entry *pending;
    size_t len, cap;
} pd_timers;

void pd_timers_free(pd_timers *timers);
/* Arms `timer` (replacing an earlier deadline of the same timer). */
void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms);
bool pd_timers_cancel(pd_timers *timers, pd_timer timer);
bool pd_timers_is_pending(const pd_timers *timers, pd_timer timer);
/* Timers due at `now_ms`, earliest first (stable). Caller frees. */
pd_timer *pd_timers_take_due(pd_timers *timers, uint64_t now_ms, size_t *count);
bool pd_timers_next_deadline(const pd_timers *timers, uint64_t *out);

/* ---- context.rs `Ctx` ----------------------------------------------------- */

typedef struct pd_ctx {
    pd_scene *scene;
    void *animator; /* animator.rs `Animator` (stage 5d); unused by stage 5e */
    pd_timers *timers;
    pd_out_events *events;
    pd_host_commands *commands;
    uint64_t now_ms; /* monotonic milliseconds */
    pd_size viewport;
    bool reduced_motion;
} pd_ctx;

/* Takes `payload` (malloc'd or NULL). */
void pd_ctx_emit(pd_ctx *ctx, pd_node_id node, uint16_t kind, uint8_t *payload, size_t length);
/* Emits only when the node carries the handler marker property; frees the
 * payload otherwise. */
bool pd_ctx_emit_if(pd_ctx *ctx, pd_node_id node, uint16_t marker, uint16_t kind, uint8_t *payload,
                    size_t length);
/* Takes ownership of the command's owned fields. */
void pd_ctx_push_command(pd_ctx *ctx, pd_host_command command);

/* ---- chrome.rs `Measure` ------------------------------------------------- */

typedef struct pd_measure {
    pd_text_metrics (*measure)(void *context, const pd_text_block *block, float max_width);
    void *context;
} pd_measure;

#ifdef __cplusplus
}
#endif

#endif

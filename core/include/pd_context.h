/* What the core's controllers work with (context.rs): the scene, the
 * animation clock, the timers and the queues of events for PHP and of
 * commands for the backend. Controllers never touch a backend; everything
 * they do becomes scene state or a host command that the next flush
 * applies. Also the runtime's timers (animator.rs `Timer`, `Timers`). */
#ifndef PD_CONTEXT_H
#define PD_CONTEXT_H

#include "pam_desktop_backend.h"
#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

struct pd_scene;
struct pd_animator;

/* ---- event kinds of the wire protocol (`Pam\Desktop\EventKind`) ------------------ */

enum {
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
    PD_EVENT_ANIMATION_COMPLETE = 60,
    PD_EVENT_MEDIA_CACHE_HIT = 61,
    PD_EVENT_MEDIA_CACHE_MISS = 62,
    PD_EVENT_MEDIA_CACHE_PROGRESS = 63,
    PD_EVENT_MEDIA_CACHE_READY = 64,
    PD_EVENT_ACCESSIBILITY_ACTION = 65,
    PD_EVENT_SPAN_PRESS = 66,
    PD_EVENT_LAYOUT = 67,
    PD_EVENT_MEDIA_BUFFERING = 68,
    PD_EVENT_MEDIA_LOAD_START = 69,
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
    /* Desktop table. */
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

/* ---- timers (animator.rs) --------------------------------------------------------- */

typedef enum pd_timer_kind {
    PD_TIMER_DRAG_SCROLL = 0,
    PD_TIMER_LONG_PRESS,      /* node */
    PD_TIMER_DEFERRED_PRESS,  /* node */
    PD_TIMER_PRESS_IN,        /* node */
    PD_TIMER_INPUT_DEBOUNCE,  /* node */
    PD_TIMER_LIST_WINDOW,     /* node */
    PD_TIMER_SCROLL_REST,     /* node */
    PD_TIMER_REFRESH_FALLBACK, /* node */
    PD_TIMER_MEDIA_PROGRESS,  /* node */
    PD_TIMER_MEDIA_RELEASE,   /* node */
    PD_TIMER_WEB_VIEW_TIMEOUT, /* node */
    PD_TIMER_ERROR_RECOVERY,
    PD_TIMER_TOAST_DISMISS,
    PD_TIMER_GESTURE_HOLD,
    PD_TIMER_GESTURE_IDLE,
    PD_TIMER_MARQUEE,         /* node */
    PD_TIMER_SCRIPT,
    PD_TIMER_TERMINAL_FRAME,  /* node */
    PD_TIMER_TERMINAL_RESIZE  /* node */
} pd_timer_kind;

typedef struct pd_timer {
    pd_timer_kind kind;
    uint64_t node; /* 0 for the timers without one */
} pd_timer;

static inline pd_timer pd_timer_make(pd_timer_kind kind, uint64_t node) {
    pd_timer timer = {kind, node};
    return timer;
}
static inline bool pd_timer_eq(pd_timer a, pd_timer b) { return a.kind == b.kind && a.node == b.node; }

typedef struct pd_timers {
    uint64_t *at;
    pd_timer *timers;
    size_t len, cap;
} pd_timers;

void pd_timers_free(pd_timers *timers);
/* Arms `timer` (replacing an earlier deadline of the same timer). */
void pd_timers_schedule(pd_timers *timers, pd_timer timer, uint64_t at_ms);
bool pd_timers_cancel(pd_timers *timers, pd_timer timer);
bool pd_timers_is_pending(const pd_timers *timers, pd_timer timer);
/* Timers due at `now_ms`, earliest first (stable). malloc'd, caller frees. */
pd_timer *pd_timers_take_due(pd_timers *timers, uint64_t now_ms, size_t *count);
/* The earliest deadline still pending. */
bool pd_timers_next_deadline(const pd_timers *timers, uint64_t *out);

/* ---- events for PHP ------------------------------------------------------------------- */

typedef struct pd_out_event {
    uint64_t node;
    uint16_t kind;
    uint8_t *payload; /* owned */
    size_t payload_len;
} pd_out_event;

typedef struct pd_out_events {
    pd_out_event *items;
    size_t len, cap;
} pd_out_events;

/* Copies `payload`. */
void pd_out_events_push(pd_out_events *events, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len);
void pd_out_events_clear(pd_out_events *events);
void pd_out_events_free(pd_out_events *events);

/* ---- host commands (context.rs `HostCommand`) ------------------------------------------ */

typedef enum pd_host_command_kind {
    PD_COMMAND_FOCUS = 0,          /* has_id, id */
    PD_COMMAND_SCROLL_TO,          /* id, point, flag = animated */
    PD_COMMAND_INPUT_CONFIG,       /* id, payload */
    PD_COMMAND_INPUT_TEXT,         /* id, text, has_range, start, end */
    PD_COMMAND_INPUT_SELECTION,    /* id, start, end */
    PD_COMMAND_BEGIN_WINDOW_DRAG,
    PD_COMMAND_LOAD_IMAGE,         /* payload */
    PD_COMMAND_RELEASE_IMAGE,      /* id = key */
    PD_COMMAND_SET_IMAGE,          /* id, payload */
    PD_COMMAND_SET_DRAWING,        /* id, payload */
    PD_COMMAND_SET_TEXT_SELECTION, /* id, has_range, start, end */
    PD_COMMAND_BEGIN_TEXT_DRAG,    /* window, id = source, text */
    PD_COMMAND_SET_MEDIA,          /* id, payload */
    PD_COMMAND_OPEN_WINDOW,        /* window, payload */
    PD_COMMAND_SET_WINDOW_ROOT,    /* window, has_id, id */
    PD_COMMAND_CLOSE_WINDOW,       /* window */
    PD_COMMAND_SET_WEB_VIEW        /* id, payload */
} pd_host_command_kind;

typedef struct pd_host_command pd_host_command;

/* The commands whose payload is a core value of a later stage (input
 * configs, images, drawings, media, windows, web views) carry it opaque,
 * with the function that hands it to the backend and the one that frees it. */
struct pd_host_command {
    pd_host_command_kind kind;
    bool has_id;
    uint64_t id;
    pam_desktop_window_id window;
    pam_desktop_point point;
    bool flag;
    bool has_range;
    uint32_t start, end;
    char *text; /* owned */
    size_t text_len;
    void *payload;
    void (*apply)(pam_desktop_backend *backend, const pd_host_command *command);
    void (*free_payload)(void *payload);
};

typedef struct pd_host_commands {
    pd_host_command *items;
    size_t len, cap;
} pd_host_commands;

void pd_host_commands_push(pd_host_commands *commands, const pd_host_command *command);
void pd_host_command_free(pd_host_command *command);
void pd_host_commands_clear(pd_host_commands *commands);
void pd_host_commands_free(pd_host_commands *commands);
/* Hands one command to the backend (the runtime's flush). */
void pd_host_command_apply(pam_desktop_backend *backend, const pd_host_command *command);

/* ---- the context ---------------------------------------------------------------------- */

typedef struct pd_ctx {
    struct pd_scene *scene;
    struct pd_animator *animator;
    pd_timers *timers;
    pd_out_events *events;
    pd_host_commands *commands;
    uint64_t now_ms; /* monotonic */
    pam_desktop_size viewport; /* the window's content area */
    bool reduced_motion;
} pd_ctx;

void pd_ctx_emit(pd_ctx *ctx, uint64_t node, uint16_t kind, const uint8_t *payload, size_t len);
/* Emits only when the node carries the handler marker property. */
bool pd_ctx_emit_if(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, const uint8_t *payload, size_t len);
/* The same, taking a malloc'd `payload` (or NULL when `len` is 0): stored as
 * is, or freed when the node does not handle the event. */
void pd_ctx_emit_owned(pd_ctx *ctx, uint64_t node, uint16_t kind, uint8_t *payload, size_t len);
bool pd_ctx_emit_if_owned(pd_ctx *ctx, uint64_t node, uint16_t marker, uint16_t kind, uint8_t *payload, size_t len);
/* Queues `command`, taking its owned fields. */
void pd_ctx_push_command(pd_ctx *ctx, const pd_host_command *command);

/* What a controller measures text with (the backend's `measure_text`). */
struct pd_text_block;
struct pd_text_metrics;
typedef struct pd_measure {
    void (*measure)(void *context, const struct pd_text_block *block, float max_width,
                    struct pd_text_metrics *out);
    void *context;
} pd_measure;

#ifdef __cplusplus
}
#endif

#endif

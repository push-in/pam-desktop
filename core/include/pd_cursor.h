/* Pointer cursors (shell.rs `Cursor`). */
#ifndef PD_CURSOR_H
#define PD_CURSOR_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pd_cursor {
    PD_CURSOR_DEFAULT = 0,
    PD_CURSOR_POINTER,
    PD_CURSOR_TEXT,
    PD_CURSOR_GRAB,
    PD_CURSOR_GRABBING,
    PD_CURSOR_NOT_ALLOWED,
    PD_CURSOR_CROSSHAIR,
    PD_CURSOR_WAIT,
    PD_CURSOR_MOVE,
    PD_CURSOR_RESIZE_HORIZONTAL,
    PD_CURSOR_RESIZE_VERTICAL
} pd_cursor;

/* CSS `cursor` keywords. */
pd_cursor pd_cursor_parse(pd_str name);

#ifdef __cplusplus
}
#endif

#endif

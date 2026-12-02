/* Pointer cursors (shell.rs `Cursor::parse`). */
#include "pd_cursor.h"

pd_cursor pd_cursor_parse(pd_str name) {
    if (pd_str_eq_c(name, "pointer")) {
        return PD_CURSOR_POINTER;
    }
    if (pd_str_eq_c(name, "text")) {
        return PD_CURSOR_TEXT;
    }
    if (pd_str_eq_c(name, "grab")) {
        return PD_CURSOR_GRAB;
    }
    if (pd_str_eq_c(name, "grabbing")) {
        return PD_CURSOR_GRABBING;
    }
    if (pd_str_eq_c(name, "not-allowed")) {
        return PD_CURSOR_NOT_ALLOWED;
    }
    if (pd_str_eq_c(name, "crosshair")) {
        return PD_CURSOR_CROSSHAIR;
    }
    if (pd_str_eq_c(name, "wait") || pd_str_eq_c(name, "progress")) {
        return PD_CURSOR_WAIT;
    }
    if (pd_str_eq_c(name, "move")) {
        return PD_CURSOR_MOVE;
    }
    if (pd_str_eq_c(name, "ew-resize") || pd_str_eq_c(name, "col-resize")) {
        return PD_CURSOR_RESIZE_HORIZONTAL;
    }
    if (pd_str_eq_c(name, "ns-resize") || pd_str_eq_c(name, "row-resize")) {
        return PD_CURSOR_RESIZE_VERTICAL;
    }
    return PD_CURSOR_DEFAULT;
}

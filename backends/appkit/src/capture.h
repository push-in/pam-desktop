/* capture.rs: screenshots of the main window (PAM_DESKTOP_CAPTURE). */
#ifndef PAB_CAPTURE_H
#define PAB_CAPTURE_H
#import "appkit.h"

NS_ASSUME_NONNULL_BEGIN
/* Schedules the capture asked for by the environment, if any. */
void capture_schedule(void);
/* The window's content as drawn, at its backing scale. */
NSBitmapImageRep *_Nullable capture_drawn(NSWindow *window, NSView *content);
/* PNG of the window's content; false when it could not be drawn. The pixel
   size goes to `width` and `height` (NULL: not wanted). */
bool capture_write_png(NSWindow *window, const char *path, uint32_t *_Nullable width, uint32_t *_Nullable height);

/* One step of PAM_DESKTOP_CAPTURE_INPUT (tests). */
typedef struct pab_input_step {
    enum { PAB_STEP_CLICK, PAB_STEP_SLEEP, PAB_STEP_MOVE, PAB_STEP_SCROLL } kind;
    double x, y, value;
} pab_input_step;
/* Parses `click:x,y;sleep:s;move:x,y;scroll:x,y,dy`; returns how many steps
   (malloc'ed in `*steps`, unknown steps skipped). */
size_t capture_parse_input(const char *script, pab_input_step *_Nullable *_Nonnull steps);
/* Plays the steps on `window`, then runs `done`. */
void capture_play_input(NSWindow *window, const pab_input_step *steps, size_t count, void (^done)(void));
NS_ASSUME_NONNULL_END
#endif

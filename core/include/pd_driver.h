/* The test driver (`PAM_DESKTOP_SCRIPT=steps.json`, driver.rs): runs a
 * script of user actions and checks against the live window, then quits
 * with the result. Actions are fed to the core as the backend would report
 * them, so it works on every backend.
 *
 * A step is one JSON object: `{"wait": sel}`, `{"click": sel}`,
 * `{"doubleClick": sel}`, `{"hover": sel}`, `{"type": text[, "into": sel]}`,
 * `{"submit": sel}`, `{"key": "Ctrl+P"}`, `{"expect": sel}`,
 * `{"expectNot": sel}`, `{"sleep": ms}`, each with an optional `timeout`
 * (10 s). A selector is `#testId`, `@accessibility label`, or shown text. */
#ifndef PD_DRIVER_H
#define PD_DRIVER_H

#include "pd_base.h"
#include "pd_geometry.h"

#ifdef __cplusplus
extern "C" {
#endif

struct pd_scene;

typedef struct pd_driver pd_driver;

typedef enum pd_driver_action_kind {
    PD_DRIVE_WAIT = 0,
    PD_DRIVE_CLICK,  /* node, point, count */
    PD_DRIVE_HOVER,  /* point */
    PD_DRIVE_TYPE,   /* has_node/node, text */
    PD_DRIVE_SUBMIT, /* node */
    PD_DRIVE_KEY,    /* text */
    PD_DRIVE_NEXT,
    PD_DRIVE_DONE,
    PD_DRIVE_FAIL, /* text = reason */
    PD_DRIVE_SCROLL /* point, delta: a wheel there, the step stays */
} pd_driver_action_kind;

typedef struct pd_driver_action {
    pd_driver_action_kind kind;
    bool has_node;
    uint64_t node;
    pd_point point;
    pd_point delta;
    uint8_t count;
    char *text; /* owned */
} pd_driver_action;

void pd_driver_action_free(pd_driver_action *action);

/* NULL with a message in `error` (malloc'd) on failure. */
pd_driver *pd_driver_load(const char *path, char **error);
pd_driver *pd_driver_parse(pd_str json, char **error);
void pd_driver_free(pd_driver *driver);
size_t pd_driver_steps(const pd_driver *driver);
pd_driver_action pd_driver_poll(pd_driver *driver, const struct pd_scene *scene, uint64_t now);
/* The node and centre of the smallest visible match of `selector`. */
bool pd_driver_find(const struct pd_scene *scene, pd_str selector, uint64_t *id, pd_point *point);

/* Process-wide result of the scripts that ran. */
void pd_driver_fail(void);
bool pd_driver_failed(void);

#ifdef __cplusplus
}
#endif

#endif

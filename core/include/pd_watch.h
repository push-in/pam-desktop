/* Development file watcher (watch.rs): restarts the PHP worker when the
 * application's sources change. It polls modification times rather than
 * using platform notification APIs: the same code runs on every system, a
 * project has a few hundred source files, and the thread only exists in
 * development. */
#ifndef PD_WATCH_H
#define PD_WATCH_H

#include "pd_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A hash of every watched file's name, size and modification time under
 * `roots` (`fingerprint`): .php .pam .json .css .svg .png .jpg .ttf files,
 * skipping hidden directories and vendor, node_modules, dist, target, build,
 * storage, cache and tmp, at most 12 levels deep. */
uint64_t pd_watch_fingerprint(char *const *roots, size_t count);

/* Posts PD_INBOUND_RELOAD to `inbox` whenever the sources under `roots`
 * change (`watch`). The thread copies the roots, holds a reference to the
 * inbox and ends with the process. */
void pd_watch_start(char *const *roots, size_t count, pd_inbox *inbox);

#ifdef __cplusplus
}
#endif

#endif

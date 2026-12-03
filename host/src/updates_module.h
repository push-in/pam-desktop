/* `updates`: signed updates of the application, as PHP sees them (port of
 * modules/updates.rs). */
#ifndef PAM_HOST_UPDATES_MODULE_H
#define PAM_HOST_UPDATES_MODULE_H

#include "module_assumed.h"
#include "updater.h"

typedef void (*pam_exit_fn)(void);

/* Takes ownership of `config` and `installed`. `exit` ends the host once an
 * installation began (pam_exit_for_update in the host). */
pam_module *pam_updates_module_new(const char *application_id, const char *version, pam_update_config *config,
                                   pam_installed *installed, pam_http_client *client, bool development,
                                   pam_exit_fn exit);
void pam_exit_for_update(void);
/* For tests: the snapshot as the module sends it. */
void pam_updates_wire(const pam_snapshot *snapshot, int policy, pam_wiremap *map);

#endif

/* The host modules as the C render core takes them: `pam_module` (the
 * host's reply with send/drop function pointers) behind the core's
 * `pd_host_module` (a `pd_reply` value per request). See core_assumed.h. */
#ifndef PAM_HOST_CORE_ADAPTER_H
#define PAM_HOST_CORE_ADAPTER_H

#include <stddef.h>

#include "backend_assumed.h"
#include "core_assumed.h"
#include "module_assumed.h"

/* Takes `module`; freeing the result destroys it. NULL stays NULL. */
pd_host_module *pam_core_module(pam_module *module);

/* Moves `modules` (pam_host_modules) into the two parallel arrays of the
 * core's runtime config (`module_names`, `modules`; malloc'd, names owned)
 * and frees the array itself. */
void pam_core_modules(pam_named_module *modules, size_t count, char ***names, pd_host_module ***core_modules);

#endif

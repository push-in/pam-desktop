/* `sqlite`: the application's local databases (port of
 * crates/pam-desktop-host/src/modules/sqlite.rs over the SQLite 3.51.1
 * amalgamation, driven the way rusqlite 0.38 drives it). */
#ifndef PAM_HOST_SQLITE_MODULE_H
#define PAM_HOST_SQLITE_MODULE_H

#include "module_assumed.h"

#define PAM_DATABASES_DIRECTORY "pam-databases"

pam_module *pam_sqlite_new(const char *data_directory);

#endif

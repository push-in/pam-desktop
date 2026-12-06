/*
 * `pam_desktop_font_families` (include/backend_assumed.h) over the shared
 * C engine's font_family.rs port, for the pam-desktop executable: there the
 * real core provides every other helper of core_shim.c, which is left out
 * (see libpam_desktop_appkit_app.a in the Makefile). The two kind enums have
 * the same values.
 */
#include "../include/backend_assumed.h"

#include <string.h>

#include "pam_desktop_engine.h"

void pam_desktop_font_families(const char *list,
                               void (*each)(void *data, pam_desktop_family_kind kind,
                                            const char *name, size_t len),
                               void *data)
{
    PamDesktopFontFamily family;
    size_t cursor = 0;
    while (pam_desktop_font_family_next((const uint8_t *)list, strlen(list), &cursor, &family))
        each(data, (pam_desktop_family_kind)family.kind, (const char *)family.name, family.name_length);
}

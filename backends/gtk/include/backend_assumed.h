/*
 * backend_assumed.h: core helpers the GTK backend calls that are not part of
 * pam_desktop_backend.h (docs/backend-abi.md, "Helpers that backends call on
 * core values").
 *
 * Real implementations, used read-only from the other stages' worktrees
 * (Makefile CORE5F/CORE5H/ENGINE_DIR):
 * - stage 5f pd_backend_helpers.h: color, style, backdrop, inline boxes,
 *   spacers, web view navigation and bridge script;
 * - stage 5h pd_i18n.h: i18n (`pam_desktop_i18n_text`, `_menu_label`);
 * - stage 1 pam_desktop_engine.h (desktop profile): font_family.rs
 *   `pam_desktop_font_family_next`, linked from the engine library.
 *
 * Still assumed here, implemented by shim/core_shim.c from the Rust
 * original until its stage lands:
 * - system.rs `locale_tag` (stage 5h module_system.c, which needs the
 *   whole module set): `pd_locale_tag`, what i18n falls back to.
 */
#ifndef PAM_DESKTOP_BACKEND_ASSUMED_H
/* Before the guard macro: pd_i18n.h declares the i18n names only when this
   header has not (the declarations it once assumed). */
#include "pd_backend_helpers.h"
#include "pd_i18n.h"

#define PAM_DESKTOP_BACKEND_ASSUMED_H

#include "pam_desktop_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- system.rs locale_tag (stage 5h) ------------------------------------ */

/* The process locale as a BCP 47 tag (`pt-BR`), `en-US` when unknown;
 * malloc'ed (free()). */
char *pd_locale_tag(void);

#ifdef __cplusplus
}
#endif

#endif

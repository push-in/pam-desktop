/* ASSUMED interface of the shared C engine (stage 1, desktop profile).
 *
 * The render core reads the engine's mutation batches and property values
 * through the types of pam-native's `pam_native_protocol.h` (`pam_value`,
 * `pam_node`, `pam_property`, `pam_mutation`), which the desktop profile
 * keeps (section 6 of docs/rustless-plan.md). Only the header is used; the
 * core does not call into protocol.c. Property keys and node kinds come from
 * the core's own `pd_keys.h` (generated from pam-desktop-wire), because the
 * desktop table (2001..=2052) and pam-native's extension keys 1012..=1041
 * share names (`OnKeyDown`, `CaptureKeys`).
 *
 * To reconcile at merge time: the include name of the protocol header and the
 * engine constants below. */
#ifndef PAM_DESKTOP_ENGINE_ASSUMED_H
#define PAM_DESKTOP_ENGINE_ASSUMED_H

#include "pam_native_protocol.h"
#include "pd_keys.h"

/* `pam_desktop_engine::SCROLLBAR_GUTTER_THIN` (layout.rs): the thin
 * scrollbar Chromium reserves, 11 on macOS (small NSScroller), 10 elsewhere. */
#if defined(__APPLE__)
#define PD_SCROLLBAR_GUTTER_THIN 11.0f
#else
#define PD_SCROLLBAR_GUTTER_THIN 10.0f
#endif

#endif

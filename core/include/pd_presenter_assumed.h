/* ASSUMED: `i18n::text(Text::Search)` and `i18n::set_locale` (i18n.rs, stage
 * 5h), as the presenters (stage 5c) use them. Implementation in
 * core/src/presenter_assumed.c. To reconcile with 5h's pd_i18n. */
#ifndef PD_PRESENTER_ASSUMED_H
#define PD_PRESENTER_ASSUMED_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Follows `tag` (BCP 47 or POSIX); empty goes back to the process locale. */
void pd_i18n_set_locale(pd_str tag);
/* `i18n::text(Text::Search)` in the chosen language. */
pd_str pd_i18n_search_text(void);

#ifdef __cplusplus
}
#endif

#endif

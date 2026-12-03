/* Rust variant names of the wire enums (`{:?}` of NodeKind and PropKey). */
#ifndef PD_NAMES_H
#define PD_NAMES_H

#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NULL for a value outside the enum. */
const char *pd_node_kind_name(uint8_t kind);
const char *pd_prop_key_name(uint16_t key);

#ifdef __cplusplus
}
#endif

#endif

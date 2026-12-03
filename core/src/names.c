/* Rust variant names of the wire enums. */
#include "pd_names.h"

#include "pd_keys.h"

const char *pd_node_kind_name(uint8_t kind) {
    switch (kind) {
#define PD_NAME_CASE(name, value) \
    case value: return #name;
        PD_KIND_NAMES(PD_NAME_CASE)
#undef PD_NAME_CASE
    default: return NULL;
    }
}

const char *pd_prop_key_name(uint16_t key) {
    switch (key) {
#define PD_NAME_CASE(name, value) \
    case value: return #name;
        PD_KEY_NAMES(PD_NAME_CASE)
#undef PD_NAME_CASE
    default: return NULL;
    }
}

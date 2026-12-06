/* serde derive over serde_json, for the documents the host reads into
 * structs (update feeds, bundle manifests, update transactions).
 *
 * A struct is described by its fields; pjs_check walks a parsed document
 * the way `serde_json::from_slice::<T>` consumes it and reports the first
 * error in the same words and at the same position: serde_json syntax
 * errors, `missing field`, `unknown field … expected one of …`,
 * `duplicate field`, `invalid type: …, expected …`, `invalid value: …`,
 * `invalid length …` and custom errors of integer enumerations. */
#ifndef PAM_HOST_JSON_STRUCT_H
#define PAM_HOST_JSON_STRUCT_H

#include "json.h"

typedef enum pjs_type {
    PJS_STRING,
    PJS_U8,
    PJS_U16,
    PJS_U64,
    PJS_STRUCT,
    PJS_VEC_STRUCT,
    /* A u8 restricted to `enum_values`; others fail with
     * "unknown <enum_name> <value>". */
    PJS_ENUM_U8,
} pjs_type;

typedef struct pjs_struct pjs_struct;

typedef struct pjs_field {
    const char *name;
    pjs_type type;
    /* `Option<T>`: null and absence are None. */
    bool optional;
    /* `#[serde(default)]`: may be absent. */
    bool has_default;
    const pjs_struct *nested;
    const char *enum_name;
    const uint8_t *enum_values;
    size_t enum_count;
} pjs_field;

struct pjs_struct {
    const char *name; /* "Release": serde expects "struct Release" */
    const pjs_field *fields;
    size_t count;
    bool deny_unknown_fields;
};

/* NULL when `document` deserializes into `shape`; otherwise serde_json's
 * message ("… at line L column C"). */
char *pjs_check(const pj_document *document, const pjs_struct *shape);

/* `serde_json::from_slice::<T>`: parses `text` the way the typed
 * deserializer reads it (what it skips is skipped like ignore_value: any
 * depth, no UTF-8 or number-range checks) and then pjs_check. The document
 * is set either way; skipped values are placeholders. */
char *pjs_parse(const uint8_t *text, size_t length, const pjs_struct *shape, pj_document *document);

#endif

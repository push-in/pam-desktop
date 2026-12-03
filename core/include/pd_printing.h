/* printing.rs: bounded text documents in typographic points, rendered by the
 * native print systems. */
#ifndef PD_PRINTING_H
#define PD_PRINTING_H

#include "pam_desktop_backend.h"
#include "pd_base.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `Document::decode`. On failure `*error` is the Rust message (malloc'd).
 * A JSON syntax error reads "Invalid print document: " plus a fixed text
 * instead of serde_json's line and column. */
bool pd_print_document_decode(pd_str text, pam_desktop_print_document *out, char **error);
void pd_print_document_free(pam_desktop_print_document *document);

#ifdef __cplusplus
}
#endif

#endif

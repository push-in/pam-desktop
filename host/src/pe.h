/* PAM Desktop host: the DLLs a Windows executable or library imports, read
 * from its PE import and delay-load tables (port of pe.rs). Portable: it
 * only reads files. */
#ifndef PAM_HOST_PE_H
#define PAM_HOST_PE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A sorted set of names (byte order, each once), NULL-terminated. */
typedef struct pam_names {
    char **items;
    size_t count;
} pam_names;

void pam_names_free(pam_names *names);
bool pam_names_contains(const pam_names *names, const char *name);

/* The names of the DLLs `image` imports, lower-cased; false when it is not
 * a PE image this can read. */
bool pam_pe_imports(const uint8_t *image, size_t length, pam_names *names);
/* The DLLs of `directory` that `roots` load, directly or through one
 * another (paths, in the order of their lower-cased names); false when one
 * of the roots cannot be read as a PE image. */
bool pam_pe_needed_libraries(const char *directory, const char *const *roots, size_t count, pam_names *paths);
/* The Visual C++ runtime DLLs the images load that are not beside them. */
void pam_pe_missing_vc_runtime(const char *directory, const char *const *roots, size_t count, pam_names *missing);
/* Whether one of the images loads `name` and it is not beside them. */
bool pam_pe_misses(const char *directory, const char *const *roots, size_t count, const char *name);
/* vcruntime140*.dll, msvcp140*.dll, concrt140*.dll (any case). */
bool pam_pe_is_vc_runtime(const char *name);

#endif

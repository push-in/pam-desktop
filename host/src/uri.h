/* PAM Desktop host: URIs as the `http` crate (1.x) parses and prints them,
 * and redirect locations joined as ureq-proto joins them, so the HTTP
 * client accepts, rejects and names a URL as the Rust host did. */
#ifndef PAM_HOST_URI_H
#define PAM_HOST_URI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct pam_uri {
    char *scheme;         /* NULL: none; "http"/"https" lower-cased, any other as written */
    char *authority;      /* NULL: none */
    char *path_and_query; /* "" when absent, fragment removed */
} pam_uri;

/* http::Uri::try_from: NULL and *uri filled, or the InvalidUri description
 * ("invalid uri character", "invalid authority", ...). */
const char *pam_uri_parse(const char *text, size_t length, pam_uri *uri);
/* Display for Uri. */
char *pam_uri_string(const pam_uri *uri);
/* Authority::host (userinfo dropped, brackets kept) and port_u16 (-1: none
 * or not a number). */
char *pam_uri_host(const pam_uri *uri);
int pam_uri_port(const pam_uri *uri);
/* Uri::path: "/" when empty, "" for an authority alone. */
char *pam_uri_path(const pam_uri *uri);
void pam_uri_free(pam_uri *uri);

/* ureq-proto's join of a Location onto the request URI: true and *next, or
 * false (the location is malformed). */
bool pam_uri_join(const pam_uri *base, const char *location, pam_uri *next);

#endif

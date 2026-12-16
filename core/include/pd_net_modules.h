/* The modules that move files and talk to the network (modules/files.rs,
 * modules/http.rs, modules/image.rs): the private file sandbox with its
 * downloads, the application's HTTP requests and transfers, and the image
 * cache with `prefetch`.
 *
 * The HTTP client is stage 7's `pam_http_client` (pam_http.h). Rust shares
 * an `Arc<dyn HttpClient>` whose response bodies are `Box<dyn Read>`; here a
 * `pd_http` carries the client and the two body functions, so the core does
 * not link against the host and tests can serve bodies of their own. The
 * host fills it with `pam_http_body_read` and `pam_http_response_free`. The
 * client must outlive the modules and every job they started (the host keeps
 * one for the whole process). POSIX file system calls; Windows paths go
 * through the same functions with `/` separators. */
#ifndef PD_NET_MODULES_H
#define PD_NET_MODULES_H

#include <stdatomic.h>

#include "pam_http.h"
#include "pd_base.h"
#include "pd_module_support.h"
#include "pd_runtime.h"
#include "pd_wiremap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `HttpRequest::get`: GET, no headers or body, 10 s to connect, 30 s per
 * read, no total deadline, redirects returned to the caller. */
pam_http_request pd_http_get(const char *url);
/* `HttpResponse::header`: first value of a lower-case name, NULL if absent. */
const char *pd_http_response_header(const pam_http_response *response, const char *name);

/* ---- URLs (http.rs) ------------------------------------------------------------- */

typedef struct pd_url {
    char *scheme; /* lower-case */
    char *host;   /* lower-case; an IPv6 address has no brackets */
    bool has_port;
    uint16_t port;
    bool credentials; /* the authority carries user[:password]@ */
    bool ipv6;
} pd_url;

/* `parse_url`: false for anything the strict parser refuses. */
bool pd_parse_url(pd_str url, pd_url *out);
void pd_url_free(pd_url *url);
bool pd_url_is_loopback(const pd_url *url);
/* `Url::origin` (malloc'd). */
char *pd_url_origin(const pd_url *url);

/* ---- files.rs ----------------------------------------------------------------------- */

#define PD_SANDBOX_DIRECTORY "pam-files"
#define PD_IMPORTS_DIRECTORY "imports"
#define PD_MISSING_FILE "File does not exist"
/* The most file content that `read`, `write` and `save` move across the
 * bridge. The bytes travel as base64 inside one wire map, so the limit is
 * what fits next to the longest path, not one mebibyte (module_files.c
 * checks the arithmetic). Files::MAX_CONTENT_BYTES on the PHP side and
 * docs/modules.md state the same number. */
#define PD_FILES_MAX_CONTENT_BYTES ((size_t)768000)
#define PD_FILES_CONTENT_LIMIT "File contents exceed the bridge limit of 768000 bytes"

/* `mime_for_name` / `mime_for_path` (static strings). */
const char *pd_mime_for_name(pd_str name);
const char *pd_mime_for_path(const char *path);
/* `extensions_for_mime`: static strings in table order; *count may be 0. */
const char **pd_extensions_for_mime(pd_str pattern, size_t *count);
/* `sandbox_root` (malloc'd). */
char *pd_sandbox_root(const char *data_directory);
/* `resolve`: the absolute path (malloc'd) or NULL with the message in
 * `*error` (static text). */
char *pd_files_resolve(const char *root, pd_str path, const char **error);
/* `resolve_uri`: NULL when refused. */
char *pd_files_resolve_uri(const char *root, pd_str uri);

typedef struct pd_file_reference {
    char *path; /* sandbox-relative, '/'-separated */
    char *name;
    char *mime_type;
    uint64_t size;
} pd_file_reference;

void pd_file_reference_free(pd_file_reference *reference);
/* `FileReference::to_map`. */
pd_wiremap pd_file_reference_map(const pd_file_reference *reference);
/* `items_map`. */
pd_wiremap pd_items_map(const pd_file_reference *items, size_t count);

typedef enum pd_pick_kind { PD_PICK_IMAGE, PD_PICK_VIDEO, PD_PICK_AUDIO, PD_PICK_ANY, PD_PICK_MEDIA } pd_pick_kind;

typedef struct pd_pick_request {
    pd_pick_kind kind;
    char *mime_type; /* NULL: none */
    uint64_t maximum_bytes;
    size_t limit;
} pd_pick_request;

/* `pick_request`: false with the message in `*error` (static). */
bool pd_pick_request_parse(const pd_wiremap *request, pd_pick_request *out, const char **error);
void pd_pick_request_free(pd_pick_request *request);
/* `PickRequest::extensions` (malloc'd array of static strings). */
const char **pd_pick_request_extensions(const pd_pick_request *request, size_t *count);
uint64_t pd_pick_request_selection_bytes(const pd_pick_request *request);
/* `import_picked` / `import_selection`: false with `*error` (malloc'd). */
bool pd_import_picked(const char *root, const char *source, uint64_t maximum_bytes, pd_file_reference *out,
                      char **error);
bool pd_import_selection(const char *root, const char *const *sources, size_t count,
                         const pd_pick_request *request, pd_file_reference **out, size_t *out_count,
                         char **error);
/* `save_request`: the default name, the title and the bytes (malloc'd), or
 * false with `*error` (malloc'd). */
bool pd_save_request(const pd_wiremap *request, char **name, char **title, uint8_t **bytes, size_t *len,
                     char **error);
/* `save_selected`: NULL or the error (malloc'd). */
char *pd_save_selected(const char *path, const uint8_t *bytes, size_t len);

/* Opens a file in its default application: NULL or the error (malloc'd). */
typedef char *(*pd_file_opener)(const char *path);

/* `Files::new`: `data_directory` holds the sandbox, `assets_directory` the
 * bundled assets of `copyAsset`. */
pd_host_module *pd_files_module_new(const char *data_directory, const char *assets_directory, pd_http http);
/* Tests: replaces the launcher of `open`. */
void pd_files_module_set_opener(pd_host_module *files, pd_file_opener opener);

/* ---- http.rs ------------------------------------------------------------------------- */

/* `Http::new`: uploads read from `files_root` (pd_sandbox_root);
 * `allow_insecure` lets requests reach plain `http://` hosts. */
pd_host_module *pd_http_module_new(const char *files_root, pd_http http, bool allow_insecure);

/* ---- image.rs ------------------------------------------------------------------------ */

#define PD_MAX_IMAGE_BYTES ((uint64_t)64 * 1024 * 1024)

/* `cache_root` / `cache_path` (malloc'd). */
char *pd_image_cache_root(const char *cache_directory);
char *pd_image_cache_path(const char *cache_root, pd_str key);

typedef struct pd_header_pair {
    char *name, *value;
} pd_header_pair;

void pd_header_pairs_free(pd_header_pair *pairs, size_t count);
/* `parse_request_headers`. */
pd_header_pair *pd_parse_image_request_headers(pd_str packed, size_t *count);
/* `fetch_to_cache` / `fetch_to_cache_reporting`: the cached path (malloc'd)
 * or NULL with `*error` (malloc'd). `progress` may be NULL. */
char *pd_fetch_to_cache(const pd_http *http, const char *cache_root, pd_str url, pd_str key,
                        const pd_header_pair *headers, size_t header_count, const atomic_bool *cancel,
                        char **error);
char *pd_fetch_to_cache_reporting(const pd_http *http, const char *cache_root, pd_str url, pd_str key,
                                  const pd_header_pair *headers, size_t header_count, const atomic_bool *cancel,
                                  void (*progress)(void *context, uint64_t received, uint64_t total),
                                  void *progress_context, char **error);

/* `ImagePrefetch::new`: images go to `<cache_directory>/pam-images-v1`. */
pd_host_module *pd_image_prefetch_new(const char *cache_directory, pd_http http);

/* ---- shared helpers ------------------------------------------------------------------- */

/* base64 STANDARD (padded, canonical decoding). */
void pd_base64_encode(pd_string *out, const uint8_t *bytes, size_t len);
bool pd_base64_decode(pd_str text, uint8_t **bytes, size_t *len);
/* `fs::remove_dir_all` (links are removed, never followed). */
bool pd_remove_dir_all(const char *path);
/* `String::from_utf8_lossy`: pd_string_push_utf8_lossy (pd_worker.h). */

#ifdef __cplusplus
}
#endif

#endif

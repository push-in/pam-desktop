/* What the files, http and image modules share: the file system the way
 * std::fs and std::path see it, staged files, JSON objects and shared
 * cancellation flags. Private to core/src. */
#ifndef PD_NET_INTERNAL_H
#define PD_NET_INTERNAL_H

#include <stdatomic.h>

#include "pd_json.h"
#include "pd_net_modules.h"

/* ---- text ------------------------------------------------------------------------ */

/* `char::is_control`: Cc. */
static inline bool pd_char_is_control(uint32_t c) { return c < 0x20 || (c >= 0x7F && c < 0xA0); }
/* Any char of `text` is a control (except a tab when `allow_tab`). */
bool pd_has_control(pd_str text, bool allow_tab);
/* `str::trim` (Unicode White_Space). */
pd_str pd_str_trim(pd_str text);
/* `str::to_ascii_lowercase` (malloc'd). */
char *pd_ascii_lower(pd_str text);
bool pd_str_eq_ignore_ascii_case(pd_str a, pd_str b);
/* `str::replace` (malloc'd). */
char *pd_str_replace(pd_str text, const char *from, const char *to);

/* ---- paths and files --------------------------------------------------------------- */

/* `Path::starts_with` for absolute paths without `.`/`..`. */
bool pd_path_starts_with(const char *path, const char *prefix);
/* `Path::file_name` (pointer into `path`), NULL when none. */
const char *pd_path_file_name(const char *path);
/* `Path::parent` (malloc'd), NULL when none. */
char *pd_path_parent(const char *path);
/* `fs::canonicalize` (malloc'd), NULL with errno. */
char *pd_canonicalize(const char *path);
bool pd_is_file(const char *path);
bool pd_is_dir(const char *path);
bool pd_exists(const char *path);
/* `fs::metadata(path).len()` following links; false when it fails. */
bool pd_file_size(const char *path, uint64_t *size);
/* `io::Error::to_string()` of errno; "File operation failed" never needed. */
char *pd_errno_text(void);

/* `File` as a pd_read_fn / pd_write_fn source and sink (context: int *fd). */
long pd_fd_read(void *context, void *buffer, size_t capacity, char **error);
bool pd_fd_write(void *context, const void *bytes, size_t len, char **error);
/* `File::sync_all`. */
bool pd_fd_sync(int fd);
/* `OpenOptions::new().write(true).create_new(true).open`: fd or -1 with errno. */
int pd_create_new(const char *path);
int pd_open_read(const char *path);
void pd_close(int fd);

/* A file that is removed unless kept (files.rs `Staged`). */
typedef struct pd_staged {
    char *path;
    int fd;
} pd_staged;

/* -1 with errno, else 0 and the open file in `staged->fd`. */
bool pd_staged_create(pd_staged *staged, char *path /* taken */);
/* Closes the file (when open), renames it over `target`; false with errno. */
bool pd_staged_publish(pd_staged *staged, const char *target);
/* Leaves the file. */
void pd_staged_keep(pd_staged *staged);
/* Drop: removes the file unless published or kept. */
void pd_staged_drop(pd_staged *staged);
/* `staging_path`: `<parent>/<name>.tmp-<uuid>` (malloc'd). */
char *pd_staging_path(const char *parent, const char *file);

/* ---- JSON output ----------------------------------------------------------------------- */

/* A serde_json object being written: members kept and sorted by key bytes
 * at the end, as `serde_json::Map` (a BTreeMap) orders them. */
typedef struct pd_json_object {
    struct pd_json_entry {
        char *key;
        char *value; /* JSON text */
    } *items;
    size_t len, cap;
} pd_json_object;

void pd_json_object_string(pd_json_object *object, pd_str key, pd_str value);
void pd_json_object_u64(pd_json_object *object, pd_str key, uint64_t value);
/* Appends the compact text and frees the object. */
void pd_json_object_finish(pd_json_object *object, pd_string *out);

/* ---- shared flags ------------------------------------------------------------------------ */

/* `Arc<AtomicBool>`. */
typedef struct pd_flag {
    atomic_bool value;
    atomic_size_t references;
} pd_flag;

pd_flag *pd_flag_new(void);
pd_flag *pd_flag_retain(pd_flag *flag);
void pd_flag_release(pd_flag *flag);

/* ---- HTTP ----------------------------------------------------------------------------------- */

/* Reads a response body through `pd_http` (a pd_read_fn; context: pd_http_body_reader). */
typedef struct pd_http_body_reader {
    const pd_http *http;
    pam_http_body *body;
} pd_http_body_reader;

long pd_http_body_reader_read(void *context, void *buffer, size_t capacity, char **error);

/* An owned header list for `pam_http_request.headers`. */
typedef struct pd_http_headers {
    pam_http_header *items; /* name and value malloc'd */
    size_t len, cap;
} pd_http_headers;

void pd_http_headers_push(pd_http_headers *headers, pd_str name, pd_str value);
void pd_http_headers_insert_front(pd_http_headers *headers, pd_str name, pd_str value);
bool pd_http_headers_has(const pd_http_headers *headers, const char *name);
void pd_http_headers_free(pd_http_headers *headers);

/* `valid_header_name` of files.rs and image.rs: an RFC 7230 token of 1-64 bytes. */
bool pd_header_token(pd_str name);

#endif

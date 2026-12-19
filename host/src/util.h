/* Small portable helpers of the host runtime: growable buffers, strings,
 * paths, files, errors worded like Rust's, randomness and digests. */
#ifndef PAM_HOST_UTIL_H
#define PAM_HOST_UTIL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(__GNUC__)
/* mingw: built with __USE_MINGW_ANSI_STDIO, whose printf is C99's. */
#define PAM_PRINTF(f, a) __attribute__((format(gnu_printf, f, a)))
#elif defined(__GNUC__) || defined(__clang__)
#define PAM_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define PAM_PRINTF(f, a)
#endif

/* ---- memory ------------------------------------------------------------ */

void *pam_xmalloc(size_t size);
void *pam_xcalloc(size_t count, size_t size);
void *pam_xrealloc(void *pointer, size_t size);
char *pam_strdup(const char *text);
char *pam_strndup(const char *text, size_t length);
/* A new string formatted like printf. */
char *pam_format(const char *format, ...) PAM_PRINTF(1, 2);
char *pam_vformat(const char *format, va_list arguments);

/* ---- byte buffer ------------------------------------------------------- */

typedef struct pam_buf {
    uint8_t *data;
    size_t length;
    size_t capacity;
} pam_buf;

void pam_buf_reserve(pam_buf *buffer, size_t additional);
void pam_buf_append(pam_buf *buffer, const void *bytes, size_t length);
void pam_buf_append_str(pam_buf *buffer, const char *text);
void pam_buf_push(pam_buf *buffer, uint8_t byte);
void pam_buf_printf(pam_buf *buffer, const char *format, ...) PAM_PRINTF(2, 3);
/* NUL-terminates (not counted in length) and hands the bytes over. */
char *pam_buf_take_string(pam_buf *buffer);
void pam_buf_free(pam_buf *buffer);

/* ---- strings ----------------------------------------------------------- */

bool pam_starts_with(const char *text, const char *prefix);
bool pam_ends_with(const char *text, const char *suffix);
/* Whether `text` (of `length` bytes) is valid UTF-8. */
bool pam_utf8_valid(const uint8_t *text, size_t length);
/* Number of Unicode scalar values of valid UTF-8. */
size_t pam_utf8_chars(const char *text, size_t length);
/* std::process::Command's child setup: SIGPIPE back to its default (the
 * host ignores it, as every Rust program does). For posix_spawn. */
/* ---- POSIX file calls with UTF-8 paths on every system ---------------------- */
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#ifndef O_CLOEXEC
#define O_CLOEXEC 0 /* pam_open never lets a child inherit the descriptor */
#endif
#ifndef S_IFLNK
#define S_IFLNK 0xA000
#endif
#ifndef S_ISLNK
#define S_ISLNK(mode) (((mode) & S_IFMT) == S_IFLNK)
#endif
#define fsync _commit
#endif
/* open(2): on Windows the wide API, binary, not inherited. */
int pam_open(const char *path, int flags, int mode);
/* lstat(2): on Windows a reparse point (symlink or junction) is S_IFLNK. */
int pam_lstat(const char *path, struct stat *status);
/* The modification time of `path` itself (links not followed); false when
 * it cannot be read. */
#include <time.h>
bool pam_modified(const char *path, struct timespec *modified);

#ifndef _WIN32
#include <spawn.h>
const posix_spawnattr_t *pam_spawn_attributes(void);
#endif

/* char::is_whitespace (the Unicode White_Space property). */
bool pam_unicode_whitespace(uint32_t c);
/* str::trim on valid UTF-8: the range [*start, *end) of text[0, length). */
void pam_trim(const char *text, size_t length, size_t *start, size_t *end);
/* Rust's `{:?}` of a string: quoted, with `\"`, `\\`, `\n`, `\r`, `\t`,
 * `\0` and `\u{..}` for other control characters. */
void pam_buf_debug_str(pam_buf *buffer, const char *text, size_t length);
char *pam_debug_str(const char *text);
/* Appends `text` as Rust's `String::from_utf8_lossy` would. */
void pam_buf_utf8_lossy(pam_buf *buffer, const uint8_t *text, size_t length);

/* ---- errors ------------------------------------------------------------ */

/* The text of an OS error as Rust prints `std::io::Error`:
 * "No such file or directory (os error 2)". Never localized. */
char *pam_os_error(int code);
/* A Win32 error code as an error value for pam_os_error (errno values are
 * positive); pam_os_error then shows the Windows text, as Rust does. On
 * Windows an errno value is shown as the Win32 error it stands for. */
#define PAM_WIN32_ERROR(code) (-(int)(code))
#ifdef _WIN32
char *pam_win32_error_text(unsigned long code);
#endif

/* ---- hex, base64, digests, randomness ---------------------------------- */

void pam_hex_lower(const uint8_t *bytes, size_t length, char *output /* 2*length+1 */);
char *pam_hex(const uint8_t *bytes, size_t length);
/* Exactly `2 * length` lowercase hexadecimal characters. */
bool pam_unhex_lower(const char *text, size_t text_length, uint8_t *output, size_t length);

char *pam_base64_encode(const uint8_t *bytes, size_t length);
/* Strict standard alphabet with padding, canonical trailing bits (the
 * `base64` crate's STANDARD engine). Returns false on malformed input. */
bool pam_base64_decode(const char *text, size_t text_length, pam_buf *output);

typedef struct pam_sha256_ctx {
    uint32_t state[8];
    uint64_t count;
    uint8_t block[64];
} pam_sha256_ctx;

void pam_sha256_init(pam_sha256_ctx *context);
void pam_sha256_update(pam_sha256_ctx *context, const void *bytes, size_t length);
void pam_sha256_final(pam_sha256_ctx *context, uint8_t digest[32]);
void pam_sha256(const void *bytes, size_t length, uint8_t digest[32]);
char *pam_sha256_hex(const void *bytes, size_t length);

/* Cryptographic randomness from the system; false when unavailable. */
bool pam_random(void *output, size_t length);
/* A random version 4 UUID (36 characters + NUL). */
void pam_uuid(char output[37]);

/* ---- time -------------------------------------------------------------- */

uint64_t pam_monotonic_ms(void);
uint64_t pam_unix_now(void);
void pam_sleep_ms(uint64_t milliseconds);

/* ---- paths ------------------------------------------------------------- */

#ifdef _WIN32
#define PAM_PATH_SEPARATOR '\\'
#else
#define PAM_PATH_SEPARATOR '/'
#endif

/* `base` joined with `relative` like Rust's `Path::join` (an absolute
 * `relative` replaces `base`). */
char *pam_path_join(const char *base, const char *relative);
char *pam_path_join3(const char *base, const char *middle, const char *last);
bool pam_path_is_absolute(const char *path);
/* The parent like `Path::parent` ("" for a relative single name, NULL for
 * a root or an empty path). */
char *pam_path_parent(const char *path);
/* The last normal component like `Path::file_name`, NULL when it ends in
 * `..` or is a root. Points into `path`; length in *length. */
const char *pam_path_file_name(const char *path, size_t *length);
/* `Path::extension` equals `extension` (without the dot). */
bool pam_path_has_extension(const char *path, const char *extension);

/* ---- files ------------------------------------------------------------- */

bool pam_exists(const char *path);  /* follows symlinks */
bool pam_is_dir(const char *path);  /* follows symlinks */
bool pam_is_file(const char *path); /* follows symlinks */
bool pam_is_symlink(const char *path);
/* `fs::create_dir_all`; 0 or an errno. */
int pam_mkdir_all(const char *path, unsigned mode);
/* A directory of the app's own data (board #193): created 0700 with any
 * missing parents (the XDG base directory rule), and on POSIX an existing
 * one the user owns that group or others can enter becomes 0700. Existing
 * parents and directories of other owners are left alone. 0 or an errno. */
int pam_mkdir_private(const char *path);
#ifndef _WIN32
/* pam_mkdir_private's test: true for a directory owned by `user` with any
 * group or other permission bit. */
bool pam_private_dir_is_loose(unsigned mode, unsigned long owner, unsigned long user);
#endif
/* `fs::remove_dir_all`: removes a tree without following symlinks. */
int pam_remove_dir_all(const char *path);
/* Reads a whole file, at most `limit` bytes (SIZE_MAX: no limit); 0 or an
 * errno (EFBIG when larger). */
int pam_read_file(const char *path, size_t limit, pam_buf *output);
/* `fs::write`: create or truncate, then write everything. 0 or an errno. */
int pam_write_file(const char *path, const void *bytes, size_t length);
/* `fs::canonicalize`; NULL with errno set. */
char *pam_canonicalize(const char *path);
/* Rust's plain_path: a verbatim Windows path without its \\?\ prefix while
 * shorter than MAX_PATH (owns and returns `path`; as is elsewhere). */
char *pam_plain_path(char *path);
/* std::env::temp_dir (TMPDIR or /tmp; GetTempPath2W on Windows). */
char *pam_temp_dir(void);
/* Copies a regular file with its permission bits (`fs::copy`). */
int pam_copy_file(const char *from, const char *to);
/* The running executable (`std::env::current_exe`). */
char *pam_current_exe(void);
/* The names in a directory (without . and ..), NULL-terminated, in the
 * order the system lists them; NULL when it cannot be read. On Windows a
 * name that is not Unicode is left out. Free with pam_string_list_free. */
char **pam_list_dir(const char *path);
/* Frees a NULL-terminated list of strings (NULL is fine). */
void pam_string_list_free(char **list);
/* fopen with a UTF-8 path (_wfopen on Windows). */
#include <stdio.h>
FILE *pam_fopen(const char *path, const char *mode);
/* `fs::rename` (replaces `to`); 0 or an errno. */
int pam_rename(const char *from, const char *to);
/* `fs::remove_file`; 0 or an errno. */
int pam_remove_file(const char *path);
/* `fs::create_dir` (mode ignored on Windows); 0 or an errno. pam_rename,
 * pam_remove_file and this also leave the errno in `errno`. */
int pam_make_dir(const char *path, unsigned mode);

/* ---- environment ------------------------------------------------------- */

/* A variable that is set (possibly empty); NULL when unset. */
const char *pam_env(const char *name);

#endif

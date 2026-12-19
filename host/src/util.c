#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include "util.h"
#include "process.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <sys/random.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

/* ---- memory ------------------------------------------------------------ */

static void out_of_memory(void) {
    fputs("pam-desktop: out of memory\n", stderr);
    abort();
}

void *pam_xmalloc(size_t size) {
    void *pointer = malloc(size ? size : 1);
    if (!pointer) out_of_memory();
    return pointer;
}

void *pam_xcalloc(size_t count, size_t size) {
    void *pointer = calloc(count ? count : 1, size ? size : 1);
    if (!pointer) out_of_memory();
    return pointer;
}

void *pam_xrealloc(void *pointer, size_t size) {
    void *resized = realloc(pointer, size ? size : 1);
    if (!resized) out_of_memory();
    return resized;
}

char *pam_strdup(const char *text) { return pam_strndup(text, strlen(text)); }

char *pam_strndup(const char *text, size_t length) {
    char *copy = pam_xmalloc(length + 1);
    if (length) memcpy(copy, text, length);
    copy[length] = 0;
    return copy;
}

char *pam_vformat(const char *format, va_list arguments) {
    va_list copy;
    va_copy(copy, arguments);
    int needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) needed = 0;
    char *text = pam_xmalloc((size_t)needed + 1);
    vsnprintf(text, (size_t)needed + 1, format, arguments);
    return text;
}

char *pam_format(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    char *text = pam_vformat(format, arguments);
    va_end(arguments);
    return text;
}

/* ---- byte buffer ------------------------------------------------------- */

void pam_buf_reserve(pam_buf *buffer, size_t additional) {
    if (buffer->capacity - buffer->length > additional) return;
    size_t capacity = buffer->capacity ? buffer->capacity : 64;
    while (capacity - buffer->length <= additional) capacity *= 2;
    buffer->data = pam_xrealloc(buffer->data, capacity);
    buffer->capacity = capacity;
}

void pam_buf_append(pam_buf *buffer, const void *bytes, size_t length) {
    if (!length) return;
    pam_buf_reserve(buffer, length);
    memcpy(buffer->data + buffer->length, bytes, length);
    buffer->length += length;
}

void pam_buf_append_str(pam_buf *buffer, const char *text) { pam_buf_append(buffer, text, strlen(text)); }

void pam_buf_push(pam_buf *buffer, uint8_t byte) {
    pam_buf_reserve(buffer, 1);
    buffer->data[buffer->length++] = byte;
}

void pam_buf_printf(pam_buf *buffer, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    char *text = pam_vformat(format, arguments);
    va_end(arguments);
    pam_buf_append_str(buffer, text);
    free(text);
}

char *pam_buf_take_string(pam_buf *buffer) {
    pam_buf_reserve(buffer, 1);
    buffer->data[buffer->length] = 0;
    char *text = (char *)buffer->data;
    buffer->data = NULL;
    buffer->length = buffer->capacity = 0;
    return text;
}

void pam_buf_free(pam_buf *buffer) {
    free(buffer->data);
    buffer->data = NULL;
    buffer->length = buffer->capacity = 0;
}

/* ---- strings ----------------------------------------------------------- */

bool pam_starts_with(const char *text, const char *prefix) {
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

bool pam_ends_with(const char *text, const char *suffix) {
    size_t length = strlen(text), suffix_length = strlen(suffix);
    return length >= suffix_length && memcmp(text + length - suffix_length, suffix, suffix_length) == 0;
}

/* Decodes one scalar; returns its byte length or 0 when invalid. */
static size_t utf8_next(const uint8_t *text, size_t length, uint32_t *scalar) {
    uint8_t first = text[0];
    if (first < 0x80) {
        *scalar = first;
        return 1;
    }
    size_t count;
    uint32_t value, minimum;
    if ((first & 0xe0) == 0xc0) {
        count = 2, value = first & 0x1f, minimum = 0x80;
    } else if ((first & 0xf0) == 0xe0) {
        count = 3, value = first & 0x0f, minimum = 0x800;
    } else if ((first & 0xf8) == 0xf0) {
        count = 4, value = first & 0x07, minimum = 0x10000;
    } else {
        return 0;
    }
    if (count > length) return 0;
    for (size_t index = 1; index < count; index++) {
        if ((text[index] & 0xc0) != 0x80) return 0;
        value = value << 6 | (text[index] & 0x3f);
    }
    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return 0;
    *scalar = value;
    return count;
}

bool pam_utf8_valid(const uint8_t *text, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        uint32_t scalar;
        size_t step = utf8_next(text + offset, length - offset, &scalar);
        if (!step) return false;
        offset += step;
    }
    return true;
}

size_t pam_utf8_chars(const char *text, size_t length) {
    size_t count = 0;
    for (size_t index = 0; index < length; index++) {
        if (((uint8_t)text[index] & 0xc0) != 0x80) count++;
    }
    return count;
}

/* Rust's `char::escape_debug`, simplified: control characters and the
 * characters it always escapes; other non-ASCII text stays as is. */
void pam_buf_debug_str(pam_buf *buffer, const char *text, size_t length) {
    pam_buf_push(buffer, '"');
    size_t offset = 0;
    while (offset < length) {
        uint32_t scalar;
        size_t step = utf8_next((const uint8_t *)text + offset, length - offset, &scalar);
        if (!step) {
            /* Not reachable for Rust strings; keep the byte. */
            pam_buf_printf(buffer, "\\x%02x", (uint8_t)text[offset]);
            offset++;
            continue;
        }
        switch (scalar) {
        case '"': pam_buf_append_str(buffer, "\\\""); break;
        case '\\': pam_buf_append_str(buffer, "\\\\"); break;
        case '\n': pam_buf_append_str(buffer, "\\n"); break;
        case '\r': pam_buf_append_str(buffer, "\\r"); break;
        case '\t': pam_buf_append_str(buffer, "\\t"); break;
        case 0: pam_buf_append_str(buffer, "\\0"); break;
        default:
            if (scalar < 0x20 || scalar == 0x7f || (scalar >= 0x80 && scalar < 0xa0) || scalar == 0xad ||
                (scalar >= 0x200b && scalar <= 0x200f) || (scalar >= 0x2028 && scalar <= 0x202e) ||
                (scalar >= 0x2060 && scalar <= 0x2064) || scalar == 0xfeff) {
                pam_buf_printf(buffer, "\\u{%x}", scalar);
            } else {
                pam_buf_append(buffer, text + offset, step);
            }
        }
        offset += step;
    }
    pam_buf_push(buffer, '"');
}

char *pam_debug_str(const char *text) {
    pam_buf buffer = {0};
    pam_buf_debug_str(&buffer, text, strlen(text));
    return pam_buf_take_string(&buffer);
}

/* ---- errors ------------------------------------------------------------ */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* Rust's io::Error display of a Win32 code: FormatMessageW's text without
 * its trailing line break, then " (os error N)". */
char *pam_win32_error_text(unsigned long code) {
    wchar_t text[2048];
    DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)code, 0,
                                  text, 2048, NULL);
    if (length == 0) return pam_format("OS Error %lu (FormatMessageW() returned error %lu) (os error %lu)", code,
                                       (unsigned long)GetLastError(), code);
    while (length && (text[length - 1] == L'\r' || text[length - 1] == L'\n' || text[length - 1] == L' ' ||
                      text[length - 1] == L'\t'))
        length--;
    int size = WideCharToMultiByte(CP_UTF8, 0, text, (int)length, NULL, 0, NULL, NULL);
    char *narrow = pam_xmalloc((size_t)size + 1);
    WideCharToMultiByte(CP_UTF8, 0, text, (int)length, narrow, size, NULL, NULL);
    narrow[size] = 0;
    char *message = pam_format("%s (os error %lu)", narrow, code);
    free(narrow);
    return message;
}
#endif

char *pam_os_error(int code) {
#ifdef _WIN32
    unsigned long win32 = code < 0 ? (unsigned long)-(long)code : 0;
    if (code >= 0) {
        switch (code) {
        case ENOENT: win32 = 2; break;    /* ERROR_FILE_NOT_FOUND */
        case EACCES: win32 = 5; break;    /* ERROR_ACCESS_DENIED */
        case EEXIST: win32 = 80; break;   /* ERROR_FILE_EXISTS */
        case ENOTEMPTY: win32 = 145; break; /* ERROR_DIR_NOT_EMPTY */
        case ENOMEM: win32 = 8; break;    /* ERROR_NOT_ENOUGH_MEMORY */
        case ENOSPC: win32 = 112; break;  /* ERROR_DISK_FULL */
        case EINVAL: win32 = 87; break;   /* ERROR_INVALID_PARAMETER */
        case EBADF: win32 = 6; break;     /* ERROR_INVALID_HANDLE */
        case ENOTDIR: win32 = 267; break; /* ERROR_DIRECTORY */
        case EISDIR: win32 = 5; break;
        case EXDEV: win32 = 17; break;    /* ERROR_NOT_SAME_DEVICE */
        case EPIPE: win32 = 109; break;   /* ERROR_BROKEN_PIPE */
        case ENAMETOOLONG: win32 = 206; break; /* ERROR_FILENAME_EXCED_RANGE */
        case EIO: win32 = 1117; break;    /* ERROR_IO_DEVICE */
        default: {
            char detail[256];
            strerror_s(detail, sizeof detail, code);
            return pam_format("%s (os error %d)", detail, code);
        }
        }
    }
    return pam_win32_error_text(win32);
#else
#ifdef __APPLE__
    return pam_format("%s (os error %d)", strerror(code), code); /* never localized there */
#else
    static locale_t c_locale;
    if (!c_locale) c_locale = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    const char *detail = c_locale ? strerror_l(code, c_locale) : strerror(code);
    return pam_format("%s (os error %d)", detail, code);
#endif
#endif
}

/* ---- hex and base64 ---------------------------------------------------- */

void pam_hex_lower(const uint8_t *bytes, size_t length, char *output) {
    static const char digits[] = "0123456789abcdef";
    for (size_t index = 0; index < length; index++) {
        output[2 * index] = digits[bytes[index] >> 4];
        output[2 * index + 1] = digits[bytes[index] & 15];
    }
    output[2 * length] = 0;
}

char *pam_hex(const uint8_t *bytes, size_t length) {
    char *text = pam_xmalloc(2 * length + 1);
    pam_hex_lower(bytes, length, text);
    return text;
}

static int lower_nibble(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    return -1;
}

bool pam_unhex_lower(const char *text, size_t text_length, uint8_t *output, size_t length) {
    if (text_length != 2 * length) return false;
    for (size_t index = 0; index < length; index++) {
        int high = lower_nibble(text[2 * index]), low = lower_nibble(text[2 * index + 1]);
        if (high < 0 || low < 0) return false;
        output[index] = (uint8_t)(high << 4 | low);
    }
    return true;
}

static const char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *pam_base64_encode(const uint8_t *bytes, size_t length) {
    char *text = pam_xmalloc((length + 2) / 3 * 4 + 1);
    size_t out = 0, index = 0;
    for (; index + 3 <= length; index += 3) {
        uint32_t value = (uint32_t)bytes[index] << 16 | (uint32_t)bytes[index + 1] << 8 | bytes[index + 2];
        text[out++] = BASE64[value >> 18];
        text[out++] = BASE64[value >> 12 & 63];
        text[out++] = BASE64[value >> 6 & 63];
        text[out++] = BASE64[value & 63];
    }
    if (length - index == 1) {
        uint32_t value = (uint32_t)bytes[index] << 16;
        text[out++] = BASE64[value >> 18];
        text[out++] = BASE64[value >> 12 & 63];
        text[out++] = '=';
        text[out++] = '=';
    } else if (length - index == 2) {
        uint32_t value = (uint32_t)bytes[index] << 16 | (uint32_t)bytes[index + 1] << 8;
        text[out++] = BASE64[value >> 18];
        text[out++] = BASE64[value >> 12 & 63];
        text[out++] = BASE64[value >> 6 & 63];
        text[out++] = '=';
    }
    text[out] = 0;
    return text;
}

static int base64_value(char character) {
    if (character >= 'A' && character <= 'Z') return character - 'A';
    if (character >= 'a' && character <= 'z') return character - 'a' + 26;
    if (character >= '0' && character <= '9') return character - '0' + 52;
    if (character == '+') return 62;
    if (character == '/') return 63;
    return -1;
}

bool pam_base64_decode(const char *text, size_t text_length, pam_buf *output) {
    if (text_length % 4) return false;
    for (size_t index = 0; index < text_length; index += 4) {
        bool last = index + 4 == text_length;
        int values[4];
        size_t padding = 0;
        for (size_t offset = 0; offset < 4; offset++) {
            char character = text[index + offset];
            if (character == '=' && last && offset >= 2) {
                values[offset] = 0;
                padding++;
                continue;
            }
            if (padding) return false; /* data after padding */
            values[offset] = base64_value(character);
            if (values[offset] < 0) return false;
        }
        uint32_t value = (uint32_t)values[0] << 18 | (uint32_t)values[1] << 12 | (uint32_t)values[2] << 6 |
                         (uint32_t)values[3];
        if (padding == 2 && (value & 0xffff)) return false;
        if (padding == 1 && (value & 0xff)) return false;
        pam_buf_push(output, (uint8_t)(value >> 16));
        if (padding < 2) pam_buf_push(output, (uint8_t)(value >> 8));
        if (padding < 1) pam_buf_push(output, (uint8_t)value);
    }
    return true;
}

/* ---- SHA-256 (FIPS 180-4) ---------------------------------------------- */

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROTR(x, n) ((x) >> (n) | (x) << (32 - (n)))

static void sha256_block(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int index = 0; index < 16; index++) {
        w[index] = (uint32_t)block[4 * index] << 24 | (uint32_t)block[4 * index + 1] << 16 |
                   (uint32_t)block[4 * index + 2] << 8 | block[4 * index + 3];
    }
    for (int index = 16; index < 64; index++) {
        uint32_t s0 = ROTR(w[index - 15], 7) ^ ROTR(w[index - 15], 18) ^ (w[index - 15] >> 3);
        uint32_t s1 = ROTR(w[index - 2], 17) ^ ROTR(w[index - 2], 19) ^ (w[index - 2] >> 10);
        w[index] = w[index - 16] + s0 + w[index - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int index = 0; index < 64; index++) {
        uint32_t s1 = ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25);
        uint32_t choose = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + choose + K256[index] + w[index];
        uint32_t s0 = ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + majority;
        h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    state[0] += a, state[1] += b, state[2] += c, state[3] += d;
    state[4] += e, state[5] += f, state[6] += g, state[7] += h;
}

void pam_sha256_init(pam_sha256_ctx *context) {
    static const uint32_t initial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(context->state, initial, sizeof initial);
    context->count = 0;
}

void pam_sha256_update(pam_sha256_ctx *context, const void *bytes, size_t length) {
    const uint8_t *input = bytes;
    size_t used = (size_t)(context->count % 64);
    context->count += length;
    if (used) {
        size_t take = 64 - used < length ? 64 - used : length;
        memcpy(context->block + used, input, take);
        input += take, length -= take, used += take;
        if (used < 64) return;
        sha256_block(context->state, context->block);
    }
    for (; length >= 64; input += 64, length -= 64) sha256_block(context->state, input);
    memcpy(context->block, input, length);
}

void pam_sha256_final(pam_sha256_ctx *context, uint8_t digest[32]) {
    uint64_t bits = context->count * 8;
    size_t used = (size_t)(context->count % 64);
    context->block[used++] = 0x80;
    if (used > 56) {
        memset(context->block + used, 0, 64 - used);
        sha256_block(context->state, context->block);
        used = 0;
    }
    memset(context->block + used, 0, 56 - used);
    for (int index = 0; index < 8; index++) context->block[56 + index] = (uint8_t)(bits >> (56 - 8 * index));
    sha256_block(context->state, context->block);
    for (int index = 0; index < 8; index++) {
        digest[4 * index] = (uint8_t)(context->state[index] >> 24);
        digest[4 * index + 1] = (uint8_t)(context->state[index] >> 16);
        digest[4 * index + 2] = (uint8_t)(context->state[index] >> 8);
        digest[4 * index + 3] = (uint8_t)context->state[index];
    }
}

void pam_sha256(const void *bytes, size_t length, uint8_t digest[32]) {
    pam_sha256_ctx context;
    pam_sha256_init(&context);
    pam_sha256_update(&context, bytes, length);
    pam_sha256_final(&context, digest);
}

char *pam_sha256_hex(const void *bytes, size_t length) {
    uint8_t digest[32];
    pam_sha256(bytes, length, digest);
    return pam_hex(digest, 32);
}

/* ---- randomness -------------------------------------------------------- */

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
bool pam_random(void *output, size_t length) {
    return BCryptGenRandom(NULL, output, (ULONG)length, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}
#elif defined(__APPLE__)
bool pam_random(void *output, size_t length) {
    arc4random_buf(output, length);
    return true;
}
#else
bool pam_random(void *output, size_t length) {
    uint8_t *bytes = output;
    while (length) {
        ssize_t count = getrandom(bytes, length, 0);
        if (count < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        bytes += count, length -= (size_t)count;
    }
    return true;
}
#endif

void pam_uuid(char output[37]) {
    static uint32_t unique;
    uint8_t bytes[16];
    if (!pam_random(bytes, sizeof bytes)) {
        uint64_t nanos = (uint64_t)time(NULL) * 1000000000u;
        uint32_t pid = pam_current_pid();
        uint32_t count = __atomic_fetch_add(&unique, 1, __ATOMIC_RELAXED);
        memcpy(bytes, &nanos, 8), memcpy(bytes + 8, &pid, 4), memcpy(bytes + 12, &count, 4);
    }
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    char digits[33];
    pam_hex_lower(bytes, 16, digits);
    snprintf(output, 37, "%.8s-%.4s-%.4s-%.4s-%.12s", digits, digits + 8, digits + 12, digits + 16, digits + 20);
}

/* ---- time -------------------------------------------------------------- */

uint64_t pam_monotonic_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

uint64_t pam_unix_now(void) {
    time_t now = time(NULL);
    return now < 0 ? 0 : (uint64_t)now;
}

void pam_sleep_ms(uint64_t milliseconds) {
    struct timespec duration = {(time_t)(milliseconds / 1000), (long)(milliseconds % 1000) * 1000000L};
    while (nanosleep(&duration, &duration) != 0 && errno == EINTR) {
    }
}

/* ---- paths ------------------------------------------------------------- */

static bool is_separator(char character) {
#ifdef _WIN32
    return character == '/' || character == '\\';
#else
    return character == '/';
#endif
}

bool pam_path_is_absolute(const char *path) {
#ifdef _WIN32
    return (path[0] && path[1] == ':' && is_separator(path[2])) || (is_separator(path[0]) && is_separator(path[1]));
#else
    return path[0] == '/';
#endif
}

#ifdef _WIN32
/* Rust's PathBuf::push onto a verbatim base (\\?\C:\…, what
 * pam_canonicalize returns): Windows does not normalize those, so the
 * relative part's components are joined with '\', "." is dropped and ".."
 * removes the last normal component (never the prefix or the root). */
static char *join_verbatim(const char *base, const char *relative) {
    size_t base_length = strlen(base), size = base_length + strlen(relative) + 2;
    char *out = pam_xmalloc(size);
    memcpy(out, base, base_length + 1);
    size_t root = 4;
    if (strncmp(base + 4, "UNC\\", 4) == 0) {
        root += 4;
        for (int part = 0; part < 2 && base[root]; part++) {
            while (base[root] && base[root] != '\\') root++;
            if (part == 0 && base[root]) root++;
        }
    } else {
        while (base[root] && base[root] != '\\') root++;
    }
    if (base[root] == '\\') root++;
    size_t length = base_length;
    while (length > root && out[length - 1] == '\\') length--;
    const char *cursor = relative;
    while (*cursor) {
        while (is_separator(*cursor)) cursor++;
        const char *start = cursor;
        while (*cursor && !is_separator(*cursor)) cursor++;
        size_t part = (size_t)(cursor - start);
        if (part == 0 || (part == 1 && start[0] == '.')) continue;
        if (part == 2 && start[0] == '.' && start[1] == '.') {
            if (length > root) {
                while (length > root && out[length - 1] != '\\') length--;
                while (length > root && out[length - 1] == '\\') length--;
            }
            continue;
        }
        if (length > 0 && out[length - 1] != '\\') out[length++] = '\\';
        memcpy(out + length, start, part);
        length += part;
    }
    out[length] = 0;
    return out;
}
#endif

/* Rust's plain_path: on Windows, pam_canonicalize gives verbatim paths
 * (\\?\C:\app), which PHP's realpath, chdir and includes do not resolve;
 * the prefix goes while the path does not need it (shorter than MAX_PATH).
 * \\?\C:\a is C:\a, \\?\UNC\host\share is \\host\share; anything else is
 * kept. Takes ownership of `path`. Elsewhere it returns `path` as is. */
char *pam_plain_path(char *path) {
#ifdef _WIN32
    if (!path) return NULL;
    char *plain = NULL;
    if (strncmp(path, "\\\\?\\UNC\\", 8) == 0) {
        plain = pam_format("\\\\%s", path + 8);
    } else if (strncmp(path, "\\\\?\\", 4) == 0 && path[4] && path[5] == ':') {
        plain = pam_strdup(path + 4);
    }
    if (plain && strlen(plain) < 260) {
        free(path);
        return plain;
    }
    free(plain);
#endif
    return path;
}

char *pam_path_join(const char *base, const char *relative) {
    if (pam_path_is_absolute(relative) || !base[0]) return pam_strdup(relative);
#ifdef _WIN32
    if (strncmp(base, "\\\\?\\", 4) == 0 && relative[0]) return join_verbatim(base, relative);
#endif
    size_t length = strlen(base);
    if (is_separator(base[length - 1])) return pam_format("%s%s", base, relative);
    return pam_format("%s%c%s", base, PAM_PATH_SEPARATOR, relative);
}

char *pam_path_join3(const char *base, const char *middle, const char *last) {
    char *first = pam_path_join(base, middle);
    char *joined = pam_path_join(first, last);
    free(first);
    return joined;
}

/* The end of the last component, skipping trailing separators and `.`
 * components the way `Path::components` normalizes them. */
static size_t trimmed_length(const char *path) {
    size_t length = strlen(path);
    for (;;) {
        while (length > 1 && is_separator(path[length - 1])) length--;
        /* "a/." → "a" (a `.` that is not the first component). */
        if (length >= 2 && path[length - 1] == '.' && is_separator(path[length - 2])) {
            length -= 2;
            if (length == 0) return 1; /* "/." */
            continue;
        }
        return length;
    }
}

const char *pam_path_file_name(const char *path, size_t *length) {
    size_t end = trimmed_length(path);
    if (end == 0 || (end == 1 && is_separator(path[0]))) return NULL;
    size_t start = end;
    while (start > 0 && !is_separator(path[start - 1])) start--;
    size_t size = end - start;
    if ((size == 2 && path[start] == '.' && path[start + 1] == '.') || (size == 1 && path[start] == '.')) return NULL;
    *length = size;
    return path + start;
}

char *pam_path_parent(const char *path) {
    size_t end = trimmed_length(path);
    if (end == 0 || (end == 1 && is_separator(path[0]))) return NULL;
    size_t start = end;
    while (start > 0 && !is_separator(path[start - 1])) start--;
    if (start == 0) {
        /* A single relative component: its parent is the empty path. */
        if (end == 1 && path[0] == '.') return NULL;
        return pam_strdup("");
    }
    size_t parent_end = start;
    while (parent_end > 1 && is_separator(path[parent_end - 1])) parent_end--;
    return pam_strndup(path, parent_end);
}

bool pam_path_has_extension(const char *path, const char *extension) {
    size_t length;
    const char *name = pam_path_file_name(path, &length);
    if (!name) return false;
    /* `Path::extension`: after the last dot, unless the name starts with it. */
    for (size_t index = length; index > 1; index--) {
        if (name[index - 1] == '.') {
            return strlen(extension) == length - index && memcmp(name + index, extension, length - index) == 0;
        }
    }
    return false;
}

/* ---- files ------------------------------------------------------------- */

#ifndef _WIN32
bool pam_exists(const char *path) {
    struct stat status;
    return stat(path, &status) == 0;
}

bool pam_is_dir(const char *path) {
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
}

bool pam_is_file(const char *path) {
    struct stat status;
    return stat(path, &status) == 0 && S_ISREG(status.st_mode);
}

bool pam_is_symlink(const char *path) {
    struct stat status;
    return lstat(path, &status) == 0 && S_ISLNK(status.st_mode);
}

int pam_mkdir_all(const char *path, unsigned mode) {
    if (!path[0]) return 0;
    if (pam_is_dir(path)) return 0;
    char *parent = pam_path_parent(path);
    if (parent && parent[0]) {
        int error = pam_mkdir_all(parent, mode);
        if (error) {
            free(parent);
            return error;
        }
    }
    free(parent);
    if (mkdir(path, (mode_t)mode) != 0) {
        int error = errno;
        if (error == EEXIST && pam_is_dir(path)) return 0;
        return error;
    }
    return 0;
}

bool pam_private_dir_is_loose(unsigned mode, unsigned long owner, unsigned long user) {
    return (mode & S_IFMT) == S_IFDIR && owner == user && (mode & 077) != 0;
}

int pam_mkdir_private(const char *path) {
    int code = pam_mkdir_all(path, 0700);
    if (code) return code;
    struct stat status;
    if (stat(path, &status) == 0 &&
        pam_private_dir_is_loose((unsigned)status.st_mode, (unsigned long)status.st_uid, (unsigned long)geteuid()))
        (void)chmod(path, status.st_mode & 07700); /* best effort: a read-only volume keeps the old mode */
    return 0;
}

static int remove_tree_at(int parent, const char *name) {
    int directory = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return errno;
    DIR *listing = fdopendir(directory);
    if (!listing) {
        int error = errno;
        close(directory);
        return error;
    }
    int result = 0;
    struct dirent *entry;
    while ((entry = readdir(listing))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        struct stat status;
        if (fstatat(directory, entry->d_name, &status, AT_SYMLINK_NOFOLLOW) != 0) {
            result = errno;
            break;
        }
        if (S_ISDIR(status.st_mode)) {
            result = remove_tree_at(directory, entry->d_name);
            if (result) break;
            if (unlinkat(directory, entry->d_name, AT_REMOVEDIR) != 0) {
                result = errno;
                break;
            }
        } else if (unlinkat(directory, entry->d_name, 0) != 0) {
            result = errno;
            break;
        }
    }
    closedir(listing);
    return result;
}

int pam_remove_dir_all(const char *path) {
    struct stat status;
    if (lstat(path, &status) != 0) return errno;
    /* Like Rust: a symlink is removed, never followed. */
    if (!S_ISDIR(status.st_mode)) return unlink(path) == 0 ? 0 : errno;
    int error = remove_tree_at(AT_FDCWD, path);
    if (error) return error;
    return rmdir(path) == 0 ? 0 : errno;
}

int pam_read_file(const char *path, size_t limit, pam_buf *output) {
    int file = open(path, O_RDONLY | O_CLOEXEC);
    if (file < 0) return errno;
    uint8_t chunk[65536];
    for (;;) {
        ssize_t count = read(file, chunk, sizeof chunk);
        if (count < 0) {
            if (errno == EINTR) continue;
            int error = errno;
            close(file);
            return error;
        }
        if (count == 0) break;
        if (output->length + (size_t)count > limit) {
            close(file);
            return EFBIG;
        }
        pam_buf_append(output, chunk, (size_t)count);
    }
    close(file);
    return 0;
}

static int write_all(int file, const void *bytes, size_t length) {
    const uint8_t *data = bytes;
    while (length) {
        ssize_t count = write(file, data, length);
        if (count < 0) {
            if (errno == EINTR) continue;
            return errno;
        }
        data += count, length -= (size_t)count;
    }
    return 0;
}

int pam_write_file(const char *path, const void *bytes, size_t length) {
    int file = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (file < 0) return errno;
    int error = write_all(file, bytes, length);
    if (close(file) != 0 && !error) error = errno;
    return error;
}

/* std::env::temp_dir: TMPDIR, else /tmp. */
char *pam_temp_dir(void) {
    const char *temporary = pam_env("TMPDIR");
    return pam_strdup(temporary ? temporary : "/tmp");
}

char *pam_canonicalize(const char *path) {
    char *resolved = realpath(path, NULL);
    if (!resolved) return NULL;
    char *copy = pam_strdup(resolved);
    free(resolved);
    return copy;
}

int pam_copy_file(const char *from, const char *to) {
    int input = open(from, O_RDONLY | O_CLOEXEC);
    if (input < 0) return errno;
    struct stat status;
    if (fstat(input, &status) != 0) {
        int error = errno;
        close(input);
        return error;
    }
    if (!S_ISREG(status.st_mode)) {
        close(input);
        return EINVAL;
    }
    int output = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, status.st_mode & 07777);
    if (output < 0) {
        int error = errno;
        close(input);
        return error;
    }
    int error = 0;
    uint8_t chunk[65536];
    for (;;) {
        ssize_t count = read(input, chunk, sizeof chunk);
        if (count < 0) {
            if (errno == EINTR) continue;
            error = errno;
            break;
        }
        if (count == 0) break;
        error = write_all(output, chunk, (size_t)count);
        if (error) break;
    }
    if (!error && fchmod(output, status.st_mode & 07777) != 0) error = errno;
    close(input);
    if (close(output) != 0 && !error) error = errno;
    return error;
}

char *pam_current_exe(void) {
#if defined(__APPLE__)
    char buffer[PATH_MAX];
    uint32_t size = sizeof buffer;
    if (_NSGetExecutablePath(buffer, &size) != 0) return NULL;
    return pam_canonicalize(buffer);
#else
    char buffer[PATH_MAX + 1];
    ssize_t length = readlink("/proc/self/exe", buffer, PATH_MAX);
    if (length <= 0) return NULL;
    return pam_strndup(buffer, (size_t)length);
#endif
}

char **pam_list_dir(const char *path) {
    DIR *listing = opendir(path);
    if (!listing) return NULL;
    size_t count = 0, capacity = 16;
    char **names = pam_xcalloc(capacity + 1, sizeof *names);
    struct dirent *entry;
    while ((entry = readdir(listing))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        if (count == capacity) {
            capacity *= 2;
            names = pam_xrealloc(names, (capacity + 1) * sizeof *names);
        }
        names[count++] = pam_strdup(entry->d_name);
        names[count] = NULL;
    }
    closedir(listing);
    return names;
}

FILE *pam_fopen(const char *path, const char *mode) { return fopen(path, mode); }

int pam_rename(const char *from, const char *to) { return rename(from, to) == 0 ? 0 : errno; }

int pam_remove_file(const char *path) { return unlink(path) == 0 ? 0 : errno; }

int pam_make_dir(const char *path, unsigned mode) { return mkdir(path, (mode_t)mode) == 0 ? 0 : errno; }

int pam_open(const char *path, int flags, int mode) { return open(path, flags, mode); }

int pam_lstat(const char *path, struct stat *status) { return lstat(path, status); }

bool pam_modified(const char *path, struct timespec *modified) {
    struct stat status;
    if (lstat(path, &status) != 0) return false;
#ifdef __APPLE__
    *modified = status.st_mtimespec;
#else
    *modified = status.st_mtim;
#endif
    return true;
}
#else
/* Windows: the wide-character API with paths converted from UTF-8, so
 * names outside the ANSI code page work, as they do in Rust's std. Errors
 * are mapped to errno values (Rust shows the Windows text instead). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static wchar_t *wide_path(const char *path) {
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (size <= 0) return NULL;
    wchar_t *result = pam_xcalloc((size_t)size, sizeof *result);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, result, size);
    return result;
}

static char *utf8_path(const wchar_t *path) {
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, NULL, 0, NULL, NULL);
    if (size <= 0) return NULL;
    char *result = pam_xmalloc((size_t)size);
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, result, size, NULL, NULL);
    return result;
}

static int errno_of(DWORD code) {
    switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        return ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return EACCES;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return EEXIST;
    case ERROR_DIR_NOT_EMPTY:
        return ENOTEMPTY;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return ENOMEM;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return ENOSPC;
    default:
        return EIO;
    }
}

static DWORD attributes(const char *path) {
    wchar_t *name = wide_path(path);
    DWORD result = name ? GetFileAttributesW(name) : INVALID_FILE_ATTRIBUTES;
    free(name);
    return result;
}

/* Follows a reparse point the way stat does: opens the target. */
static bool followed(const char *path, BY_HANDLE_FILE_INFORMATION *information) {
    wchar_t *name = wide_path(path);
    if (!name) return false;
    HANDLE file = CreateFileW(name, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(name);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool ok = GetFileInformationByHandle(file, information) != 0;
    CloseHandle(file);
    return ok;
}

bool pam_exists(const char *path) {
    BY_HANDLE_FILE_INFORMATION information;
    return followed(path, &information);
}

bool pam_is_dir(const char *path) {
    BY_HANDLE_FILE_INFORMATION information;
    return followed(path, &information) && (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool pam_is_file(const char *path) {
    BY_HANDLE_FILE_INFORMATION information;
    return followed(path, &information) && !(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool pam_is_symlink(const char *path) {
    DWORD found = attributes(path);
    return found != INVALID_FILE_ATTRIBUTES && (found & FILE_ATTRIBUTE_REPARSE_POINT);
}

int pam_mkdir_all(const char *path, unsigned mode) {
    if (!path[0]) return 0;
    if (pam_is_dir(path)) return 0;
    char *parent = pam_path_parent(path);
    if (parent && parent[0]) {
        int error = pam_mkdir_all(parent, mode);
        if (error) {
            free(parent);
            return error;
        }
    }
    free(parent);
    wchar_t *name = wide_path(path);
    if (!name) return EINVAL;
    BOOL made = CreateDirectoryW(name, NULL);
    DWORD code = GetLastError();
    free(name);
    if (!made) {
        if (code == ERROR_ALREADY_EXISTS && pam_is_dir(path)) return 0;
        return errno_of(code);
    }
    return 0;
}

/* The ACL of the user's profile already keeps AppData private. */
int pam_mkdir_private(const char *path) { return pam_mkdir_all(path, 0700); }

static int remove_tree(const wchar_t *directory) {
    size_t length = wcslen(directory);
    wchar_t *pattern = pam_xcalloc(length + 3, sizeof *pattern);
    memcpy(pattern, directory, length * sizeof *pattern);
    wcscpy(pattern + length, L"\\*");
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) return errno_of(GetLastError());
    int result = 0;
    do {
        if (!wcscmp(found.cFileName, L".") || !wcscmp(found.cFileName, L"..")) continue;
        size_t name_length = wcslen(found.cFileName);
        wchar_t *child = pam_xcalloc(length + name_length + 2, sizeof *child);
        memcpy(child, directory, length * sizeof *child);
        child[length] = L'\\';
        memcpy(child + length + 1, found.cFileName, name_length * sizeof *child);
        bool is_directory = found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        /* A link (junction or symlink) is removed, never followed. */
        bool link = found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
        if (found.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
            SetFileAttributesW(child, found.dwFileAttributes & ~(DWORD)FILE_ATTRIBUTE_READONLY);
        if (is_directory && !link) {
            result = remove_tree(child);
            if (!result && !RemoveDirectoryW(child)) result = errno_of(GetLastError());
        } else if (is_directory) {
            if (!RemoveDirectoryW(child)) result = errno_of(GetLastError());
        } else if (!DeleteFileW(child)) {
            result = errno_of(GetLastError());
        }
        free(child);
    } while (!result && FindNextFileW(search, &found));
    FindClose(search);
    return result;
}

int pam_remove_dir_all(const char *path) {
    wchar_t *name = wide_path(path);
    if (!name) return EINVAL;
    DWORD found = GetFileAttributesW(name);
    int result = 0;
    if (found == INVALID_FILE_ATTRIBUTES) result = errno_of(GetLastError());
    else if (!(found & FILE_ATTRIBUTE_DIRECTORY)) result = DeleteFileW(name) ? 0 : errno_of(GetLastError());
    else if (found & FILE_ATTRIBUTE_REPARSE_POINT) result = RemoveDirectoryW(name) ? 0 : errno_of(GetLastError());
    else {
        result = remove_tree(name);
        if (!result && !RemoveDirectoryW(name)) result = errno_of(GetLastError());
    }
    free(name);
    return result;
}

static HANDLE open_file(const char *path, bool write, DWORD *error) {
    wchar_t *name = wide_path(path);
    if (!name) {
        *error = ERROR_INVALID_NAME;
        return INVALID_HANDLE_VALUE;
    }
    HANDLE file = write ? CreateFileW(name, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL)
                        : CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    *error = GetLastError();
    free(name);
    return file;
}

int pam_read_file(const char *path, size_t limit, pam_buf *output) {
    DWORD code;
    HANDLE file = open_file(path, false, &code);
    if (file == INVALID_HANDLE_VALUE) return errno_of(code);
    uint8_t chunk[65536];
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(file, chunk, sizeof chunk, &count, NULL)) {
            code = GetLastError();
            CloseHandle(file);
            return errno_of(code);
        }
        if (count == 0) break;
        if (output->length + count > limit) {
            CloseHandle(file);
            return EFBIG;
        }
        pam_buf_append(output, chunk, count);
    }
    CloseHandle(file);
    return 0;
}

static int write_all(HANDLE file, const void *bytes, size_t length) {
    const uint8_t *data = bytes;
    while (length) {
        DWORD count = 0, step = length > 0x40000000u ? 0x40000000u : (DWORD)length;
        if (!WriteFile(file, data, step, &count, NULL)) return errno_of(GetLastError());
        data += count, length -= count;
    }
    return 0;
}

int pam_write_file(const char *path, const void *bytes, size_t length) {
    DWORD code;
    HANDLE file = open_file(path, true, &code);
    if (file == INVALID_HANDLE_VALUE) return errno_of(code);
    int error = write_all(file, bytes, length);
    if (!CloseHandle(file) && !error) error = errno_of(GetLastError());
    return error;
}

/* std::env::temp_dir: GetTempPath2W where it exists (TMP, TEMP,
 * USERPROFILE, the Windows folder; SYSTEM gets its own), else GetTempPathW.
 * The trailing backslash stays, as in Rust. */
char *pam_temp_dir(void) {
    typedef DWORD(WINAPI * temp_path_fn)(DWORD, LPWSTR);
    temp_path_fn get = NULL;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    if (kernel) get = (temp_path_fn)(void (*)(void))GetProcAddress(kernel, "GetTempPath2W");
    if (!get) get = GetTempPathW;
    wchar_t buffer[MAX_PATH + 2];
    DWORD length = get(MAX_PATH + 2, buffer);
    char *path = length && length <= MAX_PATH + 1 ? utf8_path(buffer) : NULL;
    return path ? path : pam_strdup("C:\\Windows\\Temp\\");
}

char *pam_canonicalize(const char *path) {
    wchar_t *name = wide_path(path);
    if (!name) {
        errno = EINVAL;
        return NULL;
    }
    HANDLE file = CreateFileW(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(name);
    if (file == INVALID_HANDLE_VALUE) {
        errno = errno_of(GetLastError());
        return NULL;
    }
    wchar_t buffer[32768];
    DWORD length = GetFinalPathNameByHandleW(file, buffer, 32768, 0);
    CloseHandle(file);
    if (length == 0 || length >= 32768) {
        errno = EIO;
        return NULL;
    }
    /* Like Rust: the verbatim form (\\?\C:\…). */
    return utf8_path(buffer);
}

int pam_copy_file(const char *from, const char *to) {
    wchar_t *source = wide_path(from), *target = wide_path(to);
    int error = source && target ? (CopyFileW(source, target, FALSE) ? 0 : errno_of(GetLastError())) : EINVAL;
    free(source);
    free(target);
    if (error) errno = error;
    return error;
}

char *pam_current_exe(void) {
    wchar_t buffer[32768];
    DWORD length = GetModuleFileNameW(NULL, buffer, 32768);
    if (length == 0 || length >= 32768) return NULL;
    return utf8_path(buffer);
}

char **pam_list_dir(const char *path) {
    wchar_t *name = wide_path(path);
    if (!name) return NULL;
    size_t length = wcslen(name);
    wchar_t *pattern = pam_xcalloc(length + 3, sizeof *pattern);
    memcpy(pattern, name, length * sizeof *pattern);
    wcscpy(pattern + length, L"\\*");
    free(name);
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    free(pattern);
    if (search == INVALID_HANDLE_VALUE) return NULL;
    size_t count = 0, capacity = 16;
    char **names = pam_xcalloc(capacity + 1, sizeof *names);
    do {
        if (!wcscmp(found.cFileName, L".") || !wcscmp(found.cFileName, L"..")) continue;
        char *entry = utf8_path(found.cFileName);
        if (!entry) continue; /* not Unicode (unpaired surrogates): to_str fails */
        if (count == capacity) {
            capacity *= 2;
            names = pam_xrealloc(names, (capacity + 1) * sizeof *names);
        }
        names[count++] = entry;
        names[count] = NULL;
    } while (FindNextFileW(search, &found));
    FindClose(search);
    return names;
}

FILE *pam_fopen(const char *path, const char *mode) {
    wchar_t *name = wide_path(path), *wide_mode = wide_path(mode);
    FILE *file = name && wide_mode ? _wfopen(name, wide_mode) : NULL;
    if (!name || !wide_mode) errno = EINVAL;
    free(name);
    free(wide_mode);
    return file;
}

int pam_rename(const char *from, const char *to) {
    wchar_t *source = wide_path(from), *target = wide_path(to);
    int error = source && target
                    ? (MoveFileExW(source, target, MOVEFILE_REPLACE_EXISTING) ? 0 : errno_of(GetLastError()))
                    : EINVAL;
    free(source);
    free(target);
    if (error) errno = error;
    return error;
}

int pam_open(const char *path, int flags, int mode) {
    wchar_t *name = wide_path(path);
    if (!name) {
        errno = EINVAL;
        return -1;
    }
    int fd = _wopen(name, flags | _O_BINARY | _O_NOINHERIT, (mode & 0200) ? _S_IREAD | _S_IWRITE : _S_IREAD);
    free(name);
    return fd;
}

int pam_lstat(const char *path, struct stat *status) {
    wchar_t *name = wide_path(path);
    if (!name) {
        errno = EINVAL;
        return -1;
    }
    WIN32_FILE_ATTRIBUTE_DATA data;
    BOOL found = GetFileAttributesExW(name, GetFileExInfoStandard, &data);
    DWORD code = GetLastError();
    free(name);
    if (!found) {
        errno = errno_of(code);
        return -1;
    }
    memset(status, 0, sizeof *status);
    if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) status->st_mode = S_IFLNK | 0777;
    else if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) status->st_mode = S_IFDIR | 0777;
    else status->st_mode = S_IFREG | ((data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0666);
    status->st_size = (off_t)(((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow);
    return 0;
}

bool pam_modified(const char *path, struct timespec *modified) {
    wchar_t *name = wide_path(path);
    WIN32_FILE_ATTRIBUTE_DATA data;
    bool found = name && GetFileAttributesExW(name, GetFileExInfoStandard, &data);
    free(name);
    if (!found) return false;
    /* 100 ns ticks since 1601 to the Unix epoch. */
    uint64_t ticks = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
    int64_t since = (int64_t)(ticks - 116444736000000000ull);
    modified->tv_sec = (time_t)(since / 10000000);
    modified->tv_nsec = (long)(since % 10000000) * 100;
    if (modified->tv_nsec < 0) {
        modified->tv_sec--;
        modified->tv_nsec += 1000000000L;
    }
    return true;
}

int pam_remove_file(const char *path) {
    wchar_t *name = wide_path(path);
    int error = name ? (DeleteFileW(name) ? 0 : errno_of(GetLastError())) : EINVAL;
    free(name);
    if (error) errno = error;
    return error;
}

int pam_make_dir(const char *path, unsigned mode) {
    (void)mode;
    wchar_t *name = wide_path(path);
    int error = name ? (CreateDirectoryW(name, NULL) ? 0 : errno_of(GetLastError())) : EINVAL;
    free(name);
    if (error) errno = error;
    return error;
}
#endif

void pam_string_list_free(char **list) {
    if (!list) return;
    for (char **item = list; *item; item++) free(*item);
    free(list);
}

const char *pam_env(const char *name) { return getenv(name); }

/* Rust's `String::from_utf8_lossy`: each maximal invalid subpart becomes
 * U+FFFD. */
void pam_buf_utf8_lossy(pam_buf *buffer, const uint8_t *text, size_t length) {
    size_t index = 0, start = 0;
    while (index < length) {
        uint8_t first = text[index];
        if (first < 0x80) {
            index++;
            continue;
        }
        size_t width = 0;
        uint8_t low = 0x80, high = 0xbf;
        if (first >= 0xc2 && first <= 0xdf) width = 2;
        else if (first >= 0xe0 && first <= 0xef) {
            width = 3;
            if (first == 0xe0) low = 0xa0;
            if (first == 0xed) high = 0x9f;
        } else if (first >= 0xf0 && first <= 0xf4) {
            width = 4;
            if (first == 0xf0) low = 0x90;
            if (first == 0xf4) high = 0x8f;
        }
        size_t valid = 1;
        if (width) {
            while (valid < width && index + valid < length) {
                uint8_t next = text[index + valid];
                uint8_t lower = valid == 1 ? low : 0x80, upper = valid == 1 ? high : 0xbf;
                if (next < lower || next > upper) break;
                valid++;
            }
        }
        if (width && valid == width) {
            index += width;
            continue;
        }
        pam_buf_append(buffer, text + start, index - start);
        pam_buf_append(buffer, "\xef\xbf\xbd", 3);
        index += valid;
        start = index;
    }
    pam_buf_append(buffer, text + start, length - start);
}

bool pam_unicode_whitespace(uint32_t c) {
    return (c >= 0x09 && c <= 0x0d) || c == 0x20 || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

/* The scalar of the UTF-8 sequence at text[at, at + size). */
static uint32_t scalar_at(const uint8_t *text, size_t size) {
    if (size == 1) return text[0];
    uint32_t c = text[0] & (0x7f >> size);
    for (size_t index = 1; index < size; index++) c = (c << 6) | (text[index] & 0x3f);
    return c;
}

static size_t sequence_size(uint8_t lead) {
    return lead < 0x80 ? 1 : lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
}

void pam_trim(const char *text, size_t length, size_t *start, size_t *end) {
    const uint8_t *bytes = (const uint8_t *)text;
    size_t from = 0, to = length;
    while (from < to) {
        size_t size = sequence_size(bytes[from]);
        if (size > to - from || !pam_unicode_whitespace(scalar_at(bytes + from, size))) break;
        from += size;
    }
    while (to > from) {
        size_t lead = to - 1;
        while (lead > from && (bytes[lead] & 0xc0) == 0x80) lead--;
        if (!pam_unicode_whitespace(scalar_at(bytes + lead, to - lead))) break;
        to = lead;
    }
    *start = from;
    *end = to;
}

#ifndef _WIN32
static posix_spawnattr_t spawn_attributes;
static pthread_once_t spawn_once = PTHREAD_ONCE_INIT;

static void init_spawn_attributes(void) {
    posix_spawnattr_init(&spawn_attributes);
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigdefault(&spawn_attributes, &defaults);
    posix_spawnattr_setflags(&spawn_attributes, POSIX_SPAWN_SETSIGDEF);
}

const posix_spawnattr_t *pam_spawn_attributes(void) {
    pthread_once(&spawn_once, init_spawn_attributes);
    return &spawn_attributes;
}
#endif

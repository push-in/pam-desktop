/* media.rs: media sources, the disk cache, the play gate and the events. */
#include "pd_media.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#if defined(_WIN32)
#include <direct.h>
#include <sys/utime.h>
/* No symbolic links to skip and no mode on Windows. */
#define lstat stat
#define mkdir(path, mode) _mkdir(path)
#endif

#include "media_util.h"
#include "pd_hash.h"
#include "pd_keys.h"
#include "pd_props.h"
#include "pd_wiremap.h"

#define PROGRESS_INTERVAL_MS 250u
/* A hidden player keeps its decoder this long before it is released. */
#define HIDDEN_RELEASE_MS 5000u
/* A player that lost its autoplay grant is released after this long. */
#define UNGRANTED_RELEASE_MS 1500u
#define HYSTERESIS 0.2f
#define EPSILON 0.001f
#define DEFAULT_FILE_LIMIT ((uint64_t)2 * 1024 * 1024 * 1024)
#define MIN_BUDGET ((uint64_t)16 * 1024 * 1024)
#define MAX_BUDGET ((uint64_t)256 * 1024 * 1024)
/* Positions remembered per source for players released by visible autoplay. */
#define REMEMBERED_POSITIONS 64

/* The modification time of `st` (whole seconds on Windows). */
static struct timespec modified_time(const struct stat *st) {
#if defined(_WIN32)
    struct timespec t = {st->st_mtime, 0};
    return t;
#elif defined(__APPLE__)
    return st->st_mtimespec;
#else
    return st->st_mtim;
#endif
}

/* ---- SHA-256 (FIPS 180-4) ----------------------------------------------------------------- */

typedef struct sha256 {
    uint32_t state[8];
    uint64_t length;
    uint8_t block[64];
    size_t used;
} sha256;

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_init(sha256 *s) {
    static const uint32_t initial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->state, initial, sizeof initial);
    s->length = 0;
    s->used = 0;
}

static void sha256_block(sha256 *s, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->state[0], b = s->state[1], c = s->state[2], d = s->state[3], e = s->state[4], f = s->state[5],
             g = s->state[6], h = s->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->state[0] += a;
    s->state[1] += b;
    s->state[2] += c;
    s->state[3] += d;
    s->state[4] += e;
    s->state[5] += f;
    s->state[6] += g;
    s->state[7] += h;
}

static void sha256_update(sha256 *s, const uint8_t *data, size_t len) {
    s->length += len;
    while (len > 0) {
        size_t take = 64 - s->used < len ? 64 - s->used : len;
        memcpy(s->block + s->used, data, take);
        s->used += take;
        data += take;
        len -= take;
        if (s->used == 64) {
            sha256_block(s, s->block);
            s->used = 0;
        }
    }
}

static void sha256_hex_finish(sha256 *s, char out[65]) {
    uint64_t bits = s->length * 8;
    uint8_t pad = 0x80;
    sha256_update(s, &pad, 1);
    uint8_t zero = 0;
    while (s->used != 56) {
        sha256_update(s, &zero, 1);
    }
    uint8_t length[8];
    for (int i = 0; i < 8; i++) {
        length[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha256_update(s, length, 8);
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 4; j++) {
            uint8_t byte = (uint8_t)(s->state[i] >> (24 - 8 * j));
            out[i * 8 + j * 2] = digits[byte >> 4];
            out[i * 8 + j * 2 + 1] = digits[byte & 15];
        }
    }
    out[64] = '\0';
}

void pd_media_sha256_hex(const uint8_t *bytes, size_t length, char out[65]) {
    sha256 s;
    sha256_init(&s);
    sha256_update(&s, bytes, length);
    sha256_hex_finish(&s, out);
}

/* `file_sha256(path)`: false when the file cannot be read. */
static bool file_sha256(const char *path, char out[65]) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        return false;
    }
    sha256 s;
    sha256_init(&s);
    uint8_t *buffer = pd_xmalloc(64 * 1024);
    size_t n;
    while ((n = fread(buffer, 1, 64 * 1024, file)) > 0) {
        sha256_update(&s, buffer, n);
    }
    bool ok = !ferror(file);
    fclose(file);
    free(buffer);
    if (ok) {
        sha256_hex_finish(&s, out);
    }
    return ok;
}

/* ---- the clock ------------------------------------------------------------------------------ */

static uint64_t f64_as_u64(double value) {
    if (isnan(value) || value <= 0.0) {
        return 0;
    }
    if (value >= 18446744073709551616.0) {
        return UINT64_MAX;
    }
    return (uint64_t)value;
}

static void push_format(pd_string *out, const char *format, ...) __attribute__((format(printf, 2, 3)));

#include <stdarg.h>

static void push_format(pd_string *out, const char *format, ...) {
    char buffer[96];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    pd_string_push(out, buffer, (size_t)n);
}

void pd_media_format_clock(double seconds, pd_string *out) {
    uint64_t total = isfinite(seconds) ? f64_as_u64(seconds < 0.0 ? 0.0 : seconds) : 0;
    unsigned long long hours = total / 3600, minutes = total / 60 % 60, rest = total % 60;
    if (hours > 0) {
        push_format(out, "%llu:%02llu:%02llu", hours, minutes, rest);
    } else {
        push_format(out, "%llu:%02llu", minutes, rest);
    }
}

void pd_media_clock_text(int64_t format, double position, double duration, pd_string *out) {
    double remaining = ceil(duration - position - 1e-6);
    remaining = isnan(remaining) ? 0.0 : (remaining < 0.0 ? 0.0 : remaining); /* f64::max(0.0) */
    switch (format) {
    case 2: pd_media_format_clock(remaining, out); break;
    case 3:
        pd_media_format_clock(position, out);
        pd_string_push(out, " / ", 3);
        pd_media_format_clock(duration, out);
        break;
    case 4: pd_media_format_clock(duration, out); break;
    case 5: push_format(out, "%llu", (unsigned long long)f64_as_u64(remaining)); break;
    default: pd_media_format_clock(position, out); break;
    }
}

/* ---- the disk cache ---------------------------------------------------------------------- */

/* `cache_file(root, identity)`: `<root>/<sha256(identity)>.media`. */
static char *cache_file(const char *root, pd_str identity) {
    char hex[65], name[72];
    pd_media_sha256_hex((const uint8_t *)identity.ptr, identity.len, hex);
    snprintf(name, sizeof name, "%s.media", hex);
    return pd_mu_join_c(root, name);
}

static bool path_stat(const char *path, struct stat *st) { return path && stat(path, st) == 0; }

static bool is_file(const char *path) {
    struct stat st;
    return path_stat(path, &st) && S_ISREG(st.st_mode);
}

static bool is_fresh(const char *path, uint64_t limit, int64_t max_age_ms) {
    struct stat st;
    if (!path_stat(path, &st)) {
        return false;
    }
    uint64_t size = (uint64_t)st.st_size;
    if (!S_ISREG(st.st_mode) || size == 0 || size > limit) {
        return false;
    }
    if (max_age_ms <= 0) {
        return true;
    }
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    struct timespec modified = modified_time(&st);
    if (now.tv_sec < modified.tv_sec || (now.tv_sec == modified.tv_sec && now.tv_nsec < modified.tv_nsec)) {
        return false; /* `duration_since` errs */
    }
    /* age <= max_age, compared in nanoseconds without overflow. */
    int64_t seconds = (int64_t)(now.tv_sec - modified.tv_sec);
    long nanos = now.tv_nsec - modified.tv_nsec;
    if (nanos < 0) {
        seconds -= 1;
        nanos += 1000000000L;
    }
    int64_t max_seconds = max_age_ms / 1000;
    long max_nanos = (long)(max_age_ms % 1000) * 1000000L;
    return seconds < max_seconds || (seconds == max_seconds && nanos <= max_nanos);
}

/* `path.with_extension(extension)` for the cache names: the part after the
 * last '.' of the file name is replaced. malloc'd. */
static char *with_extension(const char *path, const char *extension) {
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    const char *dot = strrchr(name, '.');
    size_t stem = dot && dot != name ? (size_t)(dot - path) : strlen(path);
    size_t ext = strlen(extension);
    char *out = pd_xmalloc(stem + 1 + ext + 1);
    memcpy(out, path, stem);
    out[stem] = '.';
    memcpy(out + stem + 1, extension, ext + 1);
    return out;
}

typedef struct cached {
    struct timespec modified;
    uint64_t size;
    char *path;
} cached;

static bool newer(const cached *a, const cached *b) {
    return a->modified.tv_sec > b->modified.tv_sec ||
           (a->modified.tv_sec == b->modified.tv_sec && a->modified.tv_nsec > b->modified.tv_nsec);
}

/* Deletes the oldest cached files beyond `budget`, sparing pinned files and
 * the newest one. */
static void trim_cache(const char *root, uint64_t budget) {
    DIR *dir = opendir(root);
    if (!dir) {
        return;
    }
    cached *files = NULL;
    size_t len = 0, cap = 0;
    struct dirent *item;
    while ((item = readdir(dir)) != NULL) {
        const char *name = item->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        const char *dot = strrchr(name, '.');
        if (!dot || dot == name || strcmp(dot, ".media") != 0) {
            continue;
        }
        char *path = pd_mu_join_c(root, name);
        /* `DirEntry::metadata` does not follow links. */
        struct stat st;
        if (lstat(path, &st) != 0) {
            free(path);
            continue;
        }
        cached file = {modified_time(&st), (uint64_t)st.st_size, path};
        PD_VEC_PUSH(files, len, cap, file);
    }
    closedir(dir);
    /* Stable sort, newest first. */
    for (size_t i = 1; i < len; i++) {
        cached current = files[i];
        size_t j = i;
        while (j > 0 && newer(&current, &files[j - 1])) {
            files[j] = files[j - 1];
            j--;
        }
        files[j] = current;
    }
    uint64_t total = 0;
    for (size_t i = 0; i < len; i++) {
        total = total + files[i].size < total ? UINT64_MAX : total + files[i].size;
        if (i > 0 && total > budget) {
            char *pin = with_extension(files[i].path, "pin");
            struct stat st;
            bool pinned = stat(pin, &st) == 0;
            free(pin);
            if (!pinned) {
                unlink(files[i].path);
                total = total > files[i].size ? total - files[i].size : 0;
            }
        }
    }
    for (size_t i = 0; i < len; i++) {
        free(files[i].path);
    }
    free(files);
}

/* `create_dir_all(root)`. */
static bool create_dir_all(const char *root) {
    char *path = pd_xstrndup(root, strlen(root));
    bool ok = true;
    for (char *p = path + 1; *p && ok; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(path, 0777) != 0 && errno != EEXIST) {
                ok = false;
            }
            *p = '/';
        }
    }
    if (ok && *path && mkdir(path, 0777) != 0 && errno != EEXIST) {
        ok = false;
    }
    struct stat st;
    ok = ok && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    free(path);
    return ok;
}

typedef void (*progress_fn)(void *context, uint64_t loaded, uint64_t total);

/* `download(client, root, url, target, limit, cancel, progress)`: true with
 * the stored size, else false with a static message. */
static bool download(const pd_http *http, const char *root, const char *url, const char *target,
                     uint64_t limit, const atomic_bool *cancel, progress_fn progress, void *context,
                     uint64_t *written_out, const char **error) {
    static const pam_http_header accept = {"Accept", "video/*,audio/*,application/octet-stream"};
    pam_http_request request = pd_http_get(url);
    request.headers = &accept;
    request.header_count = 1;
    request.connect_timeout_ms = 10000;
    request.read_timeout_ms = 30000;
    request.follow_redirects = true;
    pam_http_response response;
    memset(&response, 0, sizeof response);
    *error = "Media cache failed.";
    char *send_error = NULL;
    if (http->client->send(http->client, &request, NULL, NULL, cancel, &response, &send_error) != 0) {
        free(send_error);
        return false;
    }
    bool ok = false;
    char *partial = NULL;
    FILE *output = NULL;
    if (response.status < 200 || response.status >= 300) {
        /* Formatted per call on the worker; the message is copied at once. */
        static _Thread_local char message[64];
        snprintf(message, sizeof message, "Media request failed with HTTP %u.", (unsigned)response.status);
        *error = message;
        goto done;
    }
    uint64_t declared = response.has_content_length ? response.content_length : 0;
    if (declared > limit) {
        *error = "Media exceeds its cache size limit.";
        goto done;
    }
    if (!create_dir_all(root)) {
        goto done;
    }
    char id[37], name[64];
    pd_uuid(id);
    snprintf(name, sizeof name, "download-%s.tmp", id);
    partial = pd_mu_join_c(root, name);
    output = fopen(partial, "wb");
    if (!output) {
        goto done;
    }
    /* `copy_bounded` */
    uint8_t *buffer = pd_xmalloc(64 * 1024);
    uint64_t total = 0, last = 0;
    bool copied = false;
    for (;;) {
        if (atomic_load_explicit(cancel, memory_order_relaxed)) {
            break;
        }
        char *read_error = NULL;
        long count = http->body_read(response.body, buffer, 64 * 1024, &read_error);
        if (count < 0) {
            free(read_error);
            break;
        }
        if (count == 0) {
            copied = true;
            break;
        }
        total += (uint64_t)count;
        if (total > limit) {
            *error = "Media exceeds its cache size limit.";
            break;
        }
        if (fwrite(buffer, 1, (size_t)count, output) != (size_t)count) {
            break;
        }
        /* One report per 256 KiB keeps the bridge quiet. */
        if (total - last >= 256 * 1024) {
            last = total;
            progress(context, total, declared);
        }
    }
    free(buffer);
    bool closed = fclose(output) == 0;
    output = NULL;
    if (!copied || !closed) {
        goto done;
    }
    if (total == 0 || (declared > 0 && declared != total)) {
        goto done;
    }
    if (rename(partial, target) != 0) {
        goto done;
    }
    *written_out = total;
    ok = true;
done:
    if (output) {
        fclose(output);
    }
    if (!ok && partial) {
        unlink(partial);
    }
    free(partial);
    http->response_free(&response);
    return ok;
}

/* ---- the controller state --------------------------------------------------------------- */

typedef enum stage { STAGE_IDLE = 0, STAGE_CACHING, STAGE_LOADED, STAGE_RELEASED } stage;

/* `MediaState`. */
typedef struct media_state {
    pam_desktop_media_source_kind source_kind;
    pd_string source;
    bool playing;
    uint32_t seek_serial;
    double seek_position;
    bool controls, looping, muted;
    float volume, rate;
    pam_desktop_image_fit fit;
} media_state;

typedef struct player {
    pd_string source;
    stage stage;
    pam_desktop_media_source_kind resolved_kind; /* NONE: None */
    pd_string resolved;
    uint64_t ticket;
    pd_cancel *cancel;
    bool requested;
    bool has_autoplay, autoplay;
    uint32_t seek_serial;
    double seek_position;
    bool has_current_time;
    double current_time;
    bool has_ready;
    double ready;
    double position;
    bool has_hidden_since;
    uint64_t hidden_since;
    bool granted;
    bool has_ungranted_since;
    uint64_t ungranted_since;
    bool progress_armed;
    bool has_pushed;
    media_state pushed;
    bool rendered;
    pd_string cache_signature;
    bool dirty;
} player;

typedef struct binding {
    bool has_clock;
    pd_string clock;
    int64_t clock_format;
    bool has_progress;
    pd_string progress;
    float fraction;
} binding;

typedef struct remembered {
    pd_string source;
    double position;
} remembered;

typedef struct media {
    pd_media_environment environment;
    pd_idmap players;  /* player * */
    pd_idmap bindings; /* binding * */
    pd_worker_pool *pool;
    uint64_t next_ticket;
    remembered *remembered;
    size_t remembered_len, remembered_cap;
    pd_poster_change *posters;
    size_t poster_len, poster_cap;
    bool dirty;
    bool autoplay_dirty;
} media;

static player *player_new(void) {
    player *p = pd_xcalloc(1, sizeof *p);
    p->cancel = pd_cancel_new();
    p->granted = true;
    p->dirty = true;
    return p;
}

static void player_free(player *p) {
    if (!p) {
        return;
    }
    pd_string_free(&p->source);
    pd_string_free(&p->resolved);
    pd_cancel_release(p->cancel);
    pd_string_free(&p->pushed.source);
    pd_string_free(&p->cache_signature);
    free(p);
}

static void binding_free(binding *b) {
    if (!b) {
        return;
    }
    pd_string_free(&b->clock);
    pd_string_free(&b->progress);
    free(b);
}

static player *find_player(media *m, uint64_t id) {
    player **p = pd_idmap_get(&m->players, id);
    return p ? *p : NULL;
}

static binding *find_binding(media *m, uint64_t id) {
    binding **b = pd_idmap_get(&m->bindings, id);
    return b ? *b : NULL;
}

static bool remove_binding(media *m, uint64_t id) {
    binding *b;
    if (pd_idmap_remove(&m->bindings, id, &b)) {
        binding_free(b);
        return true;
    }
    return false;
}

static void set_string(pd_string *s, pd_str text) {
    s->len = 0;
    pd_string_push_str(s, text);
}

static void poster(media *m, uint64_t id, bool hidden) {
    pd_poster_change change = {id, hidden};
    PD_VEC_PUSH(m->posters, m->poster_len, m->poster_cap, change);
}

/* `player.resolved = None`. */
static void clear_resolved(player *p) {
    p->resolved_kind = PAM_DESKTOP_MEDIA_SOURCE_NONE;
    p->resolved.len = 0;
}

static void set_resolved(player *p, pam_desktop_media_source_kind kind, pd_str source) {
    p->resolved_kind = kind;
    set_string(&p->resolved, source);
}

pd_controller *pd_media_new_with(pd_media_environment environment) {
    media *m = pd_xcalloc(1, sizeof *m);
    m->environment = environment;
    pd_idmap_init(&m->players, sizeof(player *));
    pd_idmap_init(&m->bindings, sizeof(binding *));
    m->pool = pd_worker_pool_new("pam-media-cache", 2);
    m->next_ticket = 1;
    return (pd_controller *)m;
}

pd_controller *pd_media_new(const pd_controller_env *env) {
    pd_media_environment environment;
    memset(&environment, 0, sizeof environment);
    const pd_directories *d = env->directories;
    environment.cache_root = pd_mu_join_c(d ? d->cache : "", "pam-media-v1");
    environment.files_root = pd_mu_join_c(d ? d->data : "", "pam-files");
    const char *assets = d && d->assets ? d->assets : "";
    environment.assets = pd_xstrndup(assets, strlen(assets));
    if (env->http) {
        environment.http = *env->http;
    }
    environment.inbox = env->inbox ? pd_inbox_retain(env->inbox) : NULL;
    return pd_media_new_with(environment);
}

void pd_media_free(pd_controller *self) {
    media *m = (media *)self;
    if (!m) {
        return;
    }
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&m->players, &position, &id, &value)) {
        player *p = *(player **)value;
        pd_cancel_set(p->cancel);
        player_free(p);
    }
    pd_worker_pool_free(m->pool);
    position = 0;
    while (pd_idmap_next(&m->bindings, &position, &id, &value)) {
        binding_free(*(binding **)value);
    }
    pd_idmap_free(&m->players);
    pd_idmap_free(&m->bindings);
    for (size_t i = 0; i < m->remembered_len; i++) {
        pd_string_free(&m->remembered[i].source);
    }
    free(m->remembered);
    free(m->posters);
    free(m->environment.cache_root);
    free(m->environment.files_root);
    free(m->environment.assets);
    if (m->environment.inbox) {
        pd_inbox_release(m->environment.inbox);
    }
    free(m);
}

pd_poster_change *pd_media_take_poster_changes(pd_controller *self, size_t *count) {
    media *m = (media *)self;
    pd_poster_change *list = m->posters;
    *count = m->poster_len;
    m->posters = NULL;
    m->poster_len = m->poster_cap = 0;
    return list;
}

static void emit_map(pd_ctx *ctx, uint64_t id, uint16_t marker, uint16_t kind, pd_wiremap *map) {
    size_t len;
    uint8_t *payload = pd_wiremap_encode(map, &len);
    pd_ctx_emit_if(ctx, id, marker, kind, payload, len);
    free(payload);
    pd_wiremap_free(map);
}

static void emit_message(pd_ctx *ctx, uint64_t id, uint16_t marker, uint16_t kind, pd_str message) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "message", message);
    emit_map(ctx, id, marker, kind, &map);
}

static void emit_load_start(pd_ctx *ctx, uint64_t id) {
    pd_ctx_emit_if(ctx, id, PD_KEY_ON_MEDIA_LOAD_START, PD_EVENT_MEDIA_LOAD_START, NULL, 0);
}

static int64_t saturating_i64(uint64_t value) { return value > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)value; }

static void cache_event(pd_ctx *ctx, uint64_t id, uint16_t marker, uint16_t kind, pd_str key, uint64_t loaded,
                        uint64_t total, bool disk) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "key", key);
    pd_wiremap_insert_integer(&map, "loaded", saturating_i64(loaded));
    pd_wiremap_insert_integer(&map, "total", saturating_i64(total));
    pd_wiremap_insert_boolean(&map, "disk", disk);
    emit_map(ctx, id, marker, kind, &map);
}

static pam_desktop_image_fit fit_of(pd_props props) {
    switch (pd_props_integer_or(props, PD_KEY_IMAGE_FIT, 1)) {
    case 2: return PAM_DESKTOP_IMAGE_FIT_CONTAIN;
    case 3: return PAM_DESKTOP_IMAGE_FIT_FILL;
    case 4:
    case 5: return PAM_DESKTOP_IMAGE_FIT_CENTER;
    default: return PAM_DESKTOP_IMAGE_FIT_COVER;
    }
}

static void push(media *m, pd_ctx *ctx, uint64_t id);
static void resolve(media *m, pd_ctx *ctx, uint64_t id);

/* ---- changes -------------------------------------------------------------------------------- */

void pd_media_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    media *m = (media *)self;
    uint64_t id = change->id;
    bool binding_key = change->kind == PD_CHANGE_UPDATED &&
                       (change->key == PD_KEY_MEDIA_CLOCK || change->key == PD_KEY_MEDIA_CLOCK_FORMAT ||
                        change->key == PD_KEY_MEDIA_PROGRESS);
    if (change->kind == PD_CHANGE_CREATED && change->node_kind == PD_KIND_MEDIA) {
        player *p = player_new(), *previous;
        if (pd_idmap_insert(&m->players, id, &p, &previous)) {
            player_free(previous);
        }
        m->dirty = true;
    } else if (change->kind == PD_CHANGE_REMOVED && change->node_kind == PD_KIND_MEDIA) {
        player *p;
        if (pd_idmap_remove(&m->players, id, &p)) {
            pd_cancel_set(p->cancel);
            pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_MEDIA_PROGRESS, id));
            pd_timers_cancel(ctx->timers, pd_timer_make(PD_TIMER_MEDIA_RELEASE, id));
            player_free(p);
        }
    } else if (change->kind == PD_CHANGE_REMOVED) {
        remove_binding(m, id);
    } else if (change->kind == PD_CHANGE_CREATED || binding_key) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            return;
        }
        pd_props props = pd_scene_node_props(node);
        pd_str clock, progress;
        bool has_clock = pd_props_text(props, PD_KEY_MEDIA_CLOCK, &clock) && clock.len > 0;
        bool has_progress = pd_props_text(props, PD_KEY_MEDIA_PROGRESS, &progress) && progress.len > 0;
        if (!has_clock && !has_progress) {
            if (remove_binding(m, id)) {
                /* The node owns its text and scale again. */
                pd_scene_set_style_overlay(ctx->scene, id, PD_STYLE_LAYER_PRESENTER, NULL);
                pd_motion_values values = pd_scene_motion(ctx->scene, id);
                pd_motion_values_set(&values, PD_MOTION_SCALE_X, false, 0.0f);
                pd_scene_set_motion(ctx->scene, id, values);
            }
            return;
        }
        binding *b = pd_xcalloc(1, sizeof *b), *previous;
        b->has_clock = has_clock;
        if (has_clock) {
            pd_string_push_str(&b->clock, clock);
            b->clock_format = pd_props_integer_or(props, PD_KEY_MEDIA_CLOCK_FORMAT, 1);
        }
        b->has_progress = has_progress;
        if (has_progress) {
            pd_string_push_str(&b->progress, progress);
        }
        if (pd_idmap_insert(&m->bindings, id, &b, &previous)) {
            binding_free(previous);
        }
    } else if (change->kind == PD_CHANGE_UPDATED || change->kind == PD_CHANGE_FRAME) {
        player *p = find_player(m, id);
        if (p) {
            p->dirty = true;
            m->dirty = true;
        }
    }
}

/* Applies the properties of a player. */
static void sync_player(media *m, pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    pd_str source = pd_mu_trim(pd_props_text_or_empty(props, PD_KEY_MEDIA_SOURCE));
    bool autoplay = pd_props_flag_or(props, PD_KEY_MEDIA_AUTO_PLAY, false);
    double current_time = (double)pd_maxf(pd_props_number_or(props, PD_KEY_MEDIA_CURRENT_TIME, 0.0f), 0.0f);
    bool idle_surface = pd_props_flag_or(props, PD_KEY_MEDIA_IDLE_SURFACE, false);
    pd_string signature = {NULL, 0, 0};
    char number[32];
    int n = snprintf(number, sizeof number, "%lld|", (long long)pd_props_integer_or(props, PD_KEY_MEDIA_CACHE_POLICY, 1));
    pd_string_push(&signature, number, (size_t)n);
    pd_string_push_str(&signature, pd_props_text_or_empty(props, PD_KEY_MEDIA_CACHE_KEY));
    bool streaming = pd_props_flag_or(props, PD_KEY_MEDIA_CACHE_STREAMING, false) ||
                     pd_props_flag_or(props, PD_KEY_MEDIA_CACHE_DOWNLOAD_WHILE_PLAYING, false);
    n = snprintf(number, sizeof number, "|%lld|%s|", (long long)pd_props_integer_or(props, PD_KEY_MEDIA_CACHE_MAX_AGE_MS, 0),
                 streaming ? "true" : "false");
    pd_string_push(&signature, number, (size_t)n);
    n = snprintf(number, sizeof number, "%lld", (long long)pd_props_integer_or(props, PD_KEY_MEDIA_CACHE_MAX_BYTES, 0));
    pd_string_push(&signature, number, (size_t)n);
    player *p = find_player(m, id);
    if (!p) {
        pd_string_free(&signature);
        return;
    }
    p->dirty = false;
    /* The intent follows the property only when the property changes: a
     * pause made with the native controls survives unrelated updates. */
    if (!p->has_autoplay || p->autoplay != autoplay) {
        p->has_autoplay = true;
        p->autoplay = autoplay;
        p->requested = autoplay;
    }
    if (!p->has_current_time || p->current_time != current_time) {
        bool first = !p->has_current_time;
        p->has_current_time = true;
        p->current_time = current_time;
        if (!first || current_time > 0.0) {
            p->seek_serial += 1;
            p->seek_position = current_time;
            p->position = current_time;
        }
    }
    bool source_changed = !pd_str_eq(source, pd_string_view(&p->source));
    bool reload = source_changed ||
                  (!pd_str_eq(pd_string_view(&signature), pd_string_view(&p->cache_signature)) && p->stage != STAGE_IDLE);
    pd_string_free(&p->cache_signature);
    p->cache_signature = signature;
    if (reload) {
        pd_cancel_set(p->cancel);
        pd_cancel_release(p->cancel);
        p->cancel = pd_cancel_new();
        p->ticket = m->next_ticket++;
        if (source_changed) {
            p->position = current_time;
            p->seek_serial += 1;
            p->seek_position = current_time;
        }
        set_string(&p->source, source);
        clear_resolved(p);
        p->has_ready = false;
        p->stage = STAGE_IDLE;
        if (p->rendered) {
            p->rendered = false;
            poster(m, id, false);
        }
        if (source.len > 0 && !idle_surface) {
            resolve(m, ctx, id);
        }
    } else if (idle_surface && p->stage != STAGE_IDLE) {
        /* The surface stays mounted with nothing behind it. */
        pd_cancel_set(p->cancel);
        p->stage = STAGE_IDLE;
        clear_resolved(p);
        p->has_ready = false;
        p->position = current_time;
        if (p->rendered) {
            p->rendered = false;
            poster(m, id, false);
        }
    } else if (!idle_surface && p->stage == STAGE_IDLE && p->source.len > 0 &&
               p->resolved_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE && p->has_pushed &&
               p->pushed.source_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE) {
        resolve(m, ctx, id);
    }
    m->autoplay_dirty = true;
    push(m, ctx, id);
}

void pd_media_after_commit(pd_controller *self, pd_ctx *ctx) {
    media *m = (media *)self;
    if (pd_idmap_len(&m->players) > 0) {
        /* Routes and tabs may have covered or revealed players. */
        m->autoplay_dirty = true;
    }
    if (m->dirty) {
        m->dirty = false;
        uint64_t *ids = pd_xmalloc(sizeof(uint64_t) * (pd_idmap_len(&m->players) + 1));
        size_t count = 0, position = 0;
        uint64_t id;
        void *value;
        while (pd_idmap_next(&m->players, &position, &id, &value)) {
            if ((*(player **)value)->dirty) {
                ids[count++] = id;
            }
        }
        for (size_t i = 0; i < count; i++) {
            sync_player(m, ctx, ids[i]);
        }
        free(ids);
    }
    pd_media_evaluate(self, ctx);
}

void pd_media_on_scroll(pd_controller *self) {
    media *m = (media *)self;
    m->autoplay_dirty = pd_idmap_len(&m->players) > 0;
}

/* ---- resolving ------------------------------------------------------------------------------ */

static void fail(pd_ctx *ctx, uint64_t id, player *p, const char *message) {
    p->stage = STAGE_IDLE;
    clear_resolved(p);
    emit_message(ctx, id, PD_KEY_ON_MEDIA_ERROR, PD_EVENT_MEDIA_ERROR, pd_str_c(message));
}

/* `local(player, ctx, path, escaped)`: takes `path` (NULL for None).
 * `nul`: the path had a NUL byte, which no file name has. */
static void local(pd_ctx *ctx, uint64_t id, player *p, char *path, bool nul, const char *escaped) {
    if (!path) {
        fail(ctx, id, p, escaped);
    } else if (!nul && is_file(path)) {
        set_resolved(p, PAM_DESKTOP_MEDIA_SOURCE_FILE, pd_str_c(path));
        p->stage = STAGE_LOADED;
        emit_load_start(ctx, id);
    } else {
        fail(ctx, id, p, "Media does not exist.");
    }
    free(path);
}

typedef struct cache_job {
    pd_http http;
    pd_inbox *inbox;
    char *root;
    char *source;
    char *file;
    uint64_t limit;
    uint64_t budget;
    pd_cancel *cancel;
    uint64_t node;
    uint64_t ticket;
    bool wants_progress;
    bool pin;
    char *checksum;
} cache_job;

static void job_progress(void *context, uint64_t loaded, uint64_t total) {
    cache_job *job = context;
    if (job->wants_progress) {
        pd_inbound *item = pd_inbound_new(PD_INBOUND_MEDIA_PROGRESS);
        item->node = job->node;
        item->ticket = job->ticket;
        item->loaded = loaded;
        item->total = total;
        pd_inbox_post(job->inbox, item);
    }
}

static void cache_run(void *data, bool cancelled) {
    cache_job *job = data;
    uint64_t written = 0;
    const char *error = "Media cache failed.";
    if (cancelled) {
        pd_cancel_set(job->cancel); /* the pool was dropped: nobody waits for it */
    }
    bool ok = !cancelled && download(&job->http, job->root, job->source, job->file, job->limit, &job->cancel->flag, job_progress,
                       job, &written, &error);
    /* A file that is not the one the application expects is not kept. */
    if (ok && job->checksum[0]) {
        char hex[65];
        if (!file_sha256(job->file, hex) || strcmp(hex, job->checksum) != 0) {
            unlink(job->file);
            ok = false;
            error = "Media checksum verification failed.";
        }
    }
    if (ok) {
        if (job->pin) {
            char *pin = with_extension(job->file, "pin");
            FILE *f = fopen(pin, "wb");
            if (f) {
                fclose(f);
            }
            free(pin);
        }
        trim_cache(job->root, job->budget);
    }
    if (!pd_cancel_is_set(job->cancel)) {
        pd_inbound *item = pd_inbound_new(PD_INBOUND_MEDIA_STORED);
        item->node = job->node;
        item->ticket = job->ticket;
        item->ok = ok;
        if (ok) {
            item->size = written;
            item->text_len = strlen(job->file);
            item->text = pd_xstrndup(job->file, item->text_len);
        } else {
            item->text_len = strlen(error);
            item->text = pd_xstrndup(error, item->text_len);
        }
        pd_inbox_post(job->inbox, item);
    }
    pd_inbox_release(job->inbox);
    pd_cancel_release(job->cancel);
    free(job->root);
    free(job->source);
    free(job->file);
    free(job->checksum);
    free(job);
}

static void touch(const char *path) {
#if defined(_WIN32)
    _utime(path, NULL); /* both times to now: Windows has no UTIME_OMIT */
#else
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        struct timespec times[2] = {{0, UTIME_OMIT}, {0, UTIME_NOW}};
        futimens(fd, times);
        close(fd);
    }
#endif
}

/* Turns the source string into something the backend can open, going
 * through the disk cache when the policy asks for it. */
static void resolve(media *m, pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    int64_t policy = pd_props_integer_or(props, PD_KEY_MEDIA_CACHE_POLICY, 1);
    pd_str key = pd_props_text_or_empty(props, PD_KEY_MEDIA_CACHE_KEY);
    int64_t max_age = pd_props_integer_or(props, PD_KEY_MEDIA_CACHE_MAX_AGE_MS, 0);
    bool streaming = pd_props_flag_or(props, PD_KEY_MEDIA_CACHE_STREAMING, false) ||
                     pd_props_flag_or(props, PD_KEY_MEDIA_CACHE_DOWNLOAD_WHILE_PLAYING, false);
    int64_t max_bytes_value = pd_props_integer_or(props, PD_KEY_MEDIA_CACHE_MAX_BYTES, 0);
    uint64_t max_bytes = max_bytes_value < 0 ? 0 : (uint64_t)max_bytes_value;
    bool pin = pd_props_flag_or(props, PD_KEY_MEDIA_CACHE_PIN_OFFLINE, false);
    char *checksum = pd_mu_ascii_lowercase(pd_props_text_or_empty(props, PD_KEY_MEDIA_CACHE_CHECKSUM));
    bool wants_progress = pd_scene_node_handles(node, PD_KEY_ON_MEDIA_CACHE_PROGRESS);
    player *p = find_player(m, id);
    if (!p) {
        free(checksum);
        return;
    }
    char *source_copy = pd_xstrndup(p->source.ptr ? p->source.ptr : "", p->source.len);
    pd_str source = pd_str_make(source_copy, p->source.len);
    char *lower = pd_mu_ascii_lowercase(source);
    pd_str low = pd_str_make(lower, source.len);
    if (pd_mu_starts_with(low, "https://") || pd_mu_starts_with(low, "http://")) {
        pd_str identity = key.len == 0 ? source : key;
        char hex[65];
        pd_string cache_key = {NULL, 0, 0};
        if (pd_str_eq(identity, source)) {
            pd_media_sha256_hex((const uint8_t *)source.ptr, source.len, hex);
            pd_string_push(&cache_key, hex, 64);
        } else {
            pd_string_push_str(&cache_key, identity);
        }
        pd_str ckey = pd_string_view(&cache_key);
        char *file = cache_file(m->environment.cache_root, identity);
        uint64_t limit = max_bytes > 0 ? max_bytes : DEFAULT_FILE_LIMIT;
        uint64_t budget = max_bytes > 0 ? max_bytes : MAX_BUDGET;
        budget = budget < MIN_BUDGET ? MIN_BUDGET : budget > MAX_BUDGET ? MAX_BUDGET : budget;
        if (policy < 3) {
            set_resolved(p, PAM_DESKTOP_MEDIA_SOURCE_URL, source);
            p->stage = STAGE_LOADED;
            emit_load_start(ctx, id);
            goto remote_done;
        }
        bool fresh = is_fresh(file, limit, max_age);
        bool stored = is_file(file);
        /* Cache first, except "network first", which always asks the network. */
        if (fresh && policy != 6) {
            /* A hit refreshes the file's place in the least-recently-used order. */
            touch(file);
            cache_event(ctx, id, PD_KEY_ON_MEDIA_CACHE_HIT, PD_EVENT_MEDIA_CACHE_HIT, ckey, 0, 0, true);
            set_resolved(p, PAM_DESKTOP_MEDIA_SOURCE_FILE, pd_str_c(file));
            p->stage = STAGE_LOADED;
            emit_load_start(ctx, id);
            goto remote_done;
        }
        if (policy == 8 && stored) {
            /* Stale while revalidate: play the old file now, refresh it behind. */
            cache_event(ctx, id, PD_KEY_ON_MEDIA_CACHE_HIT, PD_EVENT_MEDIA_CACHE_HIT, ckey, 0, 0, true);
            set_resolved(p, PAM_DESKTOP_MEDIA_SOURCE_FILE, pd_str_c(file));
            p->stage = STAGE_LOADED;
            emit_load_start(ctx, id);
        }
        cache_event(ctx, id, PD_KEY_ON_MEDIA_CACHE_MISS, PD_EVENT_MEDIA_CACHE_MISS, ckey, 0, 0, false);
        if (policy == 7) {
            fail(ctx, id, p, "Media is not available in the local cache.");
            goto remote_done;
        }
        if (!m->environment.http.client) {
            fail(ctx, id, p, "Media cache failed.");
            goto remote_done;
        }
        if (p->resolved_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE) {
            if (streaming) {
                set_resolved(p, PAM_DESKTOP_MEDIA_SOURCE_URL, source);
                p->stage = STAGE_LOADED;
                emit_load_start(ctx, id);
            } else {
                p->stage = STAGE_CACHING;
            }
        }
        cache_job *job = pd_xcalloc(1, sizeof *job);
        job->http = m->environment.http;
        job->inbox = pd_inbox_retain(m->environment.inbox);
        job->root = pd_xstrndup(m->environment.cache_root, strlen(m->environment.cache_root));
        job->source = pd_mu_dup(source);
        job->file = file;
        file = NULL;
        job->limit = limit;
        job->budget = budget;
        job->cancel = pd_cancel_retain(p->cancel);
        job->node = id;
        job->ticket = p->ticket;
        job->wants_progress = wants_progress;
        job->pin = pin;
        job->checksum = checksum;
        checksum = NULL;
        pd_worker_pool_run(m->pool, cache_run, job);
    remote_done:
        free(file);
        pd_string_free(&cache_key);
    } else if (pd_mu_starts_with(low, "pam-file://")) {
        local(ctx, id, p, pd_files_resolve_uri(m->environment.files_root, source), false,
              "Media path escapes the application sandbox");
    } else if (pd_mu_starts_with(low, "asset://")) {
        pd_str relative = pd_str_make(source.ptr + 8, source.len - 8);
        bool valid = relative.len > 0 && !pd_mu_contains_any(relative, "\\\0?#:", 5);
        for (size_t start = 0; valid;) {
            const char *slash = memchr(relative.ptr + start, '/', relative.len - start);
            size_t end = slash ? (size_t)(slash - relative.ptr) : relative.len;
            pd_str segment = pd_str_make(relative.ptr + start, end - start);
            valid = segment.len > 0 && !pd_str_eq_c(segment, ".") && !pd_str_eq_c(segment, "..");
            if (!slash) {
                break;
            }
            start = end + 1;
        }
        char *path = valid ? pd_mu_path_join(m->environment.assets, strlen(m->environment.assets), relative.ptr,
                                             relative.len)
                           : NULL;
        local(ctx, id, p, path, false, "Media source is invalid.");
    } else if (pd_mu_starts_with(low, "file://")) {
        pd_str path = pd_str_make(source.ptr + 7, source.len - 7);
        if (pd_mu_starts_with(path, "localhost")) {
            path = pd_str_make(path.ptr + 9, path.len - 9);
        }
        local(ctx, id, p, path.len > 0 && path.ptr[0] == '/' ? pd_mu_dup(path) : NULL,
              memchr(path.ptr, '\0', path.len) != NULL, "Media source is invalid.");
    } else if (pd_mu_find(source, "://", 3)) {
        fail(ctx, id, p, "Media source is invalid.");
    } else if (source.len > 0 && source.ptr[0] == '/') {
        /* Desktop applications hand out absolute paths (file dialogs, drops). */
        local(ctx, id, p, pd_mu_dup(source), memchr(source.ptr, '\0', source.len) != NULL,
              "Media source is invalid.");
    } else {
        local(ctx, id, p, pd_files_resolve(m->environment.files_root, source, NULL), false,
              "Media path escapes the application sandbox");
    }
    free(lower);
    free(source_copy);
    free(checksum);
}

/* `cache_key(ctx, id)`. */
static void cache_key_of(media *m, pd_ctx *ctx, uint64_t id, pd_string *out) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    pd_str authored = node ? pd_props_text_or_empty(pd_scene_node_props(node), PD_KEY_MEDIA_CACHE_KEY) : pd_str_make("", 0);
    if (authored.len > 0) {
        pd_string_push_str(out, authored);
        return;
    }
    player *p = find_player(m, id);
    if (p) {
        char hex[65];
        pd_media_sha256_hex((const uint8_t *)(p->source.ptr ? p->source.ptr : ""), p->source.len, hex);
        pd_string_push(out, hex, 64);
    }
}

void pd_media_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item) {
    media *m = (media *)self;
    uint64_t id = item->node;
    if (item->kind == PD_INBOUND_MEDIA_PROGRESS) {
        player *p = find_player(m, id);
        if (p && p->ticket == item->ticket) {
            pd_string key = {NULL, 0, 0};
            cache_key_of(m, ctx, id, &key);
            cache_event(ctx, id, PD_KEY_ON_MEDIA_CACHE_PROGRESS, PD_EVENT_MEDIA_CACHE_PROGRESS, pd_string_view(&key),
                        item->loaded, item->total, true);
            pd_string_free(&key);
        }
        return;
    }
    if (item->kind != PD_INBOUND_MEDIA_STORED) {
        return;
    }
    pd_string key = {NULL, 0, 0};
    cache_key_of(m, ctx, id, &key);
    player *p = find_player(m, id);
    if (!p || p->ticket != item->ticket) {
        pd_string_free(&key);
        return;
    }
    pd_str text = pd_str_make(item->text ? item->text : "", item->text ? item->text_len : 0);
    if (item->ok) {
        cache_event(ctx, id, PD_KEY_ON_MEDIA_CACHE_READY, PD_EVENT_MEDIA_CACHE_READY, pd_string_view(&key), item->size,
                    item->size, true);
        if (p->stage == STAGE_CACHING) {
            set_resolved(p, PAM_DESKTOP_MEDIA_SOURCE_FILE, text);
            p->stage = STAGE_LOADED;
            emit_load_start(ctx, id);
        }
    } else if (p->stage == STAGE_CACHING) {
        p->stage = STAGE_IDLE;
        emit_message(ctx, id, PD_KEY_ON_MEDIA_ERROR, PD_EVENT_MEDIA_ERROR, text);
    }
    pd_string_free(&key);
    m->autoplay_dirty = true;
    push(m, ctx, id);
    pd_media_evaluate(self, ctx);
}

/* ---- the play gate ------------------------------------------------------------------------ */

static void grant(media *m, pd_ctx *ctx, uint64_t id, bool granted) {
    player *p = find_player(m, id);
    if (!p || p->granted == granted) {
        return;
    }
    p->granted = granted;
    if (granted) {
        p->has_ungranted_since = false;
    } else {
        p->has_ungranted_since = true;
        p->ungranted_since = ctx->now_ms;
        pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_MEDIA_RELEASE, id), ctx->now_ms + UNGRANTED_RELEASE_MS);
    }
}

typedef struct candidate {
    uint64_t id;
    float fraction, threshold, top;
    bool granted;
} candidate;

typedef struct group {
    pd_string name;
    candidate *items;
    size_t len, cap;
} group;

/* `f32::total_cmp` key. */
static int32_t total_key(float value) {
    int32_t bits;
    memcpy(&bits, &value, sizeof bits);
    return bits ^ (int32_t)((uint32_t)(bits >> 31) >> 1);
}

static bool keeps(const candidate *c) {
    return c->granted && c->fraction > 0.0f && c->fraction + EPSILON >= pd_maxf(c->threshold - HYSTERESIS, 0.01f);
}

static bool meets(const candidate *c) { return c->fraction + EPSILON >= c->threshold; }

/* Re-evaluates who may play: hidden players pause (and are released after
 * a while), visible autoplay grants one player per group. Groups are
 * visited in first-seen order (Rust: `HashMap` order, unspecified). */
void pd_media_evaluate(pd_controller *self, pd_ctx *ctx) {
    media *m = (media *)self;
    if (!m->autoplay_dirty) {
        return;
    }
    m->autoplay_dirty = false;
    size_t count = 0, position = 0;
    uint64_t *ids = pd_xmalloc(sizeof(uint64_t) * (pd_idmap_len(&m->players) + 1));
    uint64_t key;
    void *value;
    while (pd_idmap_next(&m->players, &position, &key, &value)) {
        ids[count++] = key;
    }
    group *groups = NULL;
    size_t group_len = 0, group_cap = 0;
    pd_size viewport = pd_size_new(ctx->viewport.width, ctx->viewport.height);
    for (size_t i = 0; i < count; i++) {
        uint64_t id = ids[i];
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        pd_props props = pd_scene_node_props(node);
        bool keep_alive = pd_props_flag_or(props, PD_KEY_MEDIA_KEEP_ALIVE_WHEN_COVERED, false);
        float threshold = pd_props_number_or(props, PD_KEY_MEDIA_AUTO_PLAY_VISIBLE, 0.0f);
        threshold = isfinite(threshold) ? pd_clampf(threshold, 0.0f, 1.0f) : 0.0f;
        pd_str name = pd_props_text_or_empty(props, PD_KEY_MEDIA_AUTO_PLAY_GROUP);
        bool visible = pd_scene_is_effectively_visible(ctx->scene, id);
        player *p = find_player(m, id);
        if (!p) {
            continue;
        }
        /* Hidden: pause now, release the decoder later. */
        if (visible) {
            p->has_hidden_since = false;
        } else if (!p->has_hidden_since) {
            p->has_hidden_since = true;
            p->hidden_since = ctx->now_ms;
            if (!keep_alive) {
                pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_MEDIA_RELEASE, id), ctx->now_ms + HIDDEN_RELEASE_MS);
            }
        }
        if (threshold <= 0.0f) {
            p->granted = true;
            p->has_ungranted_since = false;
            continue;
        }
        float fraction = visible && p->stage != STAGE_IDLE ? pd_scene_visible_fraction(ctx->scene, id, viewport) : 0.0f;
        float top = pd_scene_window_origin(ctx->scene, id).y;
        candidate c = {id, fraction, threshold, top, p->granted};
        if (name.len == 0) {
            float floor = pd_maxf(threshold - HYSTERESIS, 0.01f);
            bool kept = c.granted && fraction > 0.0f && fraction + EPSILON >= floor;
            grant(m, ctx, id, kept || meets(&c));
        } else {
            group *g = NULL;
            for (size_t j = 0; j < group_len && !g; j++) {
                if (pd_str_eq(pd_string_view(&groups[j].name), name)) {
                    g = &groups[j];
                }
            }
            if (!g) {
                group fresh;
                memset(&fresh, 0, sizeof fresh);
                pd_string_push_str(&fresh.name, name);
                PD_VEC_PUSH(groups, group_len, group_cap, fresh);
                g = &groups[group_len - 1];
            }
            PD_VEC_PUSH(g->items, g->len, g->cap, c);
        }
    }
    for (size_t j = 0; j < group_len; j++) {
        group *g = &groups[j];
        for (size_t a = 1; a < g->len; a++) {
            candidate current = g->items[a];
            size_t b = a;
            while (b > 0 && total_key(current.top) < total_key(g->items[b - 1].top)) {
                g->items[b] = g->items[b - 1];
                b--;
            }
            g->items[b] = current;
        }
        /* The player already playing stays while it still qualifies;
         * otherwise the topmost one that does takes over. */
        const candidate *winner = NULL;
        for (size_t a = 0; a < g->len && !winner; a++) {
            if (keeps(&g->items[a]) && meets(&g->items[a])) {
                winner = &g->items[a];
            }
        }
        for (size_t a = 0; a < g->len && !winner; a++) {
            if (meets(&g->items[a])) {
                winner = &g->items[a];
            }
        }
        for (size_t a = 0; a < g->len && !winner; a++) {
            if (keeps(&g->items[a])) {
                winner = &g->items[a];
            }
        }
        /* Withdrawals first, so two players of a group never overlap. */
        for (size_t a = 0; a < g->len; a++) {
            if (!winner || g->items[a].id != winner->id) {
                grant(m, ctx, g->items[a].id, false);
            }
        }
        if (winner) {
            grant(m, ctx, winner->id, true);
        }
        pd_string_free(&g->name);
        free(g->items);
    }
    free(groups);
    for (size_t i = 0; i < count; i++) {
        push(m, ctx, ids[i]);
    }
    free(ids);
}

/* ---- bindings ------------------------------------------------------------------------------- */

/* Refreshes the clocks and bars bound to the player `id`. */
static void update_bindings(media *m, pd_ctx *ctx, uint64_t id, double position, double duration) {
    if (pd_idmap_len(&m->bindings) == 0) {
        return;
    }
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    pd_str reference;
    if (!node || !pd_props_text(pd_scene_node_props(node), PD_KEY_NATIVE_REF, &reference)) {
        return;
    }
    char *name_copy = pd_mu_dup(reference);
    pd_str name = pd_str_make(name_copy, reference.len);
    position = isfinite(position) ? (position < 0.0 ? 0.0 : position) : 0.0;
    duration = isfinite(duration) ? (duration < 0.0 ? 0.0 : duration) : 0.0;
    float fraction = 0.0f;
    if (duration > 0.0) {
        double ratio = position / duration;
        ratio = ratio < 0.0 ? 0.0 : ratio > 1.0 ? 1.0 : ratio;
        fraction = (float)ratio;
    }
    size_t cursor = 0;
    uint64_t bound;
    void *value;
    while (pd_idmap_next(&m->bindings, &cursor, &bound, &value)) {
        binding *b = *(binding **)value;
        if (b->has_clock && pd_str_eq(pd_string_view(&b->clock), name)) {
            pd_string text = {NULL, 0, 0};
            pd_media_clock_text(b->clock_format, position, duration, &text);
            pd_string shown = {NULL, 0, 0};
            bool has_text = pd_scene_plain_text(ctx->scene, bound, &shown);
            if (!has_text || !pd_str_eq(pd_string_view(&shown), pd_string_view(&text))) {
                pd_propmap overlay = {NULL, 0, 0};
                pam_value v = pd_value_string(pd_string_view(&text));
                pd_propmap_insert(&overlay, PD_KEY_TEXT, &v);
                pd_scene_set_style_overlay(ctx->scene, bound, PD_STYLE_LAYER_PRESENTER, &overlay);
                pd_propmap_free(&overlay);
            }
            pd_string_free(&shown);
            pd_string_free(&text);
        }
        if (b->has_progress && pd_str_eq(pd_string_view(&b->progress), name)) {
            const pd_scene_node *bar = pd_scene_node_get(ctx->scene, bound);
            int64_t direction;
            bool rtl = bar && pd_props_integer(pd_scene_node_props(bar), PD_KEY_LAYOUT_DIRECTION, &direction) &&
                       direction == 2;
            /* The bar grows from its leading edge. */
            pd_propmap overlay = {NULL, 0, 0};
            pam_value v = pd_value_float(rtl ? 100.0 : 0.0);
            pd_propmap_insert(&overlay, PD_KEY_TRANSFORM_ORIGIN_X, &v);
            pd_scene_set_style_overlay(ctx->scene, bound, PD_STYLE_LAYER_INTERACTION, &overlay);
            pd_propmap_free(&overlay);
            float step = fraction - b->fraction;
            if (step > 0.0f && step < 0.25f && !ctx->reduced_motion) {
                pd_animator_start(ctx->animator, pd_owner_make(PD_OWNER_MEDIA_BAR, bound, 0), b->fraction, fraction,
                                  pd_curve_timing(PROGRESS_INTERVAL_MS, pd_easing_simple(PD_EASING_LINEAR)), 0, ctx->now_ms);
            } else {
                float ignored;
                pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_MEDIA_BAR, bound, 0), ctx->now_ms, &ignored);
                pd_motion_values values = pd_scene_motion(ctx->scene, bound);
                pd_motion_values_set(&values, PD_MOTION_SCALE_X, true, fraction);
                pd_scene_set_motion(ctx->scene, bound, values);
            }
            b->fraction = fraction;
        }
    }
    free(name_copy);
}

void pd_media_on_bar_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
    media *m = (media *)self;
    if (find_binding(m, id)) {
        pd_motion_values values = pd_scene_motion(ctx->scene, id);
        pd_motion_values_set(&values, PD_MOTION_SCALE_X, true, pd_clampf(value, 0.0f, 1.0f));
        pd_scene_set_motion(ctx->scene, id, values);
    }
}

static void arm_progress(media *m, pd_ctx *ctx, uint64_t id) {
    player *p = find_player(m, id);
    if (p && !p->progress_armed) {
        p->progress_armed = true;
        pd_timers_schedule(ctx->timers, pd_timer_make(PD_TIMER_MEDIA_PROGRESS, id), ctx->now_ms + PROGRESS_INTERVAL_MS);
    }
}

static void emit_progress(pd_ctx *ctx, uint64_t id, double current, double duration) {
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_float(&map, "currentTime", current);
    pd_wiremap_insert_float(&map, "duration", duration);
    emit_map(ctx, id, PD_KEY_ON_MEDIA_PROGRESS, PD_EVENT_MEDIA_PROGRESS, &map);
}

void pd_media_on_timer(pd_controller *self, pd_ctx *ctx, pd_timer timer, bool has_position, double current,
                       double duration) {
    media *m = (media *)self;
    uint64_t id = timer.node;
    if (timer.kind == PD_TIMER_MEDIA_PROGRESS) {
        player *p = find_player(m, id);
        if (!p) {
            return;
        }
        p->progress_armed = false;
        bool playing = p->has_pushed && p->pushed.playing && p->pushed.source_kind != PAM_DESKTOP_MEDIA_SOURCE_NONE;
        if (!playing) {
            return;
        }
        if (has_position) {
            p->position = current;
            emit_progress(ctx, id, current, duration);
            update_bindings(m, ctx, id, current, duration);
        }
        arm_progress(m, ctx, id);
    } else if (timer.kind == PD_TIMER_MEDIA_RELEASE) {
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        bool keep_alive =
            node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_MEDIA_KEEP_ALIVE_WHEN_COVERED, false);
        player *p = find_player(m, id);
        if (!p) {
            return;
        }
        uint64_t now = ctx->now_ms;
        bool hidden = p->has_hidden_since && (now > p->hidden_since ? now - p->hidden_since : 0) >= HIDDEN_RELEASE_MS &&
                      !keep_alive;
        bool ungranted = p->has_ungranted_since &&
                         (now > p->ungranted_since ? now - p->ungranted_since : 0) >= UNGRANTED_RELEASE_MS;
        if ((hidden || ungranted) && p->stage == STAGE_LOADED) {
            if (has_position) {
                /* A position at the very end restarts from the beginning. */
                p->position = duration > 0.0 && duration - current < 0.25 ? 0.0 : current;
            }
            if (ungranted) {
                size_t out = 0;
                for (size_t i = 0; i < m->remembered_len; i++) {
                    if (pd_str_eq(pd_string_view(&m->remembered[i].source), pd_string_view(&p->source))) {
                        pd_string_free(&m->remembered[i].source);
                    } else {
                        m->remembered[out++] = m->remembered[i];
                    }
                }
                m->remembered_len = out;
                remembered r = {{NULL, 0, 0}, p->position};
                pd_string_push_str(&r.source, pd_string_view(&p->source));
                PD_VEC_PUSH(m->remembered, m->remembered_len, m->remembered_cap, r);
                if (m->remembered_len > REMEMBERED_POSITIONS) {
                    pd_string_free(&m->remembered[0].source);
                    memmove(&m->remembered[0], &m->remembered[1], sizeof(remembered) * (m->remembered_len - 1));
                    m->remembered_len--;
                }
            }
            p->stage = STAGE_RELEASED;
            p->has_ready = false;
            if (p->rendered) {
                p->rendered = false;
                poster(m, id, false);
            }
            push(m, ctx, id);
        }
    }
}

/* ---- events and pushing ---------------------------------------------------------------- */

static pd_str abi_str(pam_desktop_str s) { return pd_str_make(s.ptr ? s.ptr : "", s.ptr ? s.len : 0); }

void pd_media_on_event(pd_controller *self, pd_ctx *ctx, uint64_t id, const pam_desktop_media_event *event) {
    media *m = (media *)self;
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    bool looping = node && pd_props_flag_or(pd_scene_node_props(node), PD_KEY_MEDIA_LOOP, false);
    player *p = find_player(m, id);
    if (!p) {
        return;
    }
    switch (event->kind) {
    case PAM_DESKTOP_MEDIA_READY: {
        p->has_ready = true;
        p->ready = event->duration;
        double position = p->seek_position;
        pd_wiremap map = {NULL, 0, 0};
        pd_wiremap_insert_integer(&map, "naturalWidth", (int64_t)event->width);
        pd_wiremap_insert_integer(&map, "naturalHeight", (int64_t)event->height);
        pd_wiremap_insert_float(&map, "duration", event->duration);
        emit_map(ctx, id, PD_KEY_ON_MEDIA_READY, PD_EVENT_MEDIA_READY, &map);
        update_bindings(m, ctx, id, position, event->duration);
        break;
    }
    case PAM_DESKTOP_MEDIA_RENDERED:
        if (!p->rendered) {
            p->rendered = true;
            poster(m, id, true);
        }
        break;
    case PAM_DESKTOP_MEDIA_BUFFERING: {
        pd_wiremap map = {NULL, 0, 0};
        pd_wiremap_insert_boolean(&map, "buffering", event->flag);
        emit_map(ctx, id, PD_KEY_ON_MEDIA_BUFFERING, PD_EVENT_MEDIA_BUFFERING, &map);
        break;
    }
    case PAM_DESKTOP_MEDIA_ENDED:
        if (!looping) {
            p->requested = false;
            if (p->has_ready) {
                double duration = p->ready;
                p->position = 0.0;
                emit_progress(ctx, id, duration, duration);
                update_bindings(m, ctx, id, duration, duration);
            }
            pd_ctx_emit_if(ctx, id, PD_KEY_ON_MEDIA_END, PD_EVENT_MEDIA_END, NULL, 0);
            push(m, ctx, id);
        }
        break;
    case PAM_DESKTOP_MEDIA_FAILED: {
        p->stage = STAGE_IDLE;
        clear_resolved(p);
        p->has_ready = false;
        if (p->rendered) {
            p->rendered = false;
            poster(m, id, false);
        }
        pd_str message = abi_str(event->message);
        emit_message(ctx, id, PD_KEY_ON_MEDIA_ERROR, PD_EVENT_MEDIA_ERROR,
                     message.len == 0 ? pd_str_c("Media playback failed.") : message);
        push(m, ctx, id);
        break;
    }
    case PAM_DESKTOP_MEDIA_PLAYING: {
        /* The user played or paused with the native controls. */
        bool commanded = p->has_pushed && p->pushed.playing;
        if (event->flag != commanded) {
            p->requested = event->flag;
            push(m, ctx, id);
        }
        break;
    }
    }
}

static void state_free(media_state *s) { pd_string_free(&s->source); }

static bool state_eq(const media_state *a, const media_state *b) {
    return a->source_kind == b->source_kind &&
           (a->source_kind == PAM_DESKTOP_MEDIA_SOURCE_NONE || pd_str_eq(pd_string_view(&a->source), pd_string_view(&b->source))) &&
           a->playing == b->playing && a->seek_serial == b->seek_serial && a->seek_position == b->seek_position &&
           a->controls == b->controls && a->looping == b->looping && a->muted == b->muted && a->volume == b->volume &&
           a->rate == b->rate && a->fit == b->fit;
}

static void apply_set_media(pam_desktop_backend *backend, const pd_host_command *command) {
    const media_state *s = command->payload;
    pam_desktop_media_state state;
    memset(&state, 0, sizeof state);
    state.source_kind = s->source_kind;
    state.source = pd_mu_abi(s->source.ptr ? s->source.ptr : "", s->source.len);
    state.playing = s->playing;
    state.seek_serial = s->seek_serial;
    state.seek_position = s->seek_position;
    state.controls = s->controls;
    state.looping = s->looping;
    state.muted = s->muted;
    state.volume = s->volume;
    state.rate = s->rate;
    state.fit = s->fit;
    backend->vtable->set_media(backend->self, command->id, &state);
}

static void free_media_payload(void *payload) {
    state_free(payload);
    free(payload);
}

/* Hands the backend the state the player should be in, when it changed. */
static void push(media *m, pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
    if (!node) {
        return;
    }
    pd_props props = pd_scene_node_props(node);
    bool controls = pd_props_flag_or(props, PD_KEY_MEDIA_CONTROLS, true);
    bool looping = pd_props_flag_or(props, PD_KEY_MEDIA_LOOP, false);
    bool muted = pd_props_flag_or(props, PD_KEY_MEDIA_MUTED, false);
    float volume = pd_clampf(pd_props_number_or(props, PD_KEY_MEDIA_VOLUME, 1.0f), 0.0f, 1.0f);
    float rate = pd_clampf(pd_props_number_or(props, PD_KEY_MEDIA_PLAYBACK_RATE, 1.0f), 0.25f, 4.0f);
    pam_desktop_image_fit fit = fit_of(props);
    bool visible = pd_scene_is_effectively_visible(ctx->scene, id);
    player *p = find_player(m, id);
    if (!p) {
        return;
    }
    bool has_remembered = false;
    double remembered_position = 0.0;
    for (size_t i = 0; i < m->remembered_len && !has_remembered; i++) {
        if (pd_str_eq(pd_string_view(&m->remembered[i].source), pd_string_view(&p->source))) {
            has_remembered = true;
            remembered_position = m->remembered[i].position;
        }
    }
    /* A released player comes back when it may play again. */
    if (p->stage == STAGE_RELEASED && visible && p->granted && p->resolved_kind != PAM_DESKTOP_MEDIA_SOURCE_NONE) {
        p->stage = STAGE_LOADED;
        double resume = p->position > 0.0 ? p->position : (has_remembered ? remembered_position : 0.0);
        p->seek_serial += 1;
        p->seek_position = resume;
        emit_load_start(ctx, id);
    }
    bool loaded = p->stage == STAGE_LOADED;
    bool playing = loaded && p->requested && visible && p->granted;
    media_state state;
    memset(&state, 0, sizeof state);
    state.source_kind = loaded ? p->resolved_kind : PAM_DESKTOP_MEDIA_SOURCE_NONE;
    if (state.source_kind != PAM_DESKTOP_MEDIA_SOURCE_NONE) {
        pd_string_push_str(&state.source, pd_string_view(&p->resolved));
    }
    state.playing = playing;
    state.seek_serial = p->seek_serial;
    state.seek_position = p->seek_position;
    state.controls = controls;
    state.looping = looping;
    state.muted = muted;
    state.volume = volume;
    state.rate = rate;
    state.fit = fit;
    if (!p->has_pushed || !state_eq(&p->pushed, &state)) {
        media_state *payload = pd_xcalloc(1, sizeof *payload);
        *payload = state;
        payload->source.ptr = NULL;
        payload->source.len = payload->source.cap = 0;
        pd_string_push_str(&payload->source, pd_string_view(&state.source));
        pd_host_command command;
        memset(&command, 0, sizeof command);
        command.kind = PD_COMMAND_SET_MEDIA;
        command.has_id = true;
        command.id = id;
        command.payload = payload;
        command.apply = apply_set_media;
        command.free_payload = free_media_payload;
        pd_host_commands_push(ctx->commands, &command);
        state_free(&p->pushed);
        p->pushed = state;
        p->has_pushed = true;
    } else {
        state_free(&state);
    }
    if (playing) {
        arm_progress(m, ctx, id);
    }
}

bool pd_media_file_sha256(const char *path, char out[65]) { return file_sha256(path, out); }

char *pd_media_cache_file(const char *root, pd_str identity) { return cache_file(root, identity); }

void pd_media_trim_cache(const char *root, uint64_t budget) { trim_cache(root, budget); }

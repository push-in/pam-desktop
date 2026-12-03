/* images.rs: image sources, the shared decoded set and the load events. */
#include "pd_images.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "media_util.h"
#include "pd_hash.h"
#include "pd_keys.h"
#include "pd_props.h"
#include "pd_wiremap.h"

/* Decoded images nobody shows that stay in memory. */
#define IDLE_LIMIT 48
/* Decoded bytes (RGBA) the idle set may hold. */
#define IDLE_BYTES ((uint64_t)96 * 1024 * 1024)
#define MAX_DATA_URI_BYTES ((size_t)8 * 1024 * 1024)
#define DEFAULT_FADE_MS 300
#define PROGRESS_INTERVAL_NS 50000000ull

static const uint32_t BUCKETS[5] = {128, 256, 512, 1024, 2048};

typedef enum cache_policy {
    POLICY_DEFAULT = 0,
    POLICY_RELOAD,
    POLICY_FORCE_CACHE,
    POLICY_ONLY_IF_CACHED,
    POLICY_NONE
} cache_policy;

static cache_policy policy_from_props(pd_props props) {
    switch (pd_props_integer_or(props, PD_KEY_IMAGE_CACHE_POLICY, 1)) {
    case 2: return POLICY_RELOAD;
    case 3: return POLICY_FORCE_CACHE;
    case 4: return POLICY_ONLY_IF_CACHED;
    case 5: return POLICY_NONE;
    default: return POLICY_DEFAULT;
    }
}

static pam_desktop_image_fit fit_of(pd_props props) {
    switch (pd_props_integer_or(props, PD_KEY_IMAGE_FIT, 1)) {
    case 2: return PAM_DESKTOP_IMAGE_FIT_CONTAIN;
    case 3: return PAM_DESKTOP_IMAGE_FIT_FILL;
    case 4: return PAM_DESKTOP_IMAGE_FIT_CENTER;
    case 5: return PAM_DESKTOP_IMAGE_FIT_REPEAT;
    default: return PAM_DESKTOP_IMAGE_FIT_COVER;
    }
}

/* ---- pure helpers ---------------------------------------------------------------------- */

static bool is_whitespace_at(pd_str s, size_t offset, size_t *next) {
    size_t o = offset;
    uint32_t c = pd_utf8_next(s.ptr, s.len, &o);
    *next = o;
    return pd_char_is_whitespace(c);
}

bool pd_images_pick_from_source_set(pd_str set, float scale, float width, pd_str *out) {
    bool has_best = false;
    float best_score = 0.0f;
    pd_str best = {"", 0};
    size_t start = 0;
    for (;;) {
        const char *comma = memchr(set.ptr + start, ',', set.len - start);
        size_t end = comma ? (size_t)(comma - set.ptr) : set.len;
        pd_str candidate = pd_mu_trim(pd_str_make(set.ptr + start, end - start));
        /* `rsplit_once(char::is_whitespace)`: the last whitespace character. */
        bool found = false;
        size_t split = 0, after = 0;
        for (size_t o = 0; o < candidate.len;) {
            size_t next;
            if (is_whitespace_at(candidate, o, &next)) {
                found = true;
                split = o;
                after = next;
            }
            o = next;
        }
        if (found) {
            pd_str source = pd_mu_trim(pd_str_make(candidate.ptr, split));
            pd_str descriptor = pd_str_make(candidate.ptr + after, candidate.len - after);
            float score = 0.0f;
            bool scored = false;
            float number;
            if (descriptor.len > 0 && descriptor.ptr[descriptor.len - 1] == 'x' &&
                pd_parse_f32(pd_str_make(descriptor.ptr, descriptor.len - 1), &number)) {
                score = fabsf(number - scale);
                scored = true;
            } else if (descriptor.len > 0 && descriptor.ptr[descriptor.len - 1] == 'w' &&
                       pd_parse_f32(pd_str_make(descriptor.ptr, descriptor.len - 1), &number)) {
                score = fabsf(number - width) / pd_maxf(width, 1.0f);
                scored = true;
            }
            if (scored && source.len > 0 && isfinite(score) && (!has_best || score < best_score)) {
                has_best = true;
                best_score = score;
                best = source;
            }
        }
        if (!comma) {
            break;
        }
        start = end + 1;
    }
    if (has_best) {
        *out = best;
    }
    return has_best;
}

uint32_t pd_images_bucket_for(float pixels) {
    for (size_t i = 0; i < 5; i++) {
        if ((float)BUCKETS[i] >= pixels) {
            return BUCKETS[i];
        }
    }
    return 0;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* `u8::from_str_radix(two bytes, 16)`: two hex digits, or `+` and one. */
static bool hex_byte(const char *p, uint8_t *out) {
    int a = hex_digit(p[0]), b = hex_digit(p[1]);
    if (a >= 0 && b >= 0) {
        *out = (uint8_t)(a * 16 + b);
        return true;
    }
    if (p[0] == '+' && b >= 0) {
        *out = (uint8_t)b;
        return true;
    }
    return false;
}

/* `percent_decode(text)`: malloc'd bytes; false for None. */
static bool percent_decode(pd_str text, uint8_t **out, size_t *len) {
    uint8_t *decoded = pd_xmalloc(text.len + 1);
    size_t n = 0;
    for (size_t i = 0; i < text.len;) {
        if (text.ptr[i] == '%') {
            if (i + 3 > text.len || !hex_byte(text.ptr + i + 1, &decoded[n])) {
                free(decoded);
                return false;
            }
            n++;
            i += 3;
        } else {
            decoded[n++] = (uint8_t)text.ptr[i++];
        }
    }
    decoded[n] = 0;
    *out = decoded;
    *len = n;
    return true;
}

static int base64_value(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

/* base64 0.22 STANDARD, then STANDARD_NO_PAD, of a string without trailing
 * `=`: unpadded symbols, a lone final symbol is an error, and so are bits
 * set past the last byte. */
static bool base64_decode(const char *text, size_t len, uint8_t **out, size_t *out_len) {
    if (len % 4 == 1) {
        return false;
    }
    uint8_t *bytes = pd_xmalloc(len / 4 * 3 + 3);
    size_t n = 0;
    uint32_t accumulator = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        int value = base64_value(text[i]);
        if (value < 0) {
            free(bytes);
            return false;
        }
        accumulator = (accumulator << 6) | (uint32_t)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes[n++] = (uint8_t)(accumulator >> bits);
            accumulator &= (1u << bits) - 1;
        }
    }
    if (accumulator != 0) {
        free(bytes);
        return false;
    }
    *out = bytes;
    *out_len = n;
    return true;
}

void pd_image_location_free(pd_image_location *location) {
    free(location->bytes);
    free(location->path);
    memset(location, 0, sizeof *location);
}

static pd_image_location invalid(const char *message) {
    pd_image_location location;
    memset(&location, 0, sizeof location);
    location.kind = PD_IMAGE_LOCATION_INVALID;
    location.message = message;
    return location;
}

pd_image_location pd_images_data_uri(pd_str uri) {
    if (uri.len > MAX_DATA_URI_BYTES) {
        return invalid("Image data URI is too large.");
    }
    pd_str rest = pd_str_make(uri.ptr + 5, uri.len - 5);
    const char *comma = memchr(rest.ptr, ',', rest.len);
    if (!comma) {
        return invalid("Image data URI is malformed.");
    }
    pd_str header = pd_str_make(rest.ptr, (size_t)(comma - rest.ptr));
    pd_str data = pd_str_make(comma + 1, rest.len - header.len - 1);
    const char *semicolon = memchr(header.ptr, ';', header.len);
    pd_str mime = pd_str_make(header.ptr, semicolon ? (size_t)(semicolon - header.ptr) : header.len);
    if (!pd_mu_has_prefix_ci(mime, "image/")) {
        return invalid("Only image data URIs can be displayed.");
    }
    bool base64 = false;
    for (size_t start = mime.len; semicolon && start < header.len && !base64;) {
        start++;
        const char *next = memchr(header.ptr + start, ';', header.len - start);
        size_t end = next ? (size_t)(next - header.ptr) : header.len;
        base64 = end - start == 6 && pd_mu_ascii_ieq(header.ptr + start, "base64", 6);
        start = end;
        if (!next) {
            break;
        }
    }
    uint8_t *bytes = NULL;
    size_t len = 0;
    bool ok;
    if (base64) {
        char *compact = pd_xmalloc(data.len + 1);
        size_t n = 0;
        for (size_t i = 0; i < data.len; i++) {
            char c = data.ptr[i];
            if (!(c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r')) {
                compact[n++] = c;
            }
        }
        while (n > 0 && compact[n - 1] == '=') {
            n--;
        }
        ok = base64_decode(compact, n, &bytes, &len);
        free(compact);
    } else {
        ok = percent_decode(data, &bytes, &len);
    }
    if (!ok || len == 0) {
        free(bytes);
        return invalid("Image data URI is malformed.");
    }
    pd_image_location location;
    memset(&location, 0, sizeof location);
    location.kind = PD_IMAGE_LOCATION_BYTES;
    location.bytes = bytes;
    location.len = len;
    return location;
}

char *pd_images_asset_path(const char *root, pd_str relative) {
    while (relative.len > 0 && relative.ptr[0] == '/') {
        relative.ptr++;
        relative.len--;
    }
    if (relative.len == 0 || pd_mu_contains_any(relative, "\\\0?#:", 5)) {
        return NULL;
    }
    char *path = pd_xstrndup(root, strlen(root));
    for (size_t start = 0;;) {
        const char *slash = memchr(relative.ptr + start, '/', relative.len - start);
        size_t end = slash ? (size_t)(slash - relative.ptr) : relative.len;
        pd_str segment = pd_str_make(relative.ptr + start, end - start);
        if (segment.len == 0 || pd_str_eq_c(segment, ".") || pd_str_eq_c(segment, "..")) {
            free(path);
            return NULL;
        }
        char *joined = pd_mu_path_join(path, strlen(path), segment.ptr, segment.len);
        free(path);
        path = joined;
        if (!slash) {
            break;
        }
        start = end + 1;
    }
    return path;
}

static bool is_absolute_path(pd_str source) {
    const char *b = source.ptr;
    bool alpha = source.len > 2 && ((b[0] >= 'a' && b[0] <= 'z') || (b[0] >= 'A' && b[0] <= 'Z'));
    return (source.len > 0 && b[0] == '/') || (alpha && b[1] == ':' && (b[2] == '\\' || b[2] == '/'));
}

/* `scheme(source)`: the part before "://" when it is a valid scheme. */
static bool scheme_of(pd_str source, pd_str *out) {
    const char *sep = pd_mu_find(source, "://", 3);
    if (!sep || sep == source.ptr) {
        return false;
    }
    for (const char *p = source.ptr; p < sep; p++) {
        char c = *p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' ||
                  c == '-' || c == '.';
        if (!ok) {
            return false;
        }
    }
    *out = pd_str_make(source.ptr, (size_t)(sep - source.ptr));
    return true;
}

static bool is_regular_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static pd_image_location file_location(char *path) {
    pd_image_location location;
    memset(&location, 0, sizeof location);
    location.kind = PD_IMAGE_LOCATION_FILE;
    location.path = path;
    return location;
}

/* ---- the controller state --------------------------------------------------------------- */

typedef enum entry_state { STATE_FETCHING = 0, STATE_DECODING, STATE_READY } entry_state;

typedef enum slot { SLOT_MAIN = 0, SLOT_PLACEHOLDER } slot;

typedef struct user {
    uint64_t node;
    slot slot;
} user;

typedef struct entry {
    pd_string id; /* index key: bucket and URI */
    pd_string uri;
    entry_state state;
    pd_size size; /* READY */
    bool remote;
    pd_cancel *cancel;
    user *users;
    size_t user_len, user_cap;
} entry;

typedef struct node_image {
    pd_string source;
    bool has_policy;
    cache_policy policy;
    pd_string headers;
    uint32_t bucket;
    uint64_t main; /* 0: None (keys start at 1) */
    uint64_t previous;
    pd_string placeholder_source;
    uint64_t placeholder;
    float fade;
    bool has_pushed;
    pam_desktop_image_content pushed;
    bool sketch;
    bool poster;
    bool suppressed;
    bool dirty;
} node_image;

/* `HashMap<String, ImageKey>`: open addressing, never iterated. */
typedef struct index_slot {
    char *key; /* NULL: empty; TOMBSTONE: deleted */
    size_t len;
    uint64_t hash;
    uint64_t value;
} index_slot;

static char TOMBSTONE[1];

typedef struct string_index {
    index_slot *slots;
    size_t capacity; /* power of two */
    size_t used;     /* live + tombstones */
    size_t live;
} string_index;

typedef struct rejected {
    uint64_t key;
    const char *message;
} rejected;

typedef struct images {
    pd_image_environment environment;
    pd_idmap nodes;   /* node_image * */
    pd_idmap entries; /* entry * */
    string_index index;
    uint64_t *idle; /* ready entries without users, oldest first */
    size_t idle_len, idle_cap;
    uint64_t next_key;
    pd_worker_pool *pool;
    rejected *rejected;
    size_t rejected_len, rejected_cap;
    pd_image_natural_size *natural;
    size_t natural_len, natural_cap;
    bool dirty;
} images;

static uint64_t fnv1a(const char *key, size_t len) {
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint8_t)key[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

static index_slot *index_find(string_index *index, pd_str key) {
    if (!index->slots) {
        return NULL;
    }
    uint64_t hash = fnv1a(key.ptr, key.len);
    for (size_t i = (size_t)hash & (index->capacity - 1);; i = (i + 1) & (index->capacity - 1)) {
        index_slot *s = &index->slots[i];
        if (!s->key) {
            return NULL;
        }
        if (s->key != TOMBSTONE && s->hash == hash && s->len == key.len && memcmp(s->key, key.ptr, key.len) == 0) {
            return s;
        }
    }
}

static void index_insert(string_index *index, pd_str key, uint64_t value);

static void index_grow(string_index *index) {
    index_slot *old = index->slots;
    size_t old_capacity = index->capacity;
    index->capacity = old_capacity ? (index->live * 4 > old_capacity ? old_capacity * 2 : old_capacity) : 16;
    index->slots = pd_xcalloc(index->capacity, sizeof(index_slot));
    index->used = index->live = 0;
    for (size_t i = 0; i < old_capacity; i++) {
        if (old[i].key && old[i].key != TOMBSTONE) {
            index_insert(index, pd_str_make(old[i].key, old[i].len), old[i].value);
            free(old[i].key);
        }
    }
    free(old);
}

/* `index.insert(key, value)` (replacing). */
static void index_insert(string_index *index, pd_str key, uint64_t value) {
    index_slot *found = index_find(index, key);
    if (found) {
        found->value = value;
        return;
    }
    if ((index->used + 1) * 2 > index->capacity) {
        index_grow(index);
    }
    uint64_t hash = fnv1a(key.ptr, key.len);
    for (size_t i = (size_t)hash & (index->capacity - 1);; i = (i + 1) & (index->capacity - 1)) {
        index_slot *s = &index->slots[i];
        if (!s->key || s->key == TOMBSTONE) {
            if (!s->key) {
                index->used++;
            }
            s->key = pd_xstrndup(key.ptr, key.len);
            s->len = key.len;
            s->hash = hash;
            s->value = value;
            index->live++;
            return;
        }
    }
}

static void index_remove(string_index *index, index_slot *slot_found) {
    free(slot_found->key);
    slot_found->key = TOMBSTONE;
    index->live--;
}

static void index_free(string_index *index) {
    for (size_t i = 0; i < index->capacity; i++) {
        if (index->slots[i].key && index->slots[i].key != TOMBSTONE) {
            free(index->slots[i].key);
        }
    }
    free(index->slots);
    memset(index, 0, sizeof *index);
}

static entry *find_entry(images *im, uint64_t key) {
    entry **e = key ? pd_idmap_get(&im->entries, key) : NULL;
    return e ? *e : NULL;
}

static node_image *find_node(images *im, uint64_t id) {
    node_image **n = pd_idmap_get(&im->nodes, id);
    return n ? *n : NULL;
}

static bool is_ready(images *im, uint64_t key) {
    entry *e = find_entry(im, key);
    return e && e->state == STATE_READY;
}

static void entry_free(entry *e) {
    if (!e) {
        return;
    }
    pd_string_free(&e->id);
    pd_string_free(&e->uri);
    pd_cancel_release(e->cancel);
    free(e->users);
    free(e);
}

static void node_free(node_image *n) {
    if (!n) {
        return;
    }
    pd_string_free(&n->source);
    pd_string_free(&n->headers);
    pd_string_free(&n->placeholder_source);
    free(n);
}

static void idle_remove(images *im, uint64_t key) {
    size_t out = 0;
    for (size_t i = 0; i < im->idle_len; i++) {
        if (im->idle[i] != key) {
            im->idle[out++] = im->idle[i];
        }
    }
    im->idle_len = out;
}

/* ---- host commands ----------------------------------------------------------------------- */

typedef struct load_payload {
    uint64_t key;
    pam_desktop_image_source_kind kind;
    pd_shared_bytes *bytes;
    char *path;
    size_t path_len;
    bool has_max;
    uint32_t max;
} load_payload;

static void apply_load(pam_desktop_backend *backend, const pd_host_command *command) {
    const load_payload *p = command->payload;
    pam_desktop_image_source source;
    memset(&source, 0, sizeof source);
    source.kind = p->kind;
    source.path = pd_mu_abi("", 0);
    if (p->kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
        pd_shared_bytes *bytes = pd_shared_bytes_retain(p->bytes);
        source.bytes.data = bytes->data;
        source.bytes.len = bytes->len;
        source.bytes.owner = bytes;
        source.bytes.release = pd_shared_bytes_release;
    } else {
        source.path = pd_mu_abi(p->path, p->path_len);
    }
    backend->vtable->load_image(backend->self, p->key, &source, p->has_max, p->max);
}

static void free_load(void *payload) {
    load_payload *p = payload;
    pd_shared_bytes_release(p->bytes);
    free(p->path);
    free(p);
}

/* `HostCommand::LoadImage { key, source, max_dimension }`: takes `bytes`
 * (one reference) or `path`. */
static void push_load(pd_ctx *ctx, uint64_t key, pd_shared_bytes *bytes, char *path, bool has_max, uint32_t max) {
    load_payload *p = pd_xcalloc(1, sizeof *p);
    p->key = key;
    p->kind = bytes ? PAM_DESKTOP_IMAGE_SOURCE_BYTES : PAM_DESKTOP_IMAGE_SOURCE_FILE;
    p->bytes = bytes;
    p->path = path;
    p->path_len = path ? strlen(path) : 0;
    p->has_max = has_max;
    p->max = max;
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_LOAD_IMAGE;
    command.has_id = true;
    command.id = key;
    command.payload = p;
    command.apply = apply_load;
    command.free_payload = free_load;
    pd_host_commands_push(ctx->commands, &command);
}

static void push_release(pd_ctx *ctx, uint64_t key) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_RELEASE_IMAGE;
    command.has_id = true;
    command.id = key;
    pd_host_commands_push(ctx->commands, &command);
}

typedef struct set_payload {
    bool has_content;
    pam_desktop_image_content content;
} set_payload;

static void apply_set(pam_desktop_backend *backend, const pd_host_command *command) {
    const set_payload *p = command->payload;
    backend->vtable->set_image(backend->self, command->id, p->has_content ? &p->content : NULL);
}

static void push_set(pd_ctx *ctx, uint64_t id, bool has_content, pam_desktop_image_content content) {
    set_payload *p = pd_xcalloc(1, sizeof *p);
    p->has_content = has_content;
    p->content = content;
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_SET_IMAGE;
    command.has_id = true;
    command.id = id;
    command.payload = p;
    command.apply = apply_set;
    command.free_payload = free;
    pd_host_commands_push(ctx->commands, &command);
}

static void emit_empty(pd_ctx *ctx, uint64_t id, uint16_t marker, uint16_t kind) {
    pd_ctx_emit_if(ctx, id, marker, kind, NULL, 0);
}

static void emit_map(pd_ctx *ctx, uint64_t id, uint16_t marker, uint16_t kind, pd_wiremap *map) {
    size_t len;
    uint8_t *payload = pd_wiremap_encode(map, &len);
    pd_ctx_emit_if(ctx, id, marker, kind, payload, len);
    free(payload);
    pd_wiremap_free(map);
}

/* ---- lifecycle ------------------------------------------------------------------------------ */

pd_controller *pd_images_new_with(pd_image_environment environment) {
    images *im = pd_xcalloc(1, sizeof *im);
    im->environment = environment;
    pd_idmap_init(&im->nodes, sizeof(node_image *));
    pd_idmap_init(&im->entries, sizeof(entry *));
    im->next_key = 1;
    im->pool = pd_worker_pool_new("pam-image", 4);
    return (pd_controller *)im;
}

pd_controller *pd_images_new(const pd_controller_env *env) {
    pd_image_environment environment;
    memset(&environment, 0, sizeof environment);
    const pd_directories *d = env->directories;
    char *cache = pd_mu_join_c(d ? d->cache : "", "pam-images-v1");
    environment.cache_root = cache;
    environment.files_root = pd_mu_join_c(d ? d->data : "", "pam-files");
    environment.assets = pd_xstrndup(d && d->assets ? d->assets : "", strlen(d && d->assets ? d->assets : ""));
    if (env->http) {
        environment.http = *env->http;
    }
    environment.inbox = env->inbox ? pd_inbox_retain(env->inbox) : NULL;
    environment.allow_insecure = env->development;
    return pd_images_new_with(environment);
}

void pd_images_free(pd_controller *self) {
    images *im = (images *)self;
    if (!im) {
        return;
    }
    pd_worker_pool_free(im->pool);
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&im->entries, &position, &key, &value)) {
        entry *e = *(entry **)value;
        if (e->cancel) {
            pd_cancel_set(e->cancel);
        }
        entry_free(e);
    }
    position = 0;
    while (pd_idmap_next(&im->nodes, &position, &key, &value)) {
        node_free(*(node_image **)value);
    }
    pd_idmap_free(&im->entries);
    pd_idmap_free(&im->nodes);
    index_free(&im->index);
    free(im->idle);
    free(im->rejected);
    free(im->natural);
    free(im->environment.cache_root);
    free(im->environment.files_root);
    free(im->environment.assets);
    if (im->environment.inbox) {
        pd_inbox_release(im->environment.inbox);
    }
    free(im);
}

static pd_image_location locate(images *im, pd_str source) {
    if (pd_mu_has_prefix_ci(source, "data:")) {
        return pd_images_data_uri(source);
    }
    pd_str scheme;
    if (!scheme_of(source, &scheme)) {
        /* Desktop applications hand out absolute paths (file dialogs, drops). */
        if (is_absolute_path(source) && !memchr(source.ptr, '\0', source.len)) {
            char *path = pd_mu_dup(source);
            if (is_regular_file(path)) {
                return file_location(path);
            }
            free(path);
        }
        char *path = pd_images_asset_path(im->environment.assets, source);
        return path ? file_location(path) : invalid("Image asset path is invalid.");
    }
    char *lower = pd_mu_ascii_lowercase(scheme);
    pd_image_location location;
    if (strcmp(lower, "https") == 0 || (strcmp(lower, "http") == 0 && im->environment.allow_insecure)) {
        memset(&location, 0, sizeof location);
        location.kind = PD_IMAGE_LOCATION_REMOTE;
    } else if (strcmp(lower, "http") == 0) {
        location = invalid("Remote images require HTTPS.");
    } else if (strcmp(lower, "asset") == 0) {
        char *path = pd_images_asset_path(im->environment.assets, pd_str_make(source.ptr + 8, source.len - 8));
        location = path ? file_location(path) : invalid("Image asset path is invalid.");
    } else if (strcmp(lower, "pam-file") == 0) {
        char *path = pd_files_resolve_uri(im->environment.files_root, source);
        location = path ? file_location(path) : invalid("Image file URI is invalid.");
    } else if (strcmp(lower, "file") == 0) {
        pd_str path = pd_str_make(source.ptr + 7, source.len - 7);
        if (pd_mu_starts_with(path, "localhost")) {
            path = pd_str_make(path.ptr + 9, path.len - 9);
        }
        uint8_t *decoded;
        size_t len;
        location = invalid("Image file URI is invalid.");
        if (percent_decode(path, &decoded, &len)) {
            /* `file:///C:/x.png` names a drive on Windows only. */
            if (pd_utf8_valid((const char *)decoded, len) && len > 0 && decoded[0] == '/') {
                location = file_location((char *)decoded);
            } else {
                free(decoded);
            }
        }
    } else {
        location = invalid("Unsupported image URI scheme.");
    }
    free(lower);
    return location;
}

void pd_images_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change);

static bool is_image(uint8_t kind) {
    return kind == PD_KIND_IMAGE || kind == PD_KIND_IMAGE_BACKGROUND || kind == PD_KIND_DRAWING_CANVAS ||
           kind == PD_KIND_MEDIA;
}

static void forget(images *im, uint64_t key) {
    entry *e;
    if (pd_idmap_remove(&im->entries, key, &e)) {
        index_slot *s = index_find(&im->index, pd_string_view(&e->id));
        if (s && s->value == key) {
            index_remove(&im->index, s);
        }
        entry_free(e);
    }
    idle_remove(im, key);
}

static uint64_t f32_as_u64(float value) {
    if (isnan(value) || value <= 0.0f) {
        return 0;
    }
    if (value >= 18446744073709551616.0f) {
        return UINT64_MAX;
    }
    return (uint64_t)value;
}

static uint64_t decoded_bytes(const entry *e) {
    if (!e || e->state != STATE_READY) {
        return 0;
    }
    return f32_as_u64(pd_maxf(e->size.width, 0.0f)) * f32_as_u64(pd_maxf(e->size.height, 0.0f)) * 4;
}

/* Drops the oldest idle images beyond the count and memory limits. */
static void trim(images *im, pd_ctx *ctx) {
    uint64_t bytes = 0;
    for (size_t i = 0; i < im->idle_len; i++) {
        bytes += decoded_bytes(find_entry(im, im->idle[i]));
    }
    while (im->idle_len > IDLE_LIMIT || (bytes > IDLE_BYTES && im->idle_len > 1)) {
        if (im->idle_len == 0) {
            break;
        }
        uint64_t key = im->idle[0];
        memmove(&im->idle[0], &im->idle[1], sizeof(uint64_t) * (im->idle_len - 1));
        im->idle_len--;
        uint64_t size = decoded_bytes(find_entry(im, key));
        bytes = bytes > size ? bytes - size : 0;
        forget(im, key);
        push_release(ctx, key);
    }
}

/* `node` stops using `key`; an image without users goes idle or away. */
static void release(images *im, pd_ctx *ctx, uint64_t key, uint64_t node) {
    entry *e = find_entry(im, key);
    if (!e) {
        return;
    }
    for (size_t i = 0; i < e->user_len; i++) {
        if (e->users[i].node == node) {
            e->users[i] = e->users[--e->user_len];
            break;
        }
    }
    if (e->user_len > 0) {
        return;
    }
    switch (e->state) {
    case STATE_READY:
        PD_VEC_PUSH(im->idle, im->idle_len, im->idle_cap, key);
        trim(im, ctx);
        break;
    case STATE_FETCHING:
        pd_cancel_set(e->cancel);
        forget(im, key);
        break;
    case STATE_DECODING: break; /* the result arrives and goes idle */
    }
}

void pd_images_purge_idle(pd_controller *self, pd_ctx *ctx) {
    images *im = (images *)self;
    uint64_t *idle = im->idle;
    size_t len = im->idle_len;
    im->idle = NULL;
    im->idle_len = im->idle_cap = 0;
    for (size_t i = 0; i < len; i++) {
        forget(im, idle[i]);
        push_release(ctx, idle[i]);
    }
    free(idle);
}

/* ---- downloads ---------------------------------------------------------------------------- */

typedef struct fetch_job {
    pd_inbox *inbox;
    pd_http http;
    char *root;
    char *url;
    cache_policy policy;
    pd_header_pair *headers;
    size_t header_count;
    bool wants_progress;
    pd_cancel *cancel;
    uint64_t key;
    bool has_reported;
    uint64_t reported_ns;
} fetch_job;

static uint64_t monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void report_progress(void *context, uint64_t loaded, uint64_t total) {
    fetch_job *job = context;
    if (!job->wants_progress) {
        return;
    }
    uint64_t now = monotonic_ns();
    if (job->has_reported && now - job->reported_ns < PROGRESS_INTERVAL_NS) {
        return;
    }
    job->has_reported = true;
    job->reported_ns = now;
    pd_inbound *item = pd_inbound_new(PD_INBOUND_IMAGE_PROGRESS);
    item->key = job->key;
    item->loaded = loaded;
    item->total = total;
    pd_inbox_post(job->inbox, item);
}

static void set_text(pd_inbound *item, const char *text) {
    item->text_len = strlen(text);
    item->text = pd_xstrndup(text, item->text_len);
}

static void fetch_run(void *data, bool cancelled) {
    fetch_job *job = data;
    if (cancelled || pd_cancel_is_set(job->cancel)) {
        goto done;
    }
    pd_inbound *item = pd_inbound_new(PD_INBOUND_IMAGE_FETCHED);
    item->key = job->key;
    pd_str url = pd_str_c(job->url);
    char *cached = pd_image_cache_path(job->root, url);
    char *path = NULL, *error = NULL;
    switch (job->policy) {
    case POLICY_ONLY_IF_CACHED:
        if (!is_regular_file(cached)) {
            set_text(item, "Image is not available in the local cache.");
        } else {
            item->ok = true;
            item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_FILE;
            item->text = cached;
            item->text_len = strlen(cached);
            cached = NULL;
        }
        break;
    case POLICY_NONE: {
        /* Fetched under a private name and never kept on disk. */
        char id[37], name[64];
        pd_uuid(id);
        snprintf(name, sizeof name, "pam-uncached-%s", id);
        path = pd_fetch_to_cache_reporting(&job->http, job->root, url, pd_str_c(name), job->headers,
                                           job->header_count, &job->cancel->flag, report_progress, job, &error);
        if (path) {
            FILE *file = fopen(path, "rb");
            if (!file) {
                pd_string message = {NULL, 0, 0};
                pd_mu_os_error(errno, &message);
                item->text_len = message.len;
                item->text = pd_string_finish(&message);
            } else {
                pd_string bytes = {NULL, 0, 0};
                char chunk[65536];
                size_t n;
                while ((n = fread(chunk, 1, sizeof chunk, file)) > 0) {
                    pd_string_push(&bytes, chunk, n);
                }
                fclose(file);
                item->ok = true;
                item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_BYTES;
                item->payload_len = bytes.len;
                item->payload = (uint8_t *)(bytes.ptr ? bytes.ptr : pd_xmalloc(1));
            }
            remove(path);
            free(path);
        } else {
            item->text = error ? error : pd_xstrndup("", 0);
            item->text_len = strlen(item->text);
        }
        break;
    }
    case POLICY_RELOAD: remove(cached); /* fall through */
    default:
        path = pd_fetch_to_cache_reporting(&job->http, job->root, url, pd_str_make("", 0), job->headers,
                                           job->header_count, &job->cancel->flag, report_progress, job, &error);
        if (path) {
            item->ok = true;
            item->source_kind = PAM_DESKTOP_IMAGE_SOURCE_FILE;
            item->text = path;
            item->text_len = strlen(path);
        } else {
            item->text = error ? error : pd_xstrndup("", 0);
            item->text_len = strlen(item->text);
        }
        break;
    }
    free(cached);
    if (!pd_cancel_is_set(job->cancel)) {
        pd_inbox_post(job->inbox, item);
    } else {
        pd_inbound_free(item);
    }
done:
    pd_inbox_release(job->inbox);
    pd_cancel_release(job->cancel);
    pd_header_pairs_free(job->headers, job->header_count);
    free(job->root);
    free(job->url);
    free(job);
}

/* Downloads a remote image on the pool and reports through the inbox. */
static void fetch(images *im, uint64_t key, pd_str url, cache_policy policy, pd_str headers, bool wants_progress,
                  pd_cancel *cancel) {
    if (!im->environment.http.client) {
        if (im->environment.inbox) {
            pd_inbound *item = pd_inbound_new(PD_INBOUND_IMAGE_FETCHED);
            item->key = key;
            set_text(item, "Network images are unavailable.");
            pd_inbox_post(im->environment.inbox, item);
        }
        return;
    }
    fetch_job *job = pd_xcalloc(1, sizeof *job);
    job->inbox = pd_inbox_retain(im->environment.inbox);
    job->http = im->environment.http;
    job->root = pd_xstrndup(im->environment.cache_root, strlen(im->environment.cache_root));
    job->url = pd_mu_dup(url);
    job->policy = policy;
    job->headers = pd_parse_image_request_headers(headers, &job->header_count);
    job->wants_progress = wants_progress;
    job->cancel = pd_cancel_retain(cancel);
    job->key = key;
    pd_worker_pool_run(im->pool, fetch_run, job);
}

/* Finds or starts the decoded image of `source` and registers `node` as a user. */
static uint64_t acquire(images *im, pd_ctx *ctx, uint64_t node, slot which, pd_str source, uint32_t bucket,
                        cache_policy policy, pd_str headers, bool wants_progress) {
    /* Uncached and reloaded images are never shared with other nodes. */
    bool shared = policy == POLICY_DEFAULT || policy == POLICY_FORCE_CACHE || policy == POLICY_ONLY_IF_CACHED;
    pd_string id = {NULL, 0, 0};
    char head[16];
    int n = snprintf(head, sizeof head, "%u|", (unsigned)bucket);
    pd_string_push(&id, head, (size_t)n);
    pd_string_push_str(&id, source);
    if (!shared) {
        char uuid[37];
        pd_uuid(uuid);
        pd_string_push(&id, "|", 1);
        pd_string_push(&id, uuid, 36);
    }
    index_slot *found = index_find(&im->index, pd_string_view(&id));
    entry *existing = found ? find_entry(im, found->value) : NULL;
    if (existing) {
        user u = {node, which};
        PD_VEC_PUSH(existing->users, existing->user_len, existing->user_cap, u);
        idle_remove(im, found->value);
        pd_string_free(&id);
        return found->value;
    }
    uint64_t key = im->next_key++;
    pd_cancel *cancel = pd_cancel_new();
    pd_image_location location = locate(im, source);
    bool has_max = bucket != 0;
    entry *e = pd_xcalloc(1, sizeof *e);
    e->state = STATE_FETCHING;
    switch (location.kind) {
    case PD_IMAGE_LOCATION_BYTES:
        push_load(ctx, key, pd_shared_bytes_take(location.bytes, location.len), NULL, has_max, bucket);
        location.bytes = NULL;
        e->state = STATE_DECODING;
        break;
    case PD_IMAGE_LOCATION_FILE:
        push_load(ctx, key, NULL, location.path, has_max, bucket);
        location.path = NULL;
        e->state = STATE_DECODING;
        break;
    case PD_IMAGE_LOCATION_REMOTE:
        fetch(im, key, source, policy, headers, wants_progress, cancel);
        e->remote = true;
        break;
    case PD_IMAGE_LOCATION_INVALID: {
        rejected r = {key, location.message};
        PD_VEC_PUSH(im->rejected, im->rejected_len, im->rejected_cap, r);
        break;
    }
    }
    pd_image_location_free(&location);
    index_insert(&im->index, pd_string_view(&id), key);
    e->id = id;
    pd_string_push_str(&e->uri, source);
    e->cancel = cancel;
    user u = {node, which};
    PD_VEC_PUSH(e->users, e->user_len, e->user_cap, u);
    pd_idmap_insert(&im->entries, key, &e, NULL);
    return key;
}

/* ---- presenting ----------------------------------------------------------------------------- */

static bool content_eq(bool has_a, const pam_desktop_image_content *a, bool has_b, const pam_desktop_image_content *b) {
    if (has_a != has_b) {
        return false;
    }
    if (!has_a) {
        return true;
    }
    bool tint = a->has_tint == b->has_tint &&
                (!a->has_tint || (a->tint.r == b->tint.r && a->tint.g == b->tint.g && a->tint.b == b->tint.b &&
                                  a->tint.a == b->tint.a));
    bool overlay = a->has_overlay == b->has_overlay &&
                   (!a->has_overlay || (a->overlay.r == b->overlay.r && a->overlay.g == b->overlay.g &&
                                        a->overlay.b == b->overlay.b && a->overlay.a == b->overlay.a));
    return a->key == b->key && a->fit == b->fit && tint && overlay && a->insets.left == b->insets.left &&
           a->insets.top == b->insets.top && a->insets.right == b->insets.right &&
           a->insets.bottom == b->insets.bottom && a->opacity == b->opacity;
}

/* Pushes what the node shows now: the image, the previous one, the
 * placeholder or nothing. */
static void present(images *im, pd_ctx *ctx, uint64_t id) {
    node_image *n = find_node(im, id);
    if (!n) {
        return;
    }
    uint64_t key = 0;
    float opacity = 1.0f;
    if (is_ready(im, n->main)) {
        key = n->main;
        opacity = n->fade;
    } else if (is_ready(im, n->previous)) {
        key = n->previous;
    } else if (is_ready(im, n->placeholder)) {
        key = n->placeholder;
    }
    bool has_content = false;
    pam_desktop_image_content content;
    memset(&content, 0, sizeof content);
    const pd_scene_node *scene_node = key ? pd_scene_node_get(ctx->scene, id) : NULL;
    if (scene_node) {
        has_content = true;
        content.key = key;
        content.opacity = opacity;
        if (n->sketch) {
            /* Strokes are normalised to the aspect-fit rectangle of the whole view. */
            content.fit = PAM_DESKTOP_IMAGE_FIT_CONTAIN;
        } else {
            pd_props props = pd_scene_node_props(scene_node);
            content.fit = fit_of(props);
            pd_color tint;
            if (pd_props_color(props, PD_KEY_TINT_COLOR, &tint)) {
                content.has_tint = true;
                content.tint.r = tint.r;
                content.tint.g = tint.g;
                content.tint.b = tint.b;
                content.tint.a = tint.a;
            }
            const float *w = scene_node->decoration.border.widths;
            content.insets.left = w[0];
            content.insets.top = w[1];
            content.insets.right = w[2];
            content.insets.bottom = w[3];
        }
    }
    if (!content_eq(has_content, &content, n->has_pushed, &n->pushed)) {
        if (n->sketch) {
            entry *e = find_entry(im, key);
            pd_image_natural_size natural = {id, false, pd_size_new(0.0f, 0.0f)};
            if (e && e->state == STATE_READY) {
                natural.has_size = true;
                natural.size = e->size;
            }
            PD_VEC_PUSH(im->natural, im->natural_len, im->natural_cap, natural);
        }
        push_set(ctx, id, has_content, content);
        n->has_pushed = has_content;
        n->pushed = content;
    }
}

/* The main image of `id` is decoded: it replaces what was on screen. */
static void shown(images *im, pd_ctx *ctx, uint64_t id, uint64_t key, pd_size size, bool fresh_remote) {
    node_image *n = find_node(im, id);
    if (!n || n->main != key) {
        return;
    }
    uint64_t released[2];
    size_t released_count = 0;
    if (n->previous) {
        released[released_count++] = n->previous;
        n->previous = 0;
    }
    if (n->placeholder) {
        released[released_count++] = n->placeholder;
        n->placeholder = 0;
    }
    bool had_picture = released_count > 0;
    n->placeholder_source.len = 0;
    const pd_scene_node *scene_node = pd_scene_node_get(ctx->scene, id);
    int64_t fade_ms = scene_node ? pd_props_integer_or(pd_scene_node_props(scene_node), PD_KEY_IMAGE_FADE_DURATION_MS,
                                                       DEFAULT_FADE_MS)
                                 : DEFAULT_FADE_MS;
    fade_ms = fade_ms < 0 ? 0 : fade_ms > 10000 ? 10000 : fade_ms;
    /* Only images that arrived from the network fade in, over nothing. */
    if (fresh_remote && fade_ms > 0 && !ctx->reduced_motion && !had_picture) {
        n->fade = 0.0f;
        pd_animator_start(ctx->animator, pd_owner_make(PD_OWNER_IMAGE, id, 0), 0.0f, 1.0f,
                          pd_curve_timing((uint32_t)fade_ms, pd_easing_simple(PD_EASING_OUT_CUBIC)), 0, ctx->now_ms);
    } else {
        n->fade = 1.0f;
    }
    for (size_t i = 0; i < released_count; i++) {
        release(im, ctx, released[i], id);
    }
    entry *e = find_entry(im, key);
    pd_wiremap map = {NULL, 0, 0};
    pd_wiremap_insert_text(&map, "uri", e ? pd_string_view(&e->uri) : pd_str_make("", 0));
    pd_wiremap_insert_float(&map, "width", (double)size.width);
    pd_wiremap_insert_float(&map, "height", (double)size.height);
    emit_map(ctx, id, PD_KEY_ON_IMAGE_LOAD, PD_EVENT_IMAGE_LOAD, &map);
    emit_empty(ctx, id, PD_KEY_ON_IMAGE_LOAD_END, PD_EVENT_IMAGE_LOAD_END);
    present(im, ctx, id);
}

static void failed(images *im, pd_ctx *ctx, uint64_t key, pd_str message) {
    entry *e = find_entry(im, key);
    if (!e) {
        return;
    }
    size_t count = e->user_len;
    user *users = pd_xmalloc(sizeof(user) * (count ? count : 1));
    memcpy(users, e->users, sizeof(user) * count);
    forget(im, key);
    for (size_t i = 0; i < count; i++) {
        uint64_t id = users[i].node;
        node_image *n = find_node(im, id);
        if (!n) {
            continue;
        }
        if (users[i].slot == SLOT_MAIN && n->main == key) {
            n->main = 0;
            uint64_t previous = n->previous;
            n->previous = 0;
            if (previous) {
                release(im, ctx, previous, id);
            }
            pd_wiremap map = {NULL, 0, 0};
            pd_wiremap_insert_text(&map, "error", message);
            emit_map(ctx, id, PD_KEY_ON_IMAGE_ERROR, PD_EVENT_IMAGE_ERROR, &map);
            emit_empty(ctx, id, PD_KEY_ON_IMAGE_LOAD_END, PD_EVENT_IMAGE_LOAD_END);
        } else if (users[i].slot == SLOT_PLACEHOLDER && n->placeholder == key) {
            n->placeholder = 0;
        }
        present(im, ctx, id);
    }
    free(users);
}

void pd_images_failed(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_str message) {
    failed((images *)self, ctx, key, pd_str_make(message.ptr ? message.ptr : "", message.ptr ? message.len : 0));
}

/* ---- sync ---------------------------------------------------------------------------------- */

static bool string_is(const pd_string *s, pd_str text) { return pd_str_eq(pd_string_view(s), text); }

static void set_string(pd_string *s, pd_str text) {
    s->len = 0;
    pd_string_push_str(s, text);
}

/* Brings the image of a node in line with its properties and size. */
static void sync(images *im, pd_ctx *ctx, uint64_t id) {
    const pd_scene_node *scene_node = pd_scene_node_get(ctx->scene, id);
    if (!scene_node) {
        return;
    }
    pd_props props = pd_scene_node_props(scene_node);
    pd_size size = pd_rect_size(scene_node->frame);
    float scale = pd_maxf(ctx->scene->environment.scale, 0.1f);
    node_image *n = find_node(im, id);
    bool poster = n && n->poster, suppressed = n && n->suppressed;
    pd_str authored = suppressed ? pd_str_make("", 0)
                      : poster   ? pd_props_text_or_empty(props, PD_KEY_MEDIA_THUMBNAIL_SOURCE)
                                 : pd_props_text_or_empty(props, PD_KEY_SOURCE);
    pd_str set, picked;
    pd_str chosen = authored;
    if (!poster && pd_props_text(props, PD_KEY_IMAGE_SOURCE_SET, &set) &&
        pd_images_pick_from_source_set(set, scale, size.width, &picked)) {
        chosen = picked;
    }
    pd_string source = {NULL, 0, 0};
    pd_string_push_str(&source, pd_mu_trim(chosen));
    cache_policy policy = policy_from_props(props);
    pd_str headers = pd_props_text_or_empty(props, PD_KEY_IMAGE_REQUEST_HEADERS);
    pd_str placeholder_text = pd_str_make("", 0);
    if (!pd_props_text(props, PD_KEY_IMAGE_LOADING_INDICATOR_SOURCE, &placeholder_text)) {
        pd_props_text(props, PD_KEY_IMAGE_DEFAULT_SOURCE, &placeholder_text);
    }
    pd_string placeholder_source = {NULL, 0, 0};
    pd_string_push_str(&placeholder_source, pd_mu_trim(placeholder_text));
    /* Tiled and unscaled images need every pixel; the others are decoded no
     * larger than the box needs. */
    float multiplier = pd_clampf(pd_props_number_or(props, PD_KEY_IMAGE_RESIZE_MULTIPLIER, 1.0f), 0.1f, 8.0f);
    pam_desktop_image_fit fit = fit_of(props);
    uint32_t bucket = fit == PAM_DESKTOP_IMAGE_FIT_CENTER || fit == PAM_DESKTOP_IMAGE_FIT_REPEAT
                          ? 0
                          : pd_images_bucket_for(pd_maxf(size.width, size.height) * scale * multiplier);
    bool wants_progress = pd_scene_node_handles(scene_node, PD_KEY_ON_IMAGE_PROGRESS);
    if (!n) {
        goto out;
    }
    n->dirty = false;
    pd_str src = pd_string_view(&source);
    if (src.len == 0) {
        uint64_t keys[3] = {n->main, n->previous, n->placeholder};
        n->main = n->previous = n->placeholder = 0;
        n->source.len = 0;
        n->placeholder_source.len = 0;
        for (size_t i = 0; i < 3; i++) {
            if (keys[i]) {
                release(im, ctx, keys[i], id);
            }
        }
        present(im, ctx, id);
        goto out;
    }
    /* A view without a size has nothing to decode for yet. */
    bool is_data = pd_mu_has_prefix_ci(src, "data:");
    if (pd_size_is_empty(size) && !is_data) {
        n->dirty = true;
        goto out;
    }
    bool grows = bucket != n->bucket && (bucket == 0 || (n->bucket != 0 && bucket > n->bucket));
    bool changed = !string_is(&n->source, src) || !n->has_policy || n->policy != policy ||
                   !string_is(&n->headers, headers) || (grows && n->main != 0);
    if (changed) {
        uint64_t old_main = n->main, old_previous = n->previous;
        n->main = n->previous = 0;
        set_string(&n->source, src);
        n->has_policy = true;
        n->policy = policy;
        set_string(&n->headers, headers);
        n->bucket = bucket;
        n->fade = 1.0f;
        float ignored;
        pd_animator_cancel(ctx->animator, pd_owner_make(PD_OWNER_IMAGE, id, 0), ctx->now_ms, &ignored);
        /* The picture on screen stays until the new one is decoded. */
        uint64_t keep = old_main && is_ready(im, old_main) ? old_main : 0;
        if (old_previous) {
            release(im, ctx, old_previous, id);
        }
        if (old_main && !keep) {
            release(im, ctx, old_main, id);
        }
        n = find_node(im, id);
        if (n) {
            n->previous = keep;
        }
        emit_empty(ctx, id, PD_KEY_ON_IMAGE_LOAD_START, PD_EVENT_IMAGE_LOAD_START);
        uint64_t key = acquire(im, ctx, id, SLOT_MAIN, src, bucket, policy, headers, wants_progress);
        n = find_node(im, id);
        if (n) {
            n->main = key;
        }
        entry *e = find_entry(im, key);
        if (e && e->state == STATE_READY) {
            shown(im, ctx, id, key, e->size, false);
        }
    }
    /* The placeholder only matters while the main image is on its way. */
    n = find_node(im, id);
    if (!n) {
        goto out;
    }
    bool main_ready = n->main && is_ready(im, n->main);
    pd_str wanted = main_ready || n->previous ? pd_str_make("", 0) : pd_string_view(&placeholder_source);
    if (!string_is(&n->placeholder_source, wanted)) {
        uint64_t old = n->placeholder;
        n->placeholder = 0;
        set_string(&n->placeholder_source, wanted);
        if (old) {
            release(im, ctx, old, id);
        }
        if (wanted.len > 0) {
            uint64_t key =
                acquire(im, ctx, id, SLOT_PLACEHOLDER, wanted, bucket, POLICY_DEFAULT, pd_str_make("", 0), false);
            n = find_node(im, id);
            if (n) {
                n->placeholder = key;
            }
        }
    }
    present(im, ctx, id);
out:
    pd_string_free(&source);
    pd_string_free(&placeholder_source);
}

void pd_images_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    images *im = (images *)self;
    uint64_t id = change->id;
    if (change->kind == PD_CHANGE_CREATED && is_image(change->node_kind)) {
        node_image *n = pd_xcalloc(1, sizeof *n);
        n->fade = 1.0f;
        n->dirty = true;
        n->sketch = change->node_kind == PD_KIND_DRAWING_CANVAS;
        n->poster = change->node_kind == PD_KIND_MEDIA;
        node_image *previous;
        if (pd_idmap_insert(&im->nodes, id, &n, &previous)) {
            node_free(previous);
        }
        im->dirty = true;
    } else if (change->kind == PD_CHANGE_REMOVED && is_image(change->node_kind)) {
        node_image *n;
        if (pd_idmap_remove(&im->nodes, id, &n)) {
            uint64_t keys[3] = {n->main, n->previous, n->placeholder};
            node_free(n);
            for (size_t i = 0; i < 3; i++) {
                if (keys[i]) {
                    release(im, ctx, keys[i], id);
                }
            }
        }
    } else if (change->kind == PD_CHANGE_UPDATED || change->kind == PD_CHANGE_FRAME) {
        node_image *n = find_node(im, id);
        if (n) {
            n->dirty = true;
            im->dirty = true;
        }
    }
}

void pd_images_after_commit(pd_controller *self, pd_ctx *ctx) {
    images *im = (images *)self;
    if (!im->dirty) {
        return;
    }
    im->dirty = false;
    uint64_t *ids = pd_xmalloc(sizeof(uint64_t) * (pd_idmap_len(&im->nodes) + 1));
    size_t count = 0, position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&im->nodes, &position, &id, &value)) {
        if ((*(node_image **)value)->dirty) {
            ids[count++] = id;
        }
    }
    for (size_t i = 0; i < count; i++) {
        sync(im, ctx, ids[i]);
    }
    free(ids);
    rejected *list = im->rejected;
    size_t len = im->rejected_len;
    im->rejected = NULL;
    im->rejected_len = im->rejected_cap = 0;
    for (size_t i = 0; i < len; i++) {
        failed(im, ctx, list[i].key, pd_str_c(list[i].message));
    }
    free(list);
}

void pd_images_on_inbound(pd_controller *self, pd_ctx *ctx, pd_inbound *item) {
    images *im = (images *)self;
    entry *e = find_entry(im, item->key);
    if (!e) {
        return;
    }
    if (item->kind == PD_INBOUND_IMAGE_PROGRESS) {
        int64_t loaded = item->loaded > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)item->loaded;
        int64_t total = item->total > (uint64_t)INT64_MAX ? 0 : (int64_t)item->total;
        size_t count = e->user_len;
        user *users = pd_xmalloc(sizeof(user) * (count ? count : 1));
        memcpy(users, e->users, sizeof(user) * count);
        for (size_t i = 0; i < count; i++) {
            if (users[i].slot == SLOT_MAIN) {
                pd_wiremap map = {NULL, 0, 0};
                pd_wiremap_insert_integer(&map, "loaded", loaded);
                pd_wiremap_insert_integer(&map, "total", total);
                emit_map(ctx, users[i].node, PD_KEY_ON_IMAGE_PROGRESS, PD_EVENT_IMAGE_PROGRESS, &map);
            }
        }
        free(users);
    } else if (item->kind == PD_INBOUND_IMAGE_FETCHED) {
        if (item->ok) {
            e->state = STATE_DECODING;
            /* The decode bucket is the part of the index key before '|'. */
            pd_str id = pd_string_view(&e->id);
            const char *bar = memchr(id.ptr, '|', id.len);
            uint64_t bucket = 0;
            bool has_max = pd_parse_usize(pd_str_make(id.ptr, bar ? (size_t)(bar - id.ptr) : id.len), &bucket) &&
                           bucket <= UINT32_MAX && bucket != 0;
            if (item->source_kind == PAM_DESKTOP_IMAGE_SOURCE_BYTES) {
                uint8_t *bytes = item->payload ? item->payload : pd_xmalloc(1);
                push_load(ctx, item->key, pd_shared_bytes_take(bytes, item->payload ? item->payload_len : 0), NULL,
                          has_max, (uint32_t)bucket);
                item->payload = NULL;
                item->payload_len = 0;
            } else {
                push_load(ctx, item->key, NULL, pd_xstrndup(item->text ? item->text : "", item->text_len), has_max,
                          (uint32_t)bucket);
            }
        } else {
            failed(im, ctx, item->key, pd_str_make(item->text ? item->text : "", item->text ? item->text_len : 0));
        }
    }
}

void pd_images_loaded(pd_controller *self, pd_ctx *ctx, uint64_t key, pam_desktop_size size) {
    images *im = (images *)self;
    entry *e = find_entry(im, key);
    if (!e) {
        /* Released while decoding and already forgotten. */
        push_release(ctx, key);
        return;
    }
    e->state = STATE_READY;
    e->size = pd_size_new(size.width, size.height);
    bool remote = e->remote;
    size_t count = e->user_len;
    if (count == 0) {
        PD_VEC_PUSH(im->idle, im->idle_len, im->idle_cap, key);
        trim(im, ctx);
        return;
    }
    user *users = pd_xmalloc(sizeof(user) * count);
    memcpy(users, e->users, sizeof(user) * count);
    for (size_t i = 0; i < count; i++) {
        if (users[i].slot == SLOT_MAIN) {
            shown(im, ctx, users[i].node, key, pd_size_new(size.width, size.height), remote);
        } else {
            present(im, ctx, users[i].node);
        }
    }
    free(users);
}

void pd_images_set_suppressed(pd_controller *self, pd_ctx *ctx, uint64_t id, bool hidden) {
    images *im = (images *)self;
    node_image *n = find_node(im, id);
    if (n && n->suppressed != hidden) {
        n->suppressed = hidden;
        sync(im, ctx, id);
    }
}

void pd_images_on_sample(pd_controller *self, pd_ctx *ctx, uint64_t id, float value) {
    images *im = (images *)self;
    node_image *n = find_node(im, id);
    if (n) {
        n->fade = pd_clampf(value, 0.0f, 1.0f);
        present(im, ctx, id);
    }
}

pd_image_natural_size *pd_images_take_natural_sizes(pd_controller *self, size_t *count) {
    images *im = (images *)self;
    pd_image_natural_size *list = im->natural;
    *count = im->natural_len;
    im->natural = NULL;
    im->natural_len = im->natural_cap = 0;
    return list;
}

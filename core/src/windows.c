/* windows.rs: `Modal` nodes marked as window surfaces become native windows. */
#include <stdlib.h>
#include <string.h>

#include "ctl_util.h"
#include "pd_hash.h"
#include "pd_keys.h"
#include "pd_props.h"
#include "pd_windows.h"

/* `WindowConfig` with an owned title. */
typedef struct window_config {
    char *title;
    size_t title_len;
    pd_size size;
    bool has_min_size;
    pd_size min_size;
    bool resizable;
    bool decorated;
    bool has_parent;
    pam_desktop_window_id parent;
    bool modal;
    bool remember;
} window_config;

typedef struct surface {
    pam_desktop_window_id window;
    bool open;
    /* Content size of the window, as last known. */
    pd_size size;
    bool has_config;
    window_config config;
    bool dirty;
} surface;

typedef struct windows {
    pd_idmap surfaces; /* surface */
    pam_desktop_window_id next_window;
    /* Surface sizes the engine must learn (has_size false when closed). */
    pd_surface_size *resized;
    size_t resized_len, resized_cap;
    bool dirty;
} windows;

static void config_free(window_config *config) {
    free(config->title);
    config->title = NULL;
}

static bool size_eq(pd_size a, pd_size b) { return a.width == b.width && a.height == b.height; }

static bool config_eq(const window_config *a, const window_config *b) {
    return a->title_len == b->title_len && memcmp(a->title, b->title, a->title_len) == 0 && size_eq(a->size, b->size) &&
           a->has_min_size == b->has_min_size && (!a->has_min_size || size_eq(a->min_size, b->min_size)) &&
           a->resizable == b->resizable && a->decorated == b->decorated && a->has_parent == b->has_parent &&
           (!a->has_parent || a->parent == b->parent) && a->modal == b->modal && a->remember == b->remember;
}

static void push_resized(windows *w, pd_node_id id, bool has_size, pd_size size) {
    pd_surface_size entry = {id, has_size, has_size ? size : (pd_size){0.0f, 0.0f}};
    PD_VEC_PUSH(w->resized, w->resized_len, w->resized_cap, entry);
}

static void push_close(pd_ctx *ctx, pam_desktop_window_id window) {
    pd_host_command command;
    memset(&command, 0, sizeof command);
    command.kind = PD_COMMAND_CLOSE_WINDOW;
    command.window = window;
    pd_ctx_push_command(ctx, &command);
}

static void apply_open_window(pam_desktop_backend *backend, const pd_host_command *command) {
    const window_config *config = command->payload;
    pam_desktop_window_config out;
    memset(&out, 0, sizeof out);
    out.title.ptr = config->title ? config->title : "";
    out.title.len = config->title_len;
    out.size.width = config->size.width;
    out.size.height = config->size.height;
    out.has_min_size = config->has_min_size;
    out.min_size.width = config->min_size.width;
    out.min_size.height = config->min_size.height;
    out.resizable = config->resizable;
    out.decorated = config->decorated;
    out.has_parent = config->has_parent;
    out.parent = config->parent;
    out.modal = config->modal;
    out.remember = config->remember;
    backend->vtable->open_window(backend->self, command->window, &out);
}

static void free_open_window(void *payload) {
    window_config *config = payload;
    config_free(config);
    free(config);
}

pd_controller *pd_windows_new(const pd_controller_env *env) {
    (void)env;
    windows *w = pd_xcalloc(1, sizeof *w);
    pd_idmap_init(&w->surfaces, sizeof(surface));
    w->next_window = PAM_DESKTOP_MAIN_WINDOW + 1;
    return (pd_controller *)w;
}

void pd_windows_free(pd_controller *self) {
    windows *w = (windows *)self;
    if (!w) {
        return;
    }
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&w->surfaces, &position, &id, &value)) {
        surface *s = value;
        if (s->has_config) {
            config_free(&s->config);
        }
    }
    pd_idmap_free(&w->surfaces);
    free(w->resized);
    free(w);
}

static void publish(windows *w, pd_ctx *ctx) {
    pd_id_vec roots = {NULL, 0, 0};
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&w->surfaces, &position, &id, &value)) {
        if (((surface *)value)->open) {
            pdx_ids_push(&roots, id);
        }
    }
    pd_scene_set_window_roots(ctx->scene, roots.items, roots.len);
    pdx_ids_free(&roots);
}

void pd_windows_on_change(pd_controller *self, pd_ctx *ctx, const pd_change *change) {
    windows *w = (windows *)self;
    switch (change->kind) {
    case PD_CHANGE_CREATED:
        if (change->node_kind == PD_KIND_MODAL && pdx_node_handles(ctx->scene, change->id, PD_KEY_WINDOW_SURFACE)) {
            surface s;
            memset(&s, 0, sizeof s);
            s.window = w->next_window;
            w->next_window += 1;
            s.dirty = true;
            surface previous;
            if (pd_idmap_insert(&w->surfaces, change->id, &s, &previous) && previous.has_config) {
                config_free(&previous.config);
            }
            w->dirty = true;
        }
        return;
    case PD_CHANGE_REMOVED:
        if (change->node_kind == PD_KIND_MODAL) {
            surface s;
            if (pd_idmap_remove(&w->surfaces, change->id, &s)) {
                if (s.open) {
                    push_close(ctx, s.window);
                }
                if (s.has_config) {
                    config_free(&s.config);
                }
                push_resized(w, change->id, false, (pd_size){0.0f, 0.0f});
                publish(w, ctx);
            }
        }
        return;
    case PD_CHANGE_UPDATED: {
        surface *s = pd_idmap_get(&w->surfaces, change->id);
        if (s) {
            s->dirty = true;
            w->dirty = true;
        }
        return;
    }
    default:
        return;
    }
}

/* `number_or(key, default).clamp(1.0, 16_384.0)` (NaN passes through). */
static float length(pd_props props, uint16_t key, float fallback) {
    float value = pd_props_number_or(props, key, fallback);
    if (value < 1.0f) {
        value = 1.0f;
    }
    if (value > 16384.0f) {
        value = 16384.0f;
    }
    return value;
}

/* `.chars().take(512)`: the byte length of the first 512 chars. */
static size_t take_chars(pd_str text, size_t count) {
    size_t chars = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (((uint8_t)text.ptr[i] & 0xC0) != 0x80) {
            if (chars == count) {
                return i;
            }
            chars++;
        }
    }
    return text.len;
}

void pd_windows_after_commit(pd_controller *self, pd_ctx *ctx) {
    windows *w = (windows *)self;
    if (!w->dirty) {
        return;
    }
    w->dirty = false;
    pd_id_vec dirty = {NULL, 0, 0};
    size_t position = 0;
    uint64_t key;
    void *value;
    while (pd_idmap_next(&w->surfaces, &position, &key, &value)) {
        if (((surface *)value)->dirty) {
            pdx_ids_push(&dirty, key);
        }
    }
    for (size_t i = 0; i < dirty.len; i++) {
        pd_node_id id = dirty.items[i];
        const pd_scene_node *node = pd_scene_node_get(ctx->scene, id);
        if (!node) {
            continue;
        }
        pd_props props = pd_scene_node_props(node);
        bool visible = pd_props_flag_or(props, PD_KEY_VISIBLE, true);
        window_config config;
        memset(&config, 0, sizeof config);
        float min_width, min_height;
        if (pd_props_number(props, PD_KEY_WINDOW_MIN_WIDTH, &min_width) &&
            pd_props_number(props, PD_KEY_WINDOW_MIN_HEIGHT, &min_height) && min_width >= 1.0f &&
            min_height >= 1.0f) {
            config.has_min_size = true;
            config.min_size.width = min_width;
            config.min_size.height = min_height;
        }
        pd_str title;
        if (!pd_props_text(props, PD_KEY_WINDOW_TITLE, &title)) {
            title = pd_str_make("", 0);
        }
        config.title_len = take_chars(title, 512);
        config.title = pd_xstrndup(title.ptr ? title.ptr : "", config.title_len);
        config.size.width = length(props, PD_KEY_WINDOW_WIDTH, 640.0f);
        config.size.height = length(props, PD_KEY_WINDOW_HEIGHT, 480.0f);
        config.resizable = pd_props_flag_or(props, PD_KEY_WINDOW_RESIZABLE, true);
        config.decorated = true;
        config.has_parent = true;
        config.parent = PAM_DESKTOP_MAIN_WINDOW;
        config.modal = pd_props_flag_or(props, PD_KEY_WINDOW_MODAL, false);
        config.remember = false;
        surface *s = pd_idmap_get(&w->surfaces, id);
        if (!s) {
            config_free(&config);
            continue;
        }
        s->dirty = false;
        if (!visible) {
            if (s->open) {
                s->open = false;
                push_close(ctx, s->window);
                if (s->has_config) {
                    config_free(&s->config);
                    s->has_config = false;
                }
                push_resized(w, id, false, (pd_size){0.0f, 0.0f});
            }
            config_free(&config);
            continue;
        }
        if (!s->has_config || !config_eq(&s->config, &config)) {
            /* Opening, or a new title, size or policy for an open window. */
            bool resized = !s->has_config || !size_eq(s->config.size, config.size);
            window_config *payload = pd_xcalloc(1, sizeof *payload);
            *payload = config;
            payload->title = pd_xstrndup(config.title, config.title_len);
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_OPEN_WINDOW;
            command.window = s->window;
            command.payload = payload;
            command.apply = apply_open_window;
            command.free_payload = free_open_window;
            pd_ctx_push_command(ctx, &command);
            if (resized) {
                s->size = config.size;
                push_resized(w, id, true, config.size);
            }
            if (s->has_config) {
                config_free(&s->config);
            }
            s->config = config;
            s->has_config = true;
        } else {
            config_free(&config);
        }
        if (!s->open) {
            s->open = true;
            pd_host_command command;
            memset(&command, 0, sizeof command);
            command.kind = PD_COMMAND_SET_WINDOW_ROOT;
            command.window = s->window;
            command.has_id = true;
            command.id = id;
            pd_ctx_push_command(ctx, &command);
        }
    }
    pdx_ids_free(&dirty);
    publish(w, ctx);
}

bool pd_windows_has_resized(const pd_controller *self) { return ((const windows *)self)->resized_len > 0; }

pd_surface_size *pd_windows_take_resized(pd_controller *self, size_t *count) {
    windows *w = (windows *)self;
    pd_surface_size *out = w->resized;
    *count = w->resized_len;
    w->resized = NULL;
    w->resized_len = w->resized_cap = 0;
    return out;
}

bool pd_windows_root_of(const pd_controller *self, pam_desktop_window_id window, uint64_t *root) {
    const windows *w = (const windows *)self;
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&w->surfaces, &position, &id, &value)) {
        const surface *s = value;
        if (s->open && s->window == window) {
            *root = id;
            return true;
        }
    }
    return false;
}

void pd_windows_on_resized(pd_controller *self, pam_desktop_window_id window, pam_desktop_size size) {
    windows *w = (windows *)self;
    pd_size next = {size.width, size.height};
    size_t position = 0;
    uint64_t id;
    void *value;
    while (pd_idmap_next(&w->surfaces, &position, &id, &value)) {
        surface *s = value;
        if (s->window == window) {
            if (!size_eq(s->size, next)) {
                s->size = next;
                push_resized(w, id, true, next);
            }
            return;
        }
    }
}

void pd_windows_on_close_requested(pd_controller *self, pd_ctx *ctx, pam_desktop_window_id window) {
    uint64_t id;
    if (pd_windows_root_of(self, window, &id)) {
        pd_ctx_emit_if(ctx, id, PD_KEY_ON_MODAL_REQUEST_CLOSE, PD_EVENT_MODAL_REQUEST_CLOSE, NULL, 0);
    }
}

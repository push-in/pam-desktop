/* The ssh module's assumed API (renamed by ssh_names.h) on the host's
 * WireMap (src/wiremap.c, the byte-exact port of wiremap.rs) and the core's
 * pd_reply, and the module itself behind pd_host_module. */
#include <stdlib.h>
#include <string.h>

#include "core_assumed.h"
#include "util.h"
#include "wiremap_assumed.h"

/* The host's WireMap under names that survive the renaming below. */
typedef pam_wiremap host_map;
static inline void host_map_free(host_map *map) { pam_wiremap_free(map); }
static inline pam_wiremap_error host_map_decode(const uint8_t *payload, size_t length, host_map *map) {
    return pam_wiremap_decode(payload, length, map);
}
static inline void host_map_encode(const host_map *map, pam_buf *output) { pam_wiremap_encode(map, output); }
static inline bool host_map_integer(const host_map *map, const char *key, int64_t *value) {
    return pam_wiremap_integer(map, key, value);
}
static inline bool host_map_boolean(const host_map *map, const char *key, bool *value) {
    return pam_wiremap_boolean(map, key, value);
}

#include "ssh_names.h"

#include "pam_ssh.h"
#include "ssh_core_adapter.h"

/* ---- WireMap ---------------------------------------------------------------- */

struct pam_wiremap {
    host_map map;
};

pam_wiremap *pam_wiremap_new(void) { return calloc(1, sizeof(pam_wiremap)); }

void pam_wiremap_free(pam_wiremap *map) {
    if (!map) return;
    host_map_free(&map->map);
    free(map);
}

pam_wiremap *pam_wiremap_decode(const uint8_t *payload, size_t length, const char **error) {
    pam_wiremap *map = pam_wiremap_new();
    if (!map) {
        *error = "out of memory";
        return NULL;
    }
    pam_wiremap_error status = host_map_decode(payload, length, &map->map);
    if (status != PAM_WIREMAP_OK) {
        *error = pam_wiremap_error_text(status);
        pam_wiremap_free(map);
        return NULL;
    }
    return map;
}

uint8_t *pam_wiremap_encode(const pam_wiremap *map, size_t *length) {
    pam_buf encoded = {0};
    host_map_encode(&map->map, &encoded);
    *length = encoded.length;
    return encoded.data;
}

bool pam_wiremap_has(const pam_wiremap *map, const char *key) { return pam_wiremap_get(&map->map, key) != NULL; }

bool pam_wiremap_text(const pam_wiremap *map, const char *key, const char **text, size_t *length) {
    const pam_wire_entry *entry = pam_wiremap_get(&map->map, key);
    if (!entry || entry->tag != PAM_WIRE_TEXT) return false;
    *text = entry->text.data;
    *length = entry->text.length;
    return true;
}

bool pam_wiremap_integer(const pam_wiremap *map, const char *key, int64_t *value) {
    return host_map_integer(&map->map, key, value);
}

bool pam_wiremap_boolean(const pam_wiremap *map, const char *key, bool *value) {
    return host_map_boolean(&map->map, key, value);
}

/* WireMap::bytes: Bytes, and Text as its UTF-8 bytes. */
bool pam_wiremap_bytes(const pam_wiremap *map, const char *key, const uint8_t **bytes, size_t *length) {
    const pam_wire_entry *entry = pam_wiremap_get(&map->map, key);
    if (!entry || (entry->tag != PAM_WIRE_BYTES && entry->tag != PAM_WIRE_TEXT)) return false;
    *bytes = (const uint8_t *)entry->text.data;
    *length = entry->text.length;
    return true;
}

/* The host drops invalid keys silently; this API says so. */
bool pam_wiremap_insert_text(pam_wiremap *map, const char *key, const char *text, size_t length) {
    pam_wiremap_set_text(&map->map, key, text, length);
    return pam_wiremap_get(&map->map, key) != NULL;
}

bool pam_wiremap_insert_integer(pam_wiremap *map, const char *key, int64_t value) {
    pam_wiremap_set_integer(&map->map, key, value);
    return pam_wiremap_get(&map->map, key) != NULL;
}

bool pam_wiremap_insert_boolean(pam_wiremap *map, const char *key, bool value) {
    pam_wiremap_set_boolean(&map->map, key, value);
    return pam_wiremap_get(&map->map, key) != NULL;
}

bool pam_wiremap_insert_bytes(pam_wiremap *map, const char *key, const uint8_t *bytes, size_t length) {
    pam_wiremap_set_bytes(&map->map, key, bytes, length);
    return pam_wiremap_get(&map->map, key) != NULL;
}

bool pam_wiremap_insert_float(pam_wiremap *map, const char *key, double value) {
    pam_wiremap_set_float(&map->map, key, value);
    return pam_wiremap_get(&map->map, key) != NULL;
}

pam_wiremap *pam_request_map(const uint8_t *payload, size_t length, const char **error) {
    if (length == 0) {
        pam_wiremap *map = pam_wiremap_new();
        if (!map) *error = "out of memory";
        return map;
    }
    return pam_wiremap_decode(payload, length, error);
}

/* ---- Reply: one per request, answered or dropped once ---------------------- */

struct pam_reply {
    pd_reply core;
};

static void answer(pam_reply *reply, uint8_t status, const uint8_t *payload, size_t length) {
    if (!reply) return;
    pd_reply core = reply->core;
    free(reply);
    pd_reply_send(core, status, payload, length);
}

void pam_reply_success(pam_reply *reply, const uint8_t *payload, size_t length) {
    answer(reply, PD_MODULE_SUCCESS, payload, length);
}

void pam_reply_done(pam_reply *reply) { answer(reply, PD_MODULE_SUCCESS, NULL, 0); }

void pam_reply_map(pam_reply *reply, const pam_wiremap *map) {
    size_t length = 0;
    uint8_t *bytes = pam_wiremap_encode(map, &length);
    answer(reply, PD_MODULE_SUCCESS, bytes, length);
    free(bytes);
}

void pam_reply_failure(pam_reply *reply, const char *message) {
    answer(reply, PD_MODULE_FAILURE, (const uint8_t *)message, strlen(message));
}

void pam_reply_drop(pam_reply *reply) {
    if (!reply) return;
    pd_reply core = reply->core;
    free(reply);
    pd_reply_drop(core);
}

/* ---- the module ------------------------------------------------------------ */

typedef struct ssh_core_module {
    pd_host_module base; /* first: the core holds a pd_host_module * */
    pam_module module;
} ssh_core_module;

static void module_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    ssh_core_module *adapter = (ssh_core_module *)self;
    pam_reply *bridge = malloc(sizeof *bridge);
    char *name = malloc(method.len + 1);
    if (!bridge || !name) {
        free(bridge);
        free(name);
        pd_reply_send(reply, PD_MODULE_FAILURE, (const uint8_t *)"out of memory", 13);
        return;
    }
    bridge->core = reply;
    if (method.len) memcpy(name, method.ptr, method.len);
    name[method.len] = 0;
    adapter->module.call(adapter->module.self, name, payload, len, bridge);
    free(name);
}

static void module_reset(pd_host_module *self) {
    ssh_core_module *adapter = (ssh_core_module *)self;
    if (adapter->module.reset) adapter->module.reset(adapter->module.self);
}

static void module_free(pd_host_module *self) {
    ssh_core_module *adapter = (ssh_core_module *)self;
    adapter->module.destroy(adapter->module.self);
    free(adapter);
}

pd_host_module *pam_ssh_core_module(pam_terminal_hub *hub) {
    pam_module module = pam_ssh_module_new(hub);
    if (!module.self) return NULL;
    ssh_core_module *adapter = calloc(1, sizeof *adapter);
    if (!adapter) {
        module.destroy(module.self);
        return NULL;
    }
    adapter->base.call = module_call;
    adapter->base.reset = module_reset;
    adapter->base.free = module_free;
    adapter->module = module;
    return &adapter->base;
}

void pam_ssh_core_module_stats(pd_host_module *module, pam_ssh_core_stats *stats) {
    pam_ssh_stats inner;
    pam_ssh_module_stats(((ssh_core_module *)module)->module.self, &inner);
    *stats = (pam_ssh_core_stats){inner.threads, inner.active,    inner.sessions,
                                  inner.shells,  inner.transfers, inner.forwards};
}

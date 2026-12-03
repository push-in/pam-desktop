#include "core_adapter.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

typedef struct core_module {
    pd_host_module base; /* first: the core holds a pd_host_module * */
    pam_module *module;
} core_module;

/* One request in flight: the host reply the module answers, forwarding the
 * answer (or the drop) to the core's reply exactly once. */
typedef struct core_reply {
    pam_reply reply; /* first: the module holds a pam_reply * */
    pd_reply core;
} core_reply;

static void reply_send(pam_reply *reply, uint8_t status, const uint8_t *payload, size_t length) {
    core_reply *bridge = (core_reply *)reply;
    pd_reply core = bridge->core;
    free(bridge);
    pd_reply_send(core, status, payload, length);
}

static void reply_drop(pam_reply *reply) {
    core_reply *bridge = (core_reply *)reply;
    pd_reply core = bridge->core;
    free(bridge);
    pd_reply_drop(core);
}

static void module_call(pd_host_module *self, pd_str method, const uint8_t *payload, size_t len, pd_reply reply) {
    core_module *adapter = (core_module *)self;
    core_reply *bridge = pam_xcalloc(1, sizeof *bridge);
    bridge->reply.send = reply_send;
    bridge->reply.drop = reply_drop;
    bridge->core = reply;
    /* The host modules compare NUL-terminated names. */
    char *name = pam_xmalloc(method.len + 1);
    if (method.len) memcpy(name, method.ptr, method.len);
    name[method.len] = 0;
    adapter->module->call(adapter->module, name, payload, len, &bridge->reply);
    free(name);
}

static void module_reset(pd_host_module *self) {
    core_module *adapter = (core_module *)self;
    if (adapter->module->reset) adapter->module->reset(adapter->module);
}

static void module_free(pd_host_module *self) {
    core_module *adapter = (core_module *)self;
    adapter->module->destroy(adapter->module);
    free(adapter);
}

pd_host_module *pam_core_module(pam_module *module) {
    if (!module) return NULL;
    core_module *adapter = pam_xcalloc(1, sizeof *adapter);
    adapter->base.call = module_call;
    adapter->base.reset = module_reset;
    adapter->base.free = module_free;
    adapter->module = module;
    return &adapter->base;
}

void pam_core_modules(pam_named_module *modules, size_t count, char ***names, pd_host_module ***core_modules) {
    *names = pam_xcalloc(count ? count : 1, sizeof **names);
    *core_modules = pam_xcalloc(count ? count : 1, sizeof **core_modules);
    for (size_t i = 0; i < count; i++) {
        (*names)[i] = modules[i].name;
        (*core_modules)[i] = pam_core_module(modules[i].module);
    }
    free(modules);
}

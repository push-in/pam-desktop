#include "updates_module.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EXIT_DELAY_MS 150

void pam_exit_for_update(void) { _exit(0); }

static const char *policy_keyword(int policy) {
    return policy == PAM_POLICY_MANUAL ? "manual" : policy == PAM_POLICY_NOTIFY ? "notify" : "automatic";
}

void pam_updates_wire(const pam_snapshot *snapshot, int policy, pam_wiremap *map) {
    memset(map, 0, sizeof *map);
    int64_t downloaded = snapshot->downloaded_bytes > INT64_MAX ? INT64_MAX : (int64_t)snapshot->downloaded_bytes;
    int64_t total = snapshot->total_bytes > INT64_MAX ? INT64_MAX : (int64_t)snapshot->total_bytes;
    pam_wiremap_set_str(map, "state", pam_update_status_keyword(snapshot->status));
    pam_wiremap_set_str(map, "currentVersion", snapshot->current_version);
    pam_wiremap_set_integer(map, "downloadedBytes", downloaded);
    pam_wiremap_set_integer(map, "totalBytes", total);
    if (snapshot->available_version) pam_wiremap_set_str(map, "availableVersion", snapshot->available_version);
    if (snapshot->notes_url) pam_wiremap_set_str(map, "notesUrl", snapshot->notes_url);
    if (snapshot->error) pam_wiremap_set_str(map, "error", snapshot->error);
    if (policy >= 0) pam_wiremap_set_str(map, "policy", policy_keyword(policy));
}

/* The channel of the current PHP worker, replaced on reset. */
typedef struct events {
    pthread_mutex_t lock;
    pam_watch_channel *channel;
    int policy;
} events;

static pam_watch_channel *current(events *e) {
    pthread_mutex_lock(&e->lock);
    pam_watch_channel *channel = pam_watch_retain(e->channel);
    pthread_mutex_unlock(&e->lock);
    return channel;
}

static void publish(void *context, const pam_snapshot *snapshot) {
    events *e = context;
    pam_wiremap map;
    pam_updates_wire(snapshot, e->policy, &map);
    pam_buf encoded = {0};
    pam_wiremap_encode(&map, &encoded);
    pam_wiremap_free(&map);
    pam_watch_channel *channel = current(e);
    pam_watch_offer(channel, encoded);
    pam_watch_release(channel);
}

typedef struct updates {
    pam_module base;
    pam_updater *updater;
    events *events;
    pam_serial_worker *worker;
    pam_exit_fn exit;
} updates;

typedef char *(*operation_fn)(pam_updater *, pam_snapshot *);

typedef struct job {
    updates *module;
    operation_fn operation;
    pam_reply *reply;
    bool exits;
} job;

static void run_operation(void *data) {
    job *j = data;
    pam_snapshot snapshot;
    char *error = j->operation(j->module->updater, &snapshot);
    pam_reply *reply = j->reply;
    j->reply = NULL;
    if (error) {
        pam_reply_failure_owned(reply, error);
        return;
    }
    pam_wiremap map;
    pam_updates_wire(&snapshot, j->module->events->policy, &map);
    pam_snapshot_free(&snapshot);
    pam_reply_map(reply, &map);
    pam_wiremap_free(&map);
    if (j->exits) {
        pam_sleep_ms(EXIT_DELAY_MS);
        j->module->exit();
    }
}

static void release_job(void *data) {
    job *j = data;
    if (j->reply) pam_reply_drop(j->reply);
    free(j);
}

static void run_policy(void *data) {
    updates *module = data;
    if (pam_updater_run_policy(module->updater)) {
        pam_sleep_ms(EXIT_DELAY_MS);
        module->exit();
    }
}

static void operation(updates *module, pam_reply *reply, operation_fn fn, bool exits) {
    job *j = pam_xcalloc(1, sizeof *j);
    *j = (job){module, fn, reply, exits};
    pam_serial_worker_run(module->worker, run_operation, j, release_job);
}

static void updates_call(pam_module *self, const char *method, const uint8_t *payload, size_t length,
                         pam_reply *reply) {
    (void)payload;
    (void)length;
    updates *module = (updates *)self;
    if (!strcmp(method, "state")) {
        pam_snapshot snapshot = pam_updater_snapshot(module->updater);
        pam_wiremap map;
        pam_updates_wire(&snapshot, module->events->policy, &map);
        pam_snapshot_free(&snapshot);
        pam_reply_map(reply, &map);
        pam_wiremap_free(&map);
    } else if (!strcmp(method, "check")) {
        operation(module, reply, pam_updater_check, false);
    } else if (!strcmp(method, "download")) {
        operation(module, reply, pam_updater_download, false);
    } else if (!strcmp(method, "install")) {
        operation(module, reply, pam_updater_install, true);
    } else if (!strcmp(method, "next")) {
        pam_watch_channel *channel = current(module->events);
        pam_watch_next_reply(channel, reply);
        pam_watch_release(channel);
    } else {
        pam_reply_failure(reply, "Unknown updates method");
    }
}

static void updates_reset(pam_module *self) {
    updates *module = (updates *)self;
    pam_watch_channel *fresh = pam_watch_new();
    pthread_mutex_lock(&module->events->lock);
    pam_watch_channel *stale = module->events->channel;
    module->events->channel = fresh;
    pthread_mutex_unlock(&module->events->lock);
    pam_watch_close(stale);
    pam_watch_release(stale);
}

static void updates_destroy(pam_module *self) {
    updates *module = (updates *)self;
    pam_serial_worker_free(module->worker);
    pam_updater_free(module->updater);
    pam_watch_close(module->events->channel);
    pam_watch_release(module->events->channel);
    pthread_mutex_destroy(&module->events->lock);
    free(module->events);
    free(module);
}

pam_module *pam_updates_module_new(const char *application_id, const char *version, pam_update_config *config,
                                   pam_installed *installed, pam_http_client *client, bool development,
                                   pam_exit_fn exit) {
    updates *module = pam_xcalloc(1, sizeof *module);
    module->base.call = updates_call;
    module->base.reset = updates_reset;
    module->base.destroy = updates_destroy;
    module->events = pam_xcalloc(1, sizeof *module->events);
    pthread_mutex_init(&module->events->lock, NULL);
    module->events->channel = pam_watch_new();
    module->events->policy = config ? (int)config->policy : -1;
    module->updater = pam_updater_new(application_id, version, config, installed, client, publish, module->events);
    module->worker = pam_serial_worker_new("pam-updates");
    module->exit = exit ? exit : pam_exit_for_update;
    int policy = pam_updater_policy(module->updater);
    if (!development && policy >= 0 && policy != PAM_POLICY_MANUAL)
        pam_serial_worker_run(module->worker, run_policy, module, NULL);
    return &module->base;
}

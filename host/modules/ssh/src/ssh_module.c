/* mod.rs: the module, its shared state and the dispatch of methods. */
#include "pam_ssh.h"
#include "ssh_internal.h"
#include "ssh_platform.h"

#include <stdlib.h>
#include <string.h>

typedef struct ssh_module {
    ssh_shared *shared;
} ssh_module;

/* ---- flags ---------------------------------------------------------------- */

ssh_flag *ssh_flag_new(void)
{
    ssh_flag *flag = calloc(1, sizeof(*flag));
    if (flag) {
        atomic_init(&flag->references, 1);
        atomic_init(&flag->set, false);
    }
    return flag;
}

void ssh_flag_retain(ssh_flag *flag) { atomic_fetch_add(&flag->references, 1); }

void ssh_flag_release(ssh_flag *flag)
{
    if (flag && atomic_fetch_sub(&flag->references, 1) == 1)
        free(flag);
}

/* ---- permits -------------------------------------------------------------- */

bool ssh_permit_acquire(atomic_size_t *counter, size_t limit)
{
    size_t count = atomic_load(counter);
    for (;;) {
        if (count >= limit)
            return false;
        if (atomic_compare_exchange_weak(counter, &count, count + 1))
            return true;
    }
}

void ssh_permit_release(atomic_size_t *counter) { atomic_fetch_sub(counter, 1); }

/* ---- shared state ---------------------------------------------------------- */

void ssh_shared_retain(ssh_shared *shared) { atomic_fetch_add(&shared->references, 1); }

static void children_clear(ssh_children *children)
{
    for (size_t i = 0; i < children->count; i++) {
        ssh_child *child = &children->items[i];
        ssh_conn_release(child->conn);
        ssh_flag_release(child->flag);
        if (child->input)
            ssh_shell_input_release(child->input);
    }
    free(children->items);
    children->items = NULL;
    children->count = children->capacity = 0;
}

void ssh_shared_release(ssh_shared *shared)
{
    if (!shared || atomic_fetch_sub(&shared->references, 1) != 1)
        return;
    for (size_t i = 0; i < shared->slot_count; i++) {
        ssh_events_release(shared->slots[i].events);
        ssh_conn_release(shared->slots[i].live);
    }
    free(shared->slots);
    children_clear(&shared->shells);
    children_clear(&shared->transfers);
    children_clear(&shared->forwards);
    pthread_mutex_destroy(&shared->lock);
    if (shared->net_started)
        ssh_net_stop(); /* after the last session thread let go of it */
    free(shared);
}

ssh_slot *ssh_shared_slot(ssh_shared *shared, const char *id)
{
    for (size_t i = 0; i < shared->slot_count; i++)
        if (strcmp(shared->slots[i].id, id) == 0)
            return &shared->slots[i];
    return NULL;
}

static void slot_remove(ssh_shared *shared, ssh_slot *slot)
{
    ssh_events_release(slot->events);
    ssh_conn_release(slot->live);
    size_t index = (size_t)(slot - shared->slots);
    shared->slots[index] = shared->slots[shared->slot_count - 1];
    shared->slot_count--;
}

bool ssh_children_add(ssh_children *children, const char *id, const char *session, ssh_conn *conn,
                      ssh_flag *flag, ssh_shell_input *input)
{
    if (children->count == children->capacity) {
        size_t capacity = children->capacity ? children->capacity * 2 : 8;
        ssh_child *grown = realloc(children->items, capacity * sizeof(ssh_child));
        if (!grown)
            return false;
        children->items = grown;
        children->capacity = capacity;
    }
    ssh_child *child = &children->items[children->count++];
    memset(child, 0, sizeof(*child));
    strncpy(child->id, id, SSH_ID_SIZE - 1);
    strncpy(child->session, session, SSH_ID_SIZE - 1);
    child->conn = ssh_conn_retain(conn);
    child->flag = flag;
    if (flag)
        ssh_flag_retain(flag);
    child->input = input;
    return true;
}

ssh_child *ssh_children_find(ssh_children *children, const char *id)
{
    for (size_t i = 0; i < children->count; i++)
        if (strcmp(children->items[i].id, id) == 0)
            return &children->items[i];
    return NULL;
}

void ssh_children_remove(ssh_children *children, const char *id)
{
    ssh_child *child = ssh_children_find(children, id);
    if (!child)
        return;
    ssh_conn_release(child->conn);
    ssh_flag_release(child->flag);
    if (child->input)
        ssh_shell_input_release(child->input);
    *child = children->items[children->count - 1];
    children->count--;
}

void ssh_shared_ended(ssh_shared *shared, const char *id)
{
    /* Shells, transfers and forwards of the session live on its thread and
     * were stopped there; here the session is forgotten once PHP read its
     * last event, and at most SSH_MAX_ENDED ended sessions are kept. */
    pthread_mutex_lock(&shared->lock);
    ssh_slot *slot = ssh_shared_slot(shared, id);
    if (slot) {
        ssh_conn_release(slot->live);
        slot->live = NULL;
        if (ssh_events_finished(slot->events))
            slot_remove(shared, slot);
    }
    size_t ended = 0;
    for (size_t i = 0; i < shared->slot_count; i++)
        if (!shared->slots[i].live)
            ended++;
    while (ended > SSH_MAX_ENDED) {
        ssh_slot *oldest = NULL;
        for (size_t i = 0; i < shared->slot_count; i++)
            if (!shared->slots[i].live && (!oldest || shared->slots[i].order < oldest->order))
                oldest = &shared->slots[i];
        slot_remove(shared, oldest);
        ended--;
    }
    pthread_mutex_unlock(&shared->lock);
}

/* Shared::connection: the live connection of the request's `id`. */
static ssh_conn *connection(ssh_shared *shared, const pam_wiremap *data, const char **error)
{
    const char *id;
    size_t n;
    if (!pam_wiremap_text(data, "id", &id, &n) || n == 0 || n > 64) {
        *error = "ssh: session id required";
        return NULL;
    }
    char key[65];
    memcpy(key, id, n);
    key[n] = 0;
    pthread_mutex_lock(&shared->lock);
    ssh_slot *slot = ssh_shared_slot(shared, key);
    ssh_conn *conn = slot && slot->live ? ssh_conn_retain(slot->live) : NULL;
    pthread_mutex_unlock(&shared->lock);
    if (!conn)
        *error = "ssh: unknown session";
    return conn;
}

/* data.text("id").unwrap_or("") as a C string (ids longer than 64 bytes or
 * holding NUL match no session). */
static void id_of(const pam_wiremap *data, char out[66])
{
    const char *id;
    size_t n;
    out[0] = 0;
    if (pam_wiremap_text(data, "id", &id, &n) && n <= 64 && !memchr(id, 0, n)) {
        memcpy(out, id, n);
        out[n] = 0;
    } else if (pam_wiremap_text(data, "id", &id, &n) && n > 0) {
        strcpy(out, "\x01"); /* never a session id */
    }
}

static void disconnect(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    char id[66];
    id_of(data, id);
    pthread_mutex_lock(&shared->lock);
    ssh_slot *slot = ssh_shared_slot(shared, id);
    ssh_events *events = NULL;
    ssh_conn *live = NULL;
    if (slot) {
        events = slot->events;
        live = slot->live;
        size_t index = (size_t)(slot - shared->slots);
        shared->slots[index] = shared->slots[shared->slot_count - 1];
        shared->slot_count--;
    }
    pthread_mutex_unlock(&shared->lock);
    if (slot) {
        if (live) {
            ssh_conn_drop_permit(live); /* no longer open: its place is free */
            ssh_conn_stop(live);        /* says goodbye and offers the closed event */
        }
        else
            ssh_events_stop(events);
        ssh_conn_release(live);
        ssh_events_release(events);
    }
    pam_reply_done(reply);
}

static void next(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    char id[66];
    id_of(data, id);
    pthread_mutex_lock(&shared->lock);
    ssh_slot *slot = ssh_shared_slot(shared, id);
    ssh_events *events = slot ? slot->events : NULL;
    if (events)
        ssh_events_retain(events);
    pthread_mutex_unlock(&shared->lock);
    if (!events) {
        pam_reply_failure(reply, "ssh: unknown session");
        return;
    }
    ssh_events_next(events, reply);
    ssh_events_release(events);
    pthread_mutex_lock(&shared->lock);
    slot = ssh_shared_slot(shared, id);
    if (slot && !slot->live && ssh_events_finished(slot->events))
        slot_remove(shared, slot);
    pthread_mutex_unlock(&shared->lock);
}

/* What this host's module supports, answered without any network I/O. The
   PHP layer asks before a connect that relies on an option: a host older than
   this method fails it with "unknown method" before a credential is sent. */
static void features(pam_reply *reply)
{
    pam_wiremap *map = pam_wiremap_new();
    if (map && pam_wiremap_insert_boolean(map, "requireKnownHostKey", true))
        pam_reply_map(reply, map);
    else
        pam_reply_failure(reply, "ssh: out of memory");
    if (map)
        pam_wiremap_free(map);
}

static void module_call(void *self, const char *method, const uint8_t *payload, size_t length,
                        pam_reply *reply)
{
    ssh_shared *shared = ((ssh_module *)self)->shared;
    const char *error = NULL;
    pam_wiremap *data = pam_request_map(payload, length, &error);
    if (!data) {
        pam_reply_failure(reply, error ? error : "ssh: invalid request");
        return;
    }
    if (strcmp(method, "features") == 0)
        features(reply);
    else if (strcmp(method, "connect") == 0)
        ssh_session_connect(shared, data, reply);
    else if (strcmp(method, "disconnect") == 0)
        disconnect(shared, data, reply);
    else if (strcmp(method, "next") == 0)
        next(shared, data, reply);
    else if (strcmp(method, "sftpCancel") == 0)
        ssh_sftp_cancel_call(shared, data, reply);
    else if (strcmp(method, "forwardStop") == 0)
        ssh_forward_stop_call(shared, data, reply);
    else if (strcmp(method, "shellWrite") == 0)
        ssh_shell_write_call(shared, data, reply);
    else if (strcmp(method, "shellResize") == 0)
        ssh_shell_resize_call(shared, data, reply);
    else if (strcmp(method, "shellClose") == 0)
        ssh_shell_close_call(shared, data, reply);
    else if (strcmp(method, "exec") == 0 || strcmp(method, "shellOpen") == 0 ||
             strcmp(method, "forwardLocal") == 0 || strncmp(method, "sftp", 4) == 0) {
        ssh_conn *conn = connection(shared, data, &error);
        if (!conn)
            pam_reply_failure(reply, error);
        else {
            if (strcmp(method, "exec") == 0)
                ssh_exec_call(conn, data, reply);
            else if (strcmp(method, "shellOpen") == 0)
                ssh_shell_open_call(shared, conn, data, reply);
            else if (strcmp(method, "forwardLocal") == 0)
                ssh_forward_open_call(shared, conn, data, reply);
            else
                ssh_sftp_call(shared, conn, method, data, reply);
            ssh_conn_release(conn);
        }
    } else
        pam_reply_failure(reply, "ssh: unknown method");
    pam_wiremap_free(data);
}

static void module_reset(void *self)
{
    ssh_shared *shared = ((ssh_module *)self)->shared;
    pthread_mutex_lock(&shared->lock);
    ssh_slot *slots = shared->slots;
    size_t count = shared->slot_count;
    shared->slots = NULL;
    shared->slot_count = shared->slot_capacity = 0;
    pthread_mutex_unlock(&shared->lock);
    for (size_t i = 0; i < count; i++) {
        ssh_events_stop(slots[i].events);
        if (slots[i].live)
            ssh_conn_stop(slots[i].live);
        ssh_conn_release(slots[i].live);
        ssh_events_release(slots[i].events);
    }
    free(slots);
}

static void module_destroy(void *self)
{
    ssh_module *module = self;
    module_reset(self);
    ssh_shared_release(module->shared);
    free(module);
}

pam_module pam_ssh_module_new(pam_terminal_hub *hub)
{
    pam_module out = {0};
    ssh_module *module = calloc(1, sizeof(*module));
    ssh_shared *shared = calloc(1, sizeof(*shared));
    if (!module || !shared) {
        free(module);
        free(shared);
        return out;
    }
    atomic_init(&shared->references, 1);
    shared->hub = hub ? hub : pam_terminal_hub_shared();
    pthread_mutex_init(&shared->lock, NULL);
    atomic_init(&shared->active, 0);
    atomic_init(&shared->threads, 0);
    shared->net_started = ssh_net_start(); /* WSAStartup on Windows */
    module->shared = shared;
    out.self = module;
    out.call = module_call;
    out.reset = module_reset;
    out.destroy = module_destroy;
    return out;
}

void pam_ssh_module_stats(void *self, pam_ssh_stats *stats)
{
    ssh_shared *shared = ((ssh_module *)self)->shared;
    pthread_mutex_lock(&shared->lock);
    stats->threads = atomic_load(&shared->threads);
    stats->active = atomic_load(&shared->active);
    stats->sessions = shared->slot_count;
    stats->shells = shared->shells.count;
    stats->transfers = shared->transfers.count;
    stats->forwards = shared->forwards.count;
    pthread_mutex_unlock(&shared->lock);
}

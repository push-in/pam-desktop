/* sftp.rs: SFTP over one subsystem per session: listings, metadata, small
 * reads and writes, and uploads and downloads with progress events. */
#include "ssh_conn.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CALL_TIMEOUT_MS 30000     /* russh-sftp request_timeout_secs */
#define SUBSYSTEM_TIMEOUT_MS 15000
#define TRANSFER_BUFFER (512 * 1024)

/* ---- helpers (sftp.rs) ------------------------------------------------------ */

const char *ssh_sftp_status_name(unsigned long code)
{
    static const char *const names[] = {"ok",           "eof",         "no-such-file",
                                        "permission-denied", "failure", "bad-message",
                                        "no-connection", "connection-lost", "op-unsupported"};
    return code < sizeof(names) / sizeof(names[0]) ? names[code] : NULL;
}

static bool is_space_at(const char *text, size_t length, size_t at, size_t *next)
{
    size_t cursor = at;
    uint32_t c = ssh_utf8_next(text, length, &cursor);
    *next = cursor;
    return ssh_char_is_whitespace(c);
}

void ssh_owner_group(const char *longname, size_t length, const char **owner, size_t *owner_length,
                     const char **group, size_t *group_length)
{
    *owner = *group = NULL;
    *owner_length = *group_length = 0;
    size_t at = 0;
    int column = 0;
    while (at < length) {
        size_t next;
        if (is_space_at(longname, length, at, &next)) {
            at = next;
            continue;
        }
        size_t start = at;
        while (at < length && !is_space_at(longname, length, at, &next))
            at = next;
        if (column == 2) {
            *owner = longname + start;
            *owner_length = at - start;
        } else if (column == 3) {
            *group = longname + start;
            *group_length = at - start;
            return;
        }
        column++;
    }
}

char *ssh_home_relative(const char *path, size_t length)
{
    if (length == 1 && path[0] == '~')
        return ssh_strndup(".", 1);
    if (length >= 2 && path[0] == '~' && path[1] == '/') {
        char *out = malloc(length + 2);
        if (!out)
            return NULL;
        out[0] = '.';
        memcpy(out + 1, path + 1, length - 1);
        out[length] = 0;
        return out;
    }
    return ssh_strndup(path, length);
}

const char *ssh_kind(const ssh_attributes *a)
{
    unsigned long type = (a->flags & SSH_ATTR_PERMISSIONS) ? (a->permissions & 0170000) : 0;
    switch (type) {
    case 0040000: return "dir";
    case 0100000: return "file";
    case 0120000: return "link";
    default: return "other";
    }
}

static void from_libssh2(const LIBSSH2_SFTP_ATTRIBUTES *in, ssh_attributes *out)
{
    memset(out, 0, sizeof(*out));
    out->flags = in->flags;
    out->size = in->filesize;
    out->uid = in->uid;
    out->gid = in->gid;
    out->permissions = in->permissions;
    out->mtime = in->mtime;
}

/* growing text */
typedef struct text {
    char *data;
    size_t length, capacity;
    bool failed;
} text;

static void put(text *t, const char *bytes, size_t n)
{
    if (t->failed)
        return;
    if (t->length + n + 1 > t->capacity) {
        size_t capacity = t->capacity ? t->capacity : 256;
        while (capacity < t->length + n + 1)
            capacity *= 2;
        char *grown = realloc(t->data, capacity);
        if (!grown) {
            t->failed = true;
            return;
        }
        t->data = grown;
        t->capacity = capacity;
    }
    memcpy(t->data + t->length, bytes, n);
    t->length += n;
    t->data[t->length] = 0;
}

static void put_text(text *t, const char *s) { put(t, s, strlen(s)); }

/* serde_json's string escaping */
static void put_string(text *t, const char *s, size_t n)
{
    put(t, "\"", 1);
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *escape = NULL;
        char buffer[8];
        switch (c) {
        case '"': escape = "\\\""; break;
        case '\\': escape = "\\\\"; break;
        case '\b': escape = "\\b"; break;
        case '\t': escape = "\\t"; break;
        case '\n': escape = "\\n"; break;
        case '\f': escape = "\\f"; break;
        case '\r': escape = "\\r"; break;
        default:
            if (c < 0x20) {
                snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                escape = buffer;
            }
        }
        if (escape) {
            put(t, s + start, i - start);
            put_text(t, escape);
            start = i + 1;
        }
    }
    put(t, s + start, n - start);
    put(t, "\"", 1);
}

static void put_number(text *t, uint64_t value)
{
    char buffer[24];
    snprintf(buffer, sizeof(buffer), "%llu", (unsigned long long)value);
    put_text(t, buffer);
}

char *ssh_entry_json(const uint8_t *name, size_t name_length, const uint8_t *longname,
                     size_t longname_length, const ssh_attributes *a, size_t *length)
{
    size_t lossy_name_length, lossy_long_length;
    char *lossy_name = ssh_utf8_lossy(name, name_length, &lossy_name_length);
    char *lossy_long = ssh_utf8_lossy(longname, longname_length, &lossy_long_length);
    if (!lossy_name || !lossy_long) {
        free(lossy_name);
        free(lossy_long);
        return NULL;
    }
    const char *owner, *group;
    size_t owner_length, group_length;
    ssh_owner_group(lossy_long, lossy_long_length, &owner, &owner_length, &group, &group_length);
    if (a->user) {
        owner = a->user;
        owner_length = strlen(a->user);
    }
    if (a->group) {
        group = a->group;
        group_length = strlen(a->group);
    }
    bool ids = a->flags & SSH_ATTR_UIDGID;
    text t = {0};
    put_text(&t, "{\"gid\":");
    if (ids)
        put_number(&t, a->gid);
    else
        put_text(&t, "null");
    put_text(&t, ",\"group\":");
    if (group)
        put_string(&t, group, group_length);
    else
        put_text(&t, "null");
    put_text(&t, ",\"kind\":");
    put_string(&t, ssh_kind(a), strlen(ssh_kind(a)));
    put_text(&t, ",\"mtime\":");
    if (a->flags & SSH_ATTR_ACMODTIME)
        put_number(&t, a->mtime);
    else
        put_text(&t, "null");
    put_text(&t, ",\"name\":");
    put_string(&t, lossy_name, lossy_name_length);
    put_text(&t, ",\"owner\":");
    if (owner)
        put_string(&t, owner, owner_length);
    else
        put_text(&t, "null");
    put_text(&t, ",\"permissions\":");
    if (a->flags & SSH_ATTR_PERMISSIONS) {
        char mode[16];
        snprintf(mode, sizeof(mode), "\"%04lo\"", a->permissions & 07777);
        put_text(&t, mode);
    } else {
        put_text(&t, "null");
    }
    put_text(&t, ",\"size\":");
    if (a->flags & SSH_ATTR_SIZE)
        put_number(&t, a->size);
    else
        put_text(&t, "null");
    put_text(&t, ",\"uid\":");
    if (ids)
        put_number(&t, a->uid);
    else
        put_text(&t, "null");
    put_text(&t, "}");
    free(lossy_name);
    free(lossy_long);
    if (t.failed) {
        free(t.data);
        return NULL;
    }
    *length = t.length;
    return t.data;
}

static bool insert_attributes(pam_wiremap *map, const ssh_attributes *a)
{
    const char *kind = ssh_kind(a);
    bool ok = pam_wiremap_insert_text(map, "kind", kind, strlen(kind));
    if (a->flags & SSH_ATTR_SIZE)
        ok = ok && pam_wiremap_insert_integer(map, "size",
                                              a->size > INT64_MAX ? INT64_MAX : (int64_t)a->size);
    if (a->flags & SSH_ATTR_ACMODTIME)
        ok = ok && pam_wiremap_insert_integer(map, "mtime", (int64_t)(uint32_t)a->mtime);
    if (a->flags & SSH_ATTR_PERMISSIONS) {
        char mode[16];
        int n = snprintf(mode, sizeof(mode), "%04lo", a->permissions & 07777);
        ok = ok && pam_wiremap_insert_text(map, "permissions", mode, (size_t)n);
    }
    if (a->flags & SSH_ATTR_UIDGID) {
        ok = ok && pam_wiremap_insert_integer(map, "uid", (int64_t)(uint32_t)a->uid);
        ok = ok && pam_wiremap_insert_integer(map, "gid", (int64_t)(uint32_t)a->gid);
    }
    return ok;
}

/* ---- requests (sftp.rs Request) ------------------------------------------------ */

typedef enum { OP_LIST, OP_STAT, OP_MKDIR, OP_RENAME, OP_REMOVE, OP_READ, OP_WRITE, OP_REALPATH } op_kind;

typedef struct sftp_request {
    op_kind kind;
    char *path, *to;
    bool flag; /* stat: follow; remove: recursive */
    bool has_mode;
    long mode;
    size_t max;
    uint8_t *bytes;
    size_t length;
} sftp_request;

static void request_free(void *pointer)
{
    sftp_request *r = pointer;
    if (!r)
        return;
    free(r->path);
    free(r->to);
    free(r->bytes);
    free(r);
}

static int parse_mode(const pam_wiremap *data, bool *has, long *mode, ssh_err *err)
{
    *has = pam_wiremap_has(data, "mode");
    *mode = 0;
    if (!*has)
        return 0;
    int64_t value;
    if (ssh_input_integer(data, "mode", 0, 0, 07777, &value, err) < 0)
        return -1;
    *mode = (long)value;
    return 0;
}

static int parse_path(const pam_wiremap *data, const char *key, char **out, ssh_err *err)
{
    const char *path;
    size_t length;
    if (ssh_input_path(data, key, &path, &length, err) < 0)
        return -1;
    *out = ssh_home_relative(path, length);
    if (!*out) {
        snprintf(err->text, sizeof(err->text), "ssh: out of memory");
        return -1;
    }
    return 0;
}

static sftp_request *request_parse(const char *method, const pam_wiremap *data, ssh_err *err)
{
    sftp_request *r = calloc(1, sizeof(*r));
    if (!r) {
        snprintf(err->text, sizeof(err->text), "ssh: out of memory");
        return NULL;
    }
    if (strcmp(method, "sftpList") == 0) {
        r->kind = OP_LIST;
        if (parse_path(data, "path", &r->path, err) < 0)
            goto fail;
    } else if (strcmp(method, "sftpStat") == 0) {
        r->kind = OP_STAT;
        if (parse_path(data, "path", &r->path, err) < 0)
            goto fail;
        r->flag = !ssh_input_bool(data, "noFollow");
    } else if (strcmp(method, "sftpMkdir") == 0) {
        r->kind = OP_MKDIR;
        if (parse_path(data, "path", &r->path, err) < 0 ||
            parse_mode(data, &r->has_mode, &r->mode, err) < 0)
            goto fail;
    } else if (strcmp(method, "sftpRename") == 0) {
        r->kind = OP_RENAME;
        if (parse_path(data, "from", &r->path, err) < 0 || parse_path(data, "to", &r->to, err) < 0)
            goto fail;
    } else if (strcmp(method, "sftpRemove") == 0) {
        r->kind = OP_REMOVE;
        if (parse_path(data, "path", &r->path, err) < 0)
            goto fail;
        r->flag = ssh_input_bool(data, "recursive");
    } else if (strcmp(method, "sftpRead") == 0) {
        r->kind = OP_READ;
        int64_t max;
        if (ssh_input_integer(data, "maxBytes", SSH_MAX_BYTES_VALUE, 1, SSH_MAX_BYTES_VALUE, &max,
                              err) < 0 ||
            parse_path(data, "path", &r->path, err) < 0)
            goto fail;
        r->max = (size_t)max;
    } else if (strcmp(method, "sftpWrite") == 0) {
        r->kind = OP_WRITE;
        const uint8_t *bytes;
        size_t length;
        if (parse_path(data, "path", &r->path, err) < 0 ||
            ssh_input_bytes(data, "bytes", SSH_MAX_BYTES_VALUE, &bytes, &length, err) < 0 ||
            parse_mode(data, &r->has_mode, &r->mode, err) < 0)
            goto fail;
        r->bytes = malloc(length ? length : 1);
        if (!r->bytes) {
            snprintf(err->text, sizeof(err->text), "ssh: out of memory");
            goto fail;
        }
        memcpy(r->bytes, bytes, length);
        r->length = length;
    } else {
        r->kind = OP_REALPATH;
        if (parse_path(data, "path", &r->path, err) < 0)
            goto fail;
    }
    return r;
fail:
    request_free(r);
    return NULL;
}

int ssh_sftp_parse_check(const char *method, const pam_wiremap *data, ssh_err *err)
{
    sftp_request *r = request_parse(method, data, err);
    if (!r)
        return -1;
    request_free(r);
    return 0;
}

/* ---- the subsystem -------------------------------------------------------------- */

static ssh_task grave_owner; /* closes of abandoned handles */

static ssh_sftp *wrap(LIBSSH2_SFTP *sftp)
{
    ssh_sftp *w = calloc(1, sizeof(*w));
    if (w)
        w->sftp = sftp;
    return w;
}

static void retire(ssh_conn *conn, ssh_sftp *w)
{
    w->next = conn->retired;
    conn->retired = w;
}

static void discard_graves(ssh_sftp *w)
{
    while (w->graves) {
        ssh_grave *grave = w->graves;
        w->graves = grave->next;
        libssh2_sftp_handle_discard(grave->handle);
        free(grave);
    }
}

static void mark_broken(ssh_conn *conn, ssh_sftp *w, const char *message)
{
    if (w->broken)
        return;
    w->broken = true;
    w->owner = NULL;
    snprintf(w->broken_message, sizeof(w->broken_message), "%s", message);
    discard_graves(w);
    if (conn->sftp == w) {
        conn->sftp = NULL;
        retire(conn, w);
    }
}

void ssh_sftp_adopt(ssh_conn *conn, LIBSSH2_SFTP *sftp)
{
    ssh_sftp *w = wrap(sftp);
    if (!w)
        return; /* freed with the session's channels */
    if (!conn->sftp && !atomic_load(&conn->stop)) {
        conn->sftp = w;
    } else {
        w->broken = true;
        snprintf(w->broken_message, sizeof(w->broken_message), "sftp: connection lost");
        retire(conn, w);
    }
}

int ssh_sftp_acquire(ssh_conn *conn, ssh_task *task, int64_t now, ssh_sftp **out, ssh_err *err)
{
    if (conn->sftp) {
        conn->sftp->users++;
        *out = conn->sftp;
        return 1;
    }
    if (!conn->sftp_open) {
        conn->sftp_open = ssh_open_request(conn, SSH_OPEN_SFTP, NULL, 0, NULL, 0);
        if (!conn->sftp_open) {
            snprintf(err->text, sizeof(err->text), "ssh: out of memory");
            return -1;
        }
        /* the deadline starts once the channel is open (step_opens) */
    }
    ssh_open *open = conn->sftp_open;
    if (!open->done) {
        if (!open->deadline || now < open->deadline) {
            task->deadline = open->deadline;
            return 0;
        }
        snprintf(err->text, sizeof(err->text), "sftp: subsystem timed out");
        conn->sftp_open = NULL;
        ssh_open_finish(conn, open); /* finishes on its own; adopted then */
        return -1;
    }
    conn->sftp_open = NULL;
    int result;
    if (open->sftp) {
        ssh_sftp *w = wrap(open->sftp);
        if (!w) {
            snprintf(err->text, sizeof(err->text), "ssh: out of memory");
            result = -1; /* open_free adopts it */
        } else {
            open->sftp = NULL;
            conn->sftp = w;
            w->users++;
            *out = w;
            result = 1;
        }
    } else {
        *err = open->err;
        result = -1;
    }
    ssh_open_finish(conn, open);
    return result;
}

void ssh_sftp_unuse(ssh_conn *conn, ssh_sftp *w)
{
    (void)conn;
    if (w && w->users > 0)
        w->users--;
}

static bool may_call(ssh_sftp *w, ssh_task *task)
{
    return !w->broken && (!w->owner || w->owner == task);
}

/* true while the call is in progress (EAGAIN) */
static bool called(ssh_conn *conn, ssh_sftp *w, ssh_task *task, int rc)
{
    if (rc == LIBSSH2_ERROR_EAGAIN) {
        ssh_would_block(conn, rc);
        if (w->owner != task) {
            w->owner = task;
            w->call_started = ssh_now_ms();
        }
        return true;
    }
    if (w->owner == task)
        w->owner = NULL;
    return false;
}

static bool connection_error(int rc)
{
    switch (rc) {
    case LIBSSH2_ERROR_CHANNEL_CLOSED:
    case LIBSSH2_ERROR_CHANNEL_EOF_SENT:
    case LIBSSH2_ERROR_CHANNEL_FAILURE:
    case LIBSSH2_ERROR_CHANNEL_UNKNOWN:
    case LIBSSH2_ERROR_CHANNEL_WINDOW_EXCEEDED:
    case LIBSSH2_ERROR_CHANNEL_PACKET_EXCEEDED:
        return true;
    default:
        return ssh_transport_error(rc);
    }
}

/* sftp.rs sftp_error, from what libssh2 answered */
static void failure(ssh_conn *conn, ssh_sftp *w, int rc, ssh_err *err)
{
    if (rc == LIBSSH2_ERROR_SFTP_PROTOCOL) {
        unsigned long code = libssh2_sftp_last_error(w->sftp);
        const char *name = code ? ssh_sftp_status_name(code) : NULL;
        if (name)
            snprintf(err->text, sizeof(err->text), "sftp: %s", name);
        else
            snprintf(err->text, sizeof(err->text), "sftp: protocol error");
    } else if (rc == LIBSSH2_ERROR_BUFFER_TOO_SMALL) {
        snprintf(err->text, sizeof(err->text), "sftp: server limit");
    } else if (connection_error(rc)) {
        snprintf(err->text, sizeof(err->text), "sftp: connection lost");
        ssh_conn_note_transport_error(conn, rc);
        mark_broken(conn, w, "sftp: connection lost");
    } else {
        snprintf(err->text, sizeof(err->text), "sftp: protocol error");
    }
}

/* A call that ran past russh-sftp's request timeout: libssh2 cannot drop it,
 * so the subsystem is given up. */
static bool expired(ssh_conn *conn, ssh_sftp *w, ssh_task *task, int64_t now)
{
    if (w->owner != task || now - w->call_started < CALL_TIMEOUT_MS)
        return false;
    mark_broken(conn, w, "sftp: timeout");
    return true;
}

static int64_t call_deadline(ssh_sftp *w, ssh_task *task)
{
    return w && w->owner == task ? w->call_started + CALL_TIMEOUT_MS : 0;
}

/* A handle its task no longer needs: closed by the loop, or freed. */
static void drop_handle(ssh_conn *conn, ssh_sftp *w, LIBSSH2_SFTP_HANDLE *handle)
{
    if (!handle)
        return;
    ssh_grave *grave = NULL;
    if (!w->broken && !atomic_load(&conn->stop))
        grave = malloc(sizeof(*grave));
    if (!grave) {
        libssh2_sftp_handle_discard(handle);
        return;
    }
    grave->handle = handle;
    grave->next = w->graves;
    w->graves = grave;
}

bool ssh_sftp_collect(ssh_conn *conn)
{
    bool progressed = false;
    ssh_sftp *w = conn->sftp;
    int64_t now = ssh_now_ms();
    while (w && w->graves && may_call(w, &grave_owner)) {
        if (expired(conn, w, &grave_owner, now))
            break;
        int rc = libssh2_sftp_close_handle(w->graves->handle);
        if (called(conn, w, &grave_owner, rc))
            break;
        ssh_grave *grave = w->graves;
        w->graves = grave->next;
        free(grave); /* the handle is freed whatever the answer */
        progressed = true;
        if (rc < 0 && connection_error(rc)) {
            ssh_conn_note_transport_error(conn, rc);
            mark_broken(conn, w, "sftp: connection lost");
        }
    }
    ssh_sftp **link = &conn->retired;
    while (*link) {
        ssh_sftp *r = *link;
        if (r->users > 0) {
            link = &r->next;
            continue;
        }
        int rc = libssh2_sftp_shutdown(r->sftp);
        if (ssh_would_block(conn, rc)) {
            link = &r->next;
            continue;
        }
        *link = r->next;
        free(r);
        progressed = true;
    }
    return progressed;
}

static void shut(ssh_sftp *w)
{
    discard_graves(w);
    for (int i = 0; i < 1000; i++)
        if (libssh2_sftp_shutdown(w->sftp) != LIBSSH2_ERROR_EAGAIN)
            break;
    free(w);
}

void ssh_sftp_teardown(ssh_conn *conn)
{
    if (conn->sftp) {
        shut(conn->sftp);
        conn->sftp = NULL;
    }
    while (conn->retired) {
        ssh_sftp *w = conn->retired;
        conn->retired = w->next;
        shut(w);
    }
}

void ssh_sftp_forget_task(ssh_conn *conn, ssh_task *task)
{
    if (conn->sftp && conn->sftp->owner == task)
        mark_broken(conn, conn->sftp, "sftp: connection lost");
    for (ssh_sftp *w = conn->retired; w; w = w->next)
        if (w->owner == task)
            w->owner = NULL;
}

/* rc of a libssh2 call that answers a pointer */
static int pointer_rc(ssh_conn *conn, const void *pointer)
{
    return pointer ? 0 : libssh2_session_last_errno(conn->session);
}

static LIBSSH2_SFTP_HANDLE *open_file(ssh_sftp *w, const char *path, unsigned long flags,
                                      bool has_mode, long mode)
{
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    memset(&attributes, 0, sizeof(attributes));
    if (has_mode)
        attributes.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
    return libssh2_sftp_open_ex_r(w->sftp, path, strlen(path), flags, has_mode ? mode : 0,
                                  LIBSSH2_SFTP_OPENFILE, &attributes);
}

/* ---- one request (list, stat, mkdir, rename, remove, read, write, realpath) ---- */

enum {
    PH_ACQUIRE,
    PH_OPEN,
    PH_FSTAT,
    PH_READ,
    PH_WRITE,
    PH_READDIR,
    PH_CLOSE,
    PH_CLOSE_FAIL,
    PH_STAT,
    PH_MKDIR,
    PH_RENAME,
    PH_REALPATH,
    PH_UNLINK,
    PH_RMDIR,
    PH_TREE,
};

typedef struct tree_child {
    char *name;
    bool dir;
} tree_child;

typedef struct tree_frame {
    char *dir;
    tree_child *children;
    size_t count, capacity, index;
    int stage; /* 0 open, 1 readdir, 2 close, 3 children, 4 child rmdir/unlink */
} tree_frame;

#define NAME_BUFFER 4096
#define LONG_BUFFER 4096

typedef struct op_task {
    ssh_task task;
    pam_reply *reply;
    sftp_request *r;
    ssh_sftp *sftp;
    int phase;
    LIBSSH2_SFTP_HANDLE *handle;
    ssh_err err;
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    /* list */
    text json;
    size_t count, bytes;
    bool truncated;
    char *name, *longname;
    /* read */
    uint8_t *buffer;
    size_t got;
    uint64_t size;
    /* write */
    size_t offset;
    /* remove */
    tree_frame *frames;
    size_t depth, frame_capacity, visited;
    char *child_path;
} op_task;

static void op_finish(ssh_conn *conn, op_task *t)
{
    if (t->handle) {
        drop_handle(conn, t->sftp, t->handle);
        t->handle = NULL;
    }
    t->task.done = true;
}

static bool op_fail(ssh_conn *conn, op_task *t, const char *message)
{
    if (t->reply) {
        pam_reply_failure(t->reply, message);
        t->reply = NULL;
    }
    op_finish(conn, t);
    return true;
}

static bool op_answer(ssh_conn *conn, op_task *t, pam_wiremap *map, bool ok)
{
    if (map && ok)
        pam_reply_map(t->reply, map);
    else
        pam_reply_failure(t->reply, "ssh: out of memory");
    t->reply = NULL;
    pam_wiremap_free(map);
    op_finish(conn, t);
    return true;
}

/* An error with err set: the open handle is closed first (its answer
 * ignored), as sftp.rs does. */
static bool op_abort(ssh_conn *conn, op_task *t)
{
    if (t->handle && !t->sftp->broken) {
        t->phase = PH_CLOSE_FAIL;
        return true;
    }
    if (t->handle) {
        libssh2_sftp_handle_discard(t->handle);
        t->handle = NULL;
    }
    return op_fail(conn, t, t->err.text);
}

/* 1 completed, 0 in progress, -1 failed (err set) */
static int settle(ssh_conn *conn, op_task *t, int rc)
{
    if (called(conn, t->sftp, &t->task, rc))
        return 0;
    if (rc < 0) {
        failure(conn, t->sftp, rc, &t->err);
        return -1;
    }
    return 1;
}

static bool limited(op_task *t)
{
    snprintf(t->err.text, sizeof(t->err.text), "sftp: server limit");
    return false;
}

static bool add_child(tree_frame *f, const char *name, size_t length, bool dir)
{
    if (f->count == f->capacity) {
        size_t capacity = f->capacity ? f->capacity * 2 : 16;
        tree_child *grown = realloc(f->children, capacity * sizeof(*grown));
        if (!grown)
            return false;
        f->children = grown;
        f->capacity = capacity;
    }
    char *copy = ssh_strndup(name, length);
    if (!copy)
        return false;
    f->children[f->count].name = copy;
    f->children[f->count].dir = dir;
    f->count++;
    return true;
}

static void frame_clear(tree_frame *f)
{
    for (size_t i = 0; i < f->count; i++)
        free(f->children[i].name);
    free(f->children);
    free(f->dir);
    memset(f, 0, sizeof(*f));
}

/* remove_tree: false with err set when it cannot start */
static bool push_frame(op_task *t, const char *dir, size_t length)
{
    if (t->depth >= SSH_MAX_DEPTH)
        return limited(t);
    if (t->depth == t->frame_capacity) {
        size_t capacity = t->frame_capacity ? t->frame_capacity * 2 : 8;
        tree_frame *grown = realloc(t->frames, capacity * sizeof(*grown));
        if (!grown)
            goto memory;
        t->frames = grown;
        t->frame_capacity = capacity;
    }
    tree_frame *f = &t->frames[t->depth];
    memset(f, 0, sizeof(*f));
    f->dir = ssh_strndup(dir, length);
    if (!f->dir)
        goto memory;
    t->depth++;
    return true;
memory:
    snprintf(t->err.text, sizeof(t->err.text), "ssh: out of memory");
    return false;
}

static char *join(const char *dir, const char *name)
{
    size_t a = strlen(dir), b = strlen(name);
    char *out = malloc(a + b + 2);
    if (!out)
        return NULL;
    memcpy(out, dir, a);
    out[a] = '/';
    memcpy(out + a + 1, name, b + 1);
    return out;
}

/* One step of the recursive remove. */
static bool tree_step(ssh_conn *conn, op_task *t)
{
    tree_frame *f = &t->frames[t->depth - 1];
    int r;
    switch (f->stage) {
    case 0:
        t->handle = libssh2_sftp_open_ex(t->sftp->sftp, f->dir, (unsigned int)strlen(f->dir), 0, 0,
                                         LIBSSH2_SFTP_OPENDIR);
        r = settle(conn, t, pointer_rc(conn, t->handle));
        if (r == 0)
            return false;
        if (r < 0)
            return op_abort(conn, t);
        f->stage = 1;
        return true;
    case 1:
        for (;;) {
            int n = libssh2_sftp_readdir_ex(t->handle, t->name, NAME_BUFFER, NULL, 0,
                                            &t->attributes);
            r = settle(conn, t, n);
            if (r == 0)
                return false;
            if (r < 0)
                return op_abort(conn, t);
            if (n == 0)
                break;
            if ((n == 1 && t->name[0] == '.') || (n == 2 && t->name[0] == '.' && t->name[1] == '.'))
                continue;
            if (++t->visited > SSH_MAX_REMOVE) {
                limited(t);
                return op_abort(conn, t);
            }
            ssh_attributes a;
            from_libssh2(&t->attributes, &a);
            if (!add_child(f, t->name, (size_t)n, strcmp(ssh_kind(&a), "dir") == 0)) {
                snprintf(t->err.text, sizeof(t->err.text), "ssh: out of memory");
                return op_abort(conn, t);
            }
        }
        f->stage = 2;
        return true;
    case 2:
        r = settle(conn, t, libssh2_sftp_close_handle(t->handle));
        if (r == 0)
            return false;
        t->handle = NULL;
        f->stage = 3;
        return true;
    case 3:
        if (f->index == f->count) {
            /* this directory is empty now: the parent removes it */
            frame_clear(f);
            t->depth--;
            if (t->depth == 0) {
                t->phase = PH_RMDIR;
                return true;
            }
            tree_frame *parent = &t->frames[t->depth - 1];
            parent->stage = 4;
            return true;
        }
        free(t->child_path);
        t->child_path = join(f->dir, f->children[f->index].name);
        if (!t->child_path) {
            snprintf(t->err.text, sizeof(t->err.text), "ssh: out of memory");
            return op_abort(conn, t);
        }
        if (f->children[f->index].dir) {
            if (!push_frame(t, t->child_path, strlen(t->child_path)))
                return op_abort(conn, t);
            return true;
        }
        f->stage = 4;
        return true;
    case 4: {
        bool dir = f->children[f->index].dir;
        const char *path = t->child_path;
        if (dir)
            r = settle(conn, t,
                       libssh2_sftp_rmdir_ex(t->sftp->sftp, path, (unsigned int)strlen(path)));
        else
            r = settle(conn, t,
                       libssh2_sftp_unlink_ex(t->sftp->sftp, path, (unsigned int)strlen(path)));
        if (r == 0)
            return false;
        if (r < 0)
            return op_abort(conn, t);
        f->index++;
        f->stage = 3;
        return true;
    }
    }
    return false;
}

/* After a child frame ends, the parent's child_path must be its child again. */
static void restore_child_path(op_task *t)
{
    if (t->depth == 0)
        return;
    tree_frame *f = &t->frames[t->depth - 1];
    if (f->stage == 4 && f->index < f->count) {
        char *path = join(f->dir, f->children[f->index].name);
        if (path) {
            free(t->child_path);
            t->child_path = path;
        }
    }
}

static bool op_begin(ssh_conn *conn, op_task *t)
{
    switch (t->r->kind) {
    case OP_LIST:
    case OP_READ:
    case OP_WRITE: t->phase = PH_OPEN; break;
    case OP_STAT: t->phase = PH_STAT; break;
    case OP_MKDIR: t->phase = PH_MKDIR; break;
    case OP_RENAME: t->phase = PH_RENAME; break;
    case OP_REMOVE: t->phase = PH_STAT; break; /* lstat first */
    case OP_REALPATH: t->phase = PH_REALPATH; break;
    }
    if (t->r->kind == OP_LIST) {
        t->name = malloc(NAME_BUFFER);
        t->longname = malloc(LONG_BUFFER);
        put(&t->json, "[", 1);
        t->bytes = 2;
        if (!t->name || !t->longname || t->json.failed)
            return op_fail(conn, t, "ssh: out of memory");
    } else if (t->r->kind == OP_REMOVE) {
        t->name = malloc(NAME_BUFFER);
        if (!t->name)
            return op_fail(conn, t, "ssh: out of memory");
    } else if (t->r->kind == OP_READ) {
        t->buffer = malloc(t->r->max + 1);
        if (!t->buffer)
            return op_fail(conn, t, "ssh: out of memory");
    } else if (t->r->kind == OP_REALPATH) {
        t->buffer = malloc(SSH_MAX_PATH + 1);
        if (!t->buffer)
            return op_fail(conn, t, "ssh: out of memory");
    }
    return true;
}

static bool op_step_once(ssh_conn *conn, op_task *t)
{
    sftp_request *r = t->r;
    LIBSSH2_SFTP *sftp = t->sftp->sftp;
    int rc;
    switch (t->phase) {
    case PH_OPEN:
        if (r->kind == OP_LIST)
            t->handle = libssh2_sftp_open_ex(sftp, r->path, (unsigned int)strlen(r->path), 0, 0,
                                             LIBSSH2_SFTP_OPENDIR);
        else if (r->kind == OP_READ)
            t->handle = open_file(t->sftp, r->path, LIBSSH2_FXF_READ, false, 0);
        else
            t->handle = open_file(t->sftp, r->path,
                                  LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC,
                                  r->has_mode, r->mode);
        rc = settle(conn, t, pointer_rc(conn, t->handle));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        t->phase = r->kind == OP_LIST ? PH_READDIR : r->kind == OP_READ ? PH_FSTAT : PH_WRITE;
        return true;
    case PH_FSTAT:
        rc = settle(conn, t, libssh2_sftp_fstat_ex(t->handle, &t->attributes, 0));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        t->size = (t->attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) ? t->attributes.filesize : 0;
        t->phase = PH_READ;
        return true;
    case PH_READ:
        /* one byte past the limit tells a truncated file from one that fits */
        while (t->got <= r->max) {
            ssize_t n = libssh2_sftp_read(t->handle, (char *)t->buffer + t->got, r->max + 1 - t->got);
            rc = settle(conn, t, (int)(n < 0 ? n : 0));
            if (rc == 0)
                return false;
            if (rc < 0)
                return op_abort(conn, t);
            if (n == 0)
                break;
            t->got += (size_t)n;
        }
        t->phase = PH_CLOSE;
        return true;
    case PH_WRITE:
        while (t->offset < r->length) {
            ssize_t n = libssh2_sftp_write(t->handle, (const char *)r->bytes + t->offset,
                                           r->length - t->offset);
            rc = settle(conn, t, (int)(n < 0 ? n : 0));
            if (rc == 0)
                return false;
            if (rc < 0)
                return op_abort(conn, t);
            t->offset += (size_t)n;
        }
        t->phase = PH_CLOSE;
        return true;
    case PH_READDIR:
        for (;;) {
            int n = libssh2_sftp_readdir_ex(t->handle, t->name, NAME_BUFFER, t->longname, LONG_BUFFER,
                                            &t->attributes);
            rc = settle(conn, t, n);
            if (rc == 0)
                return false;
            if (rc < 0)
                return op_abort(conn, t);
            if (n == 0)
                break;
            if ((n == 1 && t->name[0] == '.') || (n == 2 && t->name[0] == '.' && t->name[1] == '.'))
                continue;
            ssh_attributes a;
            from_libssh2(&t->attributes, &a);
            size_t length;
            char *entry = ssh_entry_json((const uint8_t *)t->name, (size_t)n,
                                         (const uint8_t *)t->longname, strlen(t->longname), &a,
                                         &length);
            if (!entry) {
                snprintf(t->err.text, sizeof(t->err.text), "ssh: out of memory");
                return op_abort(conn, t);
            }
            if (t->count >= SSH_MAX_ENTRIES || t->bytes + length + 1 > SSH_MAX_LISTING_BYTES) {
                free(entry);
                t->truncated = true;
                break;
            }
            t->bytes += length + 1;
            if (t->count)
                put(&t->json, ",", 1);
            put(&t->json, entry, length);
            free(entry);
            t->count++;
        }
        t->phase = PH_CLOSE;
        return true;
    case PH_CLOSE:
    case PH_CLOSE_FAIL: {
        rc = settle(conn, t, libssh2_sftp_close_handle(t->handle));
        if (rc == 0)
            return false;
        t->handle = NULL; /* freed whatever the answer */
        if (t->phase == PH_CLOSE_FAIL)
            return op_fail(conn, t, t->err.text);
        if (rc < 0 && r->kind == OP_WRITE)
            return op_fail(conn, t, t->err.text);
        pam_wiremap *map = pam_wiremap_new();
        bool ok = map != NULL;
        if (r->kind == OP_LIST) {
            put(&t->json, "]", 1);
            ok = ok && !t->json.failed &&
                 pam_wiremap_insert_integer(map, "count", (int64_t)t->count) &&
                 pam_wiremap_insert_text(map, "entries", t->json.data, t->json.length) &&
                 pam_wiremap_insert_boolean(map, "truncated", t->truncated);
        } else if (r->kind == OP_READ) {
            bool truncated = t->got > r->max;
            ok = ok && pam_wiremap_insert_bytes(map, "bytes", t->buffer, truncated ? r->max : t->got) &&
                 pam_wiremap_insert_integer(map, "size",
                                            t->size > INT64_MAX ? INT64_MAX : (int64_t)t->size) &&
                 pam_wiremap_insert_boolean(map, "truncated", truncated);
        } else {
            ok = ok && pam_wiremap_insert_integer(map, "bytes", (int64_t)r->length);
        }
        return op_answer(conn, t, map, ok);
    }
    case PH_STAT: {
        bool follow = r->kind == OP_STAT && r->flag;
        rc = settle(conn, t, libssh2_sftp_stat_ex(sftp, r->path, (unsigned int)strlen(r->path),
                                                  follow ? LIBSSH2_SFTP_STAT : LIBSSH2_SFTP_LSTAT,
                                                  &t->attributes));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        ssh_attributes a;
        from_libssh2(&t->attributes, &a);
        if (r->kind == OP_REMOVE) {
            if (strcmp(ssh_kind(&a), "dir") != 0) {
                t->phase = PH_UNLINK;
            } else if (r->flag) {
                size_t length = strlen(r->path);
                while (length > 0 && r->path[length - 1] == '/')
                    length--;
                if (!push_frame(t, r->path, length))
                    return op_abort(conn, t);
                t->phase = PH_TREE;
            } else {
                t->phase = PH_RMDIR;
            }
            return true;
        }
        /* the last non-empty segment, or "/" */
        const char *name = "/";
        size_t name_length = 1;
        size_t end = strlen(r->path);
        while (end > 0) {
            size_t start = end;
            while (start > 0 && r->path[start - 1] != '/')
                start--;
            if (start < end) {
                name = r->path + start;
                name_length = end - start;
                break;
            }
            end = start - 1;
        }
        pam_wiremap *map = pam_wiremap_new();
        bool ok = map && pam_wiremap_insert_text(map, "name", name, name_length) &&
                  insert_attributes(map, &a);
        return op_answer(conn, t, map, ok);
    }
    case PH_MKDIR:
        rc = settle(conn, t, libssh2_sftp_mkdir_ex(sftp, r->path, (unsigned int)strlen(r->path),
                                                   r->has_mode ? r->mode : LIBSSH2_SFTP_DEFAULT_MODE));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        return op_answer(conn, t, pam_wiremap_new(), true);
    case PH_RENAME:
        rc = settle(conn, t, libssh2_sftp_rename_ex(sftp, r->path, (unsigned int)strlen(r->path),
                                                    r->to, (unsigned int)strlen(r->to), 0));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        return op_answer(conn, t, pam_wiremap_new(), true);
    case PH_REALPATH: {
        int n = libssh2_sftp_symlink_ex(sftp, r->path, (unsigned int)strlen(r->path),
                                        (char *)t->buffer, SSH_MAX_PATH + 1, LIBSSH2_SFTP_REALPATH);
        rc = settle(conn, t, n);
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        if ((size_t)n > SSH_MAX_PATH) {
            limited(t);
            return op_abort(conn, t);
        }
        /* a path that is not UTF-8 is a protocol error for russh-sftp */
        size_t lossy_length;
        char *lossy = ssh_utf8_lossy(t->buffer, (size_t)n, &lossy_length);
        bool valid = lossy && lossy_length == (size_t)n && memcmp(lossy, t->buffer, (size_t)n) == 0;
        free(lossy);
        if (!valid) {
            snprintf(t->err.text, sizeof(t->err.text), "sftp: protocol error");
            return op_abort(conn, t);
        }
        pam_wiremap *map = pam_wiremap_new();
        bool ok = map && pam_wiremap_insert_text(map, "path", (const char *)t->buffer, (size_t)n);
        return op_answer(conn, t, map, ok);
    }
    case PH_UNLINK:
        rc = settle(conn, t, libssh2_sftp_unlink_ex(sftp, r->path, (unsigned int)strlen(r->path)));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        return op_answer(conn, t, pam_wiremap_new(), true);
    case PH_RMDIR:
        rc = settle(conn, t, libssh2_sftp_rmdir_ex(sftp, r->path, (unsigned int)strlen(r->path)));
        if (rc == 0)
            return false;
        if (rc < 0)
            return op_abort(conn, t);
        return op_answer(conn, t, pam_wiremap_new(), true);
    case PH_TREE: {
        size_t depth = t->depth;
        bool progressed = tree_step(conn, t);
        if (t->depth < depth)
            restore_child_path(t);
        return progressed;
    }
    }
    return false;
}

static bool op_step(ssh_conn *conn, ssh_task *task, int64_t now)
{
    op_task *t = (op_task *)task;
    bool progressed = false;
    if (!t->sftp) {
        int got = ssh_sftp_acquire(conn, task, now, &t->sftp, &t->err);
        if (got == 0)
            return false;
        if (got < 0)
            return op_fail(conn, t, t->err.text);
        task->deadline = 0;
        if (!op_begin(conn, t))
            return true;
        if (task->done)
            return true;
        progressed = true;
    }
    for (int round = 0; round < 64 && !task->done; round++) {
        if (t->sftp->broken) {
            if (t->handle) {
                libssh2_sftp_handle_discard(t->handle);
                t->handle = NULL;
            }
            return op_fail(conn, t, t->sftp->broken_message);
        }
        if (expired(conn, t->sftp, task, now))
            continue; /* broken now */
        if (!may_call(t->sftp, task))
            break;
        if (!op_step_once(conn, t))
            break;
        progressed = true;
    }
    if (!task->done)
        task->deadline = call_deadline(t->sftp, task);
    return progressed;
}

static void op_end(ssh_conn *conn, ssh_task *task, const char *message)
{
    op_fail(conn, (op_task *)task, message);
}

static void op_destroy(ssh_conn *conn, ssh_task *task)
{
    op_task *t = (op_task *)task;
    if (t->reply)
        pam_reply_failure(t->reply, "ssh: session closed");
    if (t->sftp) {
        if (t->handle)
            drop_handle(conn, t->sftp, t->handle);
        ssh_sftp_unuse(conn, t->sftp);
    }
    request_free(t->r);
    free(t->json.data);
    free(t->name);
    free(t->longname);
    free(t->buffer);
    for (size_t i = 0; i < t->depth; i++)
        frame_clear(&t->frames[i]);
    free(t->frames);
    free(t->child_path);
    free(t);
}

static const ssh_task_ops op_ops = {op_step, op_end, NULL, op_destroy};

void ssh_sftp_start(ssh_conn *conn, ssh_cmd *cmd)
{
    op_task *t = calloc(1, sizeof(*t));
    if (!t) {
        ssh_cmd_refuse(cmd, "ssh: out of memory");
        return;
    }
    t->task.ops = &op_ops;
    t->reply = cmd->reply;
    t->r = cmd->request;
    cmd->reply = NULL;
    cmd->request = NULL;
    ssh_cmd_free(cmd);
    ssh_conn_add_task(conn, &t->task);
}

/* ---- transfers ------------------------------------------------------------------ */

typedef struct transfer_request {
    bool upload;
    char *local, *remote;
    bool has_mode;
    long mode;
    char id[SSH_ID_SIZE];
    ssh_flag *cancel;
    ssh_shared *shared;
    ssh_conn *conn; /* for the refused event */
} transfer_request;

static void transfer_request_free(void *pointer)
{
    transfer_request *r = pointer;
    if (!r)
        return;
    free(r->local);
    free(r->remote);
    if (r->cancel)
        ssh_flag_release(r->cancel);
    if (r->shared)
        ssh_shared_release(r->shared);
    if (r->conn)
        ssh_conn_release(r->conn);
    free(r);
}

static void unregister(ssh_shared *shared, const char *id)
{
    pthread_mutex_lock(&shared->lock);
    ssh_children_remove(&shared->transfers, id);
    pthread_mutex_unlock(&shared->lock);
}

static void transfer_refused(ssh_cmd *cmd, const char *message)
{
    transfer_request *r = cmd->request;
    ssh_events_offer(r->conn->events, ssh_event_message(SSH_TRANSFER_FAILED, r->id, message));
    unregister(r->shared, r->id);
}

static void transfer_call(ssh_shared *shared, ssh_conn *conn, bool upload, const pam_wiremap *data,
                          pam_reply *reply)
{
    ssh_err err = {{0}};
    transfer_request *r = calloc(1, sizeof(*r));
    if (!r) {
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    r->upload = upload;
    const char *local;
    size_t length;
    if (ssh_input_path(data, "localPath", &local, &length, &err) < 0)
        goto fail;
    if (local[0] != '/') {
        snprintf(err.text, sizeof(err.text), "ssh: localPath must be absolute");
        goto fail;
    }
    r->local = ssh_strndup(local, length);
    if (!r->local || parse_path(data, "remotePath", &r->remote, &err) < 0 ||
        parse_mode(data, &r->has_mode, &r->mode, &err) < 0)
        goto fail;
    atomic_size_t *counter = ssh_conn_counter(conn, SSH_COUNT_TRANSFERS);
    if (!ssh_permit_acquire(counter, SSH_MAX_TRANSFERS)) {
        transfer_request_free(r);
        pam_reply_failure(reply, "ssh: too many transfers running");
        return;
    }
    ssh_cmd *cmd = calloc(1, sizeof(*cmd));
    r->cancel = ssh_flag_new();
    if (!cmd || !r->cancel) {
        free(cmd);
        ssh_permit_release(counter);
        transfer_request_free(r);
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    pam_uuid(r->id);
    ssh_shared_retain(shared);
    r->shared = shared;
    r->conn = ssh_conn_retain(conn);
    pthread_mutex_lock(&shared->lock);
    bool added = ssh_children_add(&shared->transfers, r->id, ssh_conn_id(conn), conn, r->cancel, NULL);
    pthread_mutex_unlock(&shared->lock);
    pam_wiremap *map = pam_wiremap_new();
    if (!added || !map || !pam_wiremap_insert_text(map, "transfer", r->id, strlen(r->id))) {
        pam_wiremap_free(map);
        if (added)
            unregister(shared, r->id);
        free(cmd);
        ssh_permit_release(counter);
        transfer_request_free(r);
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    pam_reply_map(reply, map);
    pam_wiremap_free(map);
    cmd->kind = SSH_CMD_TRANSFER;
    cmd->permit = counter;
    cmd->request = r;
    cmd->free_request = transfer_request_free;
    cmd->refused = transfer_refused;
    if (!ssh_conn_post(conn, cmd))
        ssh_cmd_refuse(cmd, "ssh: session closed");
    return;
fail:
    transfer_request_free(r);
    pam_reply_failure(reply, err.text);
}

enum {
    T_ACQUIRE,
    T_LOCAL,      /* upload: open the local file */
    T_OPEN,       /* the remote file */
    T_FSTAT,      /* download: its size */
    T_CREATE,     /* download: the .part file */
    T_MOVE,       /* write (upload) or read (download) */
    T_FINISH,     /* download: sync and rename */
    T_CLOSE,
    T_CLOSE_FAIL,
};

typedef struct transfer_task {
    ssh_task task;
    transfer_request *r;
    atomic_size_t *permit;
    ssh_sftp *sftp;
    int phase;
    LIBSSH2_SFTP_HANDLE *handle;
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    int fd;
    char *partial;
    bool partial_created;
    uint64_t total, moved;
    uint8_t *buffer;
    size_t length, at;
    bool local_eof;
    int64_t last_progress;
    bool reported;  /* the final event went out */
    bool draining;  /* reported; finishing the call in flight */
    ssh_err err;
} transfer_task;

static const char *local_error(int error)
{
    switch (error) {
    case ENOENT: return "local: not found";
    case EACCES:
    case EPERM: return "local: permission denied";
    case ENOSPC: return "local: disk full";
    default: return "local: io error";
    }
}

static void progress(ssh_conn *conn, transfer_task *t, uint64_t bytes, uint64_t total, bool force)
{
    int64_t now = ssh_now_ms();
    if (!force && t->last_progress && now - t->last_progress < SSH_PROGRESS_INTERVAL_MS)
        return;
    t->last_progress = now ? now : 1;
    ssh_event *event = ssh_event_new(SSH_TRANSFER_PROGRESS, t->r->id);
    if (event) {
        event->a = bytes > INT64_MAX ? INT64_MAX : (int64_t)bytes;
        event->b = total > INT64_MAX ? INT64_MAX : (int64_t)total;
    }
    ssh_events_offer(conn->events, event);
}

/* The local side ends: the file closed, a partial download removed. */
static void local_cleanup(transfer_task *t)
{
    if (t->fd >= 0) {
        close(t->fd);
        t->fd = -1;
    }
    if (t->partial_created) {
        unlink(t->partial);
        t->partial_created = false;
    }
}

/* The outcome, once: the event, then the registration and the permit go. */
static void report(ssh_conn *conn, transfer_task *t, const char *failure_message)
{
    if (t->reported)
        return;
    t->reported = true;
    local_cleanup(t);
    ssh_event *event;
    if (failure_message) {
        event = ssh_event_message(SSH_TRANSFER_FAILED, t->r->id, failure_message);
    } else {
        event = ssh_event_new(SSH_TRANSFER_DONE, t->r->id);
        if (event)
            event->a = t->moved > INT64_MAX ? INT64_MAX : (int64_t)t->moved;
    }
    ssh_events_offer(conn->events, event);
    if (t->permit) {
        ssh_permit_release(t->permit);
        t->permit = NULL;
    }
    unregister(t->r->shared, t->r->id);
}

static bool transfer_done(ssh_conn *conn, transfer_task *t, const char *failure_message)
{
    report(conn, t, failure_message);
    if (t->handle) {
        drop_handle(conn, t->sftp, t->handle);
        t->handle = NULL;
    }
    t->task.done = true;
    return true;
}

static bool transfer_abort(ssh_conn *conn, transfer_task *t)
{
    if (t->handle && !t->sftp->broken) {
        t->phase = T_CLOSE_FAIL;
        return true;
    }
    if (t->handle) {
        libssh2_sftp_handle_discard(t->handle);
        t->handle = NULL;
    }
    return transfer_done(conn, t, t->err.text);
}

static int transfer_settle(ssh_conn *conn, transfer_task *t, int rc)
{
    if (called(conn, t->sftp, &t->task, rc))
        return 0;
    if (rc < 0) {
        failure(conn, t->sftp, rc, &t->err);
        return -1;
    }
    return 1;
}

static bool local_failure(ssh_conn *conn, transfer_task *t, int error)
{
    snprintf(t->err.text, sizeof(t->err.text), "%s", local_error(error));
    return transfer_abort(conn, t);
}

static char *partial_path(const char *local)
{
    size_t end = strlen(local);
    while (end > 1 && local[end - 1] == '/')
        end--;
    char *out = malloc(end + 6);
    if (!out)
        return NULL;
    memcpy(out, local, end);
    memcpy(out + end, ".part", 6);
    return out;
}

/* Fills the buffer from the local file; false on a read error (err set). */
static bool fill(transfer_task *t, int *error)
{
    t->length = t->at = 0;
    while (t->length < TRANSFER_BUFFER) {
        ssize_t n = read(t->fd, t->buffer + t->length, TRANSFER_BUFFER - t->length);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            *error = errno;
            return false;
        }
        if (n == 0) {
            t->local_eof = true;
            break;
        }
        t->length += (size_t)n;
    }
    return true;
}

static bool transfer_once(ssh_conn *conn, transfer_task *t)
{
    transfer_request *r = t->r;
    int rc;
    switch (t->phase) {
    case T_LOCAL: {
        t->fd = open(r->local, O_RDONLY | O_CLOEXEC);
        if (t->fd < 0)
            return local_failure(conn, t, errno);
        struct stat info;
        if (fstat(t->fd, &info) < 0)
            return local_failure(conn, t, errno);
        t->total = (uint64_t)info.st_size;
        t->phase = T_OPEN;
        return true;
    }
    case T_OPEN:
        if (r->upload)
            t->handle = open_file(t->sftp, r->remote,
                                  LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC,
                                  r->has_mode, r->mode);
        else
            t->handle = open_file(t->sftp, r->remote, LIBSSH2_FXF_READ, false, 0);
        rc = transfer_settle(conn, t, pointer_rc(conn, t->handle));
        if (rc == 0)
            return false;
        if (t->draining)
            return transfer_done(conn, t, NULL);
        if (rc < 0)
            return transfer_abort(conn, t);
        if (r->upload) {
            progress(conn, t, 0, t->total, true);
            t->phase = T_MOVE;
        } else {
            t->phase = T_FSTAT;
        }
        return true;
    case T_FSTAT:
        rc = transfer_settle(conn, t, libssh2_sftp_fstat_ex(t->handle, &t->attributes, 0));
        if (rc == 0)
            return false;
        if (t->draining)
            return transfer_done(conn, t, NULL);
        if (rc < 0)
            return transfer_abort(conn, t);
        t->total = (t->attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) ? t->attributes.filesize : 0;
        t->phase = T_CREATE;
        return true;
    case T_CREATE:
        t->partial = partial_path(r->local);
        if (!t->partial) {
            snprintf(t->err.text, sizeof(t->err.text), "ssh: out of memory");
            return transfer_abort(conn, t);
        }
        t->fd = open(t->partial, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (t->fd < 0)
            return local_failure(conn, t, errno);
        t->partial_created = true;
        progress(conn, t, 0, t->total, true);
        t->phase = T_MOVE;
        return true;
    case T_MOVE:
        if (r->upload) {
            for (;;) {
                if (t->at == t->length) {
                    if (t->local_eof)
                        break;
                    int error = 0;
                    if (!fill(t, &error))
                        return local_failure(conn, t, error);
                    if (t->length == 0)
                        break;
                }
                ssize_t n = libssh2_sftp_write(t->handle, (const char *)t->buffer + t->at,
                                               t->length - t->at);
                rc = transfer_settle(conn, t, (int)(n < 0 ? n : 0));
                if (rc == 0)
                    return false;
                if (t->draining)
                    return transfer_done(conn, t, NULL);
                if (rc < 0)
                    return transfer_abort(conn, t);
                t->at += (size_t)n;
                t->moved += (uint64_t)n;
                progress(conn, t, t->moved, t->total, false);
            }
            t->phase = T_CLOSE;
            return true;
        }
        for (;;) {
            ssize_t n = libssh2_sftp_read(t->handle, (char *)t->buffer, TRANSFER_BUFFER);
            rc = transfer_settle(conn, t, (int)(n < 0 ? n : 0));
            if (rc == 0)
                return false;
            if (t->draining)
                return transfer_done(conn, t, NULL);
            if (rc < 0)
                return transfer_abort(conn, t);
            if (n == 0)
                break;
            for (size_t done = 0; done < (size_t)n;) {
                ssize_t w = write(t->fd, t->buffer + done, (size_t)n - done);
                if (w < 0) {
                    if (errno == EINTR)
                        continue;
                    return local_failure(conn, t, errno);
                }
                done += (size_t)w;
            }
            t->moved += (uint64_t)n;
            progress(conn, t, t->moved, t->total > t->moved ? t->total : t->moved, false);
        }
        t->phase = T_FINISH;
        return true;
    case T_FINISH:
        if (fsync(t->fd) < 0)
            return local_failure(conn, t, errno);
        if (close(t->fd) < 0) {
            t->fd = -1;
            return local_failure(conn, t, errno);
        }
        t->fd = -1;
        if (rename(t->partial, r->local) < 0)
            return local_failure(conn, t, errno);
        t->partial_created = false;
        t->phase = T_CLOSE;
        return true;
    case T_CLOSE:
    case T_CLOSE_FAIL:
        rc = transfer_settle(conn, t, libssh2_sftp_close_handle(t->handle));
        if (rc == 0)
            return false;
        t->handle = NULL;
        if (t->draining)
            return transfer_done(conn, t, NULL);
        if (t->phase == T_CLOSE_FAIL)
            return transfer_done(conn, t, t->err.text);
        if (rc < 0 && r->upload)
            return transfer_done(conn, t, t->err.text);
        progress(conn, t, t->moved, t->total > t->moved ? t->total : t->moved, true);
        return transfer_done(conn, t, NULL);
    }
    return false;
}

static bool transfer_step(ssh_conn *conn, ssh_task *task, int64_t now)
{
    transfer_task *t = (transfer_task *)task;
    bool progressed = false;
    if (!t->reported && atomic_load(&t->r->cancel->set)) {
        report(conn, t, "cancelled");
        progressed = true;
        if (!t->sftp || t->sftp->owner != task)
            return transfer_done(conn, t, NULL);
        t->draining = true; /* the call in flight finishes first */
    }
    if (!t->sftp) {
        int got = ssh_sftp_acquire(conn, task, now, &t->sftp, &t->err);
        if (got == 0)
            return progressed;
        if (got < 0)
            return transfer_done(conn, t, t->err.text);
        task->deadline = 0;
        t->phase = t->r->upload ? T_LOCAL : T_OPEN;
        progressed = true;
    }
    for (int round = 0; round < 64 && !task->done; round++) {
        if (t->sftp->broken) {
            if (t->handle) {
                libssh2_sftp_handle_discard(t->handle);
                t->handle = NULL;
            }
            return transfer_done(conn, t, t->sftp->broken_message);
        }
        if (expired(conn, t->sftp, task, now))
            continue;
        if (!may_call(t->sftp, task))
            break;
        if (!transfer_once(conn, t))
            break;
        progressed = true;
    }
    if (!task->done)
        task->deadline = call_deadline(t->sftp, task);
    return progressed;
}

static void transfer_end(ssh_conn *conn, ssh_task *task, const char *message)
{
    transfer_done(conn, (transfer_task *)task, message);
}

static void transfer_destroy(ssh_conn *conn, ssh_task *task)
{
    transfer_task *t = (transfer_task *)task;
    report(conn, t, "ssh: session closed");
    if (t->sftp) {
        if (t->handle)
            drop_handle(conn, t->sftp, t->handle);
        ssh_sftp_unuse(conn, t->sftp);
    }
    local_cleanup(t);
    free(t->partial);
    free(t->buffer);
    transfer_request_free(t->r);
    free(t);
}

static const ssh_task_ops transfer_ops = {transfer_step, transfer_end, NULL, transfer_destroy};

void ssh_transfer_start(ssh_conn *conn, ssh_cmd *cmd)
{
    transfer_task *t = calloc(1, sizeof(*t));
    uint8_t *buffer = malloc(TRANSFER_BUFFER);
    if (!t || !buffer) {
        free(t);
        free(buffer);
        ssh_cmd_refuse(cmd, "ssh: out of memory");
        return;
    }
    t->task.ops = &transfer_ops;
    t->fd = -1;
    t->buffer = buffer;
    t->r = cmd->request;
    t->permit = cmd->permit;
    cmd->request = NULL;
    cmd->permit = NULL;
    ssh_cmd_free(cmd);
    ssh_conn_add_task(conn, &t->task);
}

/* ---- module calls ------------------------------------------------------------------ */

void ssh_sftp_call(ssh_shared *shared, ssh_conn *conn, const char *method, const pam_wiremap *data,
                   pam_reply *reply)
{
    if (strcmp(method, "sftpUpload") == 0 || strcmp(method, "sftpDownload") == 0) {
        transfer_call(shared, conn, strcmp(method, "sftpUpload") == 0, data, reply);
        return;
    }
    static const char *const methods[] = {"sftpList", "sftpStat", "sftpMkdir",  "sftpRename",
                                          "sftpRemove", "sftpRead", "sftpWrite", "sftpRealpath"};
    bool known = false;
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); i++)
        if (strcmp(method, methods[i]) == 0)
            known = true;
    if (!known) {
        pam_reply_failure(reply, "ssh: unknown method");
        return;
    }
    ssh_err err = {{0}};
    sftp_request *r = request_parse(method, data, &err);
    if (!r) {
        pam_reply_failure(reply, err.text);
        return;
    }
    ssh_cmd *cmd = calloc(1, sizeof(*cmd));
    if (!cmd) {
        request_free(r);
        pam_reply_failure(reply, "ssh: out of memory");
        return;
    }
    cmd->kind = SSH_CMD_SFTP;
    cmd->reply = reply;
    cmd->request = r;
    cmd->free_request = request_free;
    if (!ssh_conn_post(conn, cmd))
        ssh_cmd_refuse(cmd, "ssh: session closed");
}

void ssh_sftp_cancel_call(ssh_shared *shared, const pam_wiremap *data, pam_reply *reply)
{
    ssh_err err = {{0}};
    char id[65];
    if (ssh_input_handle_copy(data, "transfer", id, &err) < 0) {
        pam_reply_failure(reply, err.text);
        return;
    }
    pthread_mutex_lock(&shared->lock);
    ssh_child *child = ssh_children_find(&shared->transfers, id);
    ssh_conn *conn = NULL;
    if (child) {
        atomic_store(&child->flag->set, true);
        conn = ssh_conn_retain(child->conn);
    }
    pthread_mutex_unlock(&shared->lock);
    if (!conn) {
        pam_reply_failure(reply, "ssh: unknown transfer");
        return;
    }
    ssh_conn_wake(conn);
    ssh_conn_release(conn);
    pam_reply_done(reply);
}

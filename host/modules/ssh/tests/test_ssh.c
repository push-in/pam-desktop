/* Tests of the ssh module: ports of the Rust unit tests (session.rs,
 * events.rs, exec.rs, forward.rs, sftp.rs, runtime.rs) and of tests.rs.
 *
 * The end-to-end test needs an OpenSSH server (see docs/ssh.md and
 * tests/sshd_container.sh): PAM_SSH_TEST_PORT, PAM_SSH_TEST_PASSWORD,
 * PAM_SSH_TEST_KEY (a private key file), optional PAM_SSH_TEST_HOST and
 * PAM_SSH_TEST_USER, and PAM_SSH_TEST_KEYS (a directory with a keys.txt
 * manifest: `<file> <passphrase|-> <ok|expected failure>` per line). Without
 * them it is skipped.
 *
 * The host key confirmation test needs PAM_SSH_TEST_PORT and a key or a
 * password; with PAM_SSH_TEST_SSHD_LOG, the server's log at LogLevel DEBUG
 * (tests/sshd_local.sh), it also checks that no authentication request
 * reached the server. */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "pam_ssh.h"
#include "pam_standin.h"
#include "ssh_internal.h"
#include "ssh_keys.h"
#include "ssh_platform.h"

#include <libssh2.h>
#include <mbedtls/asn1.h>
#include <mbedtls/build_info.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/version.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define mkdir(path, mode) _mkdir(path)
#define rmdir _rmdir
#define unlink _unlink
#define getpid _getpid
#else
#include <unistd.h>
#endif

static int checks, failures;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);                        \
            fprintf(stderr, " " __VA_ARGS__);                                                      \
            fprintf(stderr, "\n");                                                                 \
        }                                                                                          \
    } while (0)

static void sleep_ms(int ms)
{
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- maps ------------------------------------------------------------------------ */

static pam_wiremap *map_of(const char *first_key, ...)
{
    pam_wiremap *map = pam_wiremap_new();
    va_list args;
    va_start(args, first_key);
    for (const char *key = first_key; key; key = va_arg(args, const char *)) {
        const char *value = va_arg(args, const char *);
        pam_wiremap_insert_text(map, key, value, strlen(value));
    }
    va_end(args);
    return map;
}

static void set_text(pam_wiremap *map, const char *key, const char *value)
{
    pam_wiremap_insert_text(map, key, value, strlen(value));
}

static void set_int(pam_wiremap *map, const char *key, int64_t value)
{
    pam_wiremap_insert_integer(map, key, value);
}

static void set_bool(pam_wiremap *map, const char *key, bool value)
{
    pam_wiremap_insert_boolean(map, key, value);
}

static char *text_of(const pam_wiremap *map, const char *key)
{
    const char *text;
    size_t length;
    if (!map || !pam_wiremap_text(map, key, &text, &length))
        return NULL;
    char *out = malloc(length + 1);
    memcpy(out, text, length);
    out[length] = 0;
    return out;
}

static bool text_is(const pam_wiremap *map, const char *key, const char *expected)
{
    char *text = text_of(map, key);
    bool same = text && strcmp(text, expected) == 0;
    free(text);
    return same;
}

static int64_t int_of(const pam_wiremap *map, const char *key)
{
    int64_t value = INT64_MIN;
    if (map)
        pam_wiremap_integer(map, key, &value);
    return value;
}

static int bool_of(const pam_wiremap *map, const char *key)
{
    bool value;
    if (!map || !pam_wiremap_boolean(map, key, &value))
        return -1;
    return value;
}

static const uint8_t *bytes_of(const pam_wiremap *map, const char *key, size_t *length)
{
    const uint8_t *bytes = NULL;
    *length = 0;
    if (map)
        pam_wiremap_bytes(map, key, &bytes, length);
    return bytes;
}

/* ---- calls ----------------------------------------------------------------------- */

typedef struct answer {
    bool answered;
    uint8_t status;
    uint8_t *payload;
    size_t length;
} answer;

static pam_reply_receiver *send_call(pam_module *m, const char *method, const pam_wiremap *map)
{
    pam_reply_receiver *receiver;
    pam_reply *reply = pam_reply_channel(&receiver);
    size_t length = 0;
    uint8_t *payload = map ? pam_wiremap_encode(map, &length) : NULL;
    m->call(m->self, method, payload, length, reply);
    free(payload);
    return receiver;
}

static answer wait_for(pam_reply_receiver *receiver, int ms)
{
    answer a = {0};
    bool dropped = false;
    a.answered = pam_reply_receiver_wait(receiver, ms, &a.status, &a.payload, &a.length, &dropped);
    return a;
}

/* the answer's map (success) or NULL; *message set on failure (malloc'd) */
static pam_wiremap *call_ok(pam_module *m, const char *method, const pam_wiremap *map)
{
    pam_reply_receiver *receiver = send_call(m, method, map);
    answer a = wait_for(receiver, 30000);
    pam_reply_receiver_free(receiver);
    pam_wiremap *result = NULL;
    if (!a.answered || a.status != PAM_MODULE_SUCCESS) {
        fprintf(stderr, "  %s: %s\n", method,
                a.answered ? (a.payload ? (char *)a.payload : "") : "no answer");
    } else {
        const char *error = NULL;
        result = a.length ? pam_wiremap_decode(a.payload, a.length, &error) : pam_wiremap_new();
    }
    free(a.payload);
    return result;
}

static char *call_failure(pam_module *m, const char *method, const pam_wiremap *map)
{
    pam_reply_receiver *receiver = send_call(m, method, map);
    answer a = wait_for(receiver, 30000);
    pam_reply_receiver_free(receiver);
    char *message = NULL;
    if (a.answered && a.status == PAM_MODULE_FAILURE) {
        message = malloc(a.length + 1);
        memcpy(message, a.payload, a.length);
        message[a.length] = 0;
    } else {
        fprintf(stderr, "  %s should fail\n", method);
        message = strdup("");
    }
    free(a.payload);
    return message;
}

static pam_ssh_stats stats_of(pam_module *m)
{
    pam_ssh_stats s;
    pam_ssh_module_stats(m->self, &s);
    return s;
}

static bool threads_stop(pam_module *m)
{
    int64_t deadline = now_ms() + 10000;
    while (now_ms() < deadline) {
        if (stats_of(m).threads == 0)
            return true;
        sleep_ms(20);
    }
    return false;
}

/* ---- session.rs -------------------------------------------------------------------- */

static void test_options(void)
{
    pam_wiremap *good = map_of("host", "example.test", "username", "root", "password", "secret", NULL);
    ssh_options o;
    ssh_err err = {{0}};
    CHECK(ssh_options_parse(good, &o, &err) == 0, "%s", err.text);
    ssh_options_clear(&o);
    const char *cases[6][8] = {
        {"host", "bad host", "username", "root", "password", "secret", NULL},
        {"host", "-oProxyCommand", "username", "root", "password", "secret", NULL},
        {"host", "example.test", "username", "ro\not", "password", "secret", NULL},
        {"host", "example.test", "username", "root", NULL},
        {"username", "root", "password", "secret", NULL},
        {"host", "example.test", "username", "root", "password", "secret", "expectedFingerprint"},
    };
    for (int i = 0; i < 6; i++) {
        pam_wiremap *map = pam_wiremap_new();
        for (int k = 0; k < 8 && cases[i][k]; k += 2) {
            const char *value = k + 1 < 8 && cases[i][k + 1] ? cases[i][k + 1] : "not a fingerprint!";
            set_text(map, cases[i][k], value);
        }
        err.text[0] = 0;
        CHECK(ssh_options_parse(map, &o, &err) < 0, "case %d", i);
        CHECK(!strstr(err.text, "secret") && !strstr(err.text, "example"), "%s", err.text);
        pam_wiremap_free(map);
    }
    char long_secret[SSH_MAX_SECRET + 2];
    memset(long_secret, 'x', SSH_MAX_SECRET + 1);
    long_secret[SSH_MAX_SECRET + 1] = 0;
    pam_wiremap *map = map_of("host", "example.test", "username", "root", "password", long_secret, NULL);
    CHECK(ssh_options_parse(map, &o, &err) < 0);
    pam_wiremap_free(map);
    map = map_of("host", "example.test", "username", "root", "password", "secret", NULL);
    set_int(map, "port", 70000);
    CHECK(ssh_options_parse(map, &o, &err) < 0);
    CHECK(strcmp(err.text, "ssh: port must be between 1 and 65535") == 0, "%s", err.text);
    pam_wiremap_free(map);
    map = map_of("host", "example.test", "username", "root", "password", "secret", NULL);
    set_int(map, "timeoutMs", 10);
    CHECK(ssh_options_parse(map, &o, &err) < 0);
    pam_wiremap_free(map);
    pam_wiremap_free(good);
}

static void test_fingerprints(void)
{
    char *a = ssh_normalize_fingerprint("SHA256:abc+/=", 13);
    CHECK(a && strcmp(a, "abc+/") == 0, "%s", a);
    free(a);
    a = ssh_normalize_fingerprint(" abc ", 5);
    CHECK(a && strcmp(a, "abc") == 0, "%s", a);
    free(a);
    pam_wiremap *map = map_of("host", "[::1]", "username", "root", "password", "x",
                              "expectedFingerprint", "SHA256:AAAA", NULL);
    ssh_options o;
    ssh_err err = {{0}};
    CHECK(ssh_options_parse(map, &o, &err) == 0, "%s", err.text);
    CHECK(o.host && strcmp(o.host, "::1") == 0);
    CHECK(o.expected && strcmp(o.expected, "AAAA") == 0);
    ssh_options_clear(&o);
    pam_wiremap_free(map);

    /* A pin of another type fails instead of being read as no pin, which
       would accept any host key. */
    for (int kind = 0; kind < 3; kind++) {
        map = map_of("host", "example.test", "username", "root", "password", "x", NULL);
        if (kind == 0)
            CHECK(pam_wiremap_insert_bytes(map, "expectedFingerprint", (const uint8_t *)"AAAA", 4));
        else if (kind == 1)
            set_int(map, "expectedFingerprint", 1234);
        else
            set_bool(map, "expectedFingerprint", true);
        err.text[0] = 0;
        CHECK(ssh_options_parse(map, &o, &err) < 0, "kind %d", kind);
        CHECK(strcmp(err.text, "ssh: expectedFingerprint is invalid") == 0, "kind %d: %s", kind, err.text);
        pam_wiremap_free(map);
    }
    /* Empty text is still no pin (the PHP layer omits ''). */
    map = map_of("host", "example.test", "username", "root", "password", "x", NULL);
    set_text(map, "expectedFingerprint", "");
    CHECK(ssh_options_parse(map, &o, &err) == 0, "%s", err.text);
    CHECK(!o.expected);
    ssh_options_clear(&o);
    pam_wiremap_free(map);
}

/* requireKnownHostKey is off unless asked for. A value the WireMap cannot read
 * as a boolean (it reads integers as `!= 0`) fails rather than turning the
 * protection off. */
static void test_require_known_host_key_option(void)
{
    ssh_options o;
    ssh_err err = {{0}};
    pam_wiremap *map = map_of("host", "example.test", "username", "root", "password", "secret", NULL);
    CHECK(ssh_options_parse(map, &o, &err) == 0, "%s", err.text);
    CHECK(!o.require_known_host_key);
    ssh_options_clear(&o);
    for (int value = 0; value < 4; value++) {
        if (value < 2)
            set_bool(map, "requireKnownHostKey", value == 1);
        else
            set_int(map, "requireKnownHostKey", value - 2);
        CHECK(ssh_options_parse(map, &o, &err) == 0, "%s", err.text);
        CHECK(o.require_known_host_key == (value % 2 == 1), "case %d", value);
        ssh_options_clear(&o);
    }
    set_text(map, "requireKnownHostKey", "true");
    err.text[0] = 0;
    CHECK(ssh_options_parse(map, &o, &err) < 0);
    CHECK(strcmp(err.text, "ssh: requireKnownHostKey must be true or false") == 0, "%s", err.text);
    pam_wiremap_free(map);
}

/* ---- events.rs ---------------------------------------------------------------------- */

static pam_reply_receiver *next_of(ssh_events *events)
{
    pam_reply_receiver *receiver;
    pam_reply *reply = pam_reply_channel(&receiver);
    ssh_events_next(events, reply);
    return receiver;
}

static pam_wiremap *event_of(pam_reply_receiver *receiver)
{
    answer a = wait_for(receiver, 2000);
    pam_reply_receiver_free(receiver);
    pam_wiremap *map = NULL;
    if (a.answered && a.status == PAM_MODULE_SUCCESS) {
        const char *error;
        map = pam_wiremap_decode(a.payload, a.length, &error);
    }
    free(a.payload);
    return map;
}

static uint8_t status_of(pam_reply_receiver *receiver)
{
    answer a = wait_for(receiver, 2000);
    pam_reply_receiver_free(receiver);
    free(a.payload);
    return a.answered ? a.status : 0;
}

static void test_events_parked(void)
{
    ssh_events *events = ssh_events_new();
    pam_reply_receiver *parked = next_of(events);
    CHECK(status_of(next_of(events)) == PAM_MODULE_FAILURE);
    ssh_event *e = ssh_event_new(SSH_FORWARD_OPENED, "f");
    e->a = 2222;
    ssh_events_offer(events, e);
    pam_wiremap *map = event_of(parked);
    CHECK(int_of(map, "kind") == SSH_FORWARD_OPENED);
    CHECK(int_of(map, "port") == 2222);
    pam_wiremap_free(map);
    ssh_events_release(events);
}

static void test_events_replace(void)
{
    ssh_events *events = ssh_events_new();
    for (int bytes = 0; bytes < 1000; bytes++) {
        ssh_event *e = ssh_event_new(SSH_TRANSFER_PROGRESS, "t");
        e->a = bytes;
        e->b = 1000;
        CHECK(ssh_events_offer(events, e));
    }
    ssh_event *e = ssh_event_new(SSH_TRANSFER_PROGRESS, "u");
    e->a = 1;
    e->b = 2;
    ssh_events_offer(events, e);
    pam_wiremap *first = event_of(next_of(events));
    CHECK(text_is(first, "transfer", "t"));
    CHECK(int_of(first, "bytes") == 999);
    pam_wiremap *second = event_of(next_of(events));
    CHECK(text_is(second, "transfer", "u"));
    pam_wiremap_free(first);
    pam_wiremap_free(second);
    ssh_events_release(events);
}

static void test_events_overflow(void)
{
    ssh_events *events = ssh_events_new();
    for (int i = 0; i < SSH_MAX_EVENTS; i++) {
        char id[16];
        snprintf(id, sizeof(id), "%d", i);
        CHECK(ssh_events_offer(events, ssh_event_new(SSH_TRANSFER_DONE, id)));
    }
    CHECK(!ssh_events_offer(events, ssh_event_new(SSH_TRANSFER_DONE, "late")));
    CHECK(ssh_events_overflowed(events));
    pam_wiremap *map = event_of(next_of(events));
    CHECK(int_of(map, "kind") == SSH_SESSION_FAILED);
    pam_wiremap_free(map);
    CHECK(ssh_events_finished(events));
    CHECK(status_of(next_of(events)) == PAM_MODULE_FAILURE);
    ssh_events_release(events);
}

typedef struct producer {
    ssh_events *events;
    pthread_mutex_t lock;
    pthread_cond_t room;
    int wakes;
    bool result;
} producer;

static void producer_wake(void *context)
{
    producer *p = context;
    pthread_mutex_lock(&p->lock);
    p->wakes++;
    pthread_cond_signal(&p->room);
    pthread_mutex_unlock(&p->lock);
}

static void *produce(void *argument)
{
    producer *p = argument;
    static uint8_t block[SSH_MAX_CHUNK];
    memset(block, 'x', sizeof(block));
    for (int i = 0; i < (SSH_MAX_DATA_BYTES / SSH_MAX_CHUNK) * 2; i++) {
        for (;;) {
            pthread_mutex_lock(&p->lock);
            int seen = p->wakes;
            pthread_mutex_unlock(&p->lock);
            ssh_push push = ssh_events_push_data(p->events, "c", block, sizeof(block));
            if (push == SSH_PUSH_DONE)
                break;
            if (push == SSH_PUSH_CLOSED) {
                p->result = false;
                return NULL;
            }
            pthread_mutex_lock(&p->lock);
            while (p->wakes == seen)
                pthread_cond_wait(&p->room, &p->lock);
            pthread_mutex_unlock(&p->lock);
        }
    }
    p->result = true;
    return NULL;
}

static void test_events_coalesce(void)
{
    ssh_events *events = ssh_events_new();
    CHECK(ssh_events_push_data(events, "c", (const uint8_t *)"ab", 2) == SSH_PUSH_DONE);
    CHECK(ssh_events_push_data(events, "c", (const uint8_t *)"cd", 2) == SSH_PUSH_DONE);
    pam_wiremap *map = event_of(next_of(events));
    size_t length;
    const uint8_t *bytes = bytes_of(map, "bytes", &length);
    CHECK(length == 4 && memcmp(bytes, "abcd", 4) == 0);
    CHECK(text_is(map, "channel", "c"));
    pam_wiremap_free(map);

    producer p = {.events = events, .lock = PTHREAD_MUTEX_INITIALIZER, .room = PTHREAD_COND_INITIALIZER};
    ssh_events_set_waker(events, producer_wake, &p);
    pthread_t thread;
    pthread_create(&thread, NULL, produce, &p);
    size_t received = 0;
    while (received < (size_t)SSH_MAX_DATA_BYTES * 2) {
        pam_wiremap *e = event_of(next_of(events));
        if (!e) {
            CHECK(false, "no event");
            break;
        }
        bytes_of(e, "bytes", &length);
        received += length;
        CHECK(ssh_events_data_bytes(events) <= SSH_MAX_DATA_BYTES, "queued shell output stays bounded");
        pam_wiremap_free(e);
    }
    pthread_join(thread, NULL);
    CHECK(p.result);
    ssh_events_set_waker(events, NULL, NULL);
    ssh_events_release(events);
}

static void test_events_stop(void)
{
    ssh_events *events = ssh_events_new();
    pam_reply_receiver *parked = next_of(events);
    ssh_events_stop(events);
    CHECK(status_of(parked) == PAM_MODULE_FAILURE);
    CHECK(ssh_events_push_data(events, "c", (const uint8_t *)"late", 4) == SSH_PUSH_CLOSED);
    CHECK(!ssh_events_offer(events, ssh_event_new(SSH_SESSION_CLOSED, NULL)));
    ssh_events_release(events);
}

/* ---- exec.rs, forward.rs, mod.rs ------------------------------------------------------ */

static void test_output_cap(void)
{
    ssh_output o;
    ssh_output_init(&o, 5);
    ssh_output_push(&o, false, (const uint8_t *)"abc", 3);
    ssh_output_push(&o, true, (const uint8_t *)"de", 2);
    CHECK(!o.truncated);
    ssh_output_push(&o, true, (const uint8_t *)"fgh", 3);
    CHECK(o.truncated);
    CHECK(o.stdout_length == 3 && memcmp(o.stdout_bytes, "abc", 3) == 0);
    CHECK(o.stderr_length == 2 && memcmp(o.stderr_bytes, "de", 2) == 0);
    ssh_output_clear(&o);
}

static bool binds(const char *host, uint16_t port, bool allow)
{
    struct sockaddr_storage address;
    unsigned length;
    ssh_err err;
    return ssh_bind_address(host, strlen(host), port, allow, &address, &length, &err) == 0;
}

static void test_bind_address(void)
{
    CHECK(binds("127.0.0.1", 0, false));
    CHECK(binds("localhost", 8080, false));
    CHECK(binds("::1", 0, false));
    CHECK(binds("[::1]", 0, false));
    CHECK(!binds("0.0.0.0", 0, false));
    CHECK(!binds("192.168.1.2", 0, false));
    CHECK(binds("0.0.0.0", 0, true));
    CHECK(!binds("example.test", 0, true));
}

static void test_permits(void)
{
    atomic_size_t counter;
    atomic_init(&counter, 0);
    CHECK(ssh_permit_acquire(&counter, 2));
    CHECK(ssh_permit_acquire(&counter, 2));
    CHECK(!ssh_permit_acquire(&counter, 2));
    ssh_permit_release(&counter);
    CHECK(ssh_permit_acquire(&counter, 2));
}

/* ---- sftp.rs ---------------------------------------------------------------------------- */

static void test_sftp_helpers(void)
{
    CHECK(strcmp(ssh_sftp_status_name(2), "no-such-file") == 0);
    CHECK(strcmp(ssh_sftp_status_name(3), "permission-denied") == 0);
    CHECK(strcmp(ssh_sftp_status_name(1), "eof") == 0);
    const char *owner, *group;
    size_t ol, gl;
    const char *line = "-rw-r--r--    1 david    staff        12 Jan  1 00:00 a.txt";
    ssh_owner_group(line, strlen(line), &owner, &ol, &group, &gl);
    CHECK(owner && ol == 5 && memcmp(owner, "david", 5) == 0);
    CHECK(group && gl == 5 && memcmp(group, "staff", 5) == 0);
    ssh_owner_group("", 0, &owner, &ol, &group, &gl);
    CHECK(!owner && !group);

    ssh_attributes a = {0};
    a.flags = SSH_ATTR_SIZE | SSH_ATTR_PERMISSIONS | SSH_ATTR_ACMODTIME;
    a.size = 12;
    a.permissions = 0100644;
    a.mtime = 1700000000;
    const char *longname = "-rw-r--r-- 1 david staff 12 Jan 1 a.txt";
    size_t length;
    char *json = ssh_entry_json((const uint8_t *)"a.txt", 5, (const uint8_t *)longname,
                                strlen(longname), &a, &length);
    CHECK(json && strcmp(json, "{\"gid\":null,\"group\":\"staff\",\"kind\":\"file\",\"mtime\":1700000000,"
                               "\"name\":\"a.txt\",\"owner\":\"david\",\"permissions\":\"0644\","
                               "\"size\":12,\"uid\":null}") == 0,
          "%s", json);
    free(json);
    /* serde_json escaping and lossy names */
    ssh_attributes none = {0};
    json = ssh_entry_json((const uint8_t *)"a\"\\\n\x01\xff", 6, (const uint8_t *)"", 0, &none, &length);
    CHECK(json && strstr(json, "\"name\":\"a\\\"\\\\\\n\\u0001\xef\xbf\xbd\"") &&
              strstr(json, "\"kind\":\"other\""),
          "%s", json);
    free(json);

    char *path = ssh_home_relative("~", 1);
    CHECK(strcmp(path, ".") == 0);
    free(path);
    path = ssh_home_relative("~/logs", 6);
    CHECK(strcmp(path, "./logs") == 0);
    free(path);
    path = ssh_home_relative("/var/~x", 7);
    CHECK(strcmp(path, "/var/~x") == 0);
    free(path);

    ssh_err err;
    pam_wiremap *map = map_of("path", "/tmp/a", NULL);
    set_int(map, "maxBytes", SSH_MAX_BYTES_VALUE + 1);
    CHECK(ssh_sftp_parse_check("sftpRead", map, &err) < 0);
    pam_wiremap_free(map);
    map = map_of("path", "/tmp/a", NULL);
    uint8_t *big = calloc(1, SSH_MAX_BYTES_VALUE + 1);
    pam_wiremap_insert_bytes(map, "bytes", big, SSH_MAX_BYTES_VALUE + 1);
    free(big);
    CHECK(ssh_sftp_parse_check("sftpWrite", map, &err) < 0);
    pam_wiremap_free(map);
    char *long_path = malloc(SSH_MAX_PATH + 2);
    memset(long_path, 'x', SSH_MAX_PATH + 1);
    long_path[SSH_MAX_PATH + 1] = 0;
    map = map_of("path", long_path, NULL);
    free(long_path);
    CHECK(ssh_sftp_parse_check("sftpList", map, &err) < 0);
    pam_wiremap_free(map);
    map = map_of("path", "/tmp/a", NULL);
    set_int(map, "mode", 010000);
    CHECK(ssh_sftp_parse_check("sftpMkdir", map, &err) < 0);
    pam_wiremap_free(map);
}

/* ---- keys ---------------------------------------------------------------------------------- */

static void test_keys_errors(void)
{
    const char *error = NULL;
    const char *garbage = "not a key";
    CHECK(!ssh_key_decode(garbage, strlen(garbage), NULL, 0, &error));
    CHECK(error && strcmp(error, SSH_KEY_UNREADABLE) == 0);
    const char *ppk = "PuTTY-User-Key-File-3: ssh-ed25519\nEncryption: aes256-cbc\n";
    error = NULL;
    CHECK(!ssh_key_decode(ppk, strlen(ppk), NULL, 0, &error));
    CHECK(error && strcmp(error, SSH_KEY_UNREADABLE) == 0, "%s", error);
}

/* PBES2-params (RFC 8018) as an encrypted PKCS#8 key carries them: PBKDF2
 * with HMAC-SHA256, a fixed salt and the given iteration count, then
 * AES-256-CBC. Returns the length of the SEQUENCE's contents, which is what
 * mbedtls_pkcs5_pbes2_ext() reads (ssh_keys.c, decode_pkcs8_encrypted). */
static size_t pbes2_params(uint8_t *out, uint32_t iterations)
{
    static const uint8_t pbkdf2[] = {0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x05, 0x0c};
    static const uint8_t hmac_sha256[] = {0x30, 0x0c, 0x06, 0x08, 0x2a, 0x86, 0x48, 0x86,
                                          0xf7, 0x0d, 0x02, 0x09, 0x05, 0x00};
    static const uint8_t aes256_cbc[] = {0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01, 0x2a};
    uint8_t count[5];
    size_t count_length = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        uint8_t byte = (uint8_t)(iterations >> shift);
        if (count_length == 0 && byte == 0 && shift > 0)
            continue;
        if (count_length == 0 && (byte & 0x80))
            count[count_length++] = 0; /* a positive INTEGER */
        count[count_length++] = byte;
    }
    uint8_t kdf_params[64];
    size_t k = 0;
    kdf_params[k++] = 0x04; /* salt */
    kdf_params[k++] = 16;
    memset(kdf_params + k, 0x5a, 16);
    k += 16;
    kdf_params[k++] = 0x02;
    kdf_params[k++] = (uint8_t)count_length;
    memcpy(kdf_params + k, count, count_length);
    k += count_length;
    memcpy(kdf_params + k, hmac_sha256, sizeof(hmac_sha256));
    k += sizeof(hmac_sha256);

    size_t n = 0;
    out[n++] = 0x30; /* keyDerivationFunc */
    out[n++] = (uint8_t)(sizeof(pbkdf2) + 2 + k);
    memcpy(out + n, pbkdf2, sizeof(pbkdf2));
    n += sizeof(pbkdf2);
    out[n++] = 0x30;
    out[n++] = (uint8_t)k;
    memcpy(out + n, kdf_params, k);
    n += k;
    out[n++] = 0x30; /* encryptionScheme, with its IV */
    out[n++] = (uint8_t)(sizeof(aes256_cbc) + 18);
    memcpy(out + n, aes256_cbc, sizeof(aes256_cbc));
    n += sizeof(aes256_cbc);
    out[n++] = 0x04;
    out[n++] = 16;
    memset(out + n, 0xa5, 16);
    n += 16;
    return n;
}

/* An encrypted PKCS#8 key names its own PBKDF2 iteration count. mbedTLS 3.6.8
 * refuses more than MBEDTLS_PK_DECRYPT_MAX_ITERATIONS (10,000,000) before
 * deriving anything, so a crafted key cannot hold the session thread
 * (CVE-2026-50582): with 3.6.2, 10,000,001 iterations took about 12 s, and
 * 2^31 - 1 about 45 min. The same parameters with 2,048 iterations (what
 * ssh-keygen and OpenSSL write) are derived, and only the decryption of this
 * made-up ciphertext fails. The key files themselves are in the key matrix
 * (make_test_keys.py, ecdsa256_pkcs8_over_cap). */
static void test_pbkdf2_iteration_cap(void)
{
    uint8_t buffer[128], ciphertext[32], plain[32];
    memset(ciphertext, 0x3c, sizeof(ciphertext));
    size_t plain_length = 0;
    mbedtls_asn1_buf params = {.tag = MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE};
    params.p = buffer;

    params.len = pbes2_params(buffer, 2048);
    int ret = mbedtls_pkcs5_pbes2_ext(&params, MBEDTLS_PKCS5_DECRYPT, (const unsigned char *)"pam-test", 8,
                                      ciphertext, sizeof(ciphertext), plain, sizeof(plain), &plain_length);
    CHECK(ret == MBEDTLS_ERR_PKCS5_PASSWORD_MISMATCH, "2048 iterations: -0x%04x", (unsigned)-ret);

    params.len = pbes2_params(buffer, 10000001);
    int64_t started = now_ms();
    ret = mbedtls_pkcs5_pbes2_ext(&params, MBEDTLS_PKCS5_DECRYPT, (const unsigned char *)"pam-test", 8,
                                  ciphertext, sizeof(ciphertext), plain, sizeof(plain), &plain_length);
    int64_t took = now_ms() - started;
    CHECK(ret == MBEDTLS_ERR_PKCS5_BAD_INPUT_DATA, "10,000,001 iterations: -0x%04x after %lld ms",
          (unsigned)-ret, (long long)took);
    CHECK(took < 500, "the refusal took %lld ms", (long long)took);
}

/* ---- tests.rs ------------------------------------------------------------------------------- */

static void test_without_session(void)
{
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module m = pam_ssh_module_new(hub);
    const char *methods[] = {"exec", "next", "shellOpen", "forwardLocal", "sftpList", "sftpRead"};
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
        pam_wiremap *map = map_of("id", "missing", NULL);
        char *message = call_failure(&m, methods[i], map);
        CHECK(strstr(message, "unknown session"), "%s: %s", methods[i], message);
        free(message);
        pam_wiremap_free(map);
    }
    pam_wiremap *empty = pam_wiremap_new();
    char *message = call_failure(&m, "nope", empty);
    CHECK(strstr(message, "unknown method"), "%s", message);
    free(message);
    /* features answers without a session or any network I/O. */
    pam_wiremap *features = call_ok(&m, "features", empty);
    bool require_known = false;
    CHECK(features && pam_wiremap_boolean(features, "requireKnownHostKey", &require_known) && require_known);
    pam_wiremap_free(features);
    pam_wiremap *map = map_of("transfer", "x", NULL);
    message = call_failure(&m, "sftpCancel", map);
    CHECK(strstr(message, "unknown"), "%s", message);
    free(message);
    pam_wiremap_free(map);
    map = map_of("channel", "x", "bytes", "a", NULL);
    message = call_failure(&m, "shellWrite", map);
    CHECK(strstr(message, "unknown"), "%s", message);
    free(message);
    pam_wiremap_free(map);
    map = map_of("id", "missing", NULL);
    pam_wiremap *result = call_ok(&m, "disconnect", map);
    CHECK(result != NULL);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    pam_wiremap_free(empty);
    CHECK(stats_of(&m).threads == 0);
    m.destroy(m.self);
    pam_terminal_hub_free(hub);
}

static ssh_socket listener(uint16_t *port)
{
    ssh_socket fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(fd, (struct sockaddr *)&a, sizeof(a));
    listen(fd, 4);
    socklen_t size = sizeof(a);
    getsockname(fd, (struct sockaddr *)&a, &size);
    *port = ntohs(a.sin_port);
    return fd;
}

static void test_refused(void)
{
    uint16_t port;
    ssh_socket_close(listener(&port));
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module m = pam_ssh_module_new(hub);
    pam_wiremap *request = map_of("host", "127.0.0.1", "username", "nobody", "password", "secret", NULL);
    set_int(request, "port", port);
    char *message = call_failure(&m, "connect", request);
    CHECK(strncmp(message, "connect-failed", 14) == 0, "%s", message);
    CHECK(!strstr(message, "secret") && !strstr(message, "127.0.0.1"));
    free(message);
    CHECK(threads_stop(&m));
    CHECK(stats_of(&m).active == 0);
    pam_wiremap_free(request);
    m.destroy(m.self);
    pam_terminal_hub_free(hub);
}

static void test_never_answers(void)
{
    uint16_t port;
    ssh_socket fd = listener(&port);
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module m = pam_ssh_module_new(hub);
    pam_wiremap *request = map_of("host", "127.0.0.1", "username", "u", "password", "p", NULL);
    set_int(request, "port", port);
    set_int(request, "timeoutMs", 1000);
    char *message = call_failure(&m, "connect", request);
    CHECK(strcmp(message, "timeout") == 0, "%s", message);
    free(message);
    ssh_socket_close(fd);
    CHECK(threads_stop(&m));
    pam_wiremap_free(request);
    m.destroy(m.self);
    pam_terminal_hub_free(hub);
}

/* ---- end to end ----------------------------------------------------------------------------- */

typedef struct pump {
    char id[64];
    pam_reply_receiver *pending;
} pump;

static pam_wiremap *pump_next(pam_module *m, pump *p, int ms)
{
    if (!p->pending) {
        pam_wiremap *map = map_of("id", p->id, NULL);
        p->pending = send_call(m, "next", map);
        pam_wiremap_free(map);
    }
    answer a = wait_for(p->pending, ms);
    if (!a.answered)
        return NULL;
    pam_reply_receiver_free(p->pending);
    p->pending = NULL;
    pam_wiremap *map = NULL;
    if (a.status == PAM_MODULE_SUCCESS) {
        const char *error;
        map = pam_wiremap_decode(a.payload, a.length, &error);
    } else {
        fprintf(stderr, "  next failed: %.*s\n", (int)a.length, (char *)a.payload);
    }
    free(a.payload);
    return map;
}

typedef bool (*event_test)(const pam_wiremap *event, void *context);

/* events until `done` accepts one (it is returned), or NULL after 20 s; every
 * event seen is passed to `seen` */
static pam_wiremap *pump_until(pam_module *m, pump *p, event_test done, void *context)
{
    int64_t deadline = now_ms() + 20000;
    while (now_ms() < deadline) {
        pam_wiremap *event = pump_next(m, p, 200);
        if (!event)
            continue;
        if (done(event, context))
            return event;
        pam_wiremap_free(event);
    }
    return NULL;
}

static bool kind_is(const pam_wiremap *event, void *context)
{
    return int_of(event, "kind") == (int64_t)(intptr_t)context;
}

typedef struct transfer_watch {
    int progress;
    bool totals_ok;
    int64_t total;
} transfer_watch;

static bool transfer_ends(const pam_wiremap *event, void *context)
{
    transfer_watch *w = context;
    int64_t kind = int_of(event, "kind");
    if (kind == SSH_TRANSFER_PROGRESS) {
        w->progress++;
        if (int_of(event, "total") != w->total)
            w->totals_ok = false;
    }
    return kind == SSH_TRANSFER_DONE || kind == SSH_TRANSFER_FAILED;
}

typedef struct output_watch {
    char text[65536];
    size_t length;
    const char *needle;
} output_watch;

static bool output_contains(const pam_wiremap *event, void *context)
{
    output_watch *w = context;
    if (int_of(event, "kind") == SSH_SHELL_DATA) {
        size_t length;
        const uint8_t *bytes = bytes_of(event, "bytes", &length);
        if (w->length + length < sizeof(w->text) - 1) {
            memcpy(w->text + w->length, bytes, length);
            w->length += length;
            w->text[w->length] = 0;
        }
    }
    return strstr(w->text, w->needle) != NULL;
}

static bool connections_zero(const pam_wiremap *event, void *context)
{
    (void)context;
    return int_of(event, "kind") == SSH_FORWARD_CONNECTIONS && int_of(event, "connections") == 0;
}

typedef struct native_sink {
    pthread_mutex_t lock;
    char text[65536];
    size_t length;
} native_sink;

static void native_output(void *context, const pam_terminal_event *event)
{
    native_sink *sink = context;
    if (event->kind != PAM_TERMINAL_OUTPUT)
        return;
    pthread_mutex_lock(&sink->lock);
    if (sink->length + event->length < sizeof(sink->text) - 1) {
        memcpy(sink->text + sink->length, event->bytes, event->length);
        sink->length += event->length;
        sink->text[sink->length] = 0;
    }
    pthread_mutex_unlock(&sink->lock);
}

static bool native_contains(native_sink *sink, const char *needle)
{
    int64_t deadline = now_ms() + 10000;
    while (now_ms() < deadline) {
        pthread_mutex_lock(&sink->lock);
        bool found = strstr(sink->text, needle) != NULL;
        pthread_mutex_unlock(&sink->lock);
        if (found)
            return true;
        sleep_ms(20);
    }
    return false;
}

static char *read_file(const char *path, size_t *length)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *data = malloc((size_t)size + 1);
    size_t n = fread(data, 1, (size_t)size, f);
    fclose(f);
    data[n] = 0;
    if (length)
        *length = n;
    return data;
}

typedef struct server {
    const char *host, *user, *password;
    int64_t port;
    char *key;
} server;

static pam_wiremap *connect_request(const server *s)
{
    pam_wiremap *map = map_of("host", s->host, "username", s->user, NULL);
    set_int(map, "port", s->port);
    return map;
}

static pam_wiremap *session_map(const char *id) { return map_of("id", id, NULL); }

static pam_wiremap *credentials_request(const server *s)
{
    pam_wiremap *map = connect_request(s);
    if (s->key)
        set_text(map, "privateKey", s->key);
    if (s->password)
        set_text(map, "password", s->password);
    return map;
}

/* ---- the server's log (PAM_SSH_TEST_SSHD_LOG) ------------------------------------ */

static long log_size(const char *path)
{
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fclose(f);
    return size < 0 ? 0 : size;
}

static bool log_ended(const char *segment)
{
    static const char *const ends[] = {"Connection closed by", "Connection reset by",
                                       "Disconnected from", "Received disconnect from"};
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++)
        if (strstr(segment, ends[i]))
            return true;
    return false;
}

static const char *authentication_line(const char *segment, int *length);

/* What the server logged after `offset`, once it logged the end of the
 * connection or, with `until_authenticated`, an authentication (at most 5 s
 * later: a session closed right after it may log no end). malloc'd. */
static char *log_of_connection(const char *path, long offset, bool until_authenticated)
{
    int64_t deadline = now_ms() + 5000;
    for (;;) {
        char *segment = NULL;
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            if (size > offset) {
                segment = malloc((size_t)(size - offset) + 1);
                fseek(f, offset, SEEK_SET);
                segment[fread(segment, 1, (size_t)(size - offset), f)] = 0;
            }
            fclose(f);
        }
        if (!segment)
            segment = strdup("");
        int length;
        if (log_ended(segment) || (until_authenticated && authentication_line(segment, &length)) ||
            now_ms() > deadline)
            return segment;
        free(segment);
        sleep_ms(50);
    }
}

/* The first line of an authentication request or result: `userauth` comes
 * from LogLevel DEBUG (even the `none` request that lists the methods), the
 * others from VERBOSE. NULL when there is none. */
static const char *authentication_line(const char *segment, int *length)
{
    static const char *const marks[] = {"userauth", "Failed ", "Accepted ", "Postponed ",
                                        "Partial ", "Invalid user"};
    const char *first = NULL;
    for (size_t i = 0; i < sizeof(marks) / sizeof(marks[0]); i++) {
        const char *at = strstr(segment, marks[i]);
        if (at && (!first || at < first))
            first = at;
    }
    if (!first)
        return NULL;
    while (first > segment && first[-1] != '\n')
        first--;
    const char *end = strchr(first, '\n');
    *length = end ? (int)(end - first) : (int)strlen(first);
    return first;
}

static void no_authentication_logged(const char *path, long offset, const char *what)
{
    char *segment = log_of_connection(path, offset, false);
    CHECK(strstr(segment, "Connection from"), "%s: %s has no line for the connection (LogLevel DEBUG?)",
          what, path);
    CHECK(log_ended(segment), "%s: the server logged no end for the connection", what);
    int length = 0;
    const char *line = authentication_line(segment, &length);
    CHECK(!line, "%s: the server got an authentication request: %.*s", what, length, line);
    free(segment);
}

static void disconnect_session(pam_module *m, pam_wiremap *session)
{
    char *id = text_of(session, "id");
    if (id) {
        pam_wiremap *map = session_map(id);
        pam_wiremap_free(call_ok(m, "disconnect", map));
        pam_wiremap_free(map);
    }
    free(id);
}

/* requireKnownHostKey (board #372): the application gets the key of a server
 * it has not confirmed, and the server gets no credential. */
static void test_require_known_host_key(void)
{
    const char *port = getenv("PAM_SSH_TEST_PORT");
    const char *password = getenv("PAM_SSH_TEST_PASSWORD");
    const char *key_path = getenv("PAM_SSH_TEST_KEY");
    const char *log = getenv("PAM_SSH_TEST_SSHD_LOG");
    if (!port || (!password && !key_path)) {
        fprintf(stderr, "require_known_host_key_stops_before_authentication: skipped (no server)\n");
        return;
    }
    if (!log)
        fprintf(stderr, "  no PAM_SSH_TEST_SSHD_LOG: the server's log is not checked\n");
    server s = {getenv("PAM_SSH_TEST_HOST") ? getenv("PAM_SSH_TEST_HOST") : "127.0.0.1",
                getenv("PAM_SSH_TEST_USER") ? getenv("PAM_SSH_TEST_USER") : "pam", password,
                atoll(port), key_path ? read_file(key_path, NULL) : NULL};
    CHECK(!key_path || s.key, "%s", key_path);
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module m = pam_ssh_module_new(hub);

    /* Not confirmed yet: the key comes back in the failure, and the server
       sees the key exchange and the close, nothing else. */
    long offset = log_size(log);
    pam_wiremap *request = credentials_request(&s);
    set_bool(request, "requireKnownHostKey", true);
    char *message = call_failure(&m, "connect", request);
    pam_wiremap_free(request);
    CHECK(strncmp(message, "host-key-unknown:", 17) == 0, "%s", message);
    char *fingerprint = strdup(strncmp(message, "host-key-unknown:", 17) == 0 ? message + 17 : "");
    CHECK(strlen(fingerprint) == 43, "SHA-256 in unpadded base64: %s", fingerprint);
    free(message);
    if (log)
        no_authentication_logged(log, offset, "requireKnownHostKey without expectedFingerprint");

    /* Another key than the expected one is still host-key-mismatch, also
       before any authentication. */
    offset = log_size(log);
    request = credentials_request(&s);
    set_bool(request, "requireKnownHostKey", true);
    set_text(request, "expectedFingerprint", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    message = call_failure(&m, "connect", request);
    pam_wiremap_free(request);
    char expected[128];
    snprintf(expected, sizeof(expected), "host-key-mismatch:%s", fingerprint);
    CHECK(strcmp(message, expected) == 0, "%s", message);
    free(message);
    if (log)
        no_authentication_logged(log, offset, "requireKnownHostKey with another key");

    /* Without the option the same server authenticates and returns the same
       key; its log shows the authentication, so the checks above can see one. */
    offset = log_size(log);
    request = credentials_request(&s);
    pam_wiremap *session = call_ok(&m, "connect", request);
    pam_wiremap_free(request);
    CHECK(session && text_is(session, "fingerprint", fingerprint), "%s", fingerprint);
    if (session)
        disconnect_session(&m, session);
    pam_wiremap_free(session);
    if (log) {
        char *segment = log_of_connection(log, offset, true);
        int length = 0;
        CHECK(authentication_line(segment, &length), "%s logs no authentication (LogLevel DEBUG?)", log);
        free(segment);
    }

    /* Confirmed: with the expected key, requireKnownHostKey connects. */
    request = credentials_request(&s);
    set_bool(request, "requireKnownHostKey", true);
    char pinned[128];
    snprintf(pinned, sizeof(pinned), "SHA256:%s", fingerprint);
    set_text(request, "expectedFingerprint", pinned);
    session = call_ok(&m, "connect", request);
    pam_wiremap_free(request);
    CHECK(session && text_is(session, "fingerprint", fingerprint), "%s", fingerprint);
    if (session)
        disconnect_session(&m, session);
    pam_wiremap_free(session);

    free(fingerprint);
    free(s.key);
    m.destroy(m.self);
    pam_terminal_hub_free(hub);
}

/* A disconnected session gives its place back at once (board #514): 16
 * sessions, a disconnect of each, then 17 connects right away: 16 open and
 * the 17th is refused, in each of 10 waves, while the closing sessions are still
 * saying goodbye. Threads stay bounded by SSH_MAX_THREADS. */
static void test_session_slots(void)
{
    const char *port = getenv("PAM_SSH_TEST_PORT");
    const char *key_path = getenv("PAM_SSH_TEST_KEY");
    if (!port || !key_path) {
        fprintf(stderr, "a_disconnected_session_frees_its_place_at_once: skipped (no server)\n");
        return;
    }
    server s = {getenv("PAM_SSH_TEST_HOST") ? getenv("PAM_SSH_TEST_HOST") : "127.0.0.1",
                getenv("PAM_SSH_TEST_USER") ? getenv("PAM_SSH_TEST_USER") : "pam", NULL, atoll(port),
                read_file(key_path, NULL)};
    CHECK(s.key != NULL, "%s", key_path);
    if (!s.key)
        return;
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module m = pam_ssh_module_new(hub);
    char *ids[SSH_MAX_SESSIONS + 1] = {0};
    int refusals = 0;
    for (int wave = 0; wave < 10; wave++) {
        pam_reply_receiver *receivers[SSH_MAX_SESSIONS + 1];
        pam_wiremap *request = credentials_request(&s);
        for (int i = 0; i <= SSH_MAX_SESSIONS; i++)
            receivers[i] = send_call(&m, "connect", request);
        pam_wiremap_free(request);
        int opened = 0, refused = 0;
        for (int i = 0; i <= SSH_MAX_SESSIONS; i++) {
            answer a = wait_for(receivers[i], 30000);
            pam_reply_receiver_free(receivers[i]);
            if (a.answered && a.status == PAM_MODULE_SUCCESS) {
                const char *error = NULL;
                pam_wiremap *result = pam_wiremap_decode(a.payload, a.length, &error);
                ids[opened++] = result ? text_of(result, "id") : NULL;
                pam_wiremap_free(result);
            } else if (a.answered && a.length == strlen("ssh: session limit reached") &&
                       memcmp(a.payload, "ssh: session limit reached", a.length) == 0) {
                refused++;
            } else {
                CHECK(false, "wave %d: %.*s", wave, a.answered ? (int)a.length : 9,
                      a.answered ? (char *)a.payload : "no answer");
            }
            free(a.payload);
        }
        CHECK(opened == SSH_MAX_SESSIONS && refused == 1, "wave %d: %d opened, %d refused", wave, opened,
              refused);
        refusals += refused;
        CHECK(stats_of(&m).threads <= SSH_MAX_THREADS, "wave %d: %zu threads", wave,
              (size_t)stats_of(&m).threads);
        for (int i = 0; i < opened; i++) {
            if (ids[i]) {
                pam_wiremap *map = session_map(ids[i]);
                pam_wiremap_free(call_ok(&m, "disconnect", map));
                pam_wiremap_free(map);
            }
            free(ids[i]);
            ids[i] = NULL;
        }
        CHECK(stats_of(&m).active == 0, "wave %d: %zu active after the disconnects", wave,
              (size_t)stats_of(&m).active);
    }
    CHECK(refusals == 10, "%d refusals in 10 waves", refusals);
    CHECK(threads_stop(&m), "session threads end after the goodbyes");
    free(s.key);
    m.destroy(m.self);
    pam_terminal_hub_free(hub);
}

/* Every key of the manifest authenticates (or fails as written). */
static void keys_against_server(pam_module *m, const server *s)
{
    const char *dir = getenv("PAM_SSH_TEST_KEYS");
    if (!dir)
        return;
    char path[4096];
    snprintf(path, sizeof(path), "%s/keys.txt", dir);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL, "%s", path);
    if (!f)
        return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char file[256], pass[256], expect[512];
        line[strcspn(line, "\n")] = 0;
        if (!line[0] || line[0] == '#')
            continue;
        if (sscanf(line, "%255s %255s %511[^\n]", file, pass, expect) != 3)
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, file);
        char *key = read_file(path, NULL);
        CHECK(key != NULL, "%s", path);
        if (!key)
            continue;
        pam_wiremap *request = connect_request(s);
        set_text(request, "privateKey", key);
        if (strcmp(pass, "-") != 0)
            set_text(request, "passphrase", pass);
        if (strcmp(expect, "ok") == 0) {
            pam_wiremap *result = call_ok(m, "connect", request);
            CHECK(result != NULL, "key %s", file);
            char *id = text_of(result, "id");
            if (id) {
                pam_wiremap *map = session_map(id);
                pam_wiremap *done = call_ok(m, "disconnect", map);
                pam_wiremap_free(done);
                pam_wiremap_free(map);
            }
            free(id);
            pam_wiremap_free(result);
        } else {
            char *message = call_failure(m, "connect", request);
            CHECK(strcmp(message, expect) == 0, "key %s: %s", file, message);
            free(message);
        }
        free(key);
        pam_wiremap_free(request);
    }
    fclose(f);
}

static void test_end_to_end(void)
{
    const char *port = getenv("PAM_SSH_TEST_PORT");
    const char *password = getenv("PAM_SSH_TEST_PASSWORD");
    const char *key_path = getenv("PAM_SSH_TEST_KEY");
    if (!port || !password || !key_path) {
        fprintf(stderr, "end_to_end_against_openssh: skipped (no server)\n");
        return;
    }
    server s = {getenv("PAM_SSH_TEST_HOST") ? getenv("PAM_SSH_TEST_HOST") : "127.0.0.1",
                getenv("PAM_SSH_TEST_USER") ? getenv("PAM_SSH_TEST_USER") : "pam", password,
                atoll(port), read_file(key_path, NULL)};
    CHECK(s.key != NULL);
    if (!s.key)
        return;
    pam_terminal_hub *hub = pam_terminal_hub_new();
    pam_module m = pam_ssh_module_new(hub);

    /* Authentication failures and the host key policy. */
    pam_wiremap *request = connect_request(&s);
    set_text(request, "password", "wrong-password");
    char *message = call_failure(&m, "connect", request);
    CHECK(strncmp(message, "auth-failed", 11) == 0, "%s", message);
    CHECK(!strstr(message, "wrong-password"));
    free(message);
    pam_wiremap_free(request);

    request = connect_request(&s);
    set_text(request, "password", s.password);
    pam_wiremap *first = call_ok(&m, "connect", request);
    pam_wiremap_free(request);
    CHECK(first != NULL);
    char *fingerprint = text_of(first, "fingerprint");
    CHECK(fingerprint && strlen(fingerprint) == 43, "SHA-256 in unpadded base64");
    char *algorithm = text_of(first, "algorithm");
    CHECK(algorithm && algorithm[0]);
    fprintf(stderr, "  host key %s %s\n", algorithm ? algorithm : "?", fingerprint ? fingerprint : "?");

    request = connect_request(&s);
    set_text(request, "password", s.password);
    set_text(request, "expectedFingerprint", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    message = call_failure(&m, "connect", request);
    char expected[128];
    snprintf(expected, sizeof(expected), "host-key-mismatch:%s", fingerprint ? fingerprint : "");
    CHECK(strcmp(message, expected) == 0, "%s", message);
    free(message);
    pam_wiremap_free(request);

    char pinned[128];
    snprintf(pinned, sizeof(pinned), "SHA256:%s", fingerprint ? fingerprint : "");
    request = connect_request(&s);
    set_text(request, "privateKey", s.key);
    set_text(request, "expectedFingerprint", pinned);
    pam_wiremap *keyed = call_ok(&m, "connect", request);
    pam_wiremap_free(request);
    CHECK(keyed != NULL);
    if (!keyed || !first) {
        pam_wiremap_free(first);
        free(fingerprint);
        free(algorithm);
        free(s.key);
        m.destroy(m.self);
        pam_terminal_hub_free(hub);
        return;
    }
    char *id = text_of(keyed, "id");
    pump p = {{0}, NULL};
    snprintf(p.id, sizeof(p.id), "%s", id);
    char *first_id = text_of(first, "id");
    pam_wiremap *map = session_map(first_id);
    pam_wiremap_free(call_ok(&m, "disconnect", map));
    pam_wiremap_free(map);
    free(first_id);

    keys_against_server(&m, &s);

    /* exec */
    map = session_map(id);
    set_text(map, "command", "echo hi; echo err >&2; exit 3");
    pam_wiremap *result = call_ok(&m, "exec", map);
    pam_wiremap_free(map);
    size_t length;
    const uint8_t *bytes;
    CHECK(int_of(result, "exitCode") == 3);
    bytes = bytes_of(result, "stdout", &length);
    CHECK(length == 3 && memcmp(bytes, "hi\n", 3) == 0);
    bytes = bytes_of(result, "stderr", &length);
    CHECK(length == 4 && memcmp(bytes, "err\n", 4) == 0);
    CHECK(bool_of(result, "truncated") == 0);
    pam_wiremap_free(result);
    map = session_map(id);
    set_text(map, "command", "head -c 100000 /dev/zero");
    set_int(map, "maxBytes", 10);
    result = call_ok(&m, "exec", map);
    pam_wiremap_free(map);
    bytes_of(result, "stdout", &length);
    CHECK(length == 10);
    CHECK(bool_of(result, "truncated") == 1);
    pam_wiremap_free(result);
    map = session_map(id);
    set_text(map, "command", "sleep 5");
    set_int(map, "timeoutMs", 300);
    message = call_failure(&m, "exec", map);
    CHECK(strcmp(message, "exec-timeout") == 0, "%s", message);
    free(message);
    pam_wiremap_free(map);

    /* SFTP */
    map = session_map(id);
    set_text(map, "path", "~");
    result = call_ok(&m, "sftpRealpath", map);
    pam_wiremap_free(map);
    char *home = text_of(result, "path");
    pam_wiremap_free(result);
    CHECK(home && home[0] == '/', "%s", home);
    char base[4200], path[4300], other[4300];
    snprintf(base, sizeof(base), "%s/pam-ssh-test", home ? home : "/tmp");
    map = session_map(id);
    set_text(map, "path", base);
    pam_wiremap_insert_boolean(map, "recursive", true);
    pam_reply_receiver *receiver = send_call(&m, "sftpRemove", map);
    answer ignored = wait_for(receiver, 30000);
    free(ignored.payload);
    pam_reply_receiver_free(receiver);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "path", base);
    result = call_ok(&m, "sftpMkdir", map);
    CHECK(result != NULL);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    uint8_t *content = malloc(100000);
    for (int i = 0; i < 100000; i++)
        content[i] = (uint8_t)i;
    snprintf(path, sizeof(path), "%s/hello.txt", base);
    map = session_map(id);
    set_text(map, "path", path);
    pam_wiremap_insert_bytes(map, "bytes", content, 100000);
    set_int(map, "mode", 0640);
    result = call_ok(&m, "sftpWrite", map);
    CHECK(int_of(result, "bytes") == 100000);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "path", path);
    result = call_ok(&m, "sftpRead", map);
    bytes = bytes_of(result, "bytes", &length);
    CHECK(length == 100000 && memcmp(bytes, content, 100000) == 0);
    CHECK(bool_of(result, "truncated") == 0);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "path", path);
    set_int(map, "maxBytes", 1000);
    result = call_ok(&m, "sftpRead", map);
    bytes = bytes_of(result, "bytes", &length);
    CHECK(length == 1000 && memcmp(bytes, content, 1000) == 0);
    CHECK(bool_of(result, "truncated") == 1);
    CHECK(int_of(result, "size") == 100000);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    snprintf(other, sizeof(other), "%s/renamed.txt", base);
    map = session_map(id);
    set_text(map, "from", path);
    set_text(map, "to", other);
    result = call_ok(&m, "sftpRename", map);
    CHECK(result != NULL);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "path", other);
    result = call_ok(&m, "sftpStat", map);
    CHECK(text_is(result, "kind", "file"));
    CHECK(text_is(result, "permissions", "0640"));
    CHECK(int_of(result, "size") == 100000);
    CHECK(text_is(result, "name", "renamed.txt"));
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    snprintf(path, sizeof(path), "%s/sub", base);
    map = session_map(id);
    set_text(map, "path", path);
    result = call_ok(&m, "sftpMkdir", map);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "path", base);
    result = call_ok(&m, "sftpList", map);
    char *entries = text_of(result, "entries");
    CHECK(int_of(result, "count") == 2);
    CHECK(entries && strstr(entries, "\"kind\":\"file\"") && strstr(entries, "\"name\":\"renamed.txt\"") &&
              strstr(entries, "\"kind\":\"dir\"") && strstr(entries, "\"name\":\"sub\"") &&
              strstr(entries, "\"owner\":\""),
          "%s", entries);
    CHECK(bool_of(result, "truncated") == 0);
    free(entries);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    snprintf(path, sizeof(path), "%s/missing", base);
    map = session_map(id);
    set_text(map, "path", path);
    message = call_failure(&m, "sftpStat", map);
    CHECK(strncmp(message, "sftp: no-such-file", 18) == 0, "%s", message);
    free(message);
    pam_wiremap_free(map);

    /* Upload and download with progress. */
    char local[256], upload[300], download[300], partial[320];
    snprintf(local, sizeof(local), "%s/pam-ssh-%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp",
             (int)getpid());
    mkdir(local, 0700);
    snprintf(upload, sizeof(upload), "%s/upload.bin", local);
    size_t big_length = 3 * 1024 * 1024;
    uint8_t *big = malloc(big_length);
    for (uint32_t i = 0; i < big_length; i++)
        big[i] = (uint8_t)((i * 2654435761u) >> 13);
    FILE *f = fopen(upload, "wb");
    fwrite(big, 1, big_length, f);
    fclose(f);
    snprintf(path, sizeof(path), "%s/sub/big.bin", base);
    map = session_map(id);
    set_text(map, "localPath", upload);
    set_text(map, "remotePath", path);
    result = call_ok(&m, "sftpUpload", map);
    char *transfer = text_of(result, "transfer");
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    transfer_watch watch = {0, true, (int64_t)big_length};
    pam_wiremap *done = pump_until(&m, &p, transfer_ends, &watch);
    CHECK(int_of(done, "kind") == SSH_TRANSFER_DONE, "%s", done ? text_of(done, "message") : "none");
    CHECK(transfer && text_is(done, "transfer", transfer));
    CHECK(int_of(done, "bytes") == (int64_t)big_length);
    CHECK(watch.progress > 0 && watch.totals_ok);
    pam_wiremap_free(done);
    free(transfer);
    snprintf(download, sizeof(download), "%s/download.bin", local);
    map = session_map(id);
    set_text(map, "remotePath", path);
    set_text(map, "localPath", download);
    result = call_ok(&m, "sftpDownload", map);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    transfer_watch watch2 = {0, true, (int64_t)big_length};
    done = pump_until(&m, &p, transfer_ends, &watch2);
    CHECK(int_of(done, "kind") == SSH_TRANSFER_DONE);
    pam_wiremap_free(done);
    size_t downloaded_length = 0;
    char *downloaded = read_file(download, &downloaded_length);
    CHECK(downloaded && downloaded_length == big_length && memcmp(downloaded, big, big_length) == 0);
    free(downloaded);
    snprintf(partial, sizeof(partial), "%s.part", download);
    CHECK(access(partial, F_OK) != 0);
    snprintf(path, sizeof(path), "%s/nope.bin", base);
    char nope[300];
    snprintf(nope, sizeof(nope), "%s/nope.bin", local);
    map = session_map(id);
    set_text(map, "remotePath", path);
    set_text(map, "localPath", nope);
    result = call_ok(&m, "sftpDownload", map);
    transfer = text_of(result, "transfer");
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    done = pump_until(&m, &p, kind_is, (void *)(intptr_t)SSH_TRANSFER_FAILED);
    CHECK(transfer && text_is(done, "transfer", transfer));
    CHECK(text_is(done, "message", "sftp: no-such-file"));
    pam_wiremap_free(done);
    free(transfer);
    snprintf(partial, sizeof(partial), "%s.part", nope);
    CHECK(access(partial, F_OK) != 0);
    unlink(upload);
    unlink(download);
    rmdir(local);
    free(big);
    map = session_map(id);
    set_text(map, "path", base);
    pam_wiremap_insert_boolean(map, "recursive", true);
    result = call_ok(&m, "sftpRemove", map);
    CHECK(result != NULL);
    pam_wiremap_free(result);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "path", base);
    message = call_failure(&m, "sftpStat", map);
    CHECK(strncmp(message, "sftp: no-such-file", 18) == 0, "%s", message);
    free(message);
    pam_wiremap_free(map);

    /* Local forward to the server's own sshd. */
    map = session_map(id);
    set_text(map, "remoteHost", "127.0.0.1");
    set_int(map, "bindPort", 0);
    set_int(map, "remotePort", 22);
    set_text(map, "bindHost", "0.0.0.0");
    message = call_failure(&m, "forwardLocal", map);
    CHECK(strstr(message, "loopback"), "%s", message);
    free(message);
    pam_wiremap_free(map);
    map = session_map(id);
    set_text(map, "remoteHost", "127.0.0.1");
    set_int(map, "bindPort", 0);
    set_int(map, "remotePort", 22);
    result = call_ok(&m, "forwardLocal", map);
    pam_wiremap_free(map);
    char *forward_id = text_of(result, "forward");
    int64_t forward_port = int_of(result, "port");
    pam_wiremap_free(result);
    CHECK(forward_port > 0);
    pam_wiremap_free(pump_until(&m, &p, kind_is, (void *)(intptr_t)SSH_FORWARD_OPENED));
    {
        ssh_socket fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)forward_port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0);
#ifdef _WIN32
        DWORD tv = 10000;
#else
        struct timeval tv = {10, 0};
#endif
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const void *)&tv, sizeof(tv));
        char banner[8];
        size_t got = 0;
        while (got < 8) {
            ptrdiff_t n = recv(fd, banner + got, (int)(8 - got), 0);
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        CHECK(got == 8 && memcmp(banner, "SSH-2.0-", 8) == 0);
        ssh_socket_close(fd);
    }
    pam_wiremap_free(pump_until(&m, &p, connections_zero, NULL));
    map = map_of("forward", forward_id ? forward_id : "", NULL);
    pam_wiremap_free(call_ok(&m, "forwardStop", map));
    pam_wiremap_free(map);
    free(forward_id);
    {
        bool refused = false;
        int64_t deadline = now_ms() + 10000;
        while (!refused && now_ms() < deadline) {
            ssh_socket fd = socket(AF_INET, SOCK_STREAM, 0);
            struct sockaddr_in a = {0};
            a.sin_family = AF_INET;
            a.sin_port = htons((uint16_t)forward_port);
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            refused = connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0;
            ssh_socket_close(fd);
            if (!refused)
                sleep_ms(20);
        }
        CHECK(refused);
    }

    /* Shell through PHP's events, then through the hub. */
    map = session_map(id);
    set_int(map, "cols", 100);
    set_int(map, "rows", 30);
    result = call_ok(&m, "shellOpen", map);
    pam_wiremap_free(map);
    char *channel = text_of(result, "channel");
    pam_wiremap_free(result);
    CHECK(channel != NULL);
    map = map_of("channel", channel ? channel : "", NULL);
    pam_wiremap_insert_bytes(map, "bytes", (const uint8_t *)"echo pam-$((40+2))\n", 19);
    pam_wiremap_free(call_ok(&m, "shellWrite", map));
    pam_wiremap_free(map);
    output_watch *out = calloc(1, sizeof(*out));
    out->needle = "pam-42";
    done = pump_until(&m, &p, output_contains, out);
    CHECK(done != NULL, "shell output: %s", out->text);
    pam_wiremap_free(done);
    map = map_of("channel", channel ? channel : "", NULL);
    set_int(map, "cols", 120);
    set_int(map, "rows", 40);
    pam_wiremap_free(call_ok(&m, "shellResize", map));
    pam_wiremap_free(map);
    sleep_ms(200);
    map = map_of("channel", channel ? channel : "", NULL);
    pam_wiremap_insert_bytes(map, "bytes", (const uint8_t *)"stty size\n", 10);
    pam_wiremap_free(call_ok(&m, "shellWrite", map));
    pam_wiremap_free(map);
    memset(out, 0, sizeof(*out));
    out->needle = "40 120";
    done = pump_until(&m, &p, output_contains, out);
    CHECK(done != NULL, "stty: %s", out->text);
    pam_wiremap_free(done);
    free(out);
    for (pam_wiremap *e; (e = pump_next(&m, &p, 300));)
        pam_wiremap_free(e);
    native_sink *sink = calloc(1, sizeof(*sink));
    pthread_mutex_init(&sink->lock, NULL);
    pam_terminal_subscription *subscription = NULL;
    CHECK(pam_terminal_hub_subscribe(hub, channel, native_output, sink, &subscription) ==
          PAM_TERMINAL_SUBSCRIBED);
    size_t backlog_length = 0;
    if (subscription)
        pam_terminal_subscription_backlog(subscription, &backlog_length);
    CHECK(backlog_length > 0);
    CHECK(pam_terminal_hub_write(hub, channel, (const uint8_t *)"echo native-$((6*7))\n", 21));
    CHECK(native_contains(sink, "native-42"));
    pam_wiremap *nothing = pump_next(&m, &p, 500);
    CHECK(nothing == NULL, "PHP gets nothing while subscribed");
    pam_wiremap_free(nothing);
    if (subscription)
        pam_terminal_subscription_free(subscription);
    map = map_of("channel", channel ? channel : "", NULL);
    pam_wiremap_free(call_ok(&m, "shellClose", map));
    pam_wiremap_free(map);
    done = pump_until(&m, &p, kind_is, (void *)(intptr_t)SSH_SHELL_EXIT);
    CHECK(channel && text_is(done, "channel", channel));
    pam_wiremap_free(done);
    {
        bool gone = false;
        int64_t deadline = now_ms() + 10000;
        while (!gone && now_ms() < deadline) {
            gone = !pam_terminal_hub_contains(hub, channel);
            if (!gone)
                sleep_ms(20);
        }
        CHECK(gone);
    }
    pthread_mutex_destroy(&sink->lock);
    free(sink);
    free(channel);

    /* A request larger than the bridge allows is refused before the network. */
    map = session_map(id);
    set_text(map, "path", "/tmp/x");
    set_int(map, "maxBytes", SSH_MAX_BYTES_VALUE + 1);
    message = call_failure(&m, "sftpRead", map);
    CHECK(strstr(message, "maxBytes"), "%s", message);
    free(message);
    pam_wiremap_free(map);

    /* Disconnect: the parked next hears the end, then the threads stop. */
    nothing = pump_next(&m, &p, 100);
    CHECK(nothing == NULL);
    pam_wiremap_free(nothing);
    map = session_map(id);
    pam_wiremap_free(call_ok(&m, "disconnect", map));
    pam_wiremap_free(map);
    done = pump_until(&m, &p, kind_is, (void *)(intptr_t)SSH_SESSION_CLOSED);
    CHECK(done != NULL);
    pam_wiremap_free(done);
    CHECK(threads_stop(&m));
    pam_ssh_stats st = stats_of(&m);
    CHECK(st.sessions == 0 && st.shells == 0 && st.forwards == 0 && st.transfers == 0,
          "%zu %zu %zu %zu", st.sessions, st.shells, st.forwards, st.transfers);
    if (p.pending)
        pam_reply_receiver_free(p.pending);
    free(id);
    free(home);
    free(content);
    free(fingerprint);
    free(algorithm);
    pam_wiremap_free(first);
    pam_wiremap_free(keyed);
    free(s.key);
    m.destroy(m.self);
    pam_terminal_hub_free(hub);
}

/* The platform layer (ssh_platform.c): what the Windows build swaps out. */
static void test_platform(void)
{
#ifdef _WIN32
    CHECK(ssh_path_absolute("C:\\x") && ssh_path_absolute("c:/x") && ssh_path_absolute("\\\\srv\\share"));
    CHECK(!ssh_path_absolute("/x") && !ssh_path_absolute("C:x") && !ssh_path_absolute("x"));
    CHECK(ssh_path_separator('\\') && ssh_path_separator('/'));
#else
    CHECK(ssh_path_absolute("/x") && !ssh_path_absolute("x") && !ssh_path_absolute("C:\\x"));
    CHECK(ssh_path_separator('/') && !ssh_path_separator('\\'));
#endif
    /* the wake channel: a signal makes it readable, draining empties it */
    ssh_socket wake[2];
    CHECK(ssh_wake_open(wake));
    struct pollfd p = {wake[0], POLLIN, 0};
    CHECK(ssh_poll(&p, 1, 0) == 0);
    for (int i = 0; i < 3; i++)
        ssh_wake_signal(wake[1]);
    p.revents = 0;
    CHECK(ssh_poll(&p, 1, 2000) == 1 && (p.revents & POLLIN));
    ssh_wake_drain(wake[0]);
    p.revents = 0;
    CHECK(ssh_poll(&p, 1, 50) == 0);
    ssh_wake_close(wake);
    /* a connect to a closed port is refused, through the non-blocking path */
    uint16_t port;
    ssh_socket_close(listener(&port));
    ssh_socket sock = ssh_socket_open(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(sock != SSH_NO_SOCKET);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int error = 0;
    if (connect(sock, (struct sockaddr *)&a, sizeof(a)) != 0) {
        error = ssh_net_error();
        while (error == EINPROGRESS || error == EAGAIN || error == EINTR)
            if (ssh_connect_wait(sock, 5000, &error) < 0)
                break;
    }
    CHECK(error == ECONNREFUSED, "%d", error);
    ssh_socket_close(sock);
    /* local files: create, write, sync, replace, read back, errors */
    char dir[512], part[600], final[600];
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP");
#ifdef _WIN32
    snprintf(dir, sizeof(dir), "%s\\pam-ssh-platform-%d", tmp ? tmp : ".", (int)getpid());
    snprintf(part, sizeof(part), "%s\\f\xc3\xa9.part", dir);
    snprintf(final, sizeof(final), "%s\\f\xc3\xa9", dir);
#else
    snprintf(dir, sizeof(dir), "%s/pam-ssh-platform-%d", tmp ? tmp : "/tmp", (int)getpid());
    snprintf(part, sizeof(part), "%s/f\xc3\xa9.part", dir);
    snprintf(final, sizeof(final), "%s/f\xc3\xa9", dir);
#endif
    mkdir(dir, 0700);
    uint64_t size = 0;
    error = 0;
    CHECK(ssh_file_open_read(final, &size, &error) == SSH_NO_FILE && error == ENOENT, "%d", error);
    for (int round = 0; round < 2; round++) { /* the second replaces an existing file */
        error = 0;
        ssh_file f = ssh_file_create(part, &error);
        CHECK(f != SSH_NO_FILE, "%d", error);
        const char *text = round ? "second" : "first!!";
        CHECK(ssh_file_write(f, text, strlen(text), &error) == (ptrdiff_t)strlen(text));
        CHECK(ssh_file_sync(f, &error) == 0 && ssh_file_close(f, &error) == 0);
        CHECK(ssh_file_replace(part, final, &error) == 0, "%d", error);
    }
    ssh_file f = ssh_file_open_read(final, &size, &error);
    CHECK(f != SSH_NO_FILE && size == 6);
    char back[16] = {0};
    CHECK(ssh_file_read(f, back, sizeof(back), &error) == 6 && memcmp(back, "second", 6) == 0);
    CHECK(ssh_file_read(f, back, sizeof(back), &error) == 0);
    ssh_file_close(f, &error);
    error = 0;
    CHECK(ssh_file_create(dir, &error) == SSH_NO_FILE && error != 0); /* a directory */
    ssh_file_remove(final);
    CHECK(ssh_file_open_read(final, &size, &error) == SSH_NO_FILE && error == ENOENT);
    rmdir(dir);
}

/* Every session runs on a thread of its own, and libssh2's mbedTLS backend
 * draws every random number (key exchange keys, kexinit cookies, padding)
 * from one CTR_DRBG. Mbed TLS locks it only with MBEDTLS_THREADING_C: without
 * it two sessions could read the same bytes, or corrupt the generator. */
int _libssh2_mbedtls_random(unsigned char *buf, size_t len);
#define RANDOM_THREADS 4
#define RANDOM_DRAWS 20000
static unsigned char random_draws[RANDOM_THREADS * RANDOM_DRAWS][32];
static atomic_int random_go;

static void *draw_random(void *argument)
{
    unsigned char(*out)[32] = argument;
    while (!atomic_load(&random_go)) {
    }
    for (int i = 0; i < RANDOM_DRAWS; i++) {
        if (_libssh2_mbedtls_random(out[i], 32) != 0)
            memset(out[i], 0, 32); /* a failed draw counts as repeated */
    }
    return NULL;
}

static int compare_draws(const void *a, const void *b) { return memcmp(a, b, 32); }

static void test_random_threads(void)
{
    /* asked of the library linked in, not of this file's flags: a stale
     * object from an incremental build would pass an #if */
    CHECK(mbedtls_version_check_feature("MBEDTLS_THREADING_C") == 0,
          "Mbed TLS is built without MBEDTLS_THREADING_C");
    CHECK(libssh2_init(0) == 0, "libssh2_init");
    pthread_t threads[RANDOM_THREADS];
    for (int i = 0; i < RANDOM_THREADS; i++)
        CHECK(pthread_create(&threads[i], NULL, draw_random, random_draws[i * RANDOM_DRAWS]) == 0, "thread %d", i);
    atomic_store(&random_go, 1);
    for (int i = 0; i < RANDOM_THREADS; i++)
        pthread_join(threads[i], NULL);
    qsort(random_draws, RANDOM_THREADS * RANDOM_DRAWS, 32, compare_draws);
    size_t repeated = 0;
    for (size_t i = 1; i < RANDOM_THREADS * RANDOM_DRAWS; i++)
        repeated += memcmp(random_draws[i - 1], random_draws[i], 32) == 0;
    CHECK(repeated == 0, "%zu of %d random draws repeated across %d session threads", repeated,
          RANDOM_THREADS * RANDOM_DRAWS, RANDOM_THREADS);
    libssh2_exit();
}

/* The same with what the shared DRBG feeds, through raw libssh2: ECDSA
 * signatures from libssh2's own signing function, one key and one session per
 * thread, the threads released together before every signature (a tight loop
 * alone rarely lines them up). A repeated r is a repeated nonce. The module
 * itself signs with its own locked generator and deterministic ECDSA
 * (ssh_keys.c); what it shares with libssh2 is the key exchange's randomness,
 * which the test above covers. This one fails sooner without the lock. */
int _libssh2_mbedtls_ecdsa_sign(LIBSSH2_SESSION *session, mbedtls_ecdsa_context *ctx,
                                const unsigned char *hash, size_t hash_len, unsigned char **sign,
                                size_t *sign_len);
#define ECDSA_THREADS 2
#define ECDSA_SIGNS 3000
static unsigned char ecdsa_r[ECDSA_THREADS * ECDSA_SIGNS][32];
static atomic_int ecdsa_arrived, ecdsa_round;

/* A spinning barrier (pthread_barrier_t is missing on macOS), tighter than a
 * sleeping one */
static void ecdsa_barrier(void)
{
    int round = atomic_load(&ecdsa_round);
    if (atomic_fetch_add(&ecdsa_arrived, 1) == ECDSA_THREADS - 1) {
        atomic_store(&ecdsa_arrived, 0);
        atomic_fetch_add(&ecdsa_round, 1);
        return;
    }
    while (atomic_load(&ecdsa_round) == round) {
    }
}

struct ecdsa_signer {
    unsigned char (*r)[32];
    int failed; /* sessions, keys or signatures that could not be made */
};

static int libssh2_rng(void *unused, unsigned char *out, size_t len)
{
    (void)unused;
    return _libssh2_mbedtls_random(out, len);
}

static void *sign_ecdsa(void *argument)
{
    struct ecdsa_signer *signer = argument;
    LIBSSH2_SESSION *session = libssh2_session_init();
    mbedtls_ecdsa_context key;
    mbedtls_ecdsa_init(&key);
    if (!session || mbedtls_ecdsa_genkey(&key, MBEDTLS_ECP_DP_SECP256R1, libssh2_rng, NULL) != 0)
        signer->failed++;
    unsigned char hash[32];
    memset(hash, 0x5a, sizeof hash);
    for (int i = 0; i < ECDSA_SIGNS; i++) {
        unsigned char *sign = NULL;
        size_t sign_len = 0;
        memset(signer->r[i], 0, 32);
        ecdsa_barrier(); /* every thread reaches it every round, even after a failure */
        if (signer->failed || _libssh2_mbedtls_ecdsa_sign(session, &key, hash, sizeof hash, &sign, &sign_len) != 0) {
            signer->failed++;
            continue;
        }
        /* string mpint r, mpint s: a 4-byte length, then r with an optional
         * leading zero byte */
        size_t r_len = sign_len >= 4
            ? ((size_t)sign[0] << 24 | (size_t)sign[1] << 16 | (size_t)sign[2] << 8 | sign[3])
            : 0;
        const unsigned char *r = sign + 4;
        while (r_len > 32 && *r == 0) {
            r++;
            r_len--;
        }
        if (r_len == 0 || r_len > 32 || 4 + r_len > sign_len)
            signer->failed++;
        else
            memcpy(signer->r[i] + 32 - r_len, r, r_len);
        libssh2_free(session, sign);
    }
    mbedtls_ecdsa_free(&key);
    if (session)
        libssh2_session_free(session);
    return NULL;
}

static void test_ecdsa_threads(void)
{
    CHECK(libssh2_init(0) == 0, "libssh2_init");
    pthread_t threads[ECDSA_THREADS];
    struct ecdsa_signer signers[ECDSA_THREADS];
    for (int i = 0; i < ECDSA_THREADS; i++) {
        signers[i] = (struct ecdsa_signer){.r = &ecdsa_r[i * ECDSA_SIGNS], .failed = 0};
        CHECK(pthread_create(&threads[i], NULL, sign_ecdsa, &signers[i]) == 0, "thread %d", i);
    }
    for (int i = 0; i < ECDSA_THREADS; i++) {
        pthread_join(threads[i], NULL);
        CHECK(signers[i].failed == 0, "thread %d: %d failures", i, signers[i].failed);
    }
    qsort(ecdsa_r, ECDSA_THREADS * ECDSA_SIGNS, 32, compare_draws);
    size_t repeated = 0;
    for (size_t i = 1; i < ECDSA_THREADS * ECDSA_SIGNS; i++)
        repeated += memcmp(ecdsa_r[i - 1], ecdsa_r[i], 32) == 0;
    CHECK(repeated == 0, "%zu of %d ECDSA signatures repeated r (the nonce) across %d session threads",
          repeated, ECDSA_THREADS * ECDSA_SIGNS, ECDSA_THREADS);
    libssh2_exit();
}

int main(int argc, char **argv)
{
    ssh_net_start(); /* the raw sockets of the tests themselves (Windows) */
    struct {
        const char *name;
        void (*run)(void);
    } tests[] = {
        {"options_are_validated_without_echoing_values", test_options},
        {"fingerprints_accept_the_ssh_keygen_forms", test_fingerprints},
        {"require_known_host_key_takes_only_a_boolean", test_require_known_host_key_option},
        {"a_parked_next_receives_the_next_event_and_a_second_one_fails", test_events_parked},
        {"progress_and_connection_counts_replace_their_queued_value", test_events_replace},
        {"overflow_is_a_visible_terminal_failure", test_events_overflow},
        {"shell_output_is_coalesced_and_waits_for_room", test_events_coalesce},
        {"stop_fails_the_waiter_and_releases_blocked_producers", test_events_stop},
        {"output_is_capped_across_both_streams", test_output_cap},
        {"binds_only_to_loopback_unless_allowed", test_bind_address},
        {"permits_bound_their_counter", test_permits},
        {"sftp_helpers", test_sftp_helpers},
        {"key_errors", test_keys_errors},
        {"random_bytes_stay_distinct_across_session_threads", test_random_threads},
        {"ecdsa_nonces_stay_distinct_across_session_threads", test_ecdsa_threads},
        {"pbkdf2_iterations_above_the_cap_are_refused_before_deriving", test_pbkdf2_iteration_cap},
        {"platform_layer", test_platform},
        {"calls_without_a_session_fail_and_nothing_starts", test_without_session},
        {"a_refused_connection_fails_and_the_runtime_stops_again", test_refused},
        {"a_server_that_never_answers_times_out", test_never_answers},
        {"require_known_host_key_stops_before_authentication", test_require_known_host_key},
        {"a_disconnected_session_frees_its_place_at_once", test_session_slots},
        {"end_to_end_against_openssh", test_end_to_end},
    };
    int passed = 0, total = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (argc > 1 && !strstr(tests[i].name, argv[1]))
            continue;
        int before = failures;
        tests[i].run();
        total++;
        if (failures == before)
            passed++;
        fprintf(stderr, "%s %s\n", failures == before ? "ok  " : "FAIL", tests[i].name);
    }
    fprintf(stderr, "%d/%d tests passed (%d checks, %d failed)\n", passed, total, checks, failures);
    ssh_net_stop();
    return failures ? 1 : 0;
}

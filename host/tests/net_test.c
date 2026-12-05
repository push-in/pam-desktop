#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
/* Ports of the Rust host tests that need the network: http_client.rs,
 * modules/updates.rs, modules/websocket.rs and the loopback check/download
 * of updater.rs. Everything stays on 127.0.0.1. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdatomic.h>
#include <sys/stat.h>

#include "ed25519.h"
#include "manifest.h"
#include "pam_http.h"
#include "server.h"
#include "test.h"
#include "updater.h"
#include "updates_module.h"
#include "util.h"
#include "websocket_module.h"

static char *read_text(pam_http_response *response) {
    pam_buf text = {0};
    uint8_t buffer[4096];
    char *error = NULL;
    long count;
    while ((count = pam_http_body_read(response->body, buffer, sizeof buffer, &error)) > 0)
        pam_buf_append(&text, buffer, (size_t)count);
    free(error);
    return pam_buf_take_string(&text);
}

/* ---- http_client.rs ----------------------------------------------------------------------- */

static served hello_serve(const received *request, void *context) {
    (void)context;
    if (!strcmp(request->path, "/hello"))
        return (served){200, "Content-Type: text/plain; charset=utf-8\r\nX-Request-ID: r-1\r\nSet-Cookie: a=1\r\nSet-Cookie: b=2\r\n",
                        (const uint8_t *)"olá", strlen("olá")};
    if (!strcmp(request->path, "/old")) return (served){302, "Location: /new\r\n", NULL, 0};
    if (!strcmp(request->path, "/new")) return (served){200, NULL, (const uint8_t *)"arrived", 7};
    return (served){404, NULL, (const uint8_t *)"missing", 7};
}

static atomic_bool never;

static void responses_carry_status_lower_case_headers_and_the_body(void) {
    pam_http_client *client = pam_http_client_new();
    CHECK(client != NULL);
    test_server *server = test_server_start(hello_serve, NULL);
    char *url = test_server_url(server, "/hello");
    pam_http_request request = pam_http_get(url);
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) == 0);
    CHECK(response.status == 200);
    CHECK_STR(pam_http_response_header(&response, "content-type"), "text/plain; charset=utf-8");
    CHECK_STR(pam_http_response_header(&response, "x-request-id"), "r-1");
    int cookies = 0;
    for (size_t index = 0; index < response.header_count; index++) {
        if (!strcmp(response.headers[index].name, "set-cookie"))
            CHECK_STR(response.headers[index].value, cookies++ ? "b=2" : "a=1");
    }
    CHECK(cookies == 2);
    char *text = read_text(&response);
    CHECK_STR(text, "olá");
    free(text);
    pam_http_response_free(&response);
    free(url);
    url = test_server_url(server, "/nope");
    request = pam_http_get(url);
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) == 0);
    CHECK(response.status == 404);
    text = read_text(&response);
    CHECK_STR(text, "missing");
    free(text);
    pam_http_response_free(&response);
    free(url);
    char value[128];
    CHECK_STR(server->requests[0].method, "GET");
    CHECK(!received_header(&server->requests[0], "accept", value, sizeof value));
    CHECK(!received_header(&server->requests[0], "accept-encoding", value, sizeof value));
    CHECK(received_header(&server->requests[0], "user-agent", value, sizeof value) && pam_starts_with(value, "pam-desktop/"));
    test_server_stop(server);
    client->destroy(client);
}

static void redirects_are_returned_unless_asked_to_follow(void) {
    pam_http_client *client = pam_http_client_new();
    test_server *server = test_server_start(hello_serve, NULL);
    char *url = test_server_url(server, "/old");
    pam_http_request request = pam_http_get(url);
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) == 0);
    CHECK(response.status == 302);
    CHECK_STR(pam_http_response_header(&response, "location"), "/new");
    pam_http_response_free(&response);
    request.follow_redirects = true;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) == 0);
    CHECK(response.status == 200);
    char *text = read_text(&response);
    CHECK_STR(text, "arrived");
    free(text);
    pam_http_response_free(&response);
    free(url);
    test_server_stop(server);
    client->destroy(client);
}

static served status_serve(const received *request, void *context) {
    (void)request;
    const char *text = context;
    return (served){!strcmp(text, "created") ? 201 : 200, NULL, (const uint8_t *)text, strlen(text)};
}

static void bodies_are_sent_with_a_fixed_length_and_the_given_headers(void) {
    pam_http_client *client = pam_http_client_new();
    test_server *server = test_server_start(status_serve, "created");
    char *url = test_server_url(server, "/users");
    pam_http_header headers[] = {{"Content-Type", "application/json"}, {"Authorization", "Bearer secret"},
                                 {"Content-Length", "999"}};
    pam_http_request request = pam_http_get(url);
    request.method = "POST";
    request.headers = headers;
    request.header_count = 3;
    request.body_kind = PAM_HTTP_BODY_BYTES;
    request.bytes = "{\"name\":\"Ana\"}";
    request.length = 14;
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) == 0);
    CHECK(response.status == 201);
    char *text = read_text(&response);
    CHECK_STR(text, "created");
    free(text);
    pam_http_response_free(&response);
    free(url);
    url = test_server_url(server, "/users/1");
    pam_http_request removal = pam_http_get(url);
    removal.method = "DELETE";
    removal.body_kind = PAM_HTTP_BODY_BYTES;
    removal.bytes = "reason";
    removal.length = 6;
    CHECK(client->send(client, &removal, NULL, NULL, &never, &response, &error) == 0);
    pam_http_response_free(&response);
    free(url);
    char value[128];
    received *first = &server->requests[0], *second = &server->requests[1];
    CHECK_STR(first->method, "POST");
    CHECK_STR(first->path, "/users");
    CHECK(first->body.length == 14 && !memcmp(first->body.data, "{\"name\":\"Ana\"}", 14));
    CHECK(received_header(first, "content-length", value, sizeof value) && !strcmp(value, "14"));
    CHECK(received_header(first, "content-type", value, sizeof value) && !strcmp(value, "application/json"));
    CHECK(received_header(first, "authorization", value, sizeof value) && !strcmp(value, "Bearer secret"));
    CHECK(!received_header(first, "transfer-encoding", value, sizeof value));
    CHECK(!received_header(first, "expect", value, sizeof value));
    CHECK_STR(second->method, "DELETE");
    CHECK(second->body.length == 6 && !memcmp(second->body.data, "reason", 6));
    test_server_stop(server);
    client->destroy(client);
}

typedef struct reports {
    uint64_t sent[4096], total[4096];
    size_t count;
} reports;

static void record_progress(void *context, uint64_t sent, uint64_t total) {
    reports *r = context;
    if (r->count < 4096) r->sent[r->count] = sent, r->total[r->count++] = total;
}

typedef struct cursor {
    const uint8_t *data;
    size_t length, at;
} cursor;

static long cursor_read(void *context, void *buffer, size_t capacity, char **error) {
    (void)error;
    cursor *c = context;
    size_t count = c->length - c->at < capacity ? c->length - c->at : capacity;
    memcpy(buffer, c->data + c->at, count);
    c->at += count;
    return (long)count;
}

static void files_and_streams_upload_with_progress(void) {
    pam_http_client *client = pam_http_client_new();
    test_server *server = test_server_start(status_serve, "stored");
    uint8_t *contents = pam_xmalloc(300000);
    for (size_t index = 0; index < 300000; index++) contents[index] = (uint8_t)(index % 251);
    char *scratch = test_directory("upload");
    char *path = pam_path_join(scratch, "body");
    CHECK(pam_write_file(path, contents, 300000) == 0);
    reports *r = pam_xcalloc(1, sizeof *r);
    char *url = test_server_url(server, "/file");
    pam_http_request upload = pam_http_get(url);
    upload.method = "PUT";
    upload.body_kind = PAM_HTTP_BODY_FILE;
    upload.path = path;
    upload.length = 300000;
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &upload, record_progress, r, &never, &response, &error) == 0);
    CHECK(response.status == 200);
    pam_http_response_free(&response);
    CHECK(r->count > 1);
    bool increasing = true, totals = true;
    for (size_t index = 0; index < r->count; index++) {
        totals &= r->total[index] == 300000;
        if (index) increasing &= r->sent[index - 1] < r->sent[index];
    }
    CHECK(totals && increasing);
    CHECK(r->count && r->sent[r->count - 1] == 300000);
    free(url);
    url = test_server_url(server, "/stream");
    cursor c = {contents, 300000, 0};
    pam_http_request stream = pam_http_get(url);
    stream.method = "POST";
    stream.body_kind = PAM_HTTP_BODY_STREAM;
    stream.read = cursor_read;
    stream.context = &c;
    stream.length = 300000;
    CHECK(client->send(client, &stream, NULL, NULL, &never, &response, &error) == 0);
    CHECK(response.status == 200);
    pam_http_response_free(&response);
    char value[64];
    CHECK_STR(server->requests[0].method, "PUT");
    CHECK(received_header(&server->requests[0], "content-length", value, sizeof value) && !strcmp(value, "300000"));
    CHECK(server->requests[0].body.length == 300000 && !memcmp(server->requests[0].body.data, contents, 300000));
    CHECK(server->requests[1].body.length == 300000 && !memcmp(server->requests[1].body.data, contents, 300000));
    pam_remove_dir_all(scratch);
    free(scratch);
    free(path);
    free(url);
    free(r);
    free(contents);
    test_server_stop(server);
    client->destroy(client);
}

static void a_body_shorter_than_declared_fails_the_request(void) {
    pam_http_client *client = pam_http_client_new();
    test_server *server = test_server_start(status_serve, "never");
    char *url = test_server_url(server, "/short");
    cursor c = {(const uint8_t *)"abc", 3, 0};
    pam_http_request request = pam_http_get(url);
    request.method = "POST";
    request.body_kind = PAM_HTTP_BODY_STREAM;
    request.read = cursor_read;
    request.context = &c;
    request.length = 10;
    request.read_timeout_ms = 2000;
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) != 0);
    CHECK(error && strstr(error, "declared length"));
    free(error);
    free(url);
    test_server_stop(server);
    client->destroy(client);
}

static atomic_bool *raise_flag;
static void cancel_on_progress(void *context, uint64_t sent, uint64_t total) {
    (void)context, (void)sent, (void)total;
    atomic_store(raise_flag, true);
}

static void cancellation_stops_before_and_during_the_upload(void) {
    pam_http_client *client = pam_http_client_new();
    test_server *server = test_server_start(status_serve, "never");
    char *url = test_server_url(server, "/");
    atomic_bool cancelled = true;
    pam_http_request request = pam_http_get(url);
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &cancelled, &response, &error) != 0);
    CHECK_STR(error, "Request cancelled");
    free(error);
    error = NULL;
    CHECK(test_server_count(server) == 0);
    free(url);
    atomic_bool cancel = false;
    raise_flag = &cancel;
    uint8_t *big = pam_xcalloc(2000000, 1);
    url = test_server_url(server, "/big");
    pam_http_request upload = pam_http_get(url);
    upload.method = "POST";
    upload.body_kind = PAM_HTTP_BODY_BYTES;
    upload.bytes = big;
    upload.length = 2000000;
    CHECK(client->send(client, &upload, cancel_on_progress, NULL, &cancel, &response, &error) != 0);
    CHECK_STR(error, "Request cancelled");
    free(error);
    free(big);
    free(url);
    test_server_stop(server);
    client->destroy(client);
}

static void transport_failures_are_messages(void) {
    pam_http_client *client = pam_http_client_new();
    pam_net_start();
    pam_socket probe = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    bind(probe, (struct sockaddr *)&address, sizeof address);
    socklen_t size = sizeof address;
    getsockname(probe, (struct sockaddr *)&address, &size);
    unsigned closed = ntohs(address.sin_port);
    close_socket(probe);
    char *url = pam_format("http://127.0.0.1:%u/", closed);
    pam_http_request request = pam_http_get(url);
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) != 0);
#ifdef _WIN32
    /* io::Error, as ureq gives it: the system's text for WSAECONNREFUSED */
    CHECK(error && pam_ends_with(error, " (os error 10061)"));
#else
    char *expected = pam_format("Connection refused (os error %d)", ECONNREFUSED); /* io::Error, as ureq gives it */
    CHECK_STR(error, expected);
    free(expected);
#endif
    free(error);
    const char *invalid[] = {"not a url", "http://exa mple.com/"};
    for (int index = 0; index < 2; index++) {
        error = NULL;
        pam_http_request bad = pam_http_get(invalid[index]);
        CHECK(client->send(client, &bad, NULL, NULL, &never, &response, &error) != 0);
        free(error);
    }
    pam_http_header injected[] = {{"X-Bad", "a\r\nInjected: secret-value"}};
    request.headers = injected;
    request.header_count = 1;
    error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) != 0);
    CHECK_STR(error, "Invalid HTTP request");
    free(error);
    pam_http_request method = pam_http_get(url);
    method.method = "BAD METHOD";
    error = NULL;
    CHECK(client->send(client, &method, NULL, NULL, &never, &response, &error) != 0);
    CHECK_STR(error, "Unsupported HTTP method");
    free(error);
    free(url);
    client->destroy(client);
}

static uint8_t trickle_body[40000];

static served slow_serve(const received *request, void *context) {
    (void)request;
    if (!strcmp(context, "slow")) return (served){200, NULL, (const uint8_t *)"late", 4, 1500};
    memset(trickle_body, 'x', sizeof trickle_body);
    return (served){200, NULL, trickle_body, sizeof trickle_body, 0, 2000, 40};
}

static void a_silent_server_times_out(void) {
    pam_http_client *client = pam_http_client_new();
    test_server *slow = test_server_start(slow_serve, "slow");
    char *url = test_server_url(slow, "/slow");
    pam_http_request request = pam_http_get(url);
    request.read_timeout_ms = 200;
    uint64_t started = pam_monotonic_ms();
    pam_http_response response;
    char *error = NULL;
    CHECK(client->send(client, &request, NULL, NULL, &never, &response, &error) != 0);
    CHECK_STR(error, "Request timed out");
    CHECK(pam_monotonic_ms() - started < 1400);
    free(error);
    free(url);
    test_server *trickling = test_server_start(slow_serve, "trickle");
    url = test_server_url(trickling, "/trickle");
    pam_http_request patient = pam_http_get(url);
    patient.read_timeout_ms = 400;
    CHECK(client->send(client, &patient, NULL, NULL, &never, &response, &error) == 0);
    char *text = read_text(&response);
    CHECK(strlen(text) == 40000);
    free(text);
    pam_http_response_free(&response);
    pam_http_request bounded = patient;
    bounded.total_timeout_ms = 250;
    error = NULL;
    bool failed = client->send(client, &bounded, NULL, NULL, &never, &response, &error) != 0;
    if (!failed) {
        uint8_t buffer[4096];
        long count;
        while ((count = pam_http_body_read(response.body, buffer, sizeof buffer, &error)) > 0) {
        }
        failed = count < 0;
        pam_http_response_free(&response);
    }
    CHECK(failed);
    free(error);
    free(url);
    test_server_stop(slow);
    test_server_stop(trickling);
    client->destroy(client);
}

/* ---- modules/updates.rs ------------------------------------------------------------------------ */

static atomic_int exits;
static void count_exit(void) { atomic_fetch_add(&exits, 1); }

static bool answer(pam_module *module, const char *method, uint8_t *status, pam_buf *payload) {
    pam_reply_box *box = pam_reply_box_new();
    module->call(module, method, NULL, 0, pam_reply_box_reply(box));
    payload->length = 0;
    bool ok = pam_reply_box_wait(box, 10000, status, payload);
    pam_reply_box_free(box);
    return ok;
}

static char *state_text(const pam_buf *payload, const char *key) {
    pam_wiremap map;
    if (pam_wiremap_decode(payload->data, payload->length, &map)) return NULL;
    size_t length;
    const char *text = pam_wiremap_text(&map, key, &length);
    char *copy = text ? pam_strndup(text, length) : NULL;
    pam_wiremap_free(&map);
    return copy;
}

static bool failure_contains(pam_module *module, const char *method, const char *needle) {
    uint8_t status;
    pam_buf payload = {0};
    bool ok = answer(module, method, &status, &payload) && status == PAM_MODULE_FAILURE;
    pam_buf_push(&payload, 0);
    ok = ok && strstr((const char *)payload.data, needle);
    if (!ok) fprintf(stderr, "  %s answered %u %s\n", method, status, payload.data);
    pam_buf_free(&payload);
    return ok;
}

static void a_manifest_without_updates_answers_disabled(void) {
    atomic_store(&exits, 0);
    pam_http_client *client = pam_http_client_new();
    pam_module *module = pam_updates_module_new("com.pushin.test", "1.0.0", NULL, NULL, client, false, count_exit);
    uint8_t status;
    pam_buf payload = {0};
    CHECK(answer(module, "state", &status, &payload) && status == PAM_MODULE_SUCCESS);
    char *text = state_text(&payload, "state");
    CHECK_STR(text, "disabled");
    free(text);
    text = state_text(&payload, "currentVersion");
    CHECK_STR(text, "1.0.0");
    free(text);
    CHECK(state_text(&payload, "policy") == NULL);
    CHECK(failure_contains(module, "check", "not configured"));
    CHECK(failure_contains(module, "install", "No verified update"));
    CHECK(failure_contains(module, "restart", "Unknown"));
    CHECK(atomic_load(&exits) == 0);
    pam_buf_free(&payload);
    module->destroy(module);
    client->destroy(client);
}

static served not_a_feed(const received *request, void *context) {
    (void)request, (void)context;
    return (served){200, NULL, (const uint8_t *)"not a feed", 10};
}

static pam_update_config *config_for(test_server *server, pam_update_policy policy) {
    pam_update_config *config = pam_xcalloc(1, sizeof *config);
    config->endpoint = test_server_url(server, "/feed");
    config->public_key = pam_strdup("abababababababababababababababababababababababababababababababab");
    config->channel = pam_strdup("stable");
    config->policy = policy;
    return config;
}

static void the_long_poll_reports_changes_and_restarts_with_the_worker(void) {
    pam_update_allow_loopback_http = true;
    test_server *server = test_server_start(not_a_feed, NULL);
    atomic_store(&exits, 0);
    pam_http_client *client = pam_http_client_new();
    pam_module *module = pam_updates_module_new("com.pushin.test", "1.0.0", config_for(server, PAM_POLICY_MANUAL), NULL,
                                                client, false, count_exit);
    uint8_t status;
    pam_buf payload = {0};
    CHECK(answer(module, "state", &status, &payload));
    char *text = state_text(&payload, "policy");
    CHECK_STR(text, "manual");
    free(text);
    CHECK(test_server_count(server) == 0);
    pam_reply_box *parked = pam_reply_box_new();
    module->call(module, "next", NULL, 0, pam_reply_box_reply(parked));
    CHECK(failure_contains(module, "next", PAM_WATCH_PENDING_READ));
    CHECK(failure_contains(module, "check", "not valid"));
    payload.length = 0;
    CHECK(pam_reply_box_wait(parked, 10000, &status, &payload));
    text = state_text(&payload, "state");
    CHECK_STR(text, "checking");
    free(text);
    pam_reply_box_free(parked);
    CHECK(answer(module, "next", &status, &payload));
    text = state_text(&payload, "state");
    CHECK_STR(text, "failed");
    free(text);
    text = state_text(&payload, "error");
    CHECK(text && strstr(text, "not valid"));
    free(text);
    pam_reply_box *stale = pam_reply_box_new();
    module->call(module, "next", NULL, 0, pam_reply_box_reply(stale));
    module->reset(module);
    payload.length = 0;
    CHECK(pam_reply_box_wait(stale, 10000, &status, &payload) && status == PAM_MODULE_FAILURE);
    pam_buf_push(&payload, 0);
    CHECK_STR((const char *)payload.data, PAM_WATCH_STOPPED);
    pam_reply_box_free(stale);
    pam_reply_box *fresh = pam_reply_box_new();
    module->call(module, "next", NULL, 0, pam_reply_box_reply(fresh));
    CHECK(failure_contains(module, "check", "not valid"));
    payload.length = 0;
    CHECK(pam_reply_box_wait(fresh, 10000, &status, &payload));
    text = state_text(&payload, "state");
    CHECK_STR(text, "checking");
    free(text);
    pam_reply_box_free(fresh);
    CHECK(atomic_load(&exits) == 0);
    pam_buf_free(&payload);
    module->destroy(module);
    client->destroy(client);
    test_server_stop(server);
}

static void the_policy_checks_at_startup_outside_development(void) {
    test_server *server = test_server_start(not_a_feed, NULL);
    atomic_store(&exits, 0);
    pam_http_client *client = pam_http_client_new();
    pam_module *development = pam_updates_module_new("com.pushin.test", "1.0.0",
                                                     config_for(server, PAM_POLICY_AUTOMATIC), NULL, client, true,
                                                     count_exit);
    CHECK(failure_contains(development, "download", "Check for updates first"));
    CHECK(test_server_count(server) == 0);
    pam_module *installed = pam_updates_module_new("com.pushin.test", "1.0.0", config_for(server, PAM_POLICY_NOTIFY),
                                                   NULL, client, false, count_exit);
    CHECK(failure_contains(installed, "download", "Check for updates first"));
    CHECK(test_server_count(server) == 1);
    uint8_t status;
    pam_buf payload = {0};
    CHECK(answer(installed, "state", &status, &payload));
    char *text = state_text(&payload, "state");
    CHECK_STR(text, "failed");
    free(text);
    CHECK(atomic_load(&exits) == 0);
    pam_buf_free(&payload);
    development->destroy(development);
    installed->destroy(installed);
    client->destroy(client);
    test_server_stop(server);
}

/* ---- updater.rs: a signed loopback release is checked and downloaded ------------------------------ */

typedef struct release_site {
    char *feed;
    uint8_t artifact[5000];
} release_site;

static served release_serve(const received *request, void *context) {
    release_site *site = context;
    if (!strcmp(request->path, "/feed.json")) return (served){200, NULL, (const uint8_t *)site->feed, strlen(site->feed)};
    if (!strcmp(request->path, "/moved")) return (served){302, "Location: /app.tar.gz\r\n", NULL, 0};
    if (!strcmp(request->path, "/app.tar.gz")) return (served){200, NULL, site->artifact, sizeof site->artifact};
    return (served){404, NULL, NULL, 0};
}

static void checks_and_downloads_a_bounded_signed_loopback_release(void) {
    pam_update_allow_loopback_http = true;
    release_site *site = pam_xcalloc(1, sizeof *site);
    for (size_t index = 0; index < sizeof site->artifact; index++) site->artifact[index] = (uint8_t)(index * 7);
    test_server *server = test_server_start(release_serve, site);
    char *digest = pam_sha256_hex(site->artifact, sizeof site->artifact);
    char *artifact_url = test_server_url(server, "/moved");
    pam_release release = {.schema_version = 1};
    release.application_id = pam_strdup("com.pushin.test");
    release.channel = pam_strdup("stable");
    release.version = pam_strdup("1.1.0");
    release.published_at = pam_strdup("2026-12-01T00:00:00Z");
    release.artifact_count = 1;
    release.artifacts = pam_xcalloc(1, sizeof *release.artifacts);
    release.artifacts[0] = (pam_artifact){
#if defined(_WIN32)
                                          2, /* the platform this host runs on */
#elif defined(__APPLE__)
                                          3,
#else
                                          1,
#endif
                                          pam_strdup(
#if defined(__aarch64__)
                                                 "aarch64"
#else
                                                 "x86_64"
#endif
                                                 ),
                                          1, artifact_url, sizeof site->artifact, digest};
    pam_buf payload = {0};
    pam_release_serialize(&release, &payload);
    uint8_t seed[32] = {9}, secret[64], public_key[32], signature[64];
    pam_ed25519_key_pair(seed, secret, public_key);
    pam_ed25519_sign(signature, secret, payload.data, payload.length);
    pam_signed_release feed = {release, pam_hex(signature, 64)};
    pam_buf document = {0};
    pam_signed_release_serialize(&feed, &document);
    site->feed = pam_buf_take_string(&document);
    pam_update_config *config = pam_xcalloc(1, sizeof *config);
    config->endpoint = test_server_url(server, "/feed.json");
    config->public_key = pam_hex(public_key, 32);
    config->channel = pam_strdup("stable");
    config->policy = PAM_POLICY_MANUAL;
    pam_http_client *client = pam_http_client_new();
    pam_updater *updater = pam_updater_new("com.pushin.test", "1.0.0", config, NULL, client, NULL, NULL);
    pam_snapshot snapshot;
    char *error = pam_updater_check(updater, &snapshot);
    CHECK(error == NULL);
    if (error) fprintf(stderr, "  check: %s\n", error);
    free(error);
    if (!error) {
        CHECK(snapshot.status == PAM_UPDATE_AVAILABLE);
        CHECK_STR(snapshot.available_version, "1.1.0");
        CHECK(snapshot.total_bytes == sizeof site->artifact);
        pam_snapshot_free(&snapshot);
        error = pam_updater_download(updater, &snapshot);
        CHECK(error == NULL);
        if (error) fprintf(stderr, "  download: %s\n", error);
        free(error);
        if (!error) {
            CHECK(snapshot.status == PAM_UPDATE_READY);
            CHECK(snapshot.downloaded_bytes == sizeof site->artifact);
            pam_snapshot_free(&snapshot);
        }
        error = pam_updater_install(updater, &snapshot);
        CHECK(error && strstr(error, "packaged PAM Desktop application"));
        free(error);
    }
    /* A newer version than offered is up to date; a wrong key is refused. */
    pam_update_config *older = pam_xcalloc(1, sizeof *older);
    older->endpoint = test_server_url(server, "/feed.json");
    older->public_key = pam_hex(public_key, 32);
    older->channel = pam_strdup("stable");
    pam_updater *current = pam_updater_new("com.pushin.test", "1.1.0", older, NULL, client, NULL, NULL);
    error = pam_updater_check(current, &snapshot);
    CHECK(error == NULL);
    if (!error) {
        CHECK(snapshot.status == PAM_UPDATE_UP_TO_DATE);
        pam_snapshot_free(&snapshot);
    }
    free(error);
    pam_update_config *forged = pam_xcalloc(1, sizeof *forged);
    forged->endpoint = test_server_url(server, "/feed.json");
    forged->public_key = pam_strdup("abababababababababababababababababababababababababababababababab");
    forged->channel = pam_strdup("stable");
    pam_updater *untrusted = pam_updater_new("com.pushin.test", "1.0.0", forged, NULL, client, NULL, NULL);
    error = pam_updater_check(untrusted, &snapshot);
    CHECK(error != NULL);
    free(error);
    pam_updater_free(updater);
    pam_updater_free(current);
    pam_updater_free(untrusted);
    client->destroy(client);
    pam_signed_release_free(&feed);
    pam_buf_free(&payload);
    free(site->feed);
    free(site);
    test_server_stop(server);
}

/* ---- modules/websocket.rs ------------------------------------------------------------------------- */

static pam_buf wire_text(const char *a, const char *va, const char *b, const char *vb) {
    pam_wiremap map = {0};
    if (a) pam_wiremap_set_str(&map, a, va);
    if (b) pam_wiremap_set_str(&map, b, vb);
    pam_buf out = {0};
    pam_wiremap_encode(&map, &out);
    pam_wiremap_free(&map);
    return out;
}

static bool ws_call(pam_module *module, const char *method, pam_buf request, uint8_t *status, pam_buf *payload,
                    uint64_t timeout) {
    pam_reply_box *box = pam_reply_box_new();
    module->call(module, method, request.data, request.length, pam_reply_box_reply(box));
    pam_buf_free(&request);
    payload->length = 0;
    bool ok = pam_reply_box_wait(box, timeout, status, payload);
    pam_reply_box_free(box);
    return ok;
}

static void validates_transport_urls_without_echoing_sensitive_input(void) {
    pam_module *module = pam_websocket_module_new(false);
    const char *urls[] = {"https://example.test", "ws://example.test", "wss://user:secret@example.test",
                          "wss://example.test/#secret", "wss://example.test:0"};
    for (int index = 0; index < 5; index++) {
        uint8_t status;
        pam_buf payload = {0};
        CHECK(ws_call(module, "open", wire_text("url", urls[index], NULL, NULL), &status, &payload, 3000));
        CHECK(status == PAM_MODULE_FAILURE);
        pam_buf_push(&payload, 0);
        CHECK(!strstr((const char *)payload.data, "secret"));
        pam_buf_free(&payload);
    }
    CHECK(pam_websocket_active(module) == 0);
    module->destroy(module);
}

static void queue_overflow_is_terminal_instead_of_losing_business_events(void) {
    pam_ws_events *events = pam_ws_events_new();
    for (int index = 0; index < 32; index++) CHECK(pam_ws_events_offer(events, 2, "data"));
    CHECK(!pam_ws_events_offer(events, 2, "overflow"));
    pam_reply_box *box = pam_reply_box_new();
    pam_ws_events_next(events, pam_reply_box_reply(box));
    uint8_t status;
    pam_buf payload = {0};
    CHECK(pam_reply_box_wait(box, 3000, &status, &payload) && status == PAM_MODULE_SUCCESS);
    pam_wiremap map;
    int64_t kind = 0;
    CHECK(!pam_wiremap_decode(payload.data, payload.length, &map) && pam_wiremap_integer(&map, "kind", &kind) && kind == 4);
    pam_wiremap_free(&map);
    CHECK(!pam_ws_events_offer(events, 2, "late"));
    pam_reply_box_free(box);
    pam_buf_free(&payload);
    pam_ws_events_release(events);
}

/* A minimal WebSocket peer: handshake, one text frame in, one out. */
typedef struct peer {
    pam_socket listener;
    bool ok;
} peer;

static bool read_exact(pam_socket fd, uint8_t *buffer, size_t length) {
    size_t have = 0;
    while (have < length) {
        long count = recv(fd, (char *)buffer + have, (int)(length - have), 0);
        if (count <= 0) return false;
        have += (size_t)count;
    }
    return true;
}

static void *peer_main(void *data) {
    peer *p = data;
    pam_socket client = accept(p->listener, NULL, NULL);
    test_no_sigpipe(client);
#ifdef _WIN32
    DWORD timeout = 3000;
#else
    struct timeval timeout = {3, 0};
#endif
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
    char head[4096] = {0};
    size_t have = 0;
    while (have < sizeof head - 1 && !strstr(head, "\r\n\r\n")) {
        long count = recv(client, head + have, 1, 0);
        if (count <= 0) break;
        have += (size_t)count;
    }
    char *key = NULL;
    for (char *at = head; *at && !key; at++)
        if (!strncasecmp(at, "sec-websocket-key:", 18)) key = at;
    char accept_key[64] = {0};
    if (key) {
        key += 18;
        while (*key == ' ') key++;
        char *end = strstr(key, "\r\n");
        char *joined = pam_format("%.*s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", (int)(end - key), key);
        pam_ws_accept_digest(joined, accept_key);
        free(joined);
    }
    char *response = pam_format("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                "Sec-WebSocket-Accept: %s\r\n\r\n",
                                accept_key);
    write_all_fd(client, response, strlen(response));
    free(response);
    uint8_t frame[2 + 4 + 5];
    bool got = read_exact(client, frame, sizeof frame);
    char text[6] = {0};
    for (int index = 0; got && index < 5; index++) text[index] = (char)(frame[6 + index] ^ frame[2 + index % 4]);
    p->ok = got && frame[0] == 0x81 && (frame[1] & 0x7f) == 5 && !strcmp(text, "hello");
    uint8_t world[] = {0x81, 5, 'w', 'o', 'r', 'l', 'd'};
    write_all_fd(client, world, sizeof world);
    uint8_t rest[64];
    recv(client, (char *)rest, sizeof rest, 0);
    close_socket(client);
    return NULL;
}

static void real_loopback_handshake_send_receive_close_and_reset(void) {
    peer p = {0};
    pam_net_start();
    p.listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    bind(p.listener, (struct sockaddr *)&address, sizeof address);
    listen(p.listener, 1);
    socklen_t size = sizeof address;
    getsockname(p.listener, (struct sockaddr *)&address, &size);
    pthread_t thread;
    pthread_create(&thread, NULL, peer_main, &p);
    char *url = pam_format("ws://127.0.0.1:%u/socket", ntohs(address.sin_port));
    pam_module *module = pam_websocket_module_new(false);
    uint8_t status;
    pam_buf payload = {0};
    CHECK(ws_call(module, "open", wire_text("url", url, NULL, NULL), &status, &payload, 3000) && status == PAM_MODULE_SUCCESS);
    char *id = state_text(&payload, "id");
    CHECK(id != NULL);
    int64_t kind = 0;
    pam_wiremap map;
    CHECK(ws_call(module, "next", wire_text("id", id, NULL, NULL), &status, &payload, 3000) && status == PAM_MODULE_SUCCESS);
    CHECK(!pam_wiremap_decode(payload.data, payload.length, &map) && pam_wiremap_integer(&map, "kind", &kind) && kind == 1);
    pam_wiremap_free(&map);
    CHECK(ws_call(module, "send", wire_text("id", id, "text", "hello"), &status, &payload, 3000) && status == PAM_MODULE_SUCCESS);
    CHECK(ws_call(module, "next", wire_text("id", id, NULL, NULL), &status, &payload, 3000) && status == PAM_MODULE_SUCCESS);
    char *message = state_text(&payload, "text");
    CHECK_STR(message, "world");
    free(message);
    pam_reply_box *parked = pam_reply_box_new();
    pam_buf request = wire_text("id", id, NULL, NULL);
    module->call(module, "next", request.data, request.length, pam_reply_box_reply(parked));
    pam_buf_free(&request);
    module->reset(module);
    CHECK(pam_reply_box_wait(parked, 1000, &status, &payload) && status == PAM_MODULE_FAILURE);
    pam_reply_box_free(parked);
    pthread_join(thread, NULL);
    CHECK(p.ok);
    for (int index = 0; index < 100 && pam_websocket_active(module); index++) pam_sleep_ms(10);
    CHECK(pam_websocket_active(module) == 0);
    CHECK(pam_websocket_connections(module) == 0);
    close_socket(p.listener);
    pam_buf_free(&payload);
    free(id);
    free(url);
    module->destroy(module);
}

int main(void) {
    atomic_init(&never, false);
    RUN(responses_carry_status_lower_case_headers_and_the_body);
    RUN(redirects_are_returned_unless_asked_to_follow);
    RUN(bodies_are_sent_with_a_fixed_length_and_the_given_headers);
    RUN(files_and_streams_upload_with_progress);
    RUN(a_body_shorter_than_declared_fails_the_request);
    RUN(cancellation_stops_before_and_during_the_upload);
    RUN(transport_failures_are_messages);
    RUN(a_silent_server_times_out);
    RUN(a_manifest_without_updates_answers_disabled);
    RUN(the_long_poll_reports_changes_and_restarts_with_the_worker);
    RUN(the_policy_checks_at_startup_outside_development);
    RUN(checks_and_downloads_a_bounded_signed_loopback_release);
    RUN(validates_transport_urls_without_echoing_sensitive_input);
    RUN(queue_overflow_is_terminal_instead_of_losing_business_events);
    RUN(real_loopback_handshake_send_receive_close_and_reset);
    TEST_END();
}

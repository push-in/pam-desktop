/* C ports of the pure tests of modules/files.rs, http.rs and image.rs
 * (MIME types, wire paths, sandbox resolution through links, renderer URIs,
 * pickers, save requests, URLs, the image cache). The module calls that
 * need a server are checked by the parity harness (core/tests/modules)
 * against the Rust modules over a scripted client. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pd_net_modules.h"
#include "pd_watch.h"
#include "test.h"

#define S(text) pd_str_c(text)

static char *temporary(const char *name) {
    char template[256];
    const char *base = getenv("TMPDIR");
    snprintf(template, sizeof template, "%s/pd-net-%s-XXXXXX", base && *base ? base : "/tmp", name);
    char *made = mkdtemp(template);
    char *canonical = made ? realpath(made, NULL) : NULL;
    return canonical;
}

static void write_bytes(const char *path, const char *bytes) {
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs(bytes, file);
        fclose(file);
    }
}

static char *join(const char *a, const char *b) { return pd_path_join(a, b); }

static void mime_types_follow_the_extension(void) {
    CHECK_STR(pd_mime_for_name(S("photo.JPG")), "image/jpeg");
    CHECK_STR(pd_mime_for_name(S("archive.tar.gz")), "application/gzip");
    CHECK_STR(pd_mime_for_name(S("notes.txt")), "text/plain");
    CHECK_STR(pd_mime_for_name(S("clip.mp4")), "video/mp4");
    CHECK_STR(pd_mime_for_name(S("unknown.xyz")), "application/octet-stream");
    CHECK_STR(pd_mime_for_name(S("no-extension")), "application/octet-stream");
    CHECK_STR(pd_mime_for_name(S(".hidden")), "application/octet-stream");
    CHECK_STR(pd_mime_for_path("/tmp/a/song.mp3"), "audio/mpeg");
}

static void extensions_come_from_mime_patterns(void) {
    size_t n;
    const char **list = pd_extensions_for_mime(S("image/png"), &n);
    CHECK(n == 1 && strcmp(list[0], "png") == 0);
    free(list);
    list = pd_extensions_for_mime(S("image/*"), &n);
    bool webp = false, mp4 = false;
    for (size_t i = 0; i < n; i++) {
        webp = webp || strcmp(list[i], "webp") == 0;
        mp4 = mp4 || strcmp(list[i], "mp4") == 0;
    }
    CHECK(webp && !mp4);
    free(list);
    list = pd_extensions_for_mime(S("*/*"), &n);
    CHECK(n == 0);
    free(list);
    list = pd_extensions_for_mime(S("application/x-unknown"), &n);
    CHECK(n == 0);
    free(list);
}

static void expect_error(const char *root, pd_str path, const char *message) {
    const char *error = NULL;
    char *resolved = pd_files_resolve(root, path, &error);
    CHECK(resolved == NULL);
    CHECK_STR(error, message);
    free(resolved);
}

static void wire_paths_must_be_plain_relative_paths(void) {
    char *root = temporary("segments");
    CHECK(root != NULL);
    expect_error(root, S(""), "File path cannot be empty");
    expect_error(root, S("   "), "File path cannot be empty");
    static const char *const ESCAPING[] = {"/etc/passwd", "../secret", "a/../../b", "a/./b", "a//b", "a/", "a\\b", ".."};
    for (size_t i = 0; i < sizeof ESCAPING / sizeof ESCAPING[0]; i++) {
        expect_error(root, S(ESCAPING[i]), "File path escapes sandbox");
    }
    expect_error(root, S("a\nb"), "Invalid file path");
    expect_error(root, pd_str_make("a\0b", 3), "Invalid file path");
    char long_path[4098];
    memset(long_path, 'a', 4097);
    long_path[4097] = 0;
    expect_error(root, S(long_path), "Invalid file path");
    long_path[4096] = 0;
    const char *error;
    char *fits = pd_files_resolve(root, S(long_path), &error);
    CHECK(fits != NULL);
    free(fits);
    pd_remove_dir_all(root);
    free(root);
}

static void resolution_stays_inside_the_sandbox(void) {
    char *directory = temporary("resolve");
    char *root = pd_sandbox_root(directory);
    const char *error;
    char *resolved = pd_files_resolve(root, S("docs/new/file.txt"), &error);
    char *canonical = realpath(root, NULL);
    char *expected = join(canonical, "docs/new/file.txt");
    CHECK(resolved && strcmp(resolved, expected) == 0);
    expect_error(root, S("../outside"), "File path escapes sandbox");
    free(resolved);
    free(expected);
    free(canonical);
    free(root);
    pd_remove_dir_all(directory);
    free(directory);
}

static void symbolic_links_cannot_leave_the_sandbox(void) {
    char *directory = temporary("symlinks");
    char *root = pd_sandbox_root(directory);
    char *inside = join(root, "inside");
    pd_create_dir_all(inside);
    char *outside = join(directory, "outside");
    pd_create_dir_all(outside);
    char *secret = join(outside, "secret.txt");
    write_bytes(secret, "secret");
    char *missing = join(outside, "missing");
    struct {
        const char *target;
        const char *link;
    } LINKS[] = {{outside, "escape"}, {secret, "leak.txt"}, {missing, "dangling"}, {inside, "alias"}, {root, "self"}};
    for (size_t i = 0; i < 5; i++) {
        char *link = join(root, LINKS[i].link);
        CHECK(symlink(LINKS[i].target, link) == 0);
        free(link);
    }
    expect_error(root, S("escape/secret.txt"), "File path escapes sandbox");
    expect_error(root, S("escape/new.txt"), "File path escapes sandbox");
    expect_error(root, S("leak.txt"), "File path escapes sandbox");
    /* A dangling link would let a write create its target outside. */
    expect_error(root, S("dangling"), "File path escapes sandbox");
    expect_error(root, S("self"), "File path escapes sandbox");
    /* Links that stay inside resolve to their target. */
    char *canonical = realpath(root, NULL);
    char *expected = join(canonical, "inside/file.txt");
    const char *error;
    char *alias = pd_files_resolve(root, S("alias/file.txt"), &error);
    char *self = pd_files_resolve(root, S("self/inside/file.txt"), &error);
    CHECK(alias && strcmp(alias, expected) == 0);
    CHECK(self && strcmp(self, expected) == 0);
    free(alias);
    free(self);
    free(expected);
    free(canonical);
    free(missing);
    free(secret);
    free(outside);
    free(inside);
    free(root);
    pd_remove_dir_all(directory);
    free(directory);
}

static void renderer_uris_resolve_inside_the_sandbox(void) {
    char *directory = temporary("uri");
    char *root = pd_sandbox_root(directory);
    pd_create_dir_all(root);
    char *canonical = realpath(root, NULL);
    char *photo = pd_files_resolve_uri(root, S("pam-file:///imports/My%20photo%20%231.png"));
    char *expected = join(canonical, "imports/My photo #1.png");
    CHECK(photo && strcmp(photo, expected) == 0);
    free(photo);
    free(expected);
    char *upper = pd_files_resolve_uri(root, S("PAM-FILE:///a.txt"));
    expected = join(canonical, "a.txt");
    CHECK(upper && strcmp(upper, expected) == 0);
    free(upper);
    free(expected);
    static const char *const REFUSED[] = {
        "pam-file://host/a.txt", "pam-file://a.txt",     "pam-file:///../a.txt", "pam-file:///a/%2e%2e/b.txt",
        "pam-file:///a%2Fb.txt", "pam-file:///a%5Cb.txt", "pam-file:///a.txt?x=1", "pam-file:///a.txt#top",
        "pam-file:///bad%zz",    "pam-file:///trunc%2",   "pam-file:///",         "pam-file:////etc/passwd",
        "file:///etc/passwd",    "https://example.com/a.txt", ""};
    for (size_t i = 0; i < sizeof REFUSED / sizeof REFUSED[0]; i++) {
        char *refused = pd_files_resolve_uri(root, S(REFUSED[i]));
        if (refused) {
            fprintf(stderr, "  accepted %s\n", REFUSED[i]);
        }
        CHECK(refused == NULL);
        free(refused);
    }
    free(canonical);
    free(root);
    pd_remove_dir_all(directory);
    free(directory);
}

static void picker_requests_are_validated(void) {
    pd_wiremap request = {0};
    pd_pick_request pick;
    const char *error;
    CHECK(pd_pick_request_parse(&request, &pick, &error));
    CHECK(pick.kind == PD_PICK_ANY && pick.mime_type == NULL && pick.maximum_bytes == 64u * 1024 * 1024 &&
          pick.limit == 10);
    size_t n;
    const char **list = pd_pick_request_extensions(&pick, &n);
    CHECK(n == 0);
    free(list);
    CHECK(pd_pick_request_selection_bytes(&pick) == 256u * 1024 * 1024);
    pd_pick_request_free(&pick);
    pd_wiremap_insert_integer(&request, "type", 5);
    pd_wiremap_insert_integer(&request, "limit", 99);
    CHECK(pd_pick_request_parse(&request, &pick, &error));
    CHECK(pick.kind == PD_PICK_MEDIA && pick.limit == 50);
    list = pd_pick_request_extensions(&pick, &n);
    bool png = false, mp4 = false, mp3 = false;
    for (size_t i = 0; i < n; i++) {
        png = png || strcmp(list[i], "png") == 0;
        mp4 = mp4 || strcmp(list[i], "mp4") == 0;
        mp3 = mp3 || strcmp(list[i], "mp3") == 0;
    }
    CHECK(png && mp4 && !mp3);
    free(list);
    pd_pick_request_free(&pick);
    pd_wiremap_free(&request);
    pd_wiremap_insert_integer(&request, "maximumBytes", 0);
    CHECK(!pd_pick_request_parse(&request, &pick, &error));
    CHECK_STR(error, "Picker import limit must be between 1 byte and 8 GiB");
    pd_wiremap_free(&request);
    pd_wiremap_insert_text(&request, "mimeType", S("image png"));
    CHECK(!pd_pick_request_parse(&request, &pick, &error));
    CHECK_STR(error, "Picker MIME type is invalid");
    pd_wiremap_free(&request);
}

static void save_payload_is_bounded_and_filename_only(void) {
    pd_wiremap valid = {0};
    pd_wiremap_insert_text(&valid, "defaultName", S("extrato.csv"));
    pd_string data = {0};
    pd_base64_encode(&data, (const uint8_t *)"a,b\n1,2", 7);
    pd_wiremap_insert_text(&valid, "data", pd_string_view(&data));
    char *name, *title, *error = NULL;
    uint8_t *bytes;
    size_t len;
    CHECK(pd_save_request(&valid, &name, &title, &bytes, &len, &error));
    CHECK(title && strcmp(title, "") == 0 && len == 7 && memcmp(bytes, "a,b\n1,2", 7) == 0);
    free(name);
    free(title);
    free(bytes);
    pd_wiremap_insert_text(&valid, "title", S("Guardar archivo"));
    CHECK(pd_save_request(&valid, &name, &title, &bytes, &len, &error));
    CHECK_STR(title, "Guardar archivo");
    free(name);
    free(title);
    free(bytes);
    pd_wiremap_insert_text(&valid, "title", S("a\nb"));
    CHECK(!pd_save_request(&valid, &name, &title, &bytes, &len, &error));
    free(error);
    static const char *const NAMES[] = {"", "../a.csv", "a/b", "a\\b"};
    for (size_t i = 0; i < 4; i++) {
        pd_wiremap bad = {0};
        pd_wiremap_insert_text(&bad, "defaultName", S(NAMES[i]));
        pd_wiremap_insert_text(&bad, "data", S(""));
        CHECK(!pd_save_request(&bad, &name, &title, &bytes, &len, &error));
        free(error);
        pd_wiremap_free(&bad);
    }
    size_t limit = PD_FILES_MAX_CONTENT_BYTES;
    uint8_t *big = pd_xcalloc(limit + 1, 1);
    pd_string large = {0};
    pd_base64_encode(&large, big, limit);
    pd_wiremap at_limit = {0};
    pd_wiremap_insert_text(&at_limit, "defaultName", S("a.csv"));
    pd_wiremap_insert_text(&at_limit, "data", pd_string_view(&large));
    CHECK(pd_save_request(&at_limit, &name, &title, &bytes, &len, &error));
    CHECK(len == limit);
    free(name);
    free(title);
    free(bytes);
    pd_wiremap_free(&at_limit);
    pd_string_free(&large);
    pd_base64_encode(&large, big, limit + 1);
    pd_wiremap over = {0};
    pd_wiremap_insert_text(&over, "defaultName", S("a.csv"));
    pd_wiremap_insert_text(&over, "data", pd_string_view(&large));
    error = NULL;
    CHECK(!pd_save_request(&over, &name, &title, &bytes, &len, &error));
    CHECK_STR(error, PD_FILES_CONTENT_LIMIT);
    free(error);
    pd_wiremap_free(&over);
    pd_string_free(&large);
    pd_string_free(&data);
    pd_wiremap_free(&valid);

    /* selected_save_replaces_atomically_and_preserves_on_failure */
    char *directory = temporary("save");
    char *path = join(directory, "statement.csv");
    write_bytes(path, "old");
    char *failure = pd_save_selected(path, (const uint8_t *)"new", 3);
    CHECK(failure == NULL);
    free(failure);
    char buffer[8] = {0};
    FILE *file = fopen(path, "rb");
    size_t got = file ? fread(buffer, 1, sizeof buffer, file) : 0;
    if (file) {
        fclose(file);
    }
    CHECK(got == 3 && memcmp(buffer, "new", 3) == 0);
    failure = pd_save_selected(path, big, limit + 1);
    CHECK_STR(failure, PD_FILES_CONTENT_LIMIT);
    free(failure);
    failure = pd_save_selected(directory, (const uint8_t *)"no", 2);
    CHECK(failure != NULL);
    free(failure);
    free(big);
    free(path);
    pd_remove_dir_all(directory);
    free(directory);
}

static void base64_is_canonical(void) {
    static const struct {
        const char *text;
        const char *bytes;
        bool ok;
    } CASES[] = {{"", "", true},          {"QQ==", "A", true},  {"QUI=", "AB", true}, {"QUJD", "ABC", true},
                 {"QR==", NULL, false},   {"QUJ=", NULL, false}, {"QQ", NULL, false},  {"QQ=", NULL, false},
                 {"Q===", NULL, false},   {"====", NULL, false}, {"QQ==QQ==", NULL, false}, {"Q Q=", NULL, false},
                 {"QUJD\n", NULL, false}};
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        uint8_t *bytes;
        size_t len;
        bool ok = pd_base64_decode(S(CASES[i].text), &bytes, &len);
        CHECK(ok == CASES[i].ok);
        if (ok) {
            CHECK(len == strlen(CASES[i].bytes) && memcmp(bytes, CASES[i].bytes, len) == 0);
        }
        free(bytes);
    }
}

static void urls_are_parsed_strictly(void) {
    pd_url url;
    CHECK(pd_parse_url(S("HTTPS://API.Example.com:8443/v1/users?page=2#top"), &url));
    CHECK_STR(url.scheme, "https");
    CHECK_STR(url.host, "api.example.com");
    CHECK(url.has_port && url.port == 8443 && !url.credentials);
    pd_url_free(&url);
    CHECK(pd_parse_url(S("https://example.com"), &url) && !url.has_port);
    pd_url_free(&url);
    CHECK(pd_parse_url(S("https://user:secret@example.com/"), &url) && url.credentials);
    pd_url_free(&url);
    CHECK(pd_parse_url(S("https://user@example.com/"), &url) && url.credentials);
    pd_url_free(&url);
    CHECK(pd_parse_url(S("http://[::1]:8080/x"), &url) && strcmp(url.host, "::1") == 0 && url.port == 8080);
    pd_url_free(&url);
    static const char *const INVALID[] = {
        "", "example.com/path", "https:/example.com", "https://", "https:///path", "https://exa mple.com/",
        "https://example.com/a b", "https://example.com/\r\nHost: evil", "https://example.com\\@evil.com/",
        "https://example.com:port/", "https://example.com:/", "https://example.com:99999/", "https://[::1/",
        "https://[not-an-address]/", "https://[::1]8080/", "https://ex\xC3\xA4mple.com/", "1https://example.com/",
        "https://exa%6dple.com/"};
    for (size_t i = 0; i < sizeof INVALID / sizeof INVALID[0]; i++) {
        bool parsed = pd_parse_url(S(INVALID[i]), &url);
        if (parsed) {
            fprintf(stderr, "  parsed %s\n", INVALID[i]);
            pd_url_free(&url);
        }
        CHECK(!parsed);
    }
}

static void loopback_hosts_and_origins_are_recognised(void) {
    static const char *const LOOPBACK[] = {"http://localhost:3000/", "http://127.0.0.1/", "http://127.8.9.10:81/",
                                           "http://[::1]/", "http://app.localhost/"};
    static const char *const REMOTE[] = {"http://example.com/", "http://localhost.example.com/", "http://128.0.0.1/",
                                         "http://[::2]/", "http://notlocalhost/"};
    pd_url url;
    for (size_t i = 0; i < 5; i++) {
        CHECK(pd_parse_url(S(LOOPBACK[i]), &url) && pd_url_is_loopback(&url));
        pd_url_free(&url);
        CHECK(pd_parse_url(S(REMOTE[i]), &url) && !pd_url_is_loopback(&url));
        pd_url_free(&url);
    }
    static const char *const ORIGINS[][2] = {{"https://API.example.com/v1", "https://api.example.com"},
                                             {"https://api.example.com:443/v1", "https://api.example.com"},
                                             {"https://api.example.com:8443/", "https://api.example.com:8443"},
                                             {"https://[2001:db8::1]:8443/", "https://[2001:db8::1]:8443"}};
    for (size_t i = 0; i < 4; i++) {
        CHECK(pd_parse_url(S(ORIGINS[i][0]), &url));
        char *origin = pd_url_origin(&url);
        CHECK_STR(origin, ORIGINS[i][1]);
        free(origin);
        pd_url_free(&url);
    }
}

static void cache_files_are_named_by_the_digest_of_the_key(void) {
    char *root = pd_image_cache_root("/var/cache/app");
    CHECK_STR(root, "/var/cache/app/pam-images-v1");
    char *path = pd_image_cache_path(root, S("abc"));
    CHECK_STR(path, "/var/cache/app/pam-images-v1/ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    char *x = pd_image_cache_path(root, S("https://a.example/x.png"));
    char *y = pd_image_cache_path(root, S("https://a.example/y.png"));
    CHECK(strcmp(x, y) != 0);
    free(x);
    free(y);
    free(path);
    free(root);
}

static void packed_headers_keep_only_safe_lines(void) {
    size_t n;
    pd_header_pair *pairs = pd_parse_image_request_headers(S(""), &n);
    CHECK(n == 0);
    pd_header_pairs_free(pairs, n);
    pairs = pd_parse_image_request_headers(S("Authorization:Bearer a:b\nX-Tenant: acme \nAccept:image/webp"), &n);
    CHECK(n == 3);
    if (n == 3) {
        CHECK_STR(pairs[0].name, "Authorization");
        CHECK_STR(pairs[0].value, "Bearer a:b");
        CHECK_STR(pairs[1].value, "acme");
        CHECK_STR(pairs[2].name, "Accept");
    }
    pd_header_pairs_free(pairs, n);
    static const char UNSAFE[] =
        "no separator\nBad Name:v\n:empty\nHost:evil.example\nContent-Length:5\nX-Ok:1\nX-Cr:a\rb\nX-Nul:a\0b";
    pairs = pd_parse_image_request_headers(pd_str_make(UNSAFE, sizeof UNSAFE - 1), &n);
    CHECK(n == 1 && strcmp(pairs[0].name, "X-Ok") == 0 && strcmp(pairs[0].value, "1") == 0);
    pd_header_pairs_free(pairs, n);
    pd_string text = {0};
    pd_string_push(&text, "X-Long:", 7);
    for (int i = 0; i < 4097; i++) {
        pd_string_push(&text, "v", 1);
    }
    pd_string_push(&text, "\nX-Fits:", 8);
    for (int i = 0; i < 4096; i++) {
        pd_string_push(&text, "v", 1);
    }
    pairs = pd_parse_image_request_headers(pd_string_view(&text), &n);
    CHECK(n == 1);
    pd_header_pairs_free(pairs, n);
    pd_string_free(&text);
    for (int i = 0; i < 40; i++) {
        char line[16];
        snprintf(line, sizeof line, "%sX-H%d:v", i ? "\n" : "", i);
        pd_string_push(&text, line, strlen(line));
    }
    pairs = pd_parse_image_request_headers(pd_string_view(&text), &n);
    CHECK(n == 32);
    pd_header_pairs_free(pairs, n);
    pd_string_free(&text);
}

/* watch.rs fingerprint_tracks_watched_files_only. */
static void fingerprint_tracks_watched_files_only(void) {
    char *root = temporary("watch");
    CHECK(root != NULL);
    if (!root) {
        return;
    }
    char path[1024];
    snprintf(path, sizeof path, "%s/src", root);
    mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/vendor", root);
    mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/vendor/package", root);
    mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/src/App.php", root);
    write_bytes(path, "<?php");
    char *roots[1] = {root};
    uint64_t initial = pd_watch_fingerprint(roots, 1);

    snprintf(path, sizeof path, "%s/vendor/package/Ignored.php", root);
    write_bytes(path, "<?php");
    snprintf(path, sizeof path, "%s/src/notes.txt", root);
    write_bytes(path, "ignored");
    CHECK(pd_watch_fingerprint(roots, 1) == initial);

    snprintf(path, sizeof path, "%s/src/App.php", root);
    write_bytes(path, "<?php // changed");
    CHECK(pd_watch_fingerprint(roots, 1) != initial);

    char command[1100];
    snprintf(command, sizeof command, "rm -rf '%s'", root);
    CHECK(system(command) == 0);
    free(root);
}

const pd_test pd_net_tests[] = {
    {"mime_types_follow_the_extension", mime_types_follow_the_extension},
    {"extensions_come_from_mime_patterns", extensions_come_from_mime_patterns},
    {"wire_paths_must_be_plain_relative_paths", wire_paths_must_be_plain_relative_paths},
    {"resolution_stays_inside_the_sandbox", resolution_stays_inside_the_sandbox},
    {"symbolic_links_cannot_leave_the_sandbox", symbolic_links_cannot_leave_the_sandbox},
    {"renderer_uris_resolve_inside_the_sandbox", renderer_uris_resolve_inside_the_sandbox},
    {"picker_requests_are_validated", picker_requests_are_validated},
    {"save_payload_is_bounded_and_filename_only", save_payload_is_bounded_and_filename_only},
    {"base64_is_canonical", base64_is_canonical},
    {"urls_are_parsed_strictly", urls_are_parsed_strictly},
    {"loopback_hosts_and_origins_are_recognised", loopback_hosts_and_origins_are_recognised},
    {"cache_files_are_named_by_the_digest_of_the_key", cache_files_are_named_by_the_digest_of_the_key},
    {"packed_headers_keep_only_safe_lines", packed_headers_keep_only_safe_lines},
    {"fingerprint_tracks_watched_files_only", fingerprint_tracks_watched_files_only},
};
const size_t pd_net_test_count = sizeof pd_net_tests / sizeof pd_net_tests[0];

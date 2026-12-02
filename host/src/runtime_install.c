#define _GNU_SOURCE
#include "runtime_install.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bundle.h"
#include "ed25519.h"
#include "json.h"
#include "tar_gz.h"
#include "util.h"

extern char **environ;

#define AUTO_INSTALL_ENV "PAM_DESKTOP_AUTO_INSTALL"
#define REPOSITORY "push-in/pam"
#define VERSION_ENV "PAM_DESKTOP_PAM_VERSION"
#define MAX_METADATA_BYTES (1ull << 20)
#define MAX_MANIFEST_BYTES (256ull << 10)
#define MAX_ARCHIVE_BYTES (1ull << 30)
#define MAX_VALIDITY_SECONDS (31ull * 24 * 60 * 60)
#define CLOCK_SKEW_SECONDS (5ull * 60)
#define IDENTITY_TIMEOUT_MS 10000
#define CONNECT_TIMEOUT_MS 30000
#define STALL_TIMEOUT_MS 60000

const char *const pam_signing_identities[] = {"ce476acae3184856032eda6d60f3be11db8b396204ddb0a3d1444306539e3bcd"};
const size_t pam_signing_identity_count = 1;

static bool assume_yes;

size_t pam_take_assume_yes(char **arguments, size_t count) {
    size_t kept = 0;
    for (size_t index = 0; index < count; index++) {
        if (!strcmp(arguments[index], "--yes") || !strcmp(arguments[index], "-y")) {
            assume_yes = true;
            continue;
        }
        arguments[kept++] = arguments[index];
    }
    return kept;
}

int pam_agreement(bool yes, const char *environment, bool interactive) {
    if (yes || (environment && !strcmp(environment, "1"))) return 0;
    return interactive ? 1 : 2;
}

bool pam_affirmative(const char *answer, size_t length) {
    size_t start, end;
    pam_trim(answer, length, &start, &end);
    char word[8];
    if (end - start >= sizeof word) return false;
    for (size_t index = start; index < end; index++) {
        char c = answer[index];
        word[index - start] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
    }
    word[end - start] = 0;
    if (memchr(word, 0, end - start)) return false; /* NUL is text to Rust */
    return !strcmp(word, "y") || !strcmp(word, "yes") || !strcmp(word, "s") || !strcmp(word, "sim");
}

char *pam_consent(const char *description) {
    bool interactive = isatty(0) && isatty(2);
    switch (pam_agreement(assume_yes, getenv(AUTO_INSTALL_ENV), interactive)) {
    case 0: fprintf(stderr, "pam-desktop: %s\n", description); return NULL;
    case 1: {
        fprintf(stderr, "pam-desktop: %s\nInstall it now? [y/N] ", description);
        fflush(stderr);
        /* BufRead::read_line: the whole line, which must be UTF-8. */
        char *answer = NULL;
        size_t capacity = 0;
        ssize_t read = getline(&answer, &capacity, stdin);
        if (read < 0 && ferror(stdin)) {
            char *reason = pam_os_error(errno);
            char *message = pam_format("cannot read the answer: %s", reason);
            free(reason);
            free(answer);
            return message;
        }
        size_t length = read < 0 ? 0 : (size_t)read;
        if (!pam_utf8_valid((const uint8_t *)(answer ? answer : ""), length)) {
            free(answer);
            return pam_strdup("cannot read the answer: stream did not contain valid UTF-8");
        }
        bool yes = answer && pam_affirmative(answer, length);
        free(answer);
        return yes ? NULL : pam_strdup("the installation was declined");
    }
    default:
        return pam_format("%s\nNothing was installed: there is no terminal to ask. Run again with --yes or %s=1 to "
                          "allow it, install PHP 8.5 (or PAM, https://github.com/push-in/pam) yourself, or set "
                          "PAM_DESKTOP_PHP to a PHP binary",
                          description, AUTO_INSTALL_ENV);
    }
}

bool pam_target_current(pam_target *target) {
#if defined(__linux__) && defined(__x86_64__)
    *target = (pam_target){"linux-x86_64", 1, 1};
#elif defined(__linux__) && defined(__aarch64__)
    *target = (pam_target){"linux-aarch64", 1, 2};
#elif defined(__APPLE__) && defined(__x86_64__)
    *target = (pam_target){"macos-x86_64", 2, 1};
#elif defined(__APPLE__) && defined(__aarch64__)
    *target = (pam_target){"macos-arm64", 2, 2};
#else
    (void)target;
    return false;
#endif
    return true;
}

static bool digits_only(const char *text, size_t length) {
    if (!length) return false;
    for (size_t index = 0; index < length; index++) {
        if (text[index] < '0' || text[index] > '9') return false;
    }
    return true;
}

static bool number(const char *text, size_t length) {
    return digits_only(text, length) && (length == 1 || text[0] != '0');
}

bool pam_valid_release(const char *value) {
    if (value[0] != 'v' || strlen(value) > 64 || strchr(value, '+')) return false;
    const char *version = value + 1;
    const char *dash = strchr(version, '-');
    size_t core = dash ? (size_t)(dash - version) : strlen(version);
    size_t parts = 0, at = 0;
    for (;;) {
        size_t start = at;
        while (at < core && version[at] != '.') at++;
        if (!number(version + start, at - start)) return false;
        parts++;
        if (at == core) break;
        at++;
    }
    if (parts != 3) return false;
    if (!dash) return true;
    const char *pre = dash + 1;
    size_t length = strlen(pre);
    at = 0;
    for (;;) {
        size_t start = at;
        while (at < length && pre[at] != '.') at++;
        size_t size = at - start;
        if (!size) return false;
        for (size_t index = start; index < at; index++) {
            char c = pre[index];
            if (!((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '-')) return false;
        }
        if (digits_only(pre + start, size) && !number(pre + start, size)) return false;
        if (at == length) break;
        at++;
    }
    return true;
}

static bool is_sha256(const char *value, size_t length) {
    if (length != 64) return false;
    for (size_t index = 0; index < 64; index++) {
        if (!((value[index] >= '0' && value[index] <= '9') || (value[index] >= 'a' && value[index] <= 'f')))
            return false;
    }
    return true;
}

/* STANDARD base64 that re-encodes to itself, of exactly `size` bytes. */
static bool canonical_base64(const char *text, size_t length, size_t size, uint8_t *output) {
    pam_buf bytes = {0};
    bool ok = pam_base64_decode(text, length, &bytes) && bytes.length == size;
    if (ok) {
        char *again = pam_base64_encode(bytes.data, bytes.length);
        ok = strlen(again) == length && !memcmp(again, text, length);
        free(again);
        memcpy(output, bytes.data, size);
    }
    pam_buf_free(&bytes);
    return ok;
}

/* A string member and its length (JSON strings may hold NUL). */
static const char *text_of(const pj_value *object, const char *name, size_t *length) {
    const pj_value *value = pj_get(object, name);
    if (!value || value->kind != PJ_STRING) return NULL;
    *length = value->string.length;
    return value->string.text;
}

static bool same_text(const char *text, size_t length, const char *expected) {
    return length == strlen(expected) && !memcmp(text, expected, length);
}

static bool u64_of(const pj_value *object, const char *name, uint64_t *output) {
    const pj_value *value = pj_get(object, name);
    return value && pj_as_u64(value, output);
}

char *pam_authorize_manifest(const uint8_t *source, size_t length, const char *const *pinned, size_t pinned_count,
                             const char *release, pam_target target, int64_t now, pam_authorization *authorization) {
    if (length == 0 || length > MAX_MANIFEST_BYTES)
        return pam_strdup("the PAM release manifest must hold at most 256 KiB");
    pj_document document;
    pj_parse(source, length, &document);
    if (document.code != PJ_OK) {
        char *reason = pj_error_message(&document);
        char *message = pam_format("the PAM release manifest is not JSON: %s", reason);
        free(reason);
        pj_document_free(&document);
        return message;
    }
    pj_value *object = document.root;
    char *error = NULL;
    char *signature_text = NULL;
    size_t signature_length = 0, public_key_length = 0, named_length = 0, version_length = 0, sha256_length = 0,
           path_length = 0;
    if (object->kind != PJ_OBJECT) {
        error = pam_strdup("the PAM release manifest is not an object");
        goto done;
    }
    /* Map::remove: every copy of the key goes; the last one was its value. */
    const pj_value *signature_value = pj_get(object, "manifestSignature");
    if (signature_value && signature_value->kind == PJ_STRING)
        signature_text = pam_strndup(signature_value->string.text, signature_value->string.length),
        signature_length = signature_value->string.length;
    bool had_signature = signature_value != NULL;
    size_t kept = 0;
    for (size_t index = 0; index < object->object.count; index++) {
        pj_member *member = &object->object.members[index];
        if (member->key_length == 17 && !memcmp(member->key, "manifestSignature", 17)) {
            pj_free(member->value);
            free(member->key);
            continue;
        }
        object->object.members[kept++] = *member;
    }
    object->object.count = kept;
    if (!had_signature || !signature_text) {
        error = pam_strdup("the PAM release manifest is not signed");
        goto done;
    }
    const char *public_key = text_of(object, "signingPublicKey", &public_key_length);
    if (!public_key) {
        error = pam_strdup("the PAM release manifest has no signingPublicKey");
        goto done;
    }
    uint8_t key[32];
    if (!canonical_base64(public_key, public_key_length, 32, key)) {
        error = pam_strdup("the PAM release manifest has a malformed signing key");
        goto done;
    }
    char identity[65];
    uint8_t digest[32];
    pam_sha256(key, 32, digest);
    pam_hex_lower(digest, 32, identity);
    const char *named = text_of(object, "signingIdentitySha256", &named_length);
    if (!named) {
        error = pam_strdup("the PAM release manifest has no signingIdentitySha256");
        goto done;
    }
    if (!same_text(named, named_length, identity)) {
        error = pam_strdup("the PAM release manifest names another signing identity");
        goto done;
    }
    bool pinned_identity = false;
    for (size_t index = 0; index < pinned_count; index++) pinned_identity |= !strcmp(pinned[index], identity);
    if (!pinned_identity) {
        error = pam_format("the PAM release manifest was signed by %s, not by the PAM release key this PAM Desktop pins",
                           identity);
        goto done;
    }
    uint8_t signature[64];
    if (!canonical_base64(signature_text, signature_length, 64, signature)) {
        error = pam_strdup("the PAM release manifest has a malformed signature");
        goto done;
    }
    pam_buf payload = {0};
    pj_write(&payload, object, true);
    bool verified = pam_ed25519_key_valid(key) && pam_ed25519_verify_strict(key, signature, payload.data, payload.length);
    pam_buf_free(&payload);
    if (!verified) {
        error = pam_strdup("the signature of the PAM release manifest did not verify");
        goto done;
    }
    const char *release_version = text_of(object, "releaseVersion", &version_length);
    if (!release_version || !same_text(release_version, version_length, release)) {
        error = pam_format("the signed PAM manifest is not for release %s", release);
        goto done;
    }
    uint64_t surface, package, platform, architecture;
    if (!u64_of(object, "surfaceCode", &surface) || surface != 1 || !u64_of(object, "packageCode", &package) ||
        package != 1 || !u64_of(object, "platformCode", &platform) || platform != target.platform_code ||
        !u64_of(object, "architectureCode", &architecture) || architecture != target.architecture_code) {
        error = pam_format("the signed PAM manifest does not authorize a runtime archive for %s", target.name);
        goto done;
    }
    if (now >= 0) {
        uint64_t issued, expires, moment = (uint64_t)now;
        if (!u64_of(object, "issuedAtUnix", &issued)) {
            error = pam_strdup("the signed PAM manifest has no issuedAtUnix");
            goto done;
        }
        if (!u64_of(object, "expiresAtUnix", &expires)) {
            error = pam_strdup("the signed PAM manifest has no expiresAtUnix");
            goto done;
        }
        if (issued == 0 || expires <= issued || expires - issued > MAX_VALIDITY_SECONDS) {
            error = pam_strdup("the signed PAM manifest has an invalid freshness window");
            goto done;
        }
        uint64_t limit = moment > UINT64_MAX - CLOCK_SKEW_SECONDS ? UINT64_MAX : moment + CLOCK_SKEW_SECONDS;
        if (issued > limit) {
            error = pam_strdup("the signed PAM manifest was issued in the future");
            goto done;
        }
        if (expires <= moment) {
            error = pam_format("the signed PAM manifest of %s has expired; set %s to install a chosen release", release,
                               VERSION_ENV);
            goto done;
        }
    }
    const pj_value *artifact = pj_get(object, "artifact");
    if (!artifact || artifact->kind != PJ_OBJECT) {
        error = pam_strdup("the signed PAM manifest has no artifact");
        goto done;
    }
    const char *sha256 = text_of(artifact, "sha256", &sha256_length);
    if (!sha256 || !is_sha256(sha256, sha256_length)) {
        error = pam_strdup("the signed PAM manifest has no artifact SHA-256");
        goto done;
    }
    uint64_t bytes;
    if (!u64_of(artifact, "bytes", &bytes) || bytes < 1 || bytes > MAX_ARCHIVE_BYTES) {
        error = pam_strdup("the signed PAM manifest has an invalid artifact size");
        goto done;
    }
    const char *path = text_of(artifact, "path", &path_length);
    if (!path || !same_text(path, path_length, "files/candidate.tar.gz")) {
        error = pam_strdup("the signed PAM manifest does not describe the release archive");
        goto done;
    }
    memcpy(authorization->sha256, sha256, 65);
    authorization->bytes = bytes;
done:
    free(signature_text);
    pj_document_free(&document);
    return error;
}

char *pam_verify_pam_archive(const char *archive, const pam_authorization *authorization) {
    uint64_t total = 0;
    char digest[65];
    int fd = open(archive, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        char *reason = pam_os_error(errno);
        char *message = pam_format("cannot read the PAM archive: %s", reason);
        free(reason);
        return message;
    }
    close(fd);
    char *error = pam_hash_file(archive, &total, digest);
    if (error) return error;
    if (total != authorization->bytes || strcmp(digest, authorization->sha256) != 0) {
        return pam_format("the PAM archive does not match its signed manifest (expected %llu bytes with SHA-256 %s, got "
                          "%llu bytes with %s); nothing was installed",
                          (unsigned long long)authorization->bytes, authorization->sha256, (unsigned long long)total,
                          digest);
    }
    return NULL;
}

/* ---- downloads ---------------------------------------------------------------------------------- */

static char *redirect_location(const char *current, const char *location) {
    if (strstr(location, "://")) return pam_strdup(location);
    const char *separator = strstr(current, "://");
    if (!separator) return NULL;
    const char *rest = separator + 3;
    size_t authority = strcspn(rest, "/?#");
    if (location[0] == '/' && location[1] == '/')
        return pam_format("%.*s:%s", (int)(separator - current), current, location);
    if (location[0] == '/')
        return pam_format("%.*s%.*s%s", (int)(separator + 3 - current), current, (int)authority, rest, location);
    return NULL;
}

char *pam_download(pam_http_client *client, const char *url, uint64_t limit, const char *file, pam_buf *memory) {
    if (!client) return pam_format("cannot download %s: no HTTP client (libcurl) is available", url);
    char *current = pam_strdup(url);
    pam_http_response response = {0};
    bool have = false;
    for (int redirects = 0;; redirects++) {
        if (!pam_starts_with(current, "https://")) {
            free(current);
            return pam_format("cannot download %s: https required", url);
        }
        pam_http_request request = pam_http_get(current);
        request.connect_timeout_ms = CONNECT_TIMEOUT_MS;
        request.read_timeout_ms = STALL_TIMEOUT_MS;
        char *error = NULL;
        if (client->send(client, &request, NULL, NULL, NULL, &response, &error) != 0) {
            char *message = pam_format("cannot download %s: %s", url, error);
            free(error);
            free(current);
            return message;
        }
        uint16_t status = response.status;
        const char *location = pam_http_response_header(&response, "location");
        if (status >= 300 && status < 400 && location) {
            if (redirects == 3) {
                pam_http_response_free(&response);
                free(current);
                return pam_format("cannot download %s: too many redirects", url);
            }
            char *next = redirect_location(current, location);
            pam_http_response_free(&response);
            free(current);
            if (!next) return pam_format("cannot download %s: invalid redirect location", url);
            current = next;
            continue;
        }
        if (status < 200 || status >= 300) {
            pam_http_response_free(&response);
            free(current);
            return pam_format("cannot download %s: http status: %u", url, status);
        }
        have = true;
        break;
    }
    free(current);
    (void)have;
    int fd = -1;
    if (file) {
        fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (fd < 0) {
            char *reason = pam_os_error(errno);
            char *message = pam_format("cannot create %s: %s", file, reason);
            free(reason);
            pam_http_response_free(&response);
            return message;
        }
    }
    uint64_t written = 0;
    char *message = NULL;
    uint8_t *buffer = pam_xmalloc(64 * 1024);
    while (written <= limit) {
        uint64_t room = limit + 1 - written;
        char *reason = NULL;
        long count = pam_http_body_read(response.body, buffer, room < 64 * 1024 ? (size_t)room : 64 * 1024, &reason);
        if (count < 0) {
            message = pam_format("the download of %s was interrupted: %s", url, reason);
            free(reason);
            break;
        }
        if (count == 0) break;
        if (fd >= 0) {
            size_t done = 0;
            while (done < (size_t)count) {
                ssize_t n = write(fd, buffer + done, (size_t)count - done);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) {
                    char *why = pam_os_error(n < 0 ? errno : EIO);
                    message = pam_format("the download of %s was interrupted: %s", url, why);
                    free(why);
                    break;
                }
                done += (size_t)n;
            }
            if (message) break;
        } else {
            pam_buf_append(memory, buffer, (size_t)count);
        }
        written += (uint64_t)count;
    }
    free(buffer);
    if (fd >= 0) close(fd);
    pam_http_response_free(&response);
    if (!message && written > limit) message = pam_format("%s is larger than expected", url);
    return message;
}

/* ---- installing -------------------------------------------------------------------------------------- */

static char *layout_root(void) {
    const char *install = getenv("PAM_INSTALL_DIR");
    char *root;
    if (install) {
        root = pam_strdup(install);
    } else {
        const char *data = getenv("XDG_DATA_HOME");
        const char *home = getenv("HOME");
        if (data) root = pam_path_join(data, "pam");
        else if (home) root = pam_path_join3(home, ".local/share", "pam");
        else return NULL;
    }
    if (!pam_path_is_absolute(root)) {
        free(root);
        return NULL;
    }
    return root;
}

static bool runnable(const char *release) {
    if (pam_is_symlink(release) || !pam_is_dir(release)) return false;
    char *binary = pam_path_join(release, "bin/pam-run");
    bool ok = pam_is_file(binary);
    free(binary);
    return ok;
}

char *pam_check_identity(const char *directory, const char *release) {
    char *program = pam_path_join(directory, "bin/pam-run");
    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC) != 0) {
        free(program);
        return pam_strdup("cannot start the unpacked PAM runtime: pipe failed");
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, pipes[1], 1);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {program, "--version", NULL};
    pid_t child;
    int code = posix_spawn(&child, program, &actions, pam_spawn_attributes(), argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(pipes[1]);
    free(program);
    if (code) {
        close(pipes[0]);
        char *reason = pam_os_error(code);
        char *message = pam_format("cannot start the unpacked PAM runtime: %s", reason);
        free(reason);
        return message;
    }
    uint64_t started = pam_monotonic_ms();
    int status = 0;
    for (;;) {
        pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child) break;
        if (pam_monotonic_ms() - started > IDENTITY_TIMEOUT_MS) {
            kill(child, SIGKILL); /* our own child, by its exact pid */
            waitpid(child, &status, 0);
            close(pipes[0]);
            return pam_strdup("the unpacked PAM runtime did not report its version");
        }
        pam_sleep_ms(50);
    }
    char output[4096];
    size_t have = 0;
    fcntl(pipes[0], F_SETFL, O_NONBLOCK);
    while (have < sizeof output) {
        ssize_t count = read(pipes[0], output + have, sizeof output - have);
        if (count <= 0) break;
        have += (size_t)count;
    }
    close(pipes[0]);
    /* read_to_string leaves the text empty when it is not UTF-8; then
     * lines().next(): up to '\n', without the "\r" of a "\r\n". */
    size_t used = pam_utf8_valid((const uint8_t *)output, have) ? have : 0;
    const char *line_end = memchr(output, '\n', used);
    size_t first_length = line_end ? (size_t)(line_end - output) : used;
    if (line_end && first_length && output[first_length - 1] == '\r') first_length--;
    const char *version = release;
    while (*version == 'v') version++;
    char *expected = pam_format("pam %s", version);
    size_t start, end;
    pam_trim(output, first_length, &start, &end);
    bool success = WIFEXITED(status) && WEXITSTATUS(status) == 0 && used > 0 && end - start == strlen(expected) &&
                   !memcmp(output + start, expected, end - start);
    char *error = NULL;
    if (!success) {
        pam_buf shown = {0};
        pam_buf_append_str(&shown, "the unpacked PAM runtime reports ");
        pam_buf_debug_str(&shown, used ? output : "", used ? first_length : 0);
        pam_buf_append_str(&shown, ", expected ");
        pam_buf_debug_str(&shown, expected, strlen(expected));
        error = pam_buf_take_string(&shown);
    }
    free(expected);
    return error;
}

static char *activate(const char *release_directory, const char *link) {
    char *parent = pam_path_parent(link);
    if (!parent) return pam_strdup("the pam link has no folder");
    int code = pam_mkdir_all(parent, 0777);
    if (code) {
        char *reason = pam_os_error(code);
        char *message = pam_format("cannot create %s: %s", parent, reason);
        free(reason);
        free(parent);
        return message;
    }
    if (pam_exists(link) && !pam_is_symlink(link)) {
        free(parent);
        return pam_format("refusing to replace %s, which is not a symlink", link);
    }
    char name[64];
    snprintf(name, sizeof name, ".pam.next.%d.tmp", (int)getpid());
    char *next = pam_path_join(parent, name);
    free(parent);
    unlink(next);
    char *target = pam_path_join(release_directory, "bin/pam-run");
    char *error = NULL;
    if (symlink(target, next) != 0 || rename(next, link) != 0) {
        char *reason = pam_os_error(errno);
        error = pam_format("cannot link %s: %s", link, reason);
        free(reason);
        unlink(next);
    }
    free(target);
    free(next);
    return error;
}

static char *latest_release(pam_http_client *client, char **release) {
    pam_buf metadata = {0};
    char *error = pam_download(client, "https://api.github.com/repos/" REPOSITORY "/releases/latest",
                               MAX_METADATA_BYTES, NULL, &metadata);
    if (error) {
        pam_buf_free(&metadata);
        return error;
    }
    pj_document document;
    pj_parse(metadata.data, metadata.length, &document);
    const pj_value *tag = document.code == PJ_OK && document.root->kind == PJ_OBJECT
                              ? pj_get(document.root, "tag_name")
                              : NULL;
    if (tag && tag->kind == PJ_STRING) *release = pam_strndup(tag->string.text, tag->string.length);
    else error = pam_strdup("GitHub sent no latest PAM release");
    pj_document_free(&document);
    pam_buf_free(&metadata);
    return error;
}

char *pam_install_pam(const char *link, char **installed) {
    pam_target target;
    if (!pam_target_current(&target)) return pam_strdup("PAM publishes no runtime for this system");
    char *root = layout_root();
    if (!root) return pam_strdup("HOME is not set");
    pam_http_client *client = pam_http_client_new();
    char *release = NULL, *error = NULL, *destination = NULL, *archive_url = NULL;
    int64_t now = -1;
    const char *chosen = getenv(VERSION_ENV);
    if (chosen) {
        release = pam_strdup(chosen);
    } else {
        error = latest_release(client, &release);
        now = (int64_t)time(NULL);
    }
    if (!error && !pam_valid_release(release)) {
        char *shown = pam_debug_str(release);
        error = pam_format("%s is not a PAM release tag (vMAJOR.MINOR.PATCH)", shown);
        free(shown);
    }
    pam_authorization authorization;
    char *base = NULL;
    if (!error) {
        base = pam_format("https://github.com/%s/releases/download/%s", REPOSITORY, release);
        char *manifest_url = pam_format("%s/pam-%s-%s.update.json", base, release, target.name);
        pam_buf manifest = {0};
        error = pam_download(client, manifest_url, MAX_MANIFEST_BYTES, NULL, &manifest);
        free(manifest_url);
        if (!error)
            error = pam_authorize_manifest(manifest.data, manifest.length, pam_signing_identities,
                                           pam_signing_identity_count, release, target, now, &authorization);
        pam_buf_free(&manifest);
    }
    if (!error) {
        archive_url = pam_format("%s/pam-%s-%s.tar.gz", base, release, target.name);
        char *folder = pam_format("%s-%s", release, target.name);
        destination = pam_path_join(root, folder);
        free(folder);
        char *description = pam_format(
            "No PHP was found. PAM Desktop can install the PAM runtime %s for %s (%llu MB):\n  from      %s\n  "
            "verified  Ed25519-signed release manifest, signing identity %s\n  into      %s\n  linked as %s",
            release, target.name, (unsigned long long)((authorization.bytes + (1u << 20) - 1) >> 20), archive_url,
            pam_signing_identities[0], destination, link);
        error = pam_consent(description);
        free(description);
    }
    if (!error) {
        int code = pam_mkdir_all(root, 0777);
        if (code) {
            char *reason = pam_os_error(code);
            error = pam_format("cannot create %s: %s", root, reason);
            free(reason);
        }
    }
    if (!error && !runnable(destination)) {
        char *name = pam_format(".%s-%s.installing-%d", release, target.name, (int)getpid());
        char *stage = pam_path_join(root, name);
        free(name);
        pam_remove_dir_all(stage);
        if (mkdir(stage, 0700) != 0) {
            char *reason = pam_os_error(errno);
            error = pam_format("cannot create %s: %s", stage, reason);
            free(reason);
        } else {
            char *archive = pam_path_join(stage, "pam.tar.gz");
            fprintf(stderr, "pam-desktop: downloading %s\n", archive_url);
            error = pam_download(client, archive_url, authorization.bytes, archive, NULL);
            if (!error) error = pam_verify_pam_archive(archive, &authorization);
            char *folder = pam_format("pam-%s-%s", release, target.name);
            if (!error) error = pam_extract_pam_archive(archive, stage, folder);
            char *extracted = pam_path_join(stage, folder);
            if (!error) error = pam_check_identity(extracted, release);
            if (!error && (pam_exists(destination) || pam_is_symlink(destination))) {
                int code = pam_remove_dir_all(destination);
                if (code) {
                    char *reason = pam_os_error(code);
                    error = pam_format("cannot replace the incomplete %s: %s", destination, reason);
                    free(reason);
                }
            }
            if (!error && rename(extracted, destination) != 0) {
                char *reason = pam_os_error(errno);
                error = pam_format("cannot install PAM into %s: %s", destination, reason);
                free(reason);
            }
            free(extracted);
            free(folder);
            free(archive);
        }
        pam_remove_dir_all(stage);
        free(stage);
    }
    if (!error) error = activate(destination, link);
    if (!error) {
        fprintf(stderr, "pam-desktop: installed the PAM runtime %s at %s\n", release, destination);
        *installed = pam_strdup(link);
    }
    if (client) client->destroy(client);
    free(root);
    free(release);
    free(base);
    free(archive_url);
    free(destination);
    return error;
}

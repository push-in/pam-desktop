#define _GNU_SOURCE
#include "bundle.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "manifest.h"
#include "process.h"
#include "util.h"

#define MAX_MANIFEST_BYTES (10u * 1024u * 1024u)

/* ---- the manifest's shape (serde derive, unknown fields ignored) -------------- */

static const pjs_field updates_fields[] = {
    {.name = "endpoint", .type = PJS_STRING},
    {.name = "publicKey", .type = PJS_STRING},
    {.name = "channel", .type = PJS_STRING},
    {.name = "policy", .type = PJS_STRING},
};
static const pjs_struct updates_shape = {"BundleUpdates", updates_fields, 4, false};
static const pjs_field application_fields[] = {
    {.name = "identifier", .type = PJS_STRING},
    {.name = "name", .type = PJS_STRING},
    {.name = "version", .type = PJS_STRING},
    {.name = "build", .type = PJS_STRING, .has_default = true},
    {.name = "description", .type = PJS_STRING, .has_default = true},
    {.name = "publisher", .type = PJS_STRING, .has_default = true},
    {.name = "category", .type = PJS_STRING, .has_default = true},
    {.name = "updates", .type = PJS_STRUCT, .optional = true, .has_default = true, .nested = &updates_shape},
};
static const pjs_struct application_shape = {"BundleApplication", application_fields, 8, false};
static const pjs_field runtime_fields[] = {
    {.name = "pamDesktop", .type = PJS_STRING},
    {.name = "php", .type = PJS_STRING},
    {.name = "phpBinary", .type = PJS_STRING},
};
static const pjs_struct runtime_shape = {"BundleRuntime", runtime_fields, 3, false};
static const pjs_field target_fields[] = {
    {.name = "operatingSystem", .type = PJS_STRING},
    {.name = "architecture", .type = PJS_STRING},
    {.name = "abi", .type = PJS_STRING},
};
static const pjs_struct target_shape = {"BundleTarget", target_fields, 3, false};
static const pjs_field file_fields[] = {
    {.name = "path", .type = PJS_STRING},
    {.name = "bytes", .type = PJS_U64},
    {.name = "sha256", .type = PJS_STRING},
};
static const pjs_struct file_shape = {"BundleFile", file_fields, 3, false};
static const pjs_field manifest_fields[] = {
    {.name = "schemaVersion", .type = PJS_U8},
    {.name = "application", .type = PJS_STRUCT, .nested = &application_shape},
    {.name = "project", .type = PJS_STRING},
    {.name = "entry", .type = PJS_STRING},
    {.name = "launcher", .type = PJS_STRING},
    {.name = "runtime", .type = PJS_STRUCT, .nested = &runtime_shape},
    {.name = "target", .type = PJS_STRUCT, .nested = &target_shape},
    {.name = "sourceDateEpoch", .type = PJS_U64},
    {.name = "files", .type = PJS_VEC_STRUCT, .nested = &file_shape},
};
const pjs_struct pam_bundle_manifest_shape = {"BundleManifest", manifest_fields, 9, false};

/* A field of a checked struct: positional (an array) or by name (last wins). */
static const pj_value *field(const pj_value *object, const pjs_struct *shape, const char *name) {
    if (object->kind == PJ_ARRAY) {
        for (size_t index = 0; index < shape->count; index++) {
            if (!strcmp(shape->fields[index].name, name))
                return index < object->array.count ? object->array.items[index] : NULL;
        }
        return NULL;
    }
    /* serde derive takes the first occurrence and rejects a second one, so
     * a checked object has each field once. */
    return pj_get(object, name);
}

static char *text_field(const pj_value *object, const pjs_struct *shape, const char *name) {
    const pj_value *value = field(object, shape, name);
    return value && value->kind == PJ_STRING ? pam_strndup(value->string.text, value->string.length) : pam_strdup("");
}

void pam_bundle_manifest_free(pam_bundle_manifest *manifest) {
    free(manifest->identifier);
    free(manifest->name);
    free(manifest->version);
    free(manifest->project);
    free(manifest->entry);
    free(manifest->launcher);
    free(manifest->php_binary);
    for (size_t index = 0; index < manifest->file_count; index++) {
        free(manifest->files[index].path);
        free(manifest->files[index].sha256);
    }
    free(manifest->files);
    memset(manifest, 0, sizeof *manifest);
}

static void extract(const pj_value *root, pam_bundle_manifest *manifest) {
    const pjs_struct *shape = &pam_bundle_manifest_shape;
    manifest->schema_version = (uint8_t)field(root, shape, "schemaVersion")->u;
    const pj_value *application = field(root, shape, "application");
    manifest->identifier = text_field(application, &application_shape, "identifier");
    manifest->name = text_field(application, &application_shape, "name");
    manifest->version = text_field(application, &application_shape, "version");
    manifest->project = text_field(root, shape, "project");
    manifest->entry = text_field(root, shape, "entry");
    manifest->launcher = text_field(root, shape, "launcher");
    manifest->php_binary = text_field(field(root, shape, "runtime"), &runtime_shape, "phpBinary");
    const pj_value *files = field(root, shape, "files");
    manifest->file_count = files->array.count;
    manifest->files = pam_xcalloc(files->array.count ? files->array.count : 1, sizeof *manifest->files);
    for (size_t index = 0; index < files->array.count; index++) {
        const pj_value *file = files->array.items[index];
        manifest->files[index].path = text_field(file, &file_shape, "path");
        manifest->files[index].bytes = field(file, &file_shape, "bytes")->u;
        manifest->files[index].sha256 = text_field(file, &file_shape, "sha256");
    }
}

/* ---- files and digests ------------------------------------------------------------ */

static char *display(const char *path) {
    pam_buf buffer = {0};
    pam_buf_utf8_lossy(&buffer, (const uint8_t *)path, strlen(path));
    return pam_buf_take_string(&buffer);
}

static char *io_message(const char *format, const char *path, int code) {
    char *shown = path ? display(path) : NULL;
    char *reason = pam_os_error(code);
    char *message = shown ? pam_format(format, shown, reason) : pam_format(format, reason);
    free(shown);
    free(reason);
    return message;
}

char *pam_hash_file(const char *path, uint64_t *bytes, char digest[65]) {
    int fd = pam_open(path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return io_message("cannot open %s: %s", path, errno);
    pam_sha256_ctx context;
    pam_sha256_init(&context);
    uint8_t *buffer = pam_xmalloc(128 * 1024);
    uint64_t total = 0;
    for (;;) {
        ssize_t count = read(fd, buffer, 128 * 1024);
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            int code = errno;
            free(buffer);
            close(fd);
            return io_message("cannot hash %s: %s", path, code);
        }
        pam_sha256_update(&context, buffer, (size_t)count);
        total += (uint64_t)count;
    }
    free(buffer);
    close(fd);
    uint8_t raw[32];
    pam_sha256_final(&context, raw);
    pam_hex_lower(raw, 32, digest);
    if (bytes) *bytes = total;
    return NULL;
}

char *pam_verify_file_hash(const char *path, const char *expected) {
    char digest[65];
    char *error = pam_hash_file(path, NULL, digest);
    if (error) return error;
    if (strcmp(digest, expected) != 0) {
        char *shown = display(path);
        error = pam_format("SHA-256 mismatch for %s", shown);
        free(shown);
    }
    return error;
}

/* Path::components() of a Unix path are all Normal. */
static bool normal_components(const char *path) {
    if (path[0] == '/') return false;
    size_t at = 0, length = strlen(path);
    bool first = true;
    while (at < length) {
        size_t start = at;
        while (at < length && path[at] != '/') at++;
        size_t size = at - start;
        if (size == 2 && path[start] == '.' && path[start + 1] == '.') return false;
        /* "." is skipped except as the first component (CurDir). */
        if (size == 1 && path[start] == '.' && first) return false;
        if (size) first = false;
        while (at < length && path[at] == '/') at++;
    }
    return true;
}

char *pam_validate_relative_path(const char *path, const char *label) {
    if (!*path || !normal_components(path)) return pam_format("%s must be a normalized relative path", label);
    return NULL;
}

typedef struct entry {
    char *relative;
    char *path;
} entry;

typedef struct entry_list {
    entry *items;
    size_t count, capacity;
} entry_list;

static void entries_free(entry_list *list) {
    for (size_t index = 0; index < list->count; index++) {
        free(list->items[index].relative);
        free(list->items[index].path);
    }
    free(list->items);
    memset(list, 0, sizeof *list);
}

static char *visit(const char *root, const char *directory, entry_list *list) {
    errno = 0;
    char **names = pam_list_dir(directory);
    if (!names) return io_message("cannot read bundle directory %s: %s", directory, errno ? errno : EIO);
    char *error = NULL;
    for (char **name = names; *name; name++) {
        char *path = pam_path_join(directory, *name);
        enum { KIND_LINK, KIND_DIR, KIND_FILE, KIND_OTHER } type;
        char *portable = NULL;
        struct stat status;
        if (pam_lstat(path, &status) != 0) {
            error = io_message("cannot inspect %s: %s", path, errno);
            free(path);
            break;
        }
        type = S_ISLNK(status.st_mode) ? KIND_LINK : S_ISDIR(status.st_mode) ? KIND_DIR : S_ISREG(status.st_mode) ? KIND_FILE : KIND_OTHER;
        if (type == KIND_LINK) {
            char *shown = display(path);
            error = pam_format("bundle contains a symbolic link: %s", shown);
            free(shown);
        } else if (type == KIND_DIR) {
            error = visit(root, path, list);
        } else if (type == KIND_FILE) {
            size_t root_length = strlen(root);
            const char *relative = path + root_length;
            while (*relative == '/' || *relative == PAM_PATH_SEPARATOR) relative++;
            portable = pam_strdup(relative); /* `\\` as `/`, as Rust replaces it */
            for (char *c = portable; *c; c++)
                if (*c == '\\') *c = '/';
            relative = portable;
            if (strcmp(relative, PAM_BUNDLE_MANIFEST) != 0) {
                if (!pam_utf8_valid((const uint8_t *)relative, strlen(relative))) {
                    char *shown = display(path);
                    error = pam_format("bundle path is not valid UTF-8: %s", shown);
                    free(shown);
                } else {
                    if (list->count == list->capacity) {
                        list->capacity = list->capacity ? list->capacity * 2 : 64;
                        list->items = pam_xrealloc(list->items, list->capacity * sizeof *list->items);
                    }
                    list->items[list->count].relative = pam_strdup(relative);
                    list->items[list->count].path = path;
                    list->count++;
                    path = NULL;
                }
            }
        } else {
            char *shown = display(path);
            error = pam_format("bundle contains a special file: %s", shown);
            free(shown);
        }
        free(portable);
        free(path);
        if (error) break;
    }
    pam_string_list_free(names);
    return error;
}

static int compare_entries(const void *left, const void *right) {
    return strcmp(((const entry *)left)->relative, ((const entry *)right)->relative);
}

static char *bundle_files(const char *root, entry_list *list) {
    memset(list, 0, sizeof *list);
    char *error = visit(root, root, list);
    if (error) {
        entries_free(list);
        return error;
    }
    /* `sort_by` is stable; relative paths are unique. */
    qsort(list->items, list->count, sizeof *list->items, compare_entries);
    return NULL;
}

/* ---- reading and verifying ---------------------------------------------------------- */

char *pam_bundle_read_manifest(const char *root, pam_bundle_manifest *manifest) {
    memset(manifest, 0, sizeof *manifest);
    char *path = pam_path_join(root, PAM_BUNDLE_MANIFEST);
    struct stat status;
    if (pam_lstat(path, &status) != 0) {
        char *error = io_message("cannot open the bundle manifest: %s", NULL, errno);
        free(path);
        return error;
    }
    if (!S_ISREG(status.st_mode) || (uint64_t)status.st_size > MAX_MANIFEST_BYTES) {
        free(path);
        return pam_strdup("the bundle manifest is not a regular file within the size limit");
    }
    pam_buf bytes = {0};
    int code = pam_read_file(path, SIZE_MAX, &bytes);
    free(path);
    if (code) {
        pam_buf_free(&bytes);
        return io_message("cannot read the bundle manifest: %s", NULL, code);
    }
    pj_document document;
    char *reason = pjs_parse(bytes.data, bytes.length, &pam_bundle_manifest_shape, &document);
    if (reason) {
        char *error = pam_format("invalid bundle manifest: %s", reason);
        free(reason);
        pj_document_free(&document);
        pam_buf_free(&bytes);
        return error;
    }
    extract(document.root, manifest);
    pj_document_free(&document);
    pam_buf_free(&bytes);
    char *error = NULL;
    if (manifest->schema_version != PAM_BUNDLE_SCHEMA_VERSION) {
        error = pam_format("bundle manifest schema %u is unsupported; expected %d", manifest->schema_version,
                           PAM_BUNDLE_SCHEMA_VERSION);
    }
    if (!error) error = pam_validate_identifier(manifest->identifier);
    if (!error) error = pam_validate_version(manifest->version);
    if (!error) error = pam_validate_relative_path(manifest->project, "bundle project");
    if (!error) error = pam_validate_relative_path(manifest->entry, "bundle entry");
    if (!error) error = pam_validate_relative_path(manifest->launcher, "bundle launcher");
    if (error) pam_bundle_manifest_free(manifest);
    return error;
}

char *pam_bundle_verify(const char *root, pam_bundle_manifest *manifest) {
    char *error = pam_bundle_read_manifest(root, manifest);
    if (error) return error;
    size_t count = manifest->file_count;
    bool *claimed = pam_xcalloc(count ? count : 1, sizeof *claimed);
    for (size_t index = 0; index < count && !error; index++) {
        error = pam_validate_relative_path(manifest->files[index].path, "bundle file");
        for (size_t at = 0; !error && at < index; at++) {
            if (!strcmp(manifest->files[at].path, manifest->files[index].path)) {
                char *quoted = pam_debug_str(manifest->files[index].path);
                error = pam_format("bundle manifest path %s is duplicated", quoted);
                free(quoted);
            }
        }
    }
    entry_list actual = {0};
    if (!error) error = bundle_files(root, &actual);
    if (!error && actual.count != count) error = pam_strdup("bundle contents do not match its manifest");
    for (size_t index = 0; !error && index < actual.count; index++) {
        const entry *item = &actual.items[index];
        size_t at = 0;
        while (at < count && (claimed[at] || strcmp(manifest->files[at].path, item->relative))) at++;
        if (at == count) {
            error = pam_format("bundle contains an undeclared file: %s", item->relative);
            break;
        }
        claimed[at] = true;
        struct stat status;
        if (stat(item->path, &status) != 0) {
            char *reason = pam_os_error(errno);
            error = pam_format("cannot inspect bundle file %s: %s", item->relative, reason);
            free(reason);
            break;
        }
        if ((uint64_t)status.st_size != manifest->files[at].bytes) {
            error = pam_format("bundle file size mismatch: %s", item->relative);
            break;
        }
        error = pam_verify_file_hash(item->path, manifest->files[at].sha256);
    }
    if (!error) {
        for (size_t at = 0; at < count; at++) {
            if (!claimed[at]) {
                error = pam_strdup("bundle is missing files declared by its manifest");
                break;
            }
        }
    }
    entries_free(&actual);
    free(claimed);
    if (error) pam_bundle_manifest_free(manifest);
    return error;
}

char *pam_bundle_runtime_directory(const char *root) {
    if (pam_path_has_extension(root, "app")) return pam_path_join(root, "Contents/Resources/runtime");
    return pam_strdup(root);
}

/* ---- the installed bundle ------------------------------------------------------------- */

void pam_installed_free(pam_installed *installed) {
    free(installed->root);
    free(installed->launcher);
    memset(installed, 0, sizeof *installed);
}

static const char *variable(const char *name) {
    const char *value = pam_env(name);
    return value && *value ? value : NULL;
}

/* Path::strip_prefix by components. */
static char *strip_prefix(const char *path, const char *prefix) {
    size_t length = strlen(prefix);
    while (length > 1 && prefix[length - 1] == '/') length--;
    if (strncmp(path, prefix, length) != 0) return NULL;
    if (path[length] != '/' && path[length] != 0 && !(length == 1 && prefix[0] == '/')) return NULL;
    const char *rest = path + length;
    while (*rest == '/') rest++;
    return pam_strdup(rest);
}

bool pam_installed_discover(const char *application_id, pam_installed *installed) {
    memset(installed, 0, sizeof *installed);
    const char *configured = variable("PAM_DESKTOP_UPDATE_ROOT");
    if (!configured) configured = variable("PAM_DESKTOP_BUNDLE_ROOT");
    char *candidate = NULL;
    if (configured) {
        candidate = pam_strdup(configured);
    } else {
        char *executable = pam_current_exe();
        char *bin = executable ? pam_path_parent(executable) : NULL;
        candidate = bin ? pam_path_parent(bin) : NULL;
        free(executable);
        free(bin);
    }
    if (!candidate) return false;
    char *root = pam_canonicalize(candidate);
    free(candidate);
    if (!root) return false;
    char *runtime = pam_bundle_runtime_directory(root);
    pam_bundle_manifest manifest;
    char *error = pam_bundle_read_manifest(runtime, &manifest);
    free(runtime);
    if (error) {
        free(error);
        free(root);
        return false;
    }
    bool ours = strcmp(manifest.identifier, application_id) == 0;
    pam_bundle_manifest_free(&manifest);
    if (!ours) {
        free(root);
        return false;
    }
    installed->root = root;
    const char *launcher = variable("PAM_DESKTOP_LAUNCHER");
    if (launcher) {
        char *resolved = pam_canonicalize(launcher);
        if (resolved) installed->launcher = strip_prefix(resolved, root);
        free(resolved);
    }
    return true;
}

/* ---- the launcher of a Windows bundle ------------------------------------------------------ */

static char **string_array(size_t count) { return pam_xcalloc(count + 1, sizeof(char *)); }

bool pam_launch_for_executable(const char *executable, char *const *arguments, size_t count, pam_launch *launch) {
    memset(launch, 0, sizeof *launch);
    size_t name_length;
    const char *name = pam_path_file_name(executable, &name_length);
    if (!name) return false;
    /* file_stem: the name without its last extension (".x" keeps the dot). */
    size_t stem = name_length;
    for (size_t index = name_length; index-- > 1;) {
        if (name[index] == '.') {
            stem = index;
            break;
        }
    }
    if (stem == strlen("pam-desktop") && !strncmp(name, "pam-desktop", stem)) return false;
    char *bin = pam_path_parent(executable);
    char *root = bin ? pam_path_parent(bin) : NULL;
    size_t bin_name_length = 0;
    const char *bin_name = bin ? pam_path_file_name(bin, &bin_name_length) : NULL;
    bool ok = root && bin_name && bin_name_length == 3 && !strncmp(bin_name, "bin", 3);
    pam_bundle_manifest manifest = {0};
    char *relative = NULL;
    if (ok) {
        char *error = pam_bundle_read_manifest(root, &manifest);
        if (error) {
            free(error);
            ok = false;
        }
    }
    if (ok) {
        relative = strip_prefix(executable, root);
        ok = relative && pam_utf8_valid((const uint8_t *)relative, strlen(relative)) &&
             !strcmp(manifest.launcher, relative);
    }
    if (ok) {
        char *project = pam_path_join(root, manifest.project);
        char *wrapper = pam_path_join3(root, "bin", PAM_PHP_WRAPPER);
        char *php;
        if (pam_is_file(wrapper)) {
            php = wrapper;
        } else {
            free(wrapper);
            php = pam_path_join3(root, PAM_PHP_BIN, manifest.php_binary);
        }
        char *ini = pam_path_join(root, PAM_PHP_INI);
        char *extensions = pam_path_join(root, PAM_PHP_EXTENSIONS);
        launch->environment = string_array(9);
        size_t at = 0;
        launch->environment[at++] = pam_strdup("PAM_DESKTOP_BUNDLE=1");
        launch->environment[at++] = pam_format("PAM_DESKTOP_BUNDLE_ROOT=%s", root);
        launch->environment[at++] = pam_format("PAM_DESKTOP_LAUNCHER=%s", executable);
        launch->environment[at++] = pam_format("PAM_DESKTOP_PHP=%s", php);
        launch->environment[at++] = pam_format("PHPRC=%s", ini);
        launch->environment[at++] = pam_strdup("PHP_INI_SCAN_DIR=");
        launch->environment[at++] = pam_format("%s=%s", PAM_PHP_EXTENSION_DIR_VARIABLE, extensions);
        if (count > 0 && !pam_env("PAM_DESKTOP_LAUNCH_URL"))
            launch->environment[at++] = pam_format("PAM_DESKTOP_LAUNCH_URL=%s", arguments[0]);
#ifdef _WIN32
        launch->program = pam_path_join3(root, "bin", "pam-desktop.exe");
#else
        launch->program = pam_path_join3(root, "bin", "pam-desktop");
#endif
        launch->arguments = string_array(2);
        launch->arguments[0] = pam_strdup("run");
        launch->arguments[1] = pam_strdup(project);
        launch->directory = project;
        free(php);
        free(ini);
        free(extensions);
    }
    pam_bundle_manifest_free(&manifest);
    free(relative);
    free(bin);
    free(root);
    return ok;
}

int pam_launch_run(pam_launch *launch) {
    const char *arguments[] = {launch->arguments[0], launch->arguments[1], NULL};
    pam_command command = {.program = launch->program,
                           .arguments = arguments,
                           .directory = launch->directory,
                           .environment = (const char *const *)launch->environment};
    pam_process *child = NULL;
    int code = pam_process_spawn(&command, &child);
    if (code) {
        char *reason = pam_os_error(code);
        fprintf(stderr, "pam-desktop: cannot start %s: %s\n", launch->program, reason);
        free(reason);
        return 1;
    }
    pam_exit status;
    pam_process_wait(child, UINT64_MAX, &status);
    pam_process_free(child);
    /* ExitCode::from(u8): a code outside 0..=255 is a failure. */
    return status.exited && status.code >= 0 && status.code <= 255 ? status.code : 1;
}

void pam_launch_free(pam_launch *launch) {
    free(launch->program);
    pam_string_list_free(launch->arguments);
    free(launch->directory);
    pam_string_list_free(launch->environment);
    memset(launch, 0, sizeof *launch);
}

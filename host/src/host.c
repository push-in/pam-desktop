#define _GNU_SOURCE
#include "host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bundle.h"
#include "dev_links.h"
#include "paths.h"
#include "runtime_install.h"
#include "secure_storage.h"
#include "sqlite_module.h"
#include "updater.h"
#include "updates_module.h"
#include "util.h"
#include "websocket_module.h"
#include "windows_php.h"

static int usage(void) {
    fprintf(stderr,
            "PAM Desktop %s\n\nusage:\n  pam-desktop init [directory]          write the files of a new application\n"
            "  pam-desktop dev [app] [url] [--yes]   run with hot reload (default: current directory)\n"
            "  pam-desktop run [app] [url] [--yes]   run the application, opened with a link\n"
            "                                        (--yes: install PHP without asking when none is found)\n"
            "  pam-desktop build [app] [options]     bundle the application and build its installers\n"
            "  pam-desktop update-key --output FILE  create the key that signs updates\n"
            "  pam-desktop publish-update [app] ...  sign the update feed of a release\n"
            "  pam-desktop --version\n",
            PAM_DESKTOP_VERSION);
    return 64;
}

static char *lossy(const char *path) {
    pam_buf text = {0};
    pam_buf_utf8_lossy(&text, (const uint8_t *)path, strlen(path));
    return pam_buf_take_string(&text);
}

/* std::env::split_paths: ';' between entries on Windows (an entry may be
 * quoted), ':' elsewhere. Only absolute entries count: a relative one (".",
 * an empty one) would run a php/pam planted in the application's checkout. */
static bool absolute_entry(const char *path) {
#ifdef _WIN32
    bool letter = ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':';
    return (letter && (path[2] == '\\' || path[2] == '/')) || (path[0] == '\\' && path[1] == '\\');
#else
    return path[0] == '/';
#endif
}

static char *on_path(const char *name) {
    const char *paths = getenv("PATH");
    if (!paths) return NULL;
#ifdef _WIN32
    const char separator = ';';
#else
    const char separator = ':';
#endif
    for (const char *at = paths;;) {
        size_t length = 0;
        char *directory = pam_xcalloc(strlen(at) + 1, 1);
        size_t used = 0;
        bool quoted = false;
        for (; at[length] && (quoted || at[length] != separator); length++) {
#ifdef _WIN32
            if (at[length] == '"') {
                quoted = !quoted;
                continue;
            }
#endif
            directory[used++] = at[length];
        }
        if (used && absolute_entry(directory)) {
            char *candidate = pam_path_join(directory, name);
            if (pam_is_file(candidate)) {
                free(directory);
                return candidate;
            }
            free(candidate);
        }
        free(directory);
        if (!at[length]) break;
        at += length + 1;
    }
    return NULL;
}

/* PAM_DESKTOP_PHP naming the php binary itself (php, php.exe, php8.5,
 * php85.exe; any folder) takes the compiled-code cache as `-d` flags like a
 * php found on PATH: the stock CLI ignores PAM_INI_ENTRIES, so pointing at it
 * used to compile the application and the framework on every launch. Other
 * names (a bundle's launcher, `pam`) still get PAM_INI_ENTRIES only. */
static bool php_named(const char *program) {
    const char *name = program;
    for (const char *at = program; *at; at++)
        if (*at == '/' || *at == '\\') name = at + 1;
    if ((name[0] != 'p' && name[0] != 'P') || (name[1] != 'h' && name[1] != 'H') || (name[2] != 'p' && name[2] != 'P'))
        return false;
    const char *rest = name + 3;
    while ((*rest >= '0' && *rest <= '9') || *rest == '.') {
        if (rest[0] == '.' && (rest[1] < '0' || rest[1] > '9')) break;
        rest++;
    }
    if (!*rest) return true;
    const char *exe = ".exe";
    for (int index = 0; index < 4; index++)
        if (rest[index] != exe[index] && rest[index] != exe[index] - 32 * (exe[index] >= 'a')) return false;
    return !rest[4];
}

static char *installed_pam(void) {
    const char *bin = getenv("XDG_BIN_HOME");
    if (bin) return pam_path_join(bin, "pam");
    const char *home = getenv("HOME");
    return home ? pam_path_join3(home, ".local/bin", "pam") : NULL;
}

static char **list_of(const char *first) {
    char **list = pam_xcalloc(2, sizeof *list);
    if (first) list[0] = pam_strdup(first);
    return list;
}

/* pam(path): `pam-run` beside a `pam` when there is one. */
static char *pam_launcher(char *path, char ***arguments) {
    size_t length;
    const char *name = pam_path_file_name(path, &length);
    char *parent = pam_path_parent(path);
    char *launcher = parent ? pam_path_join(parent, "pam-run") : NULL;
    free(parent);
    if (name && length == 3 && !strncmp(name, "pam", 3) && launcher && pam_is_file(launcher)) {
        free(path);
        path = launcher;
    } else {
        free(launcher);
    }
    *arguments = list_of("exec");
    return path;
}

#ifdef _WIN32
/* checked(php): says what keeps it from starting, if anything. */
static char *checked_php(char *php, char ***arguments) {
    char *problem = pam_php_missing_runtime(php);
    if (problem) fprintf(stderr, "pam-desktop: %s\n", problem);
    free(problem);
    *arguments = list_of(NULL);
    return php;
}
#endif

char *pam_php_command(char ***arguments) {
    const char *php = getenv("PAM_DESKTOP_PHP");
    if (php) {
        *arguments = list_of(NULL);
        return pam_strdup(php);
    }
#ifdef _WIN32
    /* PAM has no Windows release: the official PHP of windows.php.net. */
    char *managed = pam_php_installed();
    if (managed) return checked_php(pam_php_update(managed), arguments);
    char *listed = on_path("php.exe");
    if (listed) return checked_php(listed, arguments);
    char *installed_php = NULL;
    char *problem = pam_php_install(&installed_php);
    if (!problem) return checked_php(installed_php, arguments);
    fprintf(stderr,
            "pam-desktop: could not install PHP " PAM_PHP_BRANCH ": %s; install PHP " PAM_PHP_BRANCH
            " (NTS x64) or set PAM_DESKTOP_PHP to its php.exe\n",
            problem);
    free(problem);
    *arguments = list_of(NULL);
    return pam_strdup("php.exe");
#endif
    char *found = on_path("pam");
    if (found) return pam_launcher(found, arguments);
    char *installed = installed_pam();
    if (installed && pam_is_file(installed)) return pam_launcher(installed, arguments);
    found = on_path("php");
    if (found) {
        free(installed);
        *arguments = list_of(NULL);
        return found;
    }
    if (installed) {
        char *link = NULL;
        char *error = pam_install_pam(installed, &link);
        free(link);
        if (error) {
            fprintf(stderr, "pam-desktop: could not install the PAM runtime: %s\n", error);
            fprintf(stderr, "pam-desktop: install PHP 8.5 or PAM, or set PAM_DESKTOP_PHP\n");
            free(error);
        } else if (pam_is_file(installed)) {
            return pam_launcher(installed, arguments);
        }
        free(installed);
    }
    *arguments = list_of(NULL);
    return pam_strdup("php");
}

char **pam_opcache_file_cache(const char *directory) {
    if (!pam_utf8_valid((const uint8_t *)directory, strlen(directory)) || strpbrk(directory, "\"\n\r$") ||
        pam_mkdir_all(directory, 0777) != 0)
        return NULL;
    char **settings = pam_xcalloc(4, sizeof *settings);
    settings[0] = pam_strdup("opcache.enable_cli=1");
    settings[1] = pam_format("opcache.file_cache=\"%s\"", directory);
    settings[2] = pam_strdup("opcache.file_cache_only=1");
    return settings;
}

char *pam_worker_bootstrap(const char *project) {
    const char *explicit_worker = getenv("PAM_DESKTOP_WORKER");
    if (explicit_worker) return pam_strdup(explicit_worker);
    const char *relative = "packages/desktop/bin/pam-desktop-worker";
    char *vendor = pam_path_join(project, "vendor/pushinbr/pam-desktop");
    char *candidate = pam_path_join(vendor, relative);
    free(vendor);
    if (pam_is_file(candidate)) return candidate;
    free(candidate);
    char *directory = pam_strdup(project);
    while (directory) {
        candidate = pam_path_join(directory, relative);
        if (pam_is_file(candidate)) {
            free(directory);
            return candidate;
        }
        free(candidate);
        char *parent = pam_path_parent(directory);
        free(directory);
        directory = parent;
    }
    return NULL;
}

pam_named_module *pam_host_modules(const char *data, const char *cache, const char *application_id,
                                   pam_http_client *client, bool development, const pam_manifest *manifest,
                                   size_t *count) {
    (void)cache;
    pam_module *secure_storage = pam_secure_storage_new(data, application_id);
    pam_module *sqlite = pam_sqlite_new(data);
    pam_update_config *config = NULL;
    char *error = pam_manifest_updates(manifest, &config);
    if (error) {
        fprintf(stderr, "pam-desktop: pam-desktop.json: %s; updates are disabled\n", error);
        free(error);
        config = NULL;
    }
    char *version = pam_manifest_text(manifest, "version");
    pam_installed *installed = pam_xcalloc(1, sizeof *installed);
    if (!pam_installed_discover(application_id, installed)) {
        free(installed);
        installed = NULL;
    }
    pam_module *updates = pam_updates_module_new(application_id, version ? version : "", config, installed, client,
                                                 development, pam_exit_for_update);
    free(version);
    pam_named_module *modules = pam_xcalloc(4, sizeof *modules);
    modules[0] = (pam_named_module){pam_strdup("websocket"), pam_websocket_module_new(development)};
    modules[1] = (pam_named_module){pam_strdup("secure-storage"), secure_storage};
    modules[2] = (pam_named_module){pam_strdup("sqlite"), sqlite};
    modules[3] = (pam_named_module){pam_strdup("updates"), updates};
    *count = 4;
    return modules;
}

static void push_env(pam_runtime_config *config, const char *name, const char *value) {
    config->environment =
        pam_xrealloc(config->environment, (config->environment_count + 1) * sizeof *config->environment);
    config->environment[config->environment_count++] = (pam_env_pair){pam_strdup(name), pam_strdup(value)};
}

static void push_argument(pam_runtime_config *config, size_t at, const char *value) {
    config->arguments = pam_xrealloc(config->arguments, (config->argument_count + 2) * sizeof *config->arguments);
    memmove(config->arguments + at + 1, config->arguments + at, (config->argument_count - at) * sizeof(char *));
    config->arguments[at] = pam_strdup(value);
    config->argument_count++;
    config->arguments[config->argument_count] = NULL;
}

static int run(const char *target, bool development, const char *link) {
    char *directory = pam_is_dir(target) ? pam_plain_path(pam_canonicalize(target)) : NULL;
    char *entry_path;
    if (directory) {
        pam_manifest manifest;
        pam_manifest_load(&manifest, directory);
        char *entry = pam_manifest_entry(&manifest);
        entry_path = pam_path_join(directory, entry);
        free(entry);
        pam_manifest_free(&manifest);
    } else {
        entry_path = pam_strdup(target);
    }
    char *entry = pam_plain_path(pam_canonicalize(entry_path));
    if (!entry) {
        char *shown = lossy(entry_path);
        fprintf(stderr, "pam-desktop: %s does not exist\n", shown);
        free(shown);
        if (directory) {
            char *file = pam_path_join(directory, "pam-desktop.json");
            if (!pam_is_file(file))
                fprintf(stderr, "pam-desktop: no pam-desktop.json here or in a parent folder; create an application "
                                "with `pam-desktop init`\n");
            free(file);
        }
        free(entry_path);
        free(directory);
        return 66;
    }
    free(entry_path);
    char *project = directory;
    if (!project) {
        project = pam_path_parent(entry);
        if (!project) project = pam_strdup("");
    }
    char *bootstrap = pam_worker_bootstrap(project);
    if (!bootstrap) {
        char *shown = lossy(project);
        fprintf(stderr, "pam-desktop: the pushinbr/pam-desktop package is not installed in %s\n", shown);
        free(shown);
        free(project);
        free(entry);
        return 69;
    }
    pam_runtime_config config;
    memset(&config, 0, sizeof config);
    config.program = pam_php_command(&config.arguments);
    while (config.arguments[config.argument_count]) config.argument_count++;
    bool plain_php = config.argument_count == 0 && (!getenv("PAM_DESKTOP_PHP") || php_named(config.program));
#ifdef _WIN32
    /* The runtime PAM Desktop installed turns on common extensions; the
     * others the application lists are turned on here. */
    if (pam_php_is_managed(config.program)) {
        pam_manifest listed_manifest;
        pam_manifest_load(&listed_manifest, project);
        const pj_value *extensions = pj_get(listed_manifest.document.root, "extensions");
        size_t count = extensions && extensions->kind == PJ_ARRAY ? extensions->array.count : 0;
        const char **names = pam_xcalloc(count + 1, sizeof *names);
        size_t used = 0;
        for (size_t index = 0; index < count; index++) {
            const pj_value *item = extensions->array.items[index];
            if (item->kind != PJ_STRING || item->string.length == 0 || item->string.length > 64) continue;
            bool plain = true;
            for (size_t at = 0; at < item->string.length; at++) {
                char c = item->string.text[at];
                plain = plain && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_');
            }
            if (plain) names[used++] = item->string.text;
        }
        char **added = pam_php_extension_arguments(config.program, names, used);
        for (size_t index = 0; added[index]; index++) push_argument(&config, config.argument_count, added[index]);
        pam_string_list_free(added);
        free(names);
        pam_manifest_free(&listed_manifest);
    }
#endif
    push_argument(&config, config.argument_count, bootstrap);
    free(bootstrap);
#if defined(__APPLE__)
    config.platform = "macos";
#elif defined(_WIN32)
    config.platform = "windows";
#else
    config.platform = "linux";
#endif
    pam_manifest manifest;
    pam_manifest_load(&manifest, project);
    char *application_id = pam_manifest_application_id(&manifest);
    pam_registration *registration = NULL;
#ifdef __linux__
    if (development && !link) {
        char **schemes = NULL;
        char *error = pam_manifest_url_schemes(&manifest, &schemes);
        size_t count = 0;
        while (!error && schemes[count]) count++;
        if (!error && count) {
            char *problem = pam_registration_install(application_id, project, schemes, count, &registration);
            if (problem) {
                fprintf(stderr, "pam-desktop: cannot register development URL schemes: %s\n", problem);
                free(problem);
            }
        }
        free(error);
        pam_string_list_free(schemes);
    }
#endif
    char *shown_project = lossy(project);
    push_env(&config, "PAM_DESKTOP_PROJECT_ROOT", shown_project);
    free(shown_project);
    push_env(&config, "PAM_DESKTOP_APPLICATION_ID", application_id);
    pam_app_paths paths =
        development ? pam_app_paths_for_development(project) : pam_app_paths_for_application(application_id);
    pam_app_paths_with_overrides(&paths);
    int code = pam_app_paths_create(&paths);
    int exit_code = 0;
    if (code) {
        char *reason = pam_os_error(code);
        fprintf(stderr, "pam-desktop: cannot create the application directories: %s\n", reason);
        free(reason);
        exit_code = 73;
        goto cleanup;
    }
    const char *names[3] = {"PAM_DESKTOP_DATA_DIR", "PAM_DESKTOP_CACHE_DIR", "PAM_DESKTOP_STATE_DIR"};
    const char *values[3] = {paths.data, paths.cache, paths.state};
    for (int index = 0; index < 3; index++) {
        char *shown = lossy(values[index]);
        push_env(&config, names[index], shown);
        free(shown);
    }
#ifdef _WIN32
    /* PHP's curl and OpenSSL have no certificate store on Windows: the PHP
     * PAM Desktop installed and the one of a bundle trust the roots of the
     * Windows store and Mozilla's. Another PHP keeps its own configuration. */
    const char *bundled = getenv("PAM_DESKTOP_BUNDLE");
    if ((bundled && !strcmp(bundled, "1")) || pam_php_is_managed(config.program)) {
        char *ca = pam_php_ca_bundle(paths.cache);
        if (ca) {
            char **ca_arguments = pam_php_ca_arguments(ca);
            for (int index = 3; index >= 0; index--) push_argument(&config, 0, ca_arguments[index]);
            pam_string_list_free(ca_arguments);
            push_env(&config, "PAM_DESKTOP_PHP_CA_FILE", ca);
            free(ca);
        }
    }
#endif
    char *opcache = pam_path_join(paths.cache, "opcache");
    char **settings = pam_opcache_file_cache(opcache);
    free(opcache);
    if (settings) {
        char *entries = pam_format("%s\n%s\n%s", settings[0], settings[1], settings[2]);
        const char *own = getenv("PAM_INI_ENTRIES");
        if (own && *own && pam_utf8_valid((const uint8_t *)own, strlen(own))) {
            char *joined = pam_format("%s\n%s", entries, own);
            free(entries);
            entries = joined;
        }
        push_env(&config, "PAM_INI_ENTRIES", entries);
        free(entries);
        if (plain_php) {
            for (int index = 2; index >= 0; index--) {
                push_argument(&config, 0, settings[index]);
                push_argument(&config, 0, "-d");
            }
        }
        pam_string_list_free(settings);
    }
    config.http_client = pam_http_client_new();
    config.entry = entry;
    entry = NULL;
    config.working_directory = pam_strdup(project);
    config.window = pam_manifest_window(&manifest);
    config.development = development;
    if (development) {
        config.watch = pam_xcalloc(2, sizeof *config.watch);
        config.watch[0] = pam_strdup(project);
        config.watch_count = 1;
    }
    config.data_directory = pam_strdup(paths.data);
    config.cache_directory = pam_strdup(paths.cache);
    config.state_directory = pam_strdup(paths.state);
    config.assets_directory = pam_strdup(project);
    char *version = pam_manifest_text(&manifest, "version");
    char *build = pam_manifest_text(&manifest, "build");
    config.app_version = version ? version : pam_strdup("");
    config.build_number = build ? build : pam_strdup("");
    const char *launch = link ? link : getenv("PAM_DESKTOP_LAUNCH_URL");
    config.launch_url = launch && *launch ? pam_strdup(launch) : NULL;
    config.single_instance = pam_manifest_single_instance(&manifest, development);
    config.modules = pam_host_modules(paths.data, paths.cache, application_id, config.http_client, development,
                                      &manifest, &config.module_count);
    const char *script = getenv("PAM_DESKTOP_SCRIPT");
    config.script = script && *script ? pam_strdup(script) : NULL;
    exit_code = pam_backend_run(application_id, &config);
    if (pam_driver_failed()) exit_code = 1;
cleanup:
#ifdef __linux__
    pam_registration_drop(registration);
#else
    (void)registration;
#endif
    pam_app_paths_free(&paths);
    pam_manifest_free(&manifest);
    free(application_id);
    free(project);
    free(entry);
    return exit_code;
}

static int report(char *error) {
    if (!error) return 0;
    fprintf(stderr, "pam-desktop: %s\n", error);
    free(error);
    return 1;
}

int pam_host_main(int argc, char **argv) {
    char *executable = pam_current_exe();
    if (executable) {
        pam_launch launch;
        bool bundled = pam_launch_for_executable(executable, argv + 1, (size_t)(argc - 1), &launch);
        free(executable);
        if (bundled) {
            int code = pam_launch_run(&launch);
            pam_launch_free(&launch);
            return code;
        }
    }
    if (argc < 2 || !pam_utf8_valid((const uint8_t *)argv[1], strlen(argv[1]))) return usage();
    const char *command = argv[1];
    if (!strcmp(command, "run") || !strcmp(command, "dev")) {
        size_t count = pam_take_assume_yes(argv + 2, (size_t)(argc - 2));
        char *target;
        if (count > 0) {
            target = pam_strdup(argv[2]);
        } else {
            char *current = getcwd(NULL, 0);
            target = NULL;
            for (char *directory = current ? pam_strdup(current) : NULL; directory && !target;) {
                char *file = pam_path_join(directory, "pam-desktop.json");
                if (pam_is_file(file)) target = pam_strdup(directory);
                free(file);
                char *parent = pam_path_parent(directory);
                free(directory);
                directory = target ? (free(parent), NULL) : parent;
            }
            free(current);
            if (!target) target = pam_strdup(".");
        }
        const char *link = count > 1 && pam_utf8_valid((const uint8_t *)argv[3], strlen(argv[3])) ? argv[3] : NULL;
        int code = run(target, !strcmp(command, "dev"), link);
        free(target);
        return code;
    }
    if (!strcmp(command, "init") || !strcmp(command, "build") || !strcmp(command, "update-key") ||
        !strcmp(command, "publish-update")) {
        return report(pam_format("`%s` is provided by the PHP tooling, not by the native host", command));
    }
    if (!strcmp(command, "apply-update")) {
        pam_apply_options options;
        char *error = pam_apply_options_parse(argv + 2, (size_t)(argc - 2), &options);
        if (!error) error = pam_apply(&options);
        pam_apply_options_free(&options);
        return report(error);
    }
    if (!strcmp(command, "--version") || !strcmp(command, "-V")) {
        printf("pam-desktop %s\n", PAM_DESKTOP_VERSION);
        return 0;
    }
    return usage();
}

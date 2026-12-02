#include "paths.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

static char *home(void) {
#ifdef _WIN32
    const char *value = pam_env("USERPROFILE");
#else
    const char *value = pam_env("HOME");
#endif
    if (value) return pam_strdup(value);
    /* std::env::temp_dir */
    const char *temporary = pam_env("TMPDIR");
    return pam_strdup(temporary ? temporary : "/tmp");
}

static char *from_env(const char *name) {
    const char *value = pam_env(name);
    return value && pam_path_is_absolute(value) ? pam_strdup(value) : NULL;
}

static char *join_home(const char *relative) {
    char *base = home();
    char *joined = pam_path_join(base, relative);
    free(base);
    return joined;
}

static char *base_or_home(const char *variable, const char *fallback, const char *id) {
    char *base = from_env(variable);
    if (!base) base = join_home(fallback);
    char *joined = pam_path_join(base, id);
    free(base);
    return joined;
}

pam_app_paths pam_app_paths_for_application(const char *id) {
    pam_app_paths paths;
#if defined(__APPLE__)
    char *support_base = join_home("Library/Application Support");
    paths.data = pam_path_join(support_base, id);
    paths.state = pam_path_join(paths.data, "State");
    free(support_base);
    char *caches = join_home("Library/Caches");
    paths.cache = pam_path_join(caches, id);
    free(caches);
#elif defined(_WIN32)
    char *roaming = from_env("APPDATA");
    if (!roaming) roaming = join_home("AppData/Roaming");
    char *local = from_env("LOCALAPPDATA");
    if (!local) local = join_home("AppData/Local");
    paths.data = pam_path_join(roaming, id);
    paths.cache = pam_path_join3(local, id, "Cache");
    paths.state = pam_path_join3(local, id, "State");
    free(roaming);
    free(local);
#else
    paths.data = base_or_home("XDG_DATA_HOME", ".local/share", id);
    paths.cache = base_or_home("XDG_CACHE_HOME", ".cache", id);
    paths.state = base_or_home("XDG_STATE_HOME", ".local/state", id);
#endif
    return paths;
}

pam_app_paths pam_app_paths_for_development(const char *project) {
    char *root = pam_path_join(project, ".pam-desktop");
    pam_app_paths paths = {pam_path_join(root, "data"), pam_path_join(root, "cache"), pam_path_join(root, "state")};
    free(root);
    return paths;
}

static void override(char **slot, const char *variable) {
    char *value = from_env(variable);
    if (value) {
        free(*slot);
        *slot = value;
    }
}

void pam_app_paths_with_overrides(pam_app_paths *paths) {
    override(&paths->data, "PAM_DESKTOP_DATA_DIR");
    override(&paths->cache, "PAM_DESKTOP_CACHE_DIR");
    override(&paths->state, "PAM_DESKTOP_STATE_DIR");
}

int pam_app_paths_create(const pam_app_paths *paths) {
    const char *directories[] = {paths->data, paths->cache, paths->state};
    for (int index = 0; index < 3; index++) {
        int code = pam_mkdir_all(directories[index], 0777);
        if (code) return code;
    }
    return 0;
}

void pam_app_paths_free(pam_app_paths *paths) {
    free(paths->data);
    free(paths->cache);
    free(paths->state);
    memset(paths, 0, sizeof *paths);
}

bool pam_valid_application_id(const char *id) {
    size_t length = strlen(id);
    if (length > 255) return false;
    size_t segments = 1;
    const char *segment = id;
    for (const char *at = id;; at++) {
        if (*at == '.' || *at == 0) {
            size_t size = (size_t)(at - segment);
            if (size == 0 || (segment[0] >= '0' && segment[0] <= '9')) return false;
            for (size_t index = 0; index < size; index++) {
                char c = segment[index];
                bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                          c == '-';
                if (!ok) return false;
            }
            if (*at == 0) break;
            segments++;
            segment = at + 1;
        }
    }
    return segments >= 2;
}

#define _GNU_SOURCE
/* Linux only, as in Rust (`#[cfg(target_os = "linux")] mod dev_links`). */
#ifdef __linux__
#include "dev_links.h"

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "manifest.h"
#include "util.h"

extern char **environ;

typedef struct change {
    char *mime;
    char *previous; /* NULL: none */
} change;

struct pam_registration {
    char *desktop_file, *config_file, *desktop_id;
    change *changes;
    size_t count;
};

/* ---- text lines (str::lines) -------------------------------------------------------------- */

typedef struct lines {
    char **items;
    size_t count;
} lines;

static void lines_push(lines *list, size_t at, char *line) {
    list->items = pam_xrealloc(list->items, (list->count + 1) * sizeof *list->items);
    memmove(list->items + at + 1, list->items + at, (list->count - at) * sizeof *list->items);
    list->items[at] = line;
    list->count++;
}

static lines split_lines(const char *contents) {
    lines list = {0};
    const char *at = contents;
    while (*at) {
        const char *end = strchr(at, '\n');
        size_t length = end ? (size_t)(end - at) : strlen(at);
        size_t kept = length && at[length - 1] == '\r' ? length - 1 : length;
        lines_push(&list, list.count, pam_strndup(at, kept));
        at += length + (end ? 1 : 0);
    }
    return list;
}

static void lines_free(lines *list) {
    for (size_t index = 0; index < list->count; index++) free(list->items[index]);
    free(list->items);
}

/* The str::trim copy of [start, start + length). */
static char *trimmed(const char *start, size_t length) {
    size_t from, to;
    pam_trim(start, length, &from, &to);
    return pam_strndup(start + from, to - from);
}

static bool trimmed_equals(const char *text, size_t length, const char *expected) {
    char *value = trimmed(text, length);
    bool same = !strcmp(value, expected);
    free(value);
    return same;
}

/* `line` is "key=value" whose trimmed key is `mime`. */
static bool key_matches(const char *line, const char *mime) {
    const char *equals = strchr(line, '=');
    return equals && trimmed_equals(line, (size_t)(equals - line), mime);
}

static char *default_value(const char *contents, const char *mime) {
    lines list = split_lines(contents);
    bool in_defaults = false;
    char *found = NULL;
    for (size_t index = 0; index < list.count && !found; index++) {
        const char *line = list.items[index];
        if (line[0] == '[') {
            in_defaults = trimmed_equals(line, strlen(line), "[Default Applications]");
        } else if (in_defaults && key_matches(line, mime)) {
            const char *value = strchr(line, '=') + 1;
            found = trimmed(value, strlen(value));
        }
    }
    lines_free(&list);
    return found;
}

/* The first non-empty `;`-separated part. */
static char *first_handler(const char *value) {
    const char *at = value;
    while (*at) {
        size_t length = strcspn(at, ";");
        if (length) return pam_strndup(at, length);
        at += length + (at[length] ? 1 : 0);
        if (!at[0]) break;
    }
    return NULL;
}

static char *entry_line(const char *mime, const char *handler) {
    char *value = trimmed(handler, strlen(handler));
    size_t length = strlen(value);
    char *line = pam_format("%s=%s%s", mime, value, length && value[length - 1] == ';' ? "" : ";");
    free(value);
    return line;
}

char *pam_dev_set_default(const char *contents, const char *mime, const char *handler) {
    lines list = split_lines(contents);
    const char *section = "[Default Applications]";
    long start = -1;
    for (size_t index = 0; index < list.count; index++) {
        if (trimmed_equals(list.items[index], strlen(list.items[index]), section)) {
            start = (long)index;
            break;
        }
    }
    if (start < 0 && handler) {
        if (list.count && list.items[list.count - 1][0]) lines_push(&list, list.count, pam_strdup(""));
        lines_push(&list, list.count, pam_strdup(section));
        start = (long)list.count - 1;
    }
    if (start >= 0) {
        size_t end = list.count;
        for (size_t index = (size_t)start + 1; index < list.count; index++) {
            if (list.items[index][0] == '[') {
                end = index;
                break;
            }
        }
        long key_line = -1;
        for (size_t index = (size_t)start + 1; index < end; index++) {
            if (key_matches(list.items[index], mime)) {
                key_line = (long)index;
                break;
            }
        }
        if (key_line >= 0 && handler) {
            free(list.items[key_line]);
            list.items[key_line] = entry_line(mime, handler);
        } else if (key_line >= 0) {
            free(list.items[key_line]);
            memmove(list.items + key_line, list.items + key_line + 1, (list.count - (size_t)key_line - 1) * sizeof(char *));
            list.count--;
        } else if (handler) {
            lines_push(&list, end, entry_line(mime, handler));
        }
    }
    pam_buf result = {0};
    for (size_t index = 0; index < list.count; index++) {
        if (index) pam_buf_push(&result, '\n');
        pam_buf_append_str(&result, list.items[index]);
    }
    if (result.length) pam_buf_push(&result, '\n');
    lines_free(&list);
    return pam_buf_take_string(&result);
}

char *pam_dev_desktop_exec_arg(const char *value) {
    pam_buf out = {0};
    pam_buf_push(&out, '"');
    for (const char *at = value; *at; at++) {
        switch (*at) {
        case '\\': pam_buf_append_str(&out, "\\\\"); break;
        case '"': pam_buf_append_str(&out, "\\\""); break;
        case '`': pam_buf_append_str(&out, "\\`"); break;
        case '$': pam_buf_append_str(&out, "\\$"); break;
        case '%': pam_buf_append_str(&out, "%%"); break;
        default: pam_buf_push(&out, (uint8_t)*at);
        }
    }
    pam_buf_push(&out, '"');
    return pam_buf_take_string(&out);
}

static char *desktop_value(const char *value) {
    pam_buf out = {0};
    for (const char *at = value; *at; at++) {
        if (*at == '\\') pam_buf_append_str(&out, "\\\\");
        else if (*at == '\n' || *at == '\r') pam_buf_push(&out, ' ');
        else pam_buf_push(&out, (uint8_t)*at);
    }
    return pam_buf_take_string(&out);
}

static char *safe_id(const char *value) {
    pam_buf out = {0};
    for (size_t at = 0; value[at];) {
        uint32_t c = pam_utf8_next(value, &at);
        bool keep = c < 0x80 && (((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                                 c == '-' || c == '_');
        pam_buf_push(&out, keep ? (uint8_t)c : '-');
    }
    return pam_buf_take_string(&out);
}

static void refresh_mime_database(const char *applications) {
    char *argv[] = {"update-desktop-database", (char *)applications, NULL};
    pid_t child;
    if (posix_spawnp(&child, argv[0], NULL, pam_spawn_attributes(), argv, environ) == 0) {
        int status;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
    }
}

static char *user_directory(const char *variable, const char *fallback) {
    const char *value = getenv(variable);
    if (value && *value) return pam_strdup(value);
    const char *home = getenv("HOME");
    if (!home) return NULL;
    return pam_path_join(home, fallback);
}

static bool has_control(const char *path) {
    pam_buf text = {0};
    pam_buf_utf8_lossy(&text, (const uint8_t *)path, strlen(path));
    pam_buf_push(&text, 0);
    bool found = false;
    for (size_t at = 0; text.data[at] && !found;) found = pam_char_is_control(pam_utf8_next((const char *)text.data, &at));
    pam_buf_free(&text);
    return found;
}

static char *lossy(const char *path) {
    pam_buf text = {0};
    pam_buf_utf8_lossy(&text, (const uint8_t *)path, strlen(path));
    return pam_buf_take_string(&text);
}

static char *io_message(const char *verb, const char *path, int code) {
    char *reason = pam_os_error(code);
    char *shown = lossy(path);
    char *message = pam_format("%s %s: %s", verb, shown, reason);
    free(shown);
    free(reason);
    return message;
}

char *pam_registration_install(const char *application_id, const char *project, char *const *schemes, size_t count,
                               pam_registration **out) {
    if (!count) return pam_strdup("no URL schemes are declared");
    char *executable = pam_current_exe();
    if (!executable) {
        char *reason = pam_os_error(errno);
        char *message = pam_format("cannot locate pam-desktop: %s", reason);
        free(reason);
        return message;
    }
    const char *paths[2] = {executable, project};
    for (int index = 0; index < 2; index++) {
        if (has_control(paths[index])) {
            char *shown = lossy(paths[index]);
            char *message = pam_format("%s cannot be registered as a URL handler", shown);
            free(shown);
            free(executable);
            return message;
        }
    }
    char *data_home = user_directory("XDG_DATA_HOME", ".local/share");
    char *config_home = data_home ? user_directory("XDG_CONFIG_HOME", ".config") : NULL;
    if (!data_home || !config_home) {
        free(data_home);
        free(config_home);
        free(executable);
        return pam_strdup("HOME is not set");
    }
    char *applications = pam_path_join(data_home, "applications");
    free(data_home);
    char *error = NULL;
    int code = pam_mkdir_all(applications, 0777);
    if (code) error = io_message("cannot create", applications, code);
    char *safe = safe_id(application_id);
    char *desktop_id = pam_format("pam-desktop-dev-%s.desktop", safe);
    free(safe);
    char *desktop_file = pam_path_join(applications, desktop_id);
    char *config_file = pam_path_join(config_home, "mimeapps.list");
    if (!error && (code = pam_mkdir_all(config_home, 0777))) error = io_message("cannot create", config_home, code);
    if (!error) {
        char *name = desktop_value(application_id);
        char *exe_text = lossy(executable), *project_text = lossy(project);
        char *exe_arg = pam_dev_desktop_exec_arg(exe_text), *project_arg = pam_dev_desktop_exec_arg(project_text);
        pam_buf mimes = {0};
        for (size_t index = 0; index < count; index++) pam_buf_printf(&mimes, "x-scheme-handler/%s;", schemes[index]);
        pam_buf_push(&mimes, 0);
        char *entry = pam_format("[Desktop Entry]\nType=Application\nName=PAM Desktop development: %s\nNoDisplay=true\n"
                                 "Terminal=false\nExec=%s dev %s %%u\nMimeType=%s\n",
                                 name, exe_arg, project_arg, (const char *)mimes.data);
        if ((code = pam_write_file(desktop_file, entry, strlen(entry)))) error = io_message("cannot write", desktop_file, code);
        free(entry);
        pam_buf_free(&mimes);
        free(name);
        free(exe_text);
        free(project_text);
        free(exe_arg);
        free(project_arg);
    }
    pam_registration *registration = NULL;
    if (!error) {
        refresh_mime_database(applications);
        pam_buf old_bytes = {0};
        char *old = (pam_read_file(config_file, SIZE_MAX, &old_bytes) == 0 &&
                     pam_utf8_valid(old_bytes.data, old_bytes.length))
                        ? pam_strndup((const char *)old_bytes.data, old_bytes.length)
                        : pam_strdup("");
        pam_buf_free(&old_bytes);
        registration = pam_xcalloc(1, sizeof *registration);
        registration->changes = pam_xcalloc(count, sizeof *registration->changes);
        char *updated = pam_strdup(old);
        for (size_t index = 0; index < count; index++) {
            char *mime = pam_format("x-scheme-handler/%s", schemes[index]);
            char *previous = default_value(old, mime);
            if (previous) {
                char *handler = first_handler(previous);
                bool other = handler && strcmp(handler, desktop_id) != 0;
                free(handler);
                if (!other) {
                    free(previous);
                    previous = NULL;
                }
            }
            char *next = pam_dev_set_default(updated, mime, desktop_id);
            free(updated);
            updated = next;
            registration->changes[index] = (change){mime, previous};
            registration->count++;
        }
        if ((code = pam_write_file(config_file, updated, strlen(updated)))) {
            unlink(desktop_file);
            char *reason = pam_os_error(code);
            error = pam_format("cannot register development URL handlers: %s", reason);
            free(reason);
            for (size_t index = 0; index < registration->count; index++) {
                free(registration->changes[index].mime);
                free(registration->changes[index].previous);
            }
            free(registration->changes);
            free(registration);
            registration = NULL;
        }
        free(updated);
        free(old);
    }
    if (registration) {
        registration->desktop_file = desktop_file;
        registration->config_file = config_file;
        registration->desktop_id = desktop_id;
        *out = registration;
    } else {
        free(desktop_file);
        free(config_file);
        free(desktop_id);
    }
    free(applications);
    free(config_home);
    free(executable);
    return error;
}

void pam_registration_drop(pam_registration *r) {
    if (!r) return;
    pam_buf bytes = {0};
    if (pam_read_file(r->config_file, SIZE_MAX, &bytes) == 0 && pam_utf8_valid(bytes.data, bytes.length)) {
        char *current = pam_strndup((const char *)bytes.data, bytes.length);
        for (size_t index = 0; index < r->count; index++) {
            char *value = default_value(current, r->changes[index].mime);
            char *handler = value ? first_handler(value) : NULL;
            if (handler && !strcmp(handler, r->desktop_id)) {
                char *next = pam_dev_set_default(current, r->changes[index].mime, r->changes[index].previous);
                free(current);
                current = next;
            }
            free(handler);
            free(value);
        }
        pam_write_file(r->config_file, current, strlen(current));
        free(current);
    }
    pam_buf_free(&bytes);
    unlink(r->desktop_file);
    char *applications = pam_path_parent(r->desktop_file);
    if (applications) refresh_mime_database(applications);
    free(applications);
    for (size_t index = 0; index < r->count; index++) {
        free(r->changes[index].mime);
        free(r->changes[index].previous);
    }
    free(r->changes);
    free(r->desktop_file);
    free(r->config_file);
    free(r->desktop_id);
    free(r);
}
#endif

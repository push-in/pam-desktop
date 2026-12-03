/* Module calls that need the window, the scene or the backend: typed system
 * operations, appearance, text scale, window flags and imperative view
 * commands (runtime_modules.rs), the replies of modules (modules/mod.rs
 * `Reply`) and the persisted settings. */
#include <errno.h>
#include <inttypes.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "pd_frame_dump.h"
#include "pd_json.h"
#include "pd_keys.h"
#include "pd_platform.h"
#include "pd_thread.h"
#include "runtime_internal.h"

#define APPEARANCE_SYSTEM 1
#define APPEARANCE_LIGHT 2
#define APPEARANCE_DARK 3
#define MAX_CLIPBOARD_BYTES ((size_t)1024 * 1024)

/* ---- replies ------------------------------------------------------------------------------ */

pd_reply pd_reply_new(pd_inbox *inbox, uint64_t generation, uint64_t request) {
    pd_reply reply = {pd_inbox_retain(inbox), generation, request};
    return reply;
}

void pd_reply_send(pd_reply reply, uint8_t status, const uint8_t *payload, size_t len) {
    pd_inbound *item = pd_inbound_new(PD_INBOUND_MODULE_RESULT);
    item->generation = reply.generation;
    item->request = reply.request;
    item->status = status;
    item->payload = pd_xmalloc(len ? len : 1);
    if (len) {
        memcpy(item->payload, payload, len);
    }
    item->payload_len = len;
    pd_inbox_post(reply.inbox, item);
    pd_inbox_release(reply.inbox);
}

void pd_reply_done(pd_reply reply) { pd_reply_send(reply, PD_MODULE_SUCCESS, NULL, 0); }

void pd_reply_map(pd_reply reply, const struct pd_wiremap *map) {
    size_t len = 0;
    uint8_t *payload = pd_wiremap_encode(map, &len);
    pd_reply_send(reply, PD_MODULE_SUCCESS, payload, len);
    free(payload);
}

void pd_reply_failure(pd_reply reply, const char *message) {
    pd_reply_send(reply, PD_MODULE_FAILURE, (const uint8_t *)message, strlen(message));
}

void pd_reply_failuref(pd_reply reply, const char *format, ...) {
    va_list args;
    va_start(args, format);
    char *message = NULL;
    if (vasprintf(&message, format, args) < 0) {
        message = NULL;
    }
    va_end(args);
    pd_reply_failure(reply, message ? message : "");
    free(message);
}

void pd_reply_drop(pd_reply reply) { pd_inbox_release(reply.inbox); }

/* `request_map`: an empty payload is an empty map. */
static bool request_map(const uint8_t *payload, size_t len, pd_wiremap *out, const char **error) {
    memset(out, 0, sizeof *out);
    if (len == 0) {
        return true;
    }
    pd_wiremap_error status = pd_wiremap_decode(payload, len, out);
    if (status != PD_WIREMAP_OK) {
        *error = pd_wiremap_error_text(status);
        pd_wiremap_free(out);
        memset(out, 0, sizeof *out);
        return false;
    }
    return true;
}

static void reply_map_and_free(pd_reply reply, pd_wiremap *map) {
    pd_reply_map(reply, map);
    pd_wiremap_free(map);
}

/* ---- files ---------------------------------------------------------------------------------- */

static char *join_path(const char *directory, const char *name) {
    size_t a = strlen(directory), b = strlen(name);
    char *path = pd_xmalloc(a + b + 2);
    memcpy(path, directory, a);
    size_t at = a;
    if (a > 0 && directory[a - 1] != '/') {
        path[at++] = '/';
    }
    memcpy(path + at, name, b + 1);
    return path;
}

/* The last path separator (`/`, and `\\` on Windows), NULL when none. */
static const char *last_separator(const char *path) {
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *backslash = strrchr(path, '\\');
    if (backslash && (!slash || backslash > slash)) {
        slash = backslash;
    }
#endif
    return slash;
}

/* `modules::storage::write_atomically`: pd_write_atomically (module_support.c). */

static char *read_file(const char *path, size_t *len) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        return NULL;
    }
    pd_string text = {0};
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof buffer, file)) > 0) {
        pd_string_push(&text, buffer, n);
    }
    fclose(file);
    if (!text.ptr) {
        pd_string_push(&text, "", 0);
    }
    *len = text.len;
    return text.ptr;
}

/* Reads a JSON file (NULL when missing or invalid; `std::fs::read_to_string`
 * also refuses files that are not UTF-8). */
static bool read_json(const char *path, pd_json *out) {
    size_t len = 0;
    char *text = read_file(path, &len);
    if (!text) {
        return false;
    }
    bool ok = pd_utf8_valid(text, len) && pd_json_parse(pd_str_make(text, len), out);
    free(text);
    return ok;
}

static bool json_number(const pd_json *stored, const char *key, double *out) {
    const pd_json *value = pd_json_get(stored, key);
    return value && pd_json_as_f64(value, out);
}

/* serde_json's formatting of an f32: the shortest digits that round-trip
 * as an f32, written like an f64 of those digits. */
void pd_json_write_f32(pd_string *out, float value) {
    if (!isfinite(value)) {
        pd_string_push(out, "null", 4);
        return;
    }
    char digits[64];
    for (int precision = 1; precision <= 9; precision++) {
        snprintf(digits, sizeof digits, "%.*e", precision - 1, (double)value);
        if (strtof(digits, NULL) == value) {
            break;
        }
    }
    pd_json_write_f64(out, strtod(digits, NULL));
}

/* ---- settings --------------------------------------------------------------------------------- */

static float clampf(float value, float low, float high) {
    /* `f32::clamp` (NaN stays NaN). */
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

/* `x as u8` (saturating, NaN → 0) */
static uint8_t f64_as_u8(double x) {
    if (isnan(x) || x <= 0.0) {
        return 0;
    }
    if (x >= 255.0) {
        return 255;
    }
    return (uint8_t)x;
}

void pd_settings_load(pd_settings *settings, const char *state_directory) {
    memset(settings, 0, sizeof *settings);
    settings->path = join_path(state_directory, "settings.json");
    pd_json stored;
    bool have = read_json(settings->path, &stored);
    double number;
    settings->appearance_mode = APPEARANCE_SYSTEM;
    settings->text_multiplier = 1.0f;
    settings->text_max_system = 0.0f;
    if (have) {
        if (json_number(&stored, "appearanceMode", &number)) {
            uint8_t mode = f64_as_u8(number);
            settings->appearance_mode = mode < APPEARANCE_SYSTEM ? APPEARANCE_SYSTEM
                                        : mode > APPEARANCE_DARK ? APPEARANCE_DARK
                                                                 : mode;
        }
        if (json_number(&stored, "textMultiplier", &number)) {
            settings->text_multiplier = clampf((float)number, 0.5f, 3.0f);
        }
        if (json_number(&stored, "textMaxSystemScale", &number)) {
            float value = (float)number;
            settings->text_max_system = value < 0.0f ? 0.0f : value; /* f32::max(0.0): NaN → 0 */
            if (isnan(value)) {
                settings->text_max_system = 0.0f;
            }
        }
        pd_json_free(&stored);
    }
}

void pd_settings_free(pd_settings *settings) {
    free(settings->path);
    settings->path = NULL;
}

bool pd_settings_save(const pd_settings *settings) {
    /* serde_json::json! keeps keys sorted. */
    pd_string json = {0};
    char mode[8];
    snprintf(mode, sizeof mode, "%u", (unsigned)settings->appearance_mode);
    pd_string_push(&json, "{\"appearanceMode\":", 18);
    pd_string_push(&json, mode, strlen(mode));
    pd_string_push(&json, ",\"textMaxSystemScale\":", 22);
    pd_json_write_f32(&json, settings->text_max_system);
    pd_string_push(&json, ",\"textMultiplier\":", 18);
    pd_json_write_f32(&json, settings->text_multiplier);
    pd_string_push(&json, "}", 1);
    bool ok = pd_write_atomically(settings->path, (const uint8_t *)json.ptr, json.len);
    pd_string_free(&json);
    return ok;
}

int8_t pd_settings_forced_dark(const pd_settings *settings) {
    switch (settings->appearance_mode) {
    case APPEARANCE_LIGHT:
        return 0;
    case APPEARANCE_DARK:
        return 1;
    default:
        return PAM_DESKTOP_UNSET;
    }
}

float pd_settings_effective_font_scale(const pd_settings *settings, float system) {
    if (settings->text_max_system >= 1.0f) {
        system = fminf(system, settings->text_max_system);
    }
    return clampf(system * settings->text_multiplier, 0.25f, 8.0f);
}

/* ---- window memory ----------------------------------------------------------------------------- */

void pd_window_memory_load(pd_window_memory *memory, const char *state_directory) {
    memset(memory, 0, sizeof *memory);
    memory->path = join_path(state_directory, "window.json");
    pd_json stored;
    if (read_json(memory->path, &stored)) {
        double width, height;
        bool has_width = json_number(&stored, "width", &width) && isfinite(width);
        bool has_height = json_number(&stored, "height", &height) && isfinite(height);
        if (has_width && has_height) {
            memory->has_size = true;
            memory->size.width = (float)width;
            memory->size.height = (float)height;
        }
        const pd_json *maximized = pd_json_get(&stored, "maximized");
        memory->maximized = maximized && maximized->kind == PD_JSON_BOOL && maximized->u.boolean;
        pd_json_free(&stored);
    }
    memory->saved_has_size = memory->has_size;
    memory->saved_size = memory->size;
    memory->saved_maximized = memory->maximized;
}

void pd_window_memory_free(pd_window_memory *memory) {
    free(memory->path);
    memory->path = NULL;
}

bool pd_window_memory_restore(const pd_window_memory *memory, pam_desktop_window_config *config) {
    if (!config->remember) {
        return false;
    }
    if (memory->has_size) {
        pam_desktop_size minimum = config->has_min_size ? config->min_size : (pam_desktop_size){120.0f, 120.0f};
        config->size.width = clampf(memory->size.width, fmaxf(minimum.width, 120.0f), 16384.0f);
        config->size.height = clampf(memory->size.height, fmaxf(minimum.height, 120.0f), 16384.0f);
    }
    return memory->maximized && config->resizable;
}

void pd_window_memory_resized(pd_window_memory *memory, pam_desktop_size size, pam_desktop_window_state state) {
    if (!(state.maximized || state.minimized || state.full_screen) && size.width >= 1.0f && size.height >= 1.0f) {
        memory->has_size = true;
        memory->size = size;
    }
}

void pd_window_memory_state_changed(pd_window_memory *memory, pam_desktop_window_state state) {
    if (!state.minimized && !state.full_screen) {
        memory->maximized = state.maximized;
    }
}

bool pd_window_memory_save(pd_window_memory *memory) {
    bool same = memory->has_size == memory->saved_has_size && memory->maximized == memory->saved_maximized &&
                (!memory->has_size || (memory->size.width == memory->saved_size.width &&
                                       memory->size.height == memory->saved_size.height));
    if (same || !memory->has_size) {
        return true;
    }
    pd_string json = {0};
    pd_string_push(&json, "{\"height\":", 10);
    pd_json_write_f32(&json, roundf(memory->size.height));
    pd_string_push(&json, memory->maximized ? ",\"maximized\":true" : ",\"maximized\":false",
                   memory->maximized ? 17 : 18);
    pd_string_push(&json, ",\"width\":", 9);
    pd_json_write_f32(&json, roundf(memory->size.width));
    pd_string_push(&json, "}", 1);
    bool ok = pd_write_atomically(memory->path, (const uint8_t *)json.ptr, json.len);
    pd_string_free(&json);
    if (ok) {
        memory->saved_has_size = memory->has_size;
        memory->saved_size = memory->size;
        memory->saved_maximized = memory->maximized;
    }
    return ok;
}

/* ---- module calls ------------------------------------------------------------------------------ */

typedef struct print_context {
    pd_reply reply;
} print_context;

static void print_done(void *context, pam_desktop_print_status status, pam_desktop_str error) {
    print_context *print = context;
    if (status == PAM_DESKTOP_PRINT_FAILED) {
        char *message = pd_xstrndup(error.ptr ? error.ptr : "", error.len);
        pd_reply_failure(print->reply, message);
        free(message);
    } else {
        pd_wiremap map = {0};
        pd_wiremap_insert_integer(&map, "result", status == PAM_DESKTOP_PRINT_ACCEPTED ? 1 : 2);
        reply_map_and_free(print->reply, &map);
    }
    free(print);
}

static void measure_texts(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply);
static void show_toast(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply);
static void appearance_module(pd_runtime *runtime, pd_str method, const uint8_t *payload, size_t len,
                              pd_reply reply);
static void accessibility_module(pd_runtime *runtime, pd_str method, const uint8_t *payload, size_t len,
                                 pd_reply reply);
static void view_ref_module(pd_runtime *runtime, pd_str method, const uint8_t *payload, size_t len,
                            pd_reply reply);

/* `self.modules.call(…)`: false when no module has that name. */
static bool registry_call(pd_runtime *runtime, pd_str module, pd_str method, const uint8_t *payload, size_t len,
                          pd_reply reply) {
    for (size_t i = 0; i < runtime->module_count; i++) {
        if (pd_str_eq_c(module, runtime->modules[i].name)) {
            pd_host_module *handler = runtime->modules[i].module;
            handler->call(handler, method, payload, len, reply);
            return true;
        }
    }
    return false;
}

void pd_runtime_call_module(pd_runtime *runtime, uint64_t request, pd_str module, pd_str method,
                            const uint8_t *payload, size_t len) {
    pd_reply reply = pd_runtime_reply(runtime, request);
    if (pd_str_eq_c(module, "printing")) {
        if (!pd_str_eq_c(method, "print")) {
            pd_reply_failuref(reply, "Unknown printing method %.*s", (int)method.len, method.ptr);
            return;
        }
        pd_wiremap map;
        const char *error = NULL;
        if (!request_map(payload, len, &map, &error)) {
            pd_reply_failure(reply, error);
            return;
        }
        pd_str text;
        if (!pd_wiremap_text(&map, "document", &text)) {
            pd_wiremap_free(&map);
            pd_reply_failure(reply, "Missing print document");
            return;
        }
        pam_desktop_print_document document;
        char *message = NULL;
        bool decoded = pd_print_document_decode(text, &document, &message);
        pd_wiremap_free(&map);
        if (!decoded) {
            pd_reply_failure(reply, message ? message : "");
            free(message);
            return;
        }
        print_context *print = pd_xmalloc(sizeof *print);
        print->reply = reply;
        const pam_desktop_backend_vtable *v = runtime->backend.vtable;
        if (v->print_document) {
            v->print_document(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &document, print_done, print);
        } else {
            static const char unavailable[] = "Native printing is unavailable on this backend";
            pam_desktop_str error_text = {unavailable, sizeof unavailable - 1};
            print_done(print, PAM_DESKTOP_PRINT_FAILED, error_text);
        }
        pd_print_document_free(&document);
        return;
    }
    /* The app's I18n::use() language for the host chrome. */
    if (pd_str_eq_c(module, "i18n") && pd_str_eq_c(method, "locale")) {
        pd_wiremap map;
        const char *error = NULL;
        pd_str tag = {"", 0};
        bool ok = request_map(payload, len, &map, &error);
        if (ok) {
            pd_wiremap_text(&map, "locale", &tag);
        }
        pd_i18n_set_locale(tag);
        if (ok) {
            pd_wiremap_free(&map);
        }
        pd_reply_done(reply);
        return;
    }
    /* The file pickers need the native dialog before the files module imports. */
    if (pd_str_eq_c(module, "files") && pd_str_eq_c(method, "save")) {
        pd_runtime_save_file(runtime, payload, len, reply);
        return;
    }
    if (pd_str_eq_c(module, "files") && (pd_str_eq_c(method, "pick") || pd_str_eq_c(method, "pickMany"))) {
        pd_runtime_pick_files(runtime, pd_str_eq_c(method, "pickMany"), payload, len, reply);
        return;
    }
    if (pd_str_eq_c(module, "toast") && pd_str_eq_c(method, "show")) {
        show_toast(runtime, payload, len, reply);
        return;
    }
    if (pd_str_eq_c(module, "text") && pd_str_eq_c(method, "measure")) {
        measure_texts(runtime, payload, len, reply);
        return;
    }
    /* Sharing files needs the share sheet of the backend. */
    if (pd_str_eq_c(module, "files") && pd_str_eq_c(method, "share")) {
        pd_runtime_share_files(runtime, payload, len, reply);
        return;
    }
    if (registry_call(runtime, module, method, payload, len, reply)) {
        return;
    }
    if (pd_str_eq_c(module, "appearance")) {
        appearance_module(runtime, method, payload, len, reply);
    } else if (pd_str_eq_c(module, "accessibility")) {
        accessibility_module(runtime, method, payload, len, reply);
    } else if (pd_str_eq_c(module, "window")) {
        if (pd_str_eq_c(method, "secure")) {
            pd_wiremap map;
            const char *error = NULL;
            bool wanted = true;
            if (request_map(payload, len, &map, &error)) {
                bool value;
                if (pd_wiremap_boolean(&map, "enabled", &value)) {
                    wanted = value;
                }
                pd_wiremap_free(&map);
            }
            /* Supported where the system can keep windows out of captures. */
            const pam_desktop_backend_vtable *v = runtime->backend.vtable;
            bool supported = v->set_content_protection && v->set_content_protection(runtime->backend.self, wanted);
            runtime->secure_enforced = wanted && supported;
            runtime->secure_supported = supported;
            pd_wiremap answer = {0};
            pd_wiremap_insert_boolean(&answer, "enabled", runtime->secure_enforced);
            pd_wiremap_insert_boolean(&answer, "supported", supported);
            reply_map_and_free(reply, &answer);
        } else if (pd_str_eq_c(method, "isSecure")) {
            pd_wiremap answer = {0};
            pd_wiremap_insert_boolean(&answer, "enabled", runtime->secure_enforced);
            pd_wiremap_insert_boolean(&answer, "supported", runtime->secure_supported);
            reply_map_and_free(reply, &answer);
        } else {
            pd_reply_failuref(reply, "Unknown window method %.*s", (int)method.len, method.ptr);
        }
    } else if (pd_str_eq_c(module, "view-ref")) {
        view_ref_module(runtime, method, payload, len, reply);
    } else if (pd_str_eq_c(module, "desktop")) {
        pd_shell_desktop_module(runtime, runtime->shell, method, payload, len, reply);
    } else {
        /* Unknown modules fail fast so application callbacks never hang. */
        pd_reply_failuref(reply, "Unknown native module %.*s", (int)module.len, module.ptr);
    }
}

static void measure_texts(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_wiremap request;
    const char *error = NULL;
    if (!request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, "Invalid text measure request");
        return;
    }
    double size_number = 0.0;
    pd_wiremap_number(&request, "size", &size_number);
    float size = (float)size_number;
    if (!(size >= 1.0f && size <= 512.0f)) {
        pd_wiremap_free(&request);
        pd_reply_failure(reply, "Text size must be between 1 and 512.");
        return;
    }
    pd_str family = {"", 0}, texts = {"", 0};
    pd_wiremap_text(&request, "family", &family);
    pd_wiremap_text(&request, "texts", &texts);
    /* `split('\n')` */
    size_t count = 1;
    bool too_long = false;
    size_t start = 0;
    for (size_t i = 0; i <= texts.len; i++) {
        if (i == texts.len || texts.ptr[i] == '\n') {
            too_long |= i - start > 1024;
            start = i + 1;
            if (i < texts.len) {
                count++;
            }
        }
    }
    if (family.len > 256 || count > 64 || too_long) {
        pd_wiremap_free(&request);
        pd_reply_failure(reply, "At most 64 texts of 1024 bytes in a 256-byte font family.");
        return;
    }
    double weight_number = 400.0;
    pd_wiremap_number(&request, "weight", &weight_number);
    double weight = weight_number < 1.0 ? 1.0 : weight_number > 1000.0 ? 1000.0 : weight_number;
    if (isnan(weight_number)) {
        weight = weight_number;
    }
    pd_string widths = {0};
    pd_string_push(&widths, "", 0);
    start = 0;
    size_t index = 0;
    pd_measure measure = pd_runtime_measure(runtime);
    for (size_t i = 0; i <= texts.len; i++) {
        if (i != texts.len && texts.ptr[i] != '\n') {
            continue;
        }
        pd_text_block block;
        pd_text_block_init(&block);
        pd_text_run run;
        memset(&run, 0, sizeof run);
        pd_string_push(&run.text, texts.ptr + start, i - start);
        run.font = pd_font_spec_default();
        pd_string_push(&run.font.family, family.ptr, family.len);
        run.font.size = size;
        run.font.weight = (uint16_t)(isnan(weight) ? 0 : weight);
        block.runs = &run;
        block.run_count = 1;
        pd_text_metrics metrics;
        measure.measure(measure.context, &block, INFINITY, &metrics);
        pd_text_run_free(&run);
        char formatted[64];
        snprintf(formatted, sizeof formatted, "%s%.3f", index > 0 ? "," : "", (double)metrics.width);
        pd_string_push(&widths, formatted, strlen(formatted));
        index++;
        start = i + 1;
    }
    pd_wiremap_free(&request);
    pd_wiremap answer = {0};
    pd_wiremap_insert_text(&answer, "widths", pd_str_make(widths.ptr, widths.len));
    pd_string_free(&widths);
    reply_map_and_free(reply, &answer);
}

/* `toast.show`: a message over the application, drawn by the host. */
static void show_toast(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_wiremap request;
    const char *error = NULL;
    if (!request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    {
        pd_measure measure = pd_runtime_measure(runtime);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_toasts_show(runtime->toasts, &ctx, &measure, &request);
    }
    pd_wiremap_free(&request);
    pd_runtime_update_host_overlays(runtime);
    pd_reply_done(reply);
}

static void share(pd_runtime *runtime, const pam_desktop_share_request *request, pd_reply reply) {
    if (request->text.len == 0 && request->files.count == 0) {
        pd_reply_failure(reply, "Nothing to share");
        return;
    }
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    if (v->share && v->share(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, request)) {
        pd_reply_done(reply);
    } else {
        pd_reply_failure(reply, "Sharing is not available on this platform");
    }
}

static bool path_is_file(const char *path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

/* ---- files.save / pick / pickMany / share (runtime_modules.rs) ------------------------------------- */

typedef struct save_job {
    pd_reply reply;
    uint8_t *bytes;
    size_t len;
    char *destination;
} save_job;

static void save_run(void *data) {
    save_job *job = data;
    char *error = pd_save_selected(job->destination, job->bytes, job->len);
    if (error) {
        pd_reply_failure(job->reply, error);
        free(error);
    } else {
        pd_wiremap map = {0};
        pd_wiremap_insert_boolean(&map, "saved", true);
        reply_map_and_free(job->reply, &map);
    }
    free(job->destination);
    free(job->bytes);
    free(job);
}

static void save_chosen(void *context, const pam_desktop_str *paths, size_t count) {
    save_job *job = context;
    if (count == 0) {
        pd_wiremap map = {0};
        pd_wiremap_insert_boolean(&map, "saved", false);
        reply_map_and_free(job->reply, &map);
        free(job->bytes);
        free(job);
        return;
    }
    job->destination = pd_xstrndup(paths[0].ptr, paths[0].len);
    if (!pd_thread_spawn("pam-save-file", save_run, job)) {
        /* Rust ignores a failed spawn: the reply is dropped. */
        pd_reply_drop(job->reply);
        free(job->destination);
        free(job->bytes);
        free(job);
    }
}

/* `files.save`: the native save dialog, then the write (off the UI thread). */
void pd_runtime_save_file(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_wiremap map;
    const char *problem = NULL;
    if (!request_map(payload, len, &map, &problem)) {
        pd_reply_failure(reply, problem);
        return;
    }
    char *name = NULL, *title = NULL, *error = NULL;
    uint8_t *bytes = NULL;
    size_t bytes_len = 0;
    bool ok = pd_save_request(&map, &name, &title, &bytes, &bytes_len, &error);
    pd_wiremap_free(&map);
    if (!ok) {
        pd_reply_failure(reply, error);
        free(error);
        return;
    }
    save_job *job = pd_xcalloc(1, sizeof *job);
    job->reply = reply;
    job->bytes = bytes;
    job->len = bytes_len;
    pam_desktop_file_dialog_config config;
    memset(&config, 0, sizeof config);
    config.kind = PAM_DESKTOP_FILE_DIALOG_SAVE;
    config.title = pd_abi_str(pd_str_c(title));
    config.default_name = pd_abi_str(pd_str_c(name));
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    if (v->pick_files) {
        v->pick_files(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &config, save_chosen, job);
    } else {
        save_chosen(job, NULL, 0); /* the default answers cancelled */
    }
    free(name);
    free(title);
}

typedef struct pick_job {
    pd_reply reply;
    bool many;
    pd_pick_request request;
    char *root;
    char **paths;
    size_t count;
} pick_job;

static void pick_job_free(pick_job *job) {
    for (size_t i = 0; i < job->count; i++) {
        free(job->paths[i]);
    }
    free(job->paths);
    free(job->root);
    pd_pick_request_free(&job->request);
    free(job);
}

static void pick_import(void *data) {
    pick_job *job = data;
    char *error = NULL;
    if (job->many) {
        pd_file_reference *items = NULL;
        size_t count = 0;
        if (pd_import_selection(job->root, (const char *const *)job->paths, job->count, &job->request, &items, &count,
                                &error)) {
            pd_wiremap map = pd_items_map(items, count);
            reply_map_and_free(job->reply, &map);
            for (size_t i = 0; i < count; i++) {
                pd_file_reference_free(&items[i]);
            }
            free(items);
        } else {
            pd_reply_failure(job->reply, error);
        }
    } else {
        pd_file_reference file;
        if (pd_import_picked(job->root, job->paths[0], job->request.maximum_bytes, &file, &error)) {
            pd_wiremap map = pd_file_reference_map(&file);
            reply_map_and_free(job->reply, &map);
            pd_file_reference_free(&file);
        } else {
            pd_reply_failure(job->reply, error);
        }
    }
    free(error);
    pick_job_free(job);
}

static void pick_chosen(void *context, const pam_desktop_str *paths, size_t count) {
    pick_job *job = context;
    if (count == 0) {
        /* Cancelled: an empty success (`null` / no items in PHP). */
        if (job->many) {
            pd_wiremap map = pd_items_map(NULL, 0);
            reply_map_and_free(job->reply, &map);
        } else {
            pd_reply_done(job->reply);
        }
        pick_job_free(job);
        return;
    }
    job->paths = pd_xcalloc(count, sizeof *job->paths);
    job->count = count;
    for (size_t i = 0; i < count; i++) {
        job->paths[i] = pd_xstrndup(paths[i].ptr, paths[i].len);
    }
    if (!pd_thread_spawn("pam-pick-import", pick_import, job)) {
        pd_reply_drop(job->reply);
        pick_job_free(job);
    }
}

/* `files.pick` / `files.pickMany`: the native open dialog, then a copy of
 * the selection into the sandbox (off the UI thread). */
void pd_runtime_pick_files(pd_runtime *runtime, bool many, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_wiremap map;
    const char *error = NULL;
    if (!request_map(payload, len, &map, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    pick_job *job = pd_xcalloc(1, sizeof *job);
    bool ok = pd_pick_request_parse(&map, &job->request, &error);
    pd_wiremap_free(&map);
    if (!ok) {
        pd_reply_failure(reply, error);
        free(job);
        return;
    }
    job->reply = reply;
    job->many = many;
    size_t extension_count = 0;
    const char **extensions = pd_pick_request_extensions(&job->request, &extension_count);
    static const char *const NAMES[] = {"Images", "Videos", "Audio", "Files", "Media"};
    pam_desktop_str *items = pd_xcalloc(extension_count ? extension_count : 1, sizeof *items);
    for (size_t i = 0; i < extension_count; i++) {
        items[i] = pd_abi_str(pd_str_c(extensions[i]));
    }
    pam_desktop_file_filter filter;
    filter.name = pd_abi_str(pd_str_c(NAMES[job->request.kind]));
    filter.extensions.items = items;
    filter.extensions.count = extension_count;
    pam_desktop_file_dialog_config config;
    memset(&config, 0, sizeof config);
    config.kind = many ? PAM_DESKTOP_FILE_DIALOG_OPEN_MULTIPLE : PAM_DESKTOP_FILE_DIALOG_OPEN;
    config.filters = extension_count ? &filter : NULL;
    config.filter_count = extension_count ? 1 : 0;
    job->root = pd_sandbox_root(runtime->directories.data ? runtime->directories.data : "");
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    if (v->pick_files) {
        v->pick_files(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &config, pick_chosen, job);
    } else {
        pick_chosen(job, NULL, 0);
    }
    free(items);
    free(extensions);
}

/* `files.share`: files of the sandbox, with an optional text beside them. */
void pd_runtime_share_files(pd_runtime *runtime, const uint8_t *payload, size_t len, pd_reply reply) {
    pd_wiremap map;
    const char *error = NULL;
    if (!request_map(payload, len, &map, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    pd_str package;
    /* Choosing the receiving application is the user's, in the sheet. */
    if (pd_wiremap_text(&map, "packageName", &package) && package.len > 0) {
        pd_wiremap_free(&map);
        pd_reply_failure(reply, "Sharing with one application is not available on this platform");
        return;
    }
    /* `serde_json::from_str::<Vec<String>>(paths).ok().unwrap_or_default()` */
    pd_json list = {0};
    bool parsed = false;
    pd_str json;
    if (pd_wiremap_text(&map, "paths", &json) && pd_json_parse(json, &list)) {
        parsed = list.kind == PD_JSON_ARRAY;
        for (size_t i = 0; parsed && i < list.u.array.len; i++) {
            parsed = list.u.array.items[i].kind == PD_JSON_STRING;
        }
    }
    size_t count = parsed ? list.u.array.len : 0;
    if (count == 0 || count > 50) {
        pd_json_free(&list);
        pd_wiremap_free(&map);
        pd_reply_failure(reply, "Share between 1 and 50 private files");
        return;
    }
    char *root = pd_sandbox_root(runtime->directories.data ? runtime->directories.data : "");
    char **files = pd_xcalloc(count, sizeof *files);
    pam_desktop_str *shared = pd_xcalloc(count, sizeof *shared);
    bool ok = true;
    for (size_t i = 0; i < count && ok; i++) {
        const pd_json *item = &list.u.array.items[i];
        pd_str path = pd_str_make(item->u.string.ptr, item->u.string.len);
        const char *problem = NULL;
        files[i] = pd_files_resolve(root, path, &problem);
        if (!files[i]) {
            pd_reply_failure(reply, problem);
            ok = false;
        } else if (!path_is_file(files[i])) {
            pd_reply_failuref(reply, "%.*s is not a file", (int)path.len, path.ptr);
            ok = false;
        } else {
            shared[i] = pd_abi_str(pd_str_c(files[i]));
        }
    }
    if (ok) {
        pd_str text = pd_str_c(""), title = pd_str_c("");
        pd_wiremap_text(&map, "text", &text);
        pd_wiremap_text(&map, "title", &title);
        pam_desktop_share_request request;
        request.text = pd_abi_str(text);
        request.title = pd_abi_str(title);
        request.files.items = shared;
        request.files.count = count;
        share(runtime, &request, reply);
    }
    for (size_t i = 0; i < count; i++) {
        free(files[i]);
    }
    free(files);
    free(shared);
    free(root);
    pd_json_free(&list);
    pd_wiremap_free(&map);
}

/* ---- typed operations ------------------------------------------------------------------------------ */

static void alert(pd_runtime *runtime, const pd_wiremap *request, pd_reply reply);
static void device_info(pd_runtime *runtime, pd_wiremap *out);

typedef struct clipboard_context {
    pd_reply reply;
    bool has_text_only;
} clipboard_context;

static void clipboard_done(void *context, const pam_desktop_str *text) {
    clipboard_context *clipboard = context;
    pd_wiremap map = {0};
    if (clipboard->has_text_only) {
        pd_wiremap_insert_boolean(&map, "hasText", text && text->len > 0);
    } else {
        pam_desktop_str value = {"", 0};
        if (text && text->len <= MAX_CLIPBOARD_BYTES) {
            value = *text;
        }
        pd_wiremap_insert_text(&map, "text", pd_str_make(value.ptr ? value.ptr : "", value.len));
    }
    reply_map_and_free(clipboard->reply, &map);
    free(clipboard);
}

static void route(pd_runtime *runtime, const char *module, const char *method, const uint8_t *payload, size_t len,
                  pd_reply reply) {
    if (!registry_call(runtime, pd_str_c(module), pd_str_c(method), payload, len, reply)) {
        pd_reply_failuref(reply, "Unknown native module %s", module);
    }
}

void pd_runtime_call_typed(pd_runtime *runtime, uint64_t request, uint16_t operation, const uint8_t *payload,
                           size_t len) {
    pd_reply reply = pd_runtime_reply(runtime, request);
    pd_wiremap map;
    const char *error = NULL;
    if (!request_map(payload, len, &map, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    void *self = runtime->backend.self;
    pd_str text = {"", 0};
    switch (operation) {
    case 1:
        route(runtime, "http", "get", payload, len, reply);
        break;
    case 2:
        route(runtime, "storage", "get", payload, len, reply);
        break;
    case 3:
        route(runtime, "storage", "set", payload, len, reply);
        break;
    case 4:
        alert(runtime, &map, reply);
        break;
    case 5:
        show_toast(runtime, payload, len, reply);
        break;
    case 6: {
        pam_desktop_share_request share_request;
        memset(&share_request, 0, sizeof share_request);
        pd_str value = {"", 0};
        pd_wiremap_text(&map, "text", &value);
        share_request.text = pd_abi_str(value);
        value = pd_str_make("", 0);
        pd_wiremap_text(&map, "title", &value);
        share_request.title = pd_abi_str(value);
        share(runtime, &share_request, reply);
        break;
    }
    case 7:
        if (pd_wiremap_text(&map, "url", &text)) {
            char *message = pd_open_url(text);
            if (message) {
                pd_reply_failure(reply, message);
                free(message);
            } else {
                pd_reply_done(reply);
            }
        } else {
            pd_reply_failure(reply, "Missing text value url");
        }
        break;
    case 8: {
        bool supported = pd_wiremap_text(&map, "url", &text) && pd_can_open_url(text);
        pd_wiremap answer = {0};
        pd_wiremap_insert_boolean(&answer, "supported", supported);
        reply_map_and_free(reply, &answer);
        break;
    }
    /* Vibration and haptics have no desktop equivalent. */
    case 9:
    case 15:
        pd_reply_done(reply);
        break;
    case 10: {
        pd_wiremap info = {0};
        device_info(runtime, &info);
        reply_map_and_free(reply, &info);
        break;
    }
    case 11: {
        pd_host_command command;
        memset(&command, 0, sizeof command);
        command.kind = PD_COMMAND_FOCUS;
        pd_host_commands_push(&runtime->commands, &command);
        pd_reply_done(reply);
        break;
    }
    case 12:
    case 13: {
        pd_wiremap answer = {0};
        pd_wiremap_insert_boolean(&answer, "granted", true);
        reply_map_and_free(reply, &answer);
        break;
    }
    /* CloseApp: PHP has nowhere left to go back to. */
    case 14:
        pd_reply_done(reply);
        if (runtime->worker) {
            pd_worker_shutdown(runtime->worker);
        }
        runtime->finished = true;
        break;
    case 16:
        if (!pd_wiremap_text(&map, "text", &text)) {
            pd_reply_failure(reply, "Missing text value text");
        } else if (text.len > MAX_CLIPBOARD_BYTES) {
            pd_reply_failure(reply, "Clipboard text exceeds one megabyte");
        } else {
            v->clipboard_set_text(self, pd_abi_str(text));
            pd_reply_done(reply);
        }
        break;
    case 17:
    case 18: {
        clipboard_context *clipboard = pd_xmalloc(sizeof *clipboard);
        clipboard->reply = reply;
        clipboard->has_text_only = operation == 18;
        v->clipboard_text(self, clipboard_done, clipboard);
        break;
    }
    case 19:
        pd_reply_failure(reply, "Sensors moved to the pushinbr/pam-desktop-sensors plugin");
        break;
    default:
        pd_reply_failuref(reply, "Unknown native operation %u", (unsigned)operation);
        break;
    }
    pd_wiremap_free(&map);
}

static void device_info(pd_runtime *runtime, pd_wiremap *info) {
    pam_desktop_window_metrics metrics = runtime->metrics;
    pd_wiremap_insert_float(info, "width", (double)metrics.size.width);
    pd_wiremap_insert_float(info, "height", (double)metrics.size.height);
    pd_wiremap_insert_float(info, "density", (double)metrics.scale);
    pd_wiremap_insert_integer(info, "appearance", metrics.dark ? 2 : 1);
    pd_wiremap_insert_integer(info, "appState", pd_runtime_app_state(runtime));
    pd_wiremap_insert_float(info, "safeAreaTop", 0.0);
    pd_wiremap_insert_float(info, "safeAreaRight", 0.0);
    pd_wiremap_insert_float(info, "safeAreaBottom", 0.0);
    pd_wiremap_insert_float(info, "safeAreaLeft", 0.0);
    char *zone = pd_time_zone();
    pd_wiremap_insert_text(info, "timeZone", pd_str_c(zone ? zone : ""));
    free(zone);
    pd_wiremap_insert_integer(info, "memoryClassMb", 0);
    pd_wiremap_insert_boolean(info, "lowRamDevice", false);
    pd_wiremap_insert_boolean(info, "powerSaveMode", pd_low_power_hint());
    pd_wiremap_insert_text(info, "appVersion", pd_str_c(runtime->app_version));
    pd_wiremap_insert_text(info, "buildNumber", pd_str_c(runtime->build_number));
    char *locale = pd_locale_tag();
    pd_wiremap_insert_text(info, "locale", pd_str_c(locale ? locale : ""));
    free(locale);
    pd_wiremap_insert_text(info, "manufacturer", pd_str_c(""));
    pd_wiremap_insert_text(info, "model", pd_str_c(""));
}

typedef struct alert_context {
    pd_reply reply;
    bool legacy;
    bool has_cancel;
    size_t cancel;
} alert_context;

static void alert_done(void *context, bool has_index, size_t index) {
    alert_context *alert_state = context;
    if (alert_state->legacy) {
        pd_reply_done(alert_state->reply);
    } else {
        int64_t chosen = -1;
        if (has_index) {
            chosen = (int64_t)index;
        } else if (alert_state->has_cancel) {
            chosen = (int64_t)alert_state->cancel;
        }
        pd_wiremap map = {0};
        pd_wiremap_insert_integer(&map, "index", chosen);
        reply_map_and_free(alert_state->reply, &map);
    }
    free(alert_state);
}

static bool is_blank(pd_str text) {
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = (unsigned char)text.ptr[i];
        if (!(c == ' ' || (c >= '\t' && c <= '\r'))) {
            /* Non-ASCII whitespace (U+00A0…) is rare in labels; treated as text. */
            return false;
        }
    }
    return true;
}

/* Typed operation 4: a native message dialog. */
static void alert(pd_runtime *runtime, const pd_wiremap *request, pd_reply reply) {
    pd_str title = {"", 0}, message = {"", 0};
    pd_wiremap_text(request, "title", &title);
    pd_wiremap_text(request, "message", &message);
    pam_desktop_alert_config config;
    memset(&config, 0, sizeof config);
    config.title = pd_abi_str(title);
    config.message = pd_abi_str(message);
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    alert_context *context = pd_xcalloc(1, sizeof *context);
    context->reply = reply;
    int64_t count;
    if (!pd_wiremap_integer(request, "buttonCount", &count)) {
        /* Legacy alert: one OK button, answered when it is dismissed. */
        context->legacy = true;
        v->show_alert(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &config, alert_done, context);
        return;
    }
    if (count < 1 || count > 3) {
        free(context);
        pd_reply_failure(reply, "Alert supports between 1 and 3 buttons");
        return;
    }
    pam_desktop_alert_button buttons[3];
    size_t cancels = 0;
    for (int64_t index = 0; index < count; index++) {
        char key[32];
        snprintf(key, sizeof key, "button%" PRId64 "Label", index);
        pd_str label;
        if (!pd_wiremap_text(request, key, &label)) {
            free(context);
            pd_reply_failuref(reply, "Missing alert button label %" PRId64, index);
            return;
        }
        if (is_blank(label)) {
            free(context);
            pd_reply_failure(reply, "Alert button labels cannot be empty");
            return;
        }
        snprintf(key, sizeof key, "button%" PRId64 "Style", index);
        int64_t style = 1;
        pd_wiremap_integer(request, key, &style);
        pam_desktop_alert_button_style mapped;
        switch (style) {
        case 1:
            mapped = PAM_DESKTOP_ALERT_BUTTON_DEFAULT;
            break;
        case 2:
            mapped = PAM_DESKTOP_ALERT_BUTTON_CANCEL;
            break;
        case 3:
            mapped = PAM_DESKTOP_ALERT_BUTTON_DESTRUCTIVE;
            break;
        default:
            free(context);
            pd_reply_failuref(reply, "Unknown alert button style %" PRId64, style);
            return;
        }
        buttons[index].label = pd_abi_str(label);
        buttons[index].style = mapped;
        if (mapped == PAM_DESKTOP_ALERT_BUTTON_CANCEL) {
            if (!context->has_cancel) {
                context->has_cancel = true;
                context->cancel = (size_t)index;
            }
            cancels++;
        }
    }
    if (cancels > 1) {
        free(context);
        pd_reply_failure(reply, "Alert supports one cancel button");
        return;
    }
    config.buttons = buttons;
    config.button_count = (size_t)count;
    v->show_alert(runtime->backend.self, PAM_DESKTOP_MAIN_WINDOW, &config, alert_done, context);
}

/* ---- appearance ------------------------------------------------------------------------------------ */

static void appearance_snapshot(const pd_runtime *runtime, pd_wiremap *map) {
    pd_wiremap_insert_integer(map, "mode", runtime->settings.appearance_mode);
    pd_wiremap_insert_integer(map, "appearance", runtime->metrics.dark ? 2 : 1);
    pd_wiremap_insert_integer(map, "systemAppearance", runtime->system_dark ? 2 : 1);
}

static void appearance_module(pd_runtime *runtime, pd_str method, const uint8_t *payload, size_t len,
                              pd_reply reply) {
    if (pd_str_eq_c(method, "get")) {
        pd_wiremap map = {0};
        appearance_snapshot(runtime, &map);
        reply_map_and_free(reply, &map);
        return;
    }
    if (pd_str_eq_c(method, "set")) {
        pd_wiremap request;
        const char *error = NULL;
        int64_t mode = 0;
        bool has_mode = false;
        if (request_map(payload, len, &request, &error)) {
            has_mode = pd_wiremap_integer(&request, "mode", &mode);
            pd_wiremap_free(&request);
        }
        if (!has_mode || mode < 1 || mode > 3) {
            pd_reply_failure(reply, "Appearance mode must be 1 (System), 2 (Light) or 3 (Dark)");
            return;
        }
        runtime->settings.appearance_mode = (uint8_t)mode;
        if (!pd_settings_save(&runtime->settings)) {
            pd_reply_failure(reply, "Appearance preference could not be persisted");
            return;
        }
        pd_runtime_apply_appearance(runtime);
        pd_wiremap map = {0};
        appearance_snapshot(runtime, &map);
        reply_map_and_free(reply, &map);
        return;
    }
    pd_reply_failuref(reply, "Unknown appearance method %.*s", (int)method.len, method.ptr);
}

/* Recomputes the effective appearance from the system's and the app's
 * preference; PHP learns about it through a Dimensions event. */
void pd_runtime_apply_appearance(pd_runtime *runtime) {
    int8_t forced = pd_settings_forced_dark(&runtime->settings);
    runtime->backend.vtable->set_appearance(runtime->backend.self, forced);
    bool dark = forced == PAM_DESKTOP_UNSET ? runtime->system_dark : forced != 0;
    if (runtime->metrics.dark != dark) {
        runtime->metrics.dark = dark;
        pd_interaction_set_dark(runtime->interaction, dark);
        pd_controls_set_dark(runtime->controls, dark);
        pd_ctx ctx = pd_runtime_ctx(runtime);
        pd_interaction_refresh_defaults(runtime->interaction, &ctx);
        pd_controls_refresh(runtime->controls, &ctx);
        if (pd_error_overlay_is_visible(runtime->error_overlay)) {
            pd_runtime_refresh_error_overlay(runtime);
        }
    }
    pd_runtime_send_dimensions(runtime);
}

/* ---- accessibility ---------------------------------------------------------------------------------- */

static void text_scale_snapshot(const pd_runtime *runtime, pd_wiremap *map) {
    pd_wiremap_insert_float(map, "multiplier", (double)runtime->settings.text_multiplier);
    pd_wiremap_insert_float(map, "maxSystemScale", (double)runtime->settings.text_max_system);
    /* Preferences apply at once on desktop: applied always equals stored. */
    pd_wiremap_insert_float(map, "appliedMultiplier", (double)runtime->settings.text_multiplier);
    pd_wiremap_insert_float(map, "appliedMaxSystemScale", (double)runtime->settings.text_max_system);
    pd_wiremap_insert_float(map, "systemScale", (double)runtime->system_font_scale);
    pd_wiremap_insert_float(map, "effectiveScale", (double)runtime->metrics.font_scale);
}

/* `str::trim` (Unicode White_Space; the ASCII ones and U+0085, U+00A0 cover
 * what announcements carry). */
static pd_str trim(pd_str text) {
    while (text.len > 0 && (text.ptr[0] == ' ' || (text.ptr[0] >= '\t' && text.ptr[0] <= '\r'))) {
        text.ptr++;
        text.len--;
    }
    while (text.len > 0 &&
           (text.ptr[text.len - 1] == ' ' || (text.ptr[text.len - 1] >= '\t' && text.ptr[text.len - 1] <= '\r'))) {
        text.len--;
    }
    return text;
}

static void accessibility_module(pd_runtime *runtime, pd_str method, const uint8_t *payload, size_t len,
                                 pd_reply reply) {
    pd_wiremap request;
    const char *error = NULL;
    if (!request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, error);
        return;
    }
    const pam_desktop_backend_vtable *v = runtime->backend.vtable;
    void *self = runtime->backend.self;
    if (pd_str_eq_c(method, "announce")) {
        pd_str text;
        if (!pd_wiremap_text(&request, "text", &text)) {
            pd_reply_failure(reply, "Announcement text is required");
        } else {
            text = trim(text);
            if (text.len > 0 && pd_utf8_char_count(text) <= 4096) {
                bool delivered = v->announce && v->announce(self, pd_abi_str(text), false);
                pd_wiremap answer = {0};
                pd_wiremap_insert_boolean(&answer, "delivered", delivered);
                reply_map_and_free(reply, &answer);
            } else {
                pd_reply_failure(reply, "Announcement text is invalid");
            }
        }
    } else if (pd_str_eq_c(method, "status")) {
        /* Desktop screen readers explore with the keyboard and the pointer alike. */
        bool enabled = v->screen_reader_active && v->screen_reader_active(self);
        pd_wiremap answer = {0};
        pd_wiremap_insert_boolean(&answer, "enabled", enabled);
        pd_wiremap_insert_boolean(&answer, "touchExploration", enabled);
        reply_map_and_free(reply, &answer);
    } else if (pd_str_eq_c(method, "textScale")) {
        pd_wiremap answer = {0};
        text_scale_snapshot(runtime, &answer);
        reply_map_and_free(reply, &answer);
    } else if (pd_str_eq_c(method, "setTextScale")) {
        double multiplier;
        if (!pd_wiremap_number(&request, "multiplier", &multiplier)) {
            pd_reply_failure(reply, "Text scale multiplier is required");
        } else {
            runtime->settings.text_multiplier = clampf((float)multiplier, 0.5f, 3.0f);
            double maximum;
            if (pd_wiremap_number(&request, "maxSystemScale", &maximum)) {
                float value = (float)maximum;
                runtime->settings.text_max_system = isnan(value) || value < 0.0f ? 0.0f : value;
            } else {
                runtime->settings.text_max_system = 0.0f;
            }
            if (!pd_settings_save(&runtime->settings)) {
                pd_reply_failure(reply, "Text scale could not be persisted");
            } else {
                pd_runtime_apply_text_scale(runtime);
                pd_wiremap answer = {0};
                text_scale_snapshot(runtime, &answer);
                reply_map_and_free(reply, &answer);
            }
        }
    } else {
        pd_reply_failuref(reply, "Unknown accessibility method %.*s", (int)method.len, method.ptr);
    }
    pd_wiremap_free(&request);
}

/* Applies a new effective text scale to layout and paint, live. */
void pd_runtime_apply_text_scale(pd_runtime *runtime) {
    float scale = pd_settings_effective_font_scale(&runtime->settings, runtime->system_font_scale);
    if (fabsf(runtime->metrics.font_scale - scale) < FLT_EPSILON) {
        return;
    }
    runtime->metrics.font_scale = scale;
    runtime->scene.environment.font_scale = scale;
    pam_desktop_engine_set_text_scale(runtime->engine, scale);
    pam_desktop_engine_invalidate_text_measurements(runtime->engine);
    pd_scene_invalidate_all(&runtime->scene);
    pd_runtime_relayout(runtime);
    pd_runtime_send_dimensions(runtime);
}

/* ---- view-ref ------------------------------------------------------------------------------------- */

static bool has_native_ref(const pd_scene *scene, uint64_t id, pd_str wanted) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    pd_str value;
    return node && pd_props_text(pd_scene_node_props(node), PD_KEY_NATIVE_REF, &value) && pd_str_eq(value, wanted);
}

static bool node_by_ref(const pd_runtime *runtime, pd_str reference, bool has_within, pd_str within, uint64_t *out) {
    const pd_scene *scene = &runtime->scene;
    bool has_ancestor = false;
    uint64_t ancestor = 0;
    size_t position = 0;
    const pd_scene_node *node;
    if (has_within) {
        size_t found = 0;
        while ((node = pd_scene_nodes_next(scene, &position)) != NULL) {
            if (has_native_ref(scene, node->id, within)) {
                if (found++ == 0) {
                    ancestor = node->id;
                }
            }
        }
        /* `within` must name a unique ancestor. */
        if (found != 1) {
            return false;
        }
        has_ancestor = true;
    }
    /* Prefer what is on screen (a covered route may carry the same ref):
     * the first visible candidate, else the first one. */
    bool has_first = false, has_visible = false;
    uint64_t first = 0, visible = 0;
    position = 0;
    while ((node = pd_scene_nodes_next(scene, &position)) != NULL) {
        uint64_t id = node->id;
        if (!has_native_ref(scene, id, reference)) {
            continue;
        }
        if (has_ancestor && (id == ancestor || !pd_scene_is_within(scene, id, ancestor))) {
            continue;
        }
        if (!has_first) {
            has_first = true;
            first = id;
        }
        if (!has_visible && pd_scene_is_effectively_visible(scene, id)) {
            has_visible = true;
            visible = id;
        }
    }
    if (has_visible) {
        *out = visible;
        return true;
    }
    if (has_first) {
        *out = first;
        return true;
    }
    return false;
}

/* The text input a view-ref command targets: the view, or the first input inside it. */
static bool input_under(const pd_scene *scene, uint64_t id, uint64_t *out) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    if (!node) {
        return false;
    }
    if (node->kind == PD_KIND_INPUT) {
        *out = id;
        return true;
    }
    size_t count = 0;
    pd_node_id *children = pd_scene_ordered_children(scene, id, &count);
    bool found = false;
    for (size_t i = 0; i < count && !found; i++) {
        found = input_under(scene, children[i], out);
    }
    free(children);
    return found;
}

static bool view_focus_target(const pd_scene *scene, uint64_t id, bool has_input, uint64_t input, uint64_t *out) {
    const pd_scene_node *node = pd_scene_node_get(scene, id);
    uint64_t target;
    if (node && pd_scene_node_is_pressable(node)) {
        target = node->id;
    } else if (has_input) {
        target = input;
    } else {
        return false;
    }
    const pd_scene_node *found = pd_scene_node_get(scene, target);
    if (!found) {
        return false;
    }
    pd_props props = pd_scene_node_props(found);
    if (pd_scene_is_effectively_visible(scene, target) && pd_props_flag_or(props, PD_KEY_VISIBLE, true) &&
        pd_props_flag_or(props, PD_KEY_ENABLED, true)) {
        *out = target;
        return true;
    }
    return false;
}

static void view_ref_module(pd_runtime *runtime, pd_str method, const uint8_t *payload, size_t len,
                            pd_reply reply) {
    pd_wiremap request;
    const char *error = NULL;
    if (!request_map(payload, len, &request, &error)) {
        pd_reply_failure(reply, "Invalid view ref request");
        return;
    }
    pd_str reference;
    if (!pd_wiremap_text(&request, "ref", &reference) || reference.len == 0) {
        pd_wiremap_free(&request);
        pd_reply_failure(reply, "A valid nativeRef is required.");
        return;
    }
    pd_str within = {"", 0};
    bool has_within = pd_wiremap_text(&request, "within", &within) && within.len > 0;
    uint64_t id;
    if (!node_by_ref(runtime, reference, has_within, within, &id)) {
        if (has_within) {
            pd_reply_failuref(reply, "No mounted view has nativeRef %.*s within %.*s.", (int)reference.len,
                              reference.ptr, (int)within.len, within.ptr);
        } else {
            pd_reply_failuref(reply, "No mounted view has nativeRef %.*s.", (int)reference.len, reference.ptr);
        }
        pd_wiremap_free(&request);
        return;
    }
    uint64_t input = 0;
    bool has_input = input_under(&runtime->scene, id, &input);
    pd_host_command command;
    memset(&command, 0, sizeof command);
    if (pd_str_eq_c(method, "focus")) {
        uint64_t target;
        if (view_focus_target(&runtime->scene, id, has_input, input, &target)) {
            command.kind = PD_COMMAND_FOCUS;
            command.has_id = true;
            command.id = target;
            pd_host_commands_push(&runtime->commands, &command);
            pd_reply_done(reply);
        } else {
            pd_reply_failuref(reply, "The view %.*s is not an enabled, visible input or pressable.",
                              (int)reference.len, reference.ptr);
        }
    } else if (pd_str_eq_c(method, "blur")) {
        command.kind = PD_COMMAND_FOCUS;
        pd_host_commands_push(&runtime->commands, &command);
        pd_reply_done(reply);
    } else if (pd_str_eq_c(method, "clear")) {
        if (has_input) {
            pd_ctx ctx = pd_runtime_ctx(runtime);
            /* Like the user clearing it: the change event fires with ''. */
            pd_inputs_set_text(runtime->inputs, &ctx, input, pd_str_make("", 0));
            pd_reply_done(reply);
        } else {
            pd_reply_failuref(reply, "The view %.*s is not a text input.", (int)reference.len, reference.ptr);
        }
    } else if (pd_str_eq_c(method, "setSelection")) {
        if (has_input) {
            pd_str text;
            uint32_t length = pd_inputs_text(runtime->inputs, input, &text) ? pd_utf16_len(text) : 0;
            int64_t start = 0, end = 0;
            pd_wiremap_integer(&request, "start", &start);
            pd_wiremap_integer(&request, "end", &end);
            /* `x.max(0) as u32` truncates. */
            uint32_t from = (uint32_t)(uint64_t)(start < 0 ? 0 : start);
            uint32_t to = (uint32_t)(uint64_t)(end < 0 ? 0 : end);
            from = from < length ? from : length;
            to = to < from ? from : to > length ? length : to;
            command.kind = PD_COMMAND_INPUT_SELECTION;
            command.id = input;
            command.start = from;
            command.end = to;
            pd_host_commands_push(&runtime->commands, &command);
            pd_reply_done(reply);
        } else {
            pd_reply_failuref(reply, "The view %.*s is not a text input.", (int)reference.len, reference.ptr);
        }
    } else if (pd_str_eq_c(method, "isFocused")) {
        uint64_t focused = 0;
        bool is_focused = (has_input && pd_inputs_is_focused(runtime->inputs, input)) ||
                          (pd_interaction_focused(runtime->interaction, &focused) && focused == id);
        pd_wiremap answer = {0};
        pd_wiremap_insert_boolean(&answer, "focused", is_focused);
        reply_map_and_free(reply, &answer);
    } else if (pd_str_eq_c(method, "measure")) {
        const pd_scene_node *node = pd_scene_node_get(&runtime->scene, id);
        if (!node) {
            pd_reply_failuref(reply, "The view %.*s has not been laid out.", (int)reference.len, reference.ptr);
        } else {
            const pd_scene_node *parent = pd_scene_node_get(&runtime->scene, node->parent);
            float parent_x = parent ? parent->frame.x : 0.0f;
            float parent_y = parent ? parent->frame.y : 0.0f;
            pd_point window = pd_scene_window_origin(&runtime->scene, id);
            pd_wiremap answer = {0};
            pd_wiremap_insert_float(&answer, "x", (double)(node->frame.x - parent_x));
            pd_wiremap_insert_float(&answer, "y", (double)(node->frame.y - parent_y));
            pd_wiremap_insert_float(&answer, "width", (double)node->frame.width);
            pd_wiremap_insert_float(&answer, "height", (double)node->frame.height);
            pd_wiremap_insert_float(&answer, "windowX", (double)window.x);
            pd_wiremap_insert_float(&answer, "windowY", (double)window.y);
            pd_wiremap_insert_float(&answer, "pageX", (double)window.x);
            pd_wiremap_insert_float(&answer, "pageY", (double)window.y);
            reply_map_and_free(reply, &answer);
        }
    } else {
        pd_reply_failuref(reply, "Unknown view ref method %.*s", (int)method.len, method.ptr);
    }
    pd_wiremap_free(&request);
}

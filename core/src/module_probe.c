/* Battery, connectivity and power-saving state as each operating system
 * reports them (modules/probe.rs). Every probe is cheap enough to run on a
 * polling thread. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "pd_core_modules.h"
#include "pd_thread.h"
#include "pd_unicode.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif

/* ---- text helpers (Rust `str` methods) --------------------------------------------- */

static bool is_white(uint32_t c) { return pd_char_is_whitespace(c); }

static pd_str trim(pd_str text) {
    size_t start = 0, end = text.len;
    while (start < end) {
        size_t next = start;
        if (!is_white(pd_utf8_next(text.ptr, end, &next))) {
            break;
        }
        start = next;
    }
    while (end > start) {
        size_t before = end;
        if (!is_white(pd_utf8_prev(text.ptr, &before))) {
            break;
        }
        end = before;
    }
    return pd_str_make(text.ptr + start, end - start);
}

/* `str::lines`: the next line (without `\n` or `\r\n`); false at the end. */
static bool next_line(pd_str text, size_t *at, pd_str *line) {
    if (*at >= text.len) {
        return false;
    }
    const char *start = text.ptr + *at;
    const char *newline = memchr(start, '\n', text.len - *at);
    size_t len = newline ? (size_t)(newline - start) : text.len - *at;
    *at += len + (newline ? 1 : 0);
    /* A final `\r` without `\n` stays in the last line. */
    if (newline && len > 0 && start[len - 1] == '\r') {
        len--;
    }
    *line = pd_str_make(start, len);
    return true;
}

/* `split_whitespace`: up to `capacity` fields; returns the full count. */
static size_t fields_of(pd_str line, pd_str *fields, size_t capacity) {
    size_t count = 0, at = 0;
    while (at < line.len) {
        size_t next = at;
        uint32_t c = pd_utf8_next(line.ptr, line.len, &next);
        if (is_white(c)) {
            at = next;
            continue;
        }
        size_t start = at;
        while (at < line.len) {
            next = at;
            c = pd_utf8_next(line.ptr, line.len, &next);
            if (is_white(c)) {
                break;
            }
            at = next;
        }
        if (count < capacity) {
            fields[count] = pd_str_make(line.ptr + start, at - start);
        }
        count++;
    }
    return count;
}

static bool starts_with(pd_str text, const char *prefix, pd_str *rest) {
    size_t n = strlen(prefix);
    if (text.len < n || memcmp(text.ptr, prefix, n) != 0) {
        return false;
    }
    *rest = pd_str_make(text.ptr + n, text.len - n);
    return true;
}

static bool contains(pd_str text, const char *needle) {
    size_t n = strlen(needle);
    for (size_t i = 0; n <= text.len && i <= text.len - n; i++) {
        if (memcmp(text.ptr + i, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

static double clamp_unit(double value) {
    if (value < 0.0) {
        value = 0.0;
    }
    if (value > 1.0) {
        value = 1.0;
    }
    return value;
}

/* ---- Linux --------------------------------------------------------------------------- */

size_t pd_probe_default_route_interfaces(pd_str ipv4, pd_str ipv6, pd_string *out) {
    size_t count = 0, at = 0;
    pd_str line;
    bool first = true;
    while (next_line(ipv4, &at, &line)) {
        if (first) {
            first = false;
            continue;
        }
        pd_str f[8];
        size_t n = fields_of(line, f, 8);
        /* Iface Destination Gateway Flags … Mask: destination and mask 0. */
        if (n >= 8 && pd_str_eq_c(f[1], "00000000") && pd_str_eq_c(f[7], "00000000")) {
            pd_string_push(out, f[0].ptr, f[0].len);
            pd_string_push(out, "", 1);
            count++;
        }
    }
    at = 0;
    while (next_line(ipv6, &at, &line)) {
        pd_str f[10];
        size_t n = fields_of(line, f, 10);
        if (n < 10) {
            continue;
        }
        bool zero = true;
        for (size_t i = 0; i < f[0].len; i++) {
            zero = zero && f[0].ptr[i] == '0';
        }
        /* dest/prefix … flags device: ::/0 that is not the unreachable entry. */
        if (zero && pd_str_eq_c(f[1], "00") && !pd_str_eq_c(f[9], "lo")) {
            pd_string_push(out, f[9].ptr, f[9].len);
            pd_string_push(out, "", 1);
            count++;
        }
    }
    return count;
}

#if defined(__linux__) || (!defined(_WIN32) && !defined(__APPLE__))

/* `fs::read_to_string(path).unwrap_or_default()`; false when it failed. */
static bool read_text(const char *directory, const char *name, pd_string *out) {
    char *path = pd_path_join(directory, name);
    uint8_t *bytes = NULL;
    size_t len = 0;
    bool ok = pd_read_file(path, &bytes, &len);
    free(path);
    out->ptr = NULL;
    out->len = out->cap = 0;
    if (!ok) {
        return false;
    }
    if (!pd_utf8_valid((const char *)bytes, len)) {
        free(bytes);
        return false;
    }
    out->ptr = (char *)bytes;
    out->len = len;
    out->cap = len + 1;
    return true;
}

static bool exists(const char *directory, const char *name) {
    char *path = pd_path_join(directory, name);
    struct stat info;
    bool found = stat(path, &info) == 0;
    free(path);
    return found;
}

static void battery(double *level, bool *charging) {
    *level = -1.0;
    *charging = false;
    DIR *entries = opendir("/sys/class/power_supply");
    if (!entries) {
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(entries)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char *path = pd_path_join("/sys/class/power_supply", entry->d_name);
        pd_string text;
        read_text(path, "type", &text);
        bool is_battery = pd_str_eq_c(trim(pd_string_view(&text)), "Battery");
        pd_string_free(&text);
        if (!is_battery) {
            free(path);
            continue;
        }
        /* Peripherals (mice, headsets) report batteries too. */
        bool device = read_text(path, "scope", &text) && pd_str_eq_c(trim(pd_string_view(&text)), "Device");
        pd_string_free(&text);
        if (device) {
            free(path);
            continue;
        }
        double capacity = 0.0;
        bool parsed = read_text(path, "capacity", &text) && pd_parse_f64(trim(pd_string_view(&text)), &capacity);
        pd_string_free(&text);
        if (!parsed) {
            free(path);
            continue;
        }
        read_text(path, "status", &text);
        pd_str state = trim(pd_string_view(&text));
        *level = clamp_unit(capacity / 100.0);
        *charging = pd_str_eq_c(state, "Charging") || pd_str_eq_c(state, "Full");
        pd_string_free(&text);
        free(path);
        break;
    }
    closedir(entries);
}

static bool listed(const pd_string *names, size_t count, const char *name) {
    size_t at = 0;
    for (size_t i = 0; i < count; i++) {
        const char *item = names->ptr + at;
        if (strcmp(item, name) == 0) {
            return true;
        }
        at += strlen(item) + 1;
    }
    return false;
}

static int64_t network(void) {
    DIR *entries = opendir("/sys/class/net");
    if (!entries) {
        return PD_NETWORK_OTHER;
    }
    pd_string ipv4, ipv6, routes = {0};
    read_text("/proc/net", "route", &ipv4);
    read_text("/proc/net", "ipv6_route", &ipv6);
    size_t route_count = pd_probe_default_route_interfaces(pd_string_view(&ipv4), pd_string_view(&ipv6), &routes);
    pd_string_free(&ipv4);
    pd_string_free(&ipv6);
    int64_t connected = PD_NETWORK_NONE;
    struct dirent *entry;
    while ((entry = readdir(entries)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char *path = pd_path_join("/sys/class/net", entry->d_name);
        pd_string state, carrier_text;
        read_text(path, "operstate", &state);
        bool carrier = read_text(path, "carrier", &carrier_text) && pd_str_eq_c(trim(pd_string_view(&carrier_text)), "1");
        pd_string_free(&carrier_text);
        pd_str s = trim(pd_string_view(&state));
        /* Tunnels (VPN, WireGuard, PPP) report `unknown` with a carrier. */
        bool up = pd_str_eq_c(s, "up") || (pd_str_eq_c(s, "unknown") && carrier);
        pd_string_free(&state);
        if (strcmp(entry->d_name, "lo") == 0 || !up) {
            free(path);
            continue;
        }
        if (exists(path, "wireless")) {
            connected = connected > PD_NETWORK_WIFI ? connected : PD_NETWORK_WIFI;
        } else if (exists(path, "device")) {
            free(path);
            closedir(entries);
            pd_string_free(&routes);
            return PD_NETWORK_ETHERNET;
        } else if (listed(&routes, route_count, entry->d_name)) {
            /* A virtual link (VPN, VM or container NIC) that carries the
             * default route; a bridge without it (docker0) is not online. */
            connected = connected > PD_NETWORK_OTHER ? connected : PD_NETWORK_OTHER;
        }
        free(path);
    }
    closedir(entries);
    pd_string_free(&routes);
    return connected;
}

/* The firmware power profile, where the machine exposes one. */
static bool low_power(void) {
    pd_string text;
    bool low = false;
    if (read_text("/sys/firmware/acpi", "platform_profile", &text)) {
        pd_str profile = trim(pd_string_view(&text));
        low = pd_str_eq_c(profile, "low-power") || pd_str_eq_c(profile, "quiet");
    }
    pd_string_free(&text);
    return low;
}

pd_device_status pd_probe_status(void) {
    pd_device_status status;
    battery(&status.battery_level, &status.charging);
    status.network = network();
    status.low_power = low_power();
    return status;
}

bool pd_low_power_hint(void) { return low_power(); }

#endif

/* ---- macOS ------------------------------------------------------------------------- */

void pd_probe_parse_battery(pd_str text, double *level, bool *charging) {
    size_t at = 0;
    pd_str line;
    while (next_line(text, &at, &line)) {
        if (!contains(line, "InternalBattery")) {
            continue;
        }
        const char *percent = memchr(line.ptr, '%', line.len);
        if (!percent) {
            continue;
        }
        size_t end = (size_t)(percent - line.ptr);
        size_t start = end;
        while (start > 0 && line.ptr[start - 1] >= '0' && line.ptr[start - 1] <= '9') {
            start--;
        }
        double value;
        if (!pd_parse_f64(pd_str_make(line.ptr + start, end - start), &value)) {
            continue;
        }
        /* `line[end..].split(';').nth(1)` */
        pd_str state = {"", 0};
        const char *semicolon = memchr(line.ptr + end, ';', line.len - end);
        if (semicolon) {
            const char *after = semicolon + 1;
            size_t remaining = line.len - (size_t)(after - line.ptr);
            const char *next = memchr(after, ';', remaining);
            state = trim(pd_str_make(after, next ? (size_t)(next - after) : remaining));
        }
        *level = clamp_unit(value / 100.0);
        *charging = pd_str_eq_c(state, "charging") || pd_str_eq_c(state, "charged") ||
                    pd_str_eq_c(state, "finishing charge");
        return;
    }
    *level = -1.0;
    *charging = false;
}

bool pd_probe_parse_low_power(pd_str text) {
    size_t at = 0;
    pd_str line;
    while (next_line(text, &at, &line)) {
        pd_str f[2];
        size_t n = fields_of(line, f, 2);
        if (n >= 2 && pd_str_eq_c(f[0], "lowpowermode") && pd_str_eq_c(f[1], "1")) {
            return true;
        }
    }
    return false;
}

bool pd_probe_is_wifi(pd_str ports, pd_str device) {
    pd_str port = {"", 0};
    size_t at = 0;
    pd_str line, rest;
    while (next_line(ports, &at, &line)) {
        if (starts_with(line, "Hardware Port:", &rest)) {
            port = trim(rest);
        } else if (starts_with(line, "Device:", &rest) && pd_str_eq(trim(rest), device)) {
            return contains(port, "Wi-Fi") || contains(port, "AirPort");
        }
    }
    return false;
}

#if defined(__APPLE__)

/* `Command::new(program).args(..).output()` stdout, lossy; "" on failure. */
static pd_string output(const char *program, char *const arguments[]) {
    pd_string text = {0};
    int pipes[2];
    if (pipe(pipes) != 0) {
        return text;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, pipes[1], 1);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, pipes[0]);
    pid_t pid;
    int failed = posix_spawn(&pid, program, &actions, NULL, arguments, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(pipes[1]);
    if (failed == 0) {
        char chunk[4096];
        ssize_t n;
        while ((n = read(pipes[0], chunk, sizeof chunk)) != 0) {
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            pd_string_push(&text, chunk, (size_t)n);
        }
        int status;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }
    close(pipes[0]);
    return text;
}

static int64_t network(void) {
    char *const route_arguments[] = {"route", "-n", "get", "default", NULL};
    pd_string route = output("/sbin/route", route_arguments);
    size_t at = 0;
    pd_str line, rest;
    bool found = false;
    pd_str device = {"", 0};
    pd_str all = pd_string_view(&route);
    while (next_line(all, &at, &line)) {
        if (starts_with(trim(line), "interface:", &rest)) {
            device = trim(rest);
            found = true;
            break;
        }
    }
    int64_t result = PD_NETWORK_NONE;
    if (found) {
        char *const port_arguments[] = {"networksetup", "-listallhardwareports", NULL};
        pd_string ports = output("/usr/sbin/networksetup", port_arguments);
        result = pd_probe_is_wifi(pd_string_view(&ports), device) ? PD_NETWORK_WIFI : PD_NETWORK_ETHERNET;
        pd_string_free(&ports);
    }
    pd_string_free(&route);
    return result;
}

/* The system tools are asked at most every 10 s. */
static pd_mutex known_lock = {PTHREAD_MUTEX_INITIALIZER};
static bool known_valid;
static uint64_t known_at;
static pd_device_status known;

pd_device_status pd_probe_status(void) {
    pd_mutex_lock(&known_lock);
    if (known_valid && pd_monotonic_ms() - known_at < 10000) {
        pd_device_status status = known;
        pd_mutex_unlock(&known_lock);
        return status;
    }
    char *const battery_arguments[] = {"pmset", "-g", "batt", NULL};
    char *const power_arguments[] = {"pmset", "-g", NULL};
    pd_string battery = output("/usr/bin/pmset", battery_arguments);
    pd_device_status status;
    pd_probe_parse_battery(pd_string_view(&battery), &status.battery_level, &status.charging);
    pd_string_free(&battery);
    status.network = network();
    pd_string power = output("/usr/bin/pmset", power_arguments);
    status.low_power = pd_probe_parse_low_power(pd_string_view(&power));
    pd_string_free(&power);
    known = status;
    known_at = pd_monotonic_ms();
    known_valid = true;
    pd_mutex_unlock(&known_lock);
    return status;
}

bool pd_low_power_hint(void) {
    if (pthread_mutex_trylock(&known_lock.lock) != 0) {
        return false;
    }
    bool low = known_valid && known.low_power;
    pd_mutex_unlock(&known_lock);
    return low;
}

#endif

/* ---- Windows ------------------------------------------------------------------------ */

#if defined(_WIN32)

static int64_t network(void) {
    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16 * 1024;
    for (int attempt = 0; attempt < 3; attempt++) {
        uint64_t *buffer = pd_xcalloc((size + 7) / 8, 8);
        IP_ADAPTER_ADDRESSES *first = (IP_ADAPTER_ADDRESSES *)buffer;
        ULONG result = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, first, &size);
        if (result == NO_ERROR) {
            int64_t best = PD_NETWORK_NONE;
            for (IP_ADAPTER_ADDRESSES *current = first; current; current = current->Next) {
                if (current->OperStatus != IfOperStatusUp || current->IfType == 24 ||
                    current->FirstGatewayAddress == NULL) {
                    continue;
                }
                switch (current->IfType) {
                case 6: free(buffer); return PD_NETWORK_ETHERNET;
                case 71: best = PD_NETWORK_WIFI; break;
                case 243:
                case 244:
                    if (best != PD_NETWORK_WIFI) {
                        best = PD_NETWORK_CELLULAR;
                    }
                    break;
                default:
                    if (best == PD_NETWORK_NONE) {
                        best = PD_NETWORK_OTHER;
                    }
                    break;
                }
            }
            free(buffer);
            return best;
        }
        free(buffer);
        if (result != ERROR_BUFFER_OVERFLOW) {
            return PD_NETWORK_OTHER;
        }
    }
    return PD_NETWORK_OTHER;
}

pd_device_status pd_probe_status(void) {
    pd_device_status status = {-1.0, false, 0, false};
    SYSTEM_POWER_STATUS power;
    memset(&power, 0, sizeof power);
    if (GetSystemPowerStatus(&power)) {
        bool present = power.BatteryFlag != 255 && (power.BatteryFlag & 128) == 0 && power.BatteryLifePercent <= 100;
        status.battery_level = present ? (double)power.BatteryLifePercent / 100.0 : -1.0;
        status.charging = present && ((power.BatteryFlag & 8) != 0 ||
                                      (power.ACLineStatus == 1 && power.BatteryLifePercent == 100));
        status.low_power = power.SystemStatusFlag == 1;
    }
    status.network = network();
    return status;
}

bool pd_low_power_hint(void) { return pd_probe_status().low_power; }

#endif

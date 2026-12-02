/* The render core's own modules (modules/{timers,storage,system,probe}.rs):
 * what PHP reaches through `pam_desktop_call` without the host binary's
 * modules. Each constructor returns a `pd_host_module` the runtime owns
 * (released with its `free`). */
#ifndef PD_CORE_MODULES_H
#define PD_CORE_MODULES_H

#include "pd_base.h"
#include "pd_module_support.h"
#include "pd_modules_assumed.h"
#include "pd_wiremap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- probe.rs ------------------------------------------------------------------ */

#define PD_NETWORK_NONE 1
#define PD_NETWORK_WIFI 2
#define PD_NETWORK_CELLULAR 3
#define PD_NETWORK_ETHERNET 4
#define PD_NETWORK_OTHER 5

typedef struct pd_device_status {
    double battery_level; /* 0..=1, -1 when there is no battery or it is unknown */
    bool charging;
    int64_t network;
    bool low_power;
} pd_device_status;

/* `probe::status()` */
pd_device_status pd_probe_status(void);
/* `probe::low_power_hint()`: never waits (asked from the UI thread). */
bool pd_low_power_hint(void);
/* Linux `default_route_interfaces`: names separated by NUL in `out`
 * (each pushed with its NUL); returns the count. */
size_t pd_probe_default_route_interfaces(pd_str ipv4, pd_str ipv6, pd_string *out);
/* macOS parsers (`pmset -g batt`, `pmset -g`, `networksetup
 * -listallhardwareports`). */
void pd_probe_parse_battery(pd_str text, double *level, bool *charging);
bool pd_probe_parse_low_power(pd_str text);
bool pd_probe_is_wifi(pd_str ports, pd_str interface);

/* ---- system.rs ------------------------------------------------------------------ */

/* `device_status()`: battery, charging, network type, expensive network,
 * low power, as a WireMap (free with pd_wiremap_free). */
pd_wiremap pd_device_status_map(void);
/* The same map from a given status (tests, fixtures). */
pd_wiremap pd_device_status_map_of(pd_device_status status);

pd_host_module *pd_device_module_new(void);
pd_host_module *pd_permissions_module_new(void);
/* `Linking::new(initial)`: `launch_url` NULL for None. */
pd_host_module *pd_linking_new(const char *launch_url);
/* `Linking::deliver`: a link arrived while the app runs. Any thread. */
void pd_linking_deliver(pd_host_module *linking, pd_str url);
/* `Cache::new(cache_directory)` */
pd_host_module *pd_cache_module_new(const char *cache_directory);
pd_host_module *pd_background_module_new(void);
/* `toast` without the plugin's host: answers every call with success. */
pd_host_module *pd_toast_module_new(void);

#define PD_IMAGE_CACHE_DIRECTORY "pam-images-v1"
#define PD_MEDIA_CACHE_DIRECTORY "pam-media-v1"

/* `can_open_url`: http(s), mailto, tel and geo URLs with something after the colon. */
bool pd_can_open_url(pd_str url);
/* `open_url`: NULL on success, else the message (malloc'd). */
char *pd_open_url(pd_str url);
/* `locale_tag()`: the BCP-47 tag of the process locale (malloc'd). */
char *pd_locale_tag(void);
/* `time_zone()`: the IANA id of the system's zone, `UTC` when unknown (malloc'd). */
char *pd_time_zone(void);

/* ---- storage.rs, timers.rs ------------------------------------------------------- */

/* `Storage::new(data_directory)`: values in `<data>/storage.json`. */
pd_host_module *pd_storage_module_new(const char *data_directory);
/* Tests: `Store::values()` validation of keys. */
bool pd_storage_valid_key(pd_str key);
pd_host_module *pd_timers_module_new(void);

/* ---- registration -------------------------------------------------------------------- */

/* The core's own modules in the order runtime.rs registers them: timers,
 * storage, device, permissions, linking, cache, background, toast. `linking`
 * also stays reachable through `*linking` for pd_linking_deliver. `add` takes
 * ownership of each module. */
void pd_core_modules_create(const char *data_directory, const char *cache_directory, const char *launch_url,
                            void (*add)(void *context, const char *name, pd_host_module *module), void *context,
                            pd_host_module **linking);

#ifdef __cplusplus
}
#endif

#endif

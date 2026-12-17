// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_net: Wi-Fi in AP+STA mode, the setup hotspot and its captive DNS,
// scanning, joining with the failure classified, mDNS, SNTP, and Improv
// Wi-Fi on the serial port (docs/architecture.md#wi-fi-and-setup-kb_net).

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_WIFI_IDLE = 0,
    KB_WIFI_JOINING,   // associating and checking the password
    KB_WIFI_DHCP,      // associated, waiting for an address
    KB_WIFI_JOINED,
    KB_WIFI_FAILED,
} kb_wifi_phase_t;

typedef enum {
    KB_WIFI_ERR_NONE = 0,
    KB_WIFI_ERR_WRONG_PASSWORD,
    KB_WIFI_ERR_NOT_FOUND,
    KB_WIFI_ERR_NO_IP,
} kb_wifi_error_t;

const char *kb_wifi_phase_name(kb_wifi_phase_t p); // "idle", "joining", ...
const char *kb_wifi_error_name(kb_wifi_error_t e); // NULL for none, "wrong_password", ...

// Bring up the network interfaces and the Wi-Fi driver, and work out the
// bridge ID from the base MAC.
esp_err_t kb_net_init(void);

// Join the saved network, or start the setup hotspot when there is none.
// While setup is not finished the hotspot stays up as well.
esp_err_t kb_net_start(bool setup_done);

// Names. The bridge ID is the last 4 hex digits of the base (station) MAC.
const char *kb_net_bridge_id(void);       // "7F3A"
const char *kb_net_hotspot_ssid(void);    // "KazeBridge32-7F3A"
const char *kb_net_display_name(void);    // "KazeBridge32 7F3A"
void kb_net_hostname(char *out, size_t len); // the name mDNS really got, with ".local"
void kb_net_base_mac(uint8_t mac[6]);

// Scanning (on the hotspot during setup).
esp_err_t kb_net_scan_start(void);
cJSON *kb_net_scan_json(void);            // {"scanning", "networks": [...]}

// Join a network. Asynchronous: follow kb_net_phase(). The network is
// saved once the bridge has an address.
esp_err_t kb_net_join(const char *ssid, const char *password);
kb_wifi_phase_t kb_net_phase(void);
kb_wifi_error_t kb_net_error(void);
const char *kb_net_join_ssid(void);       // the network being joined or joined
bool kb_net_current_ssid(char *out, size_t len); // the network the station is on now

bool kb_net_connected(void);              // station has an address
bool kb_net_sta_ip(char *out, size_t len);
int kb_net_rssi(void);                    // 0 when not connected
const char *kb_net_rssi_level(int rssi);  // "excellent", "good", "fair", "weak"
bool kb_net_saved_ssid(char *out, size_t len);

// The network group of Bridge information (http-api.md, /api/bridge).
cJSON *kb_net_info_json(void);

// The bridge's name and IPv4 settings (http-api.md#network).
cJSON *kb_net_network_json(void);
// NULL: the default, kazebridge32-xxxx. ESP_ERR_INVALID_ARG for a bad name.
esp_err_t kb_net_set_hostname(const char *name);
bool kb_net_hostname_valid(const char *name);
// {"mode": "dhcp"} or {"mode": "static", "ip", "netmask", "gateway", "dns"}.
// Saved for the current network and applied about a second later.
// ESP_ERR_INVALID_ARG for addresses that don't make a subnet.
esp_err_t kb_net_set_ipv4(const cJSON *ipv4);
// Back to DHCP (the button hold).
void kb_net_reset_ipv4(void);
// Change Network after setup: turn the hotspot on and join `ssid`; the saved
// network stays saved until the new one has an address.
esp_err_t kb_net_change(const char *ssid, const char *password);

// The setup hotspot.
bool kb_net_hotspot_on(void);
void kb_net_hotspot_stop_after(uint32_t seconds);
int kb_net_hotspot_off_in(void);          // seconds until it turns off, -1 when not scheduled
// Whether an IPv4 address (network byte order) belongs to a hotspot client.
bool kb_net_is_hotspot_client(uint32_t addr);

// Time: SNTP once joined; the browser's clock until then.
bool kb_net_time_synced(void);
void kb_net_set_time(int64_t epoch);
void kb_net_set_tz_offset(int minutes_east); // applied to log times and "errors today"
int kb_net_tz_offset_now(void);              // the current UTC offset in minutes east
// The time zone (http-api.md#time-zone), kept in the "ui" document.
cJSON *kb_net_timezone_json(void);
// From the settings page: `automatic`, or a zone `name` and its POSIX `rule`.
esp_err_t kb_net_set_timezone(bool automatic, const char *name, const char *rule);
// From the browser (PUT /api/time): taken only while the time zone is
// automatic. `rule` and `name` may be NULL (an offset alone).
void kb_net_browser_timezone(int offset_min, const char *name, const char *rule);

// Something changed (phase, connection, hotspot). Called from the event task.
typedef void (*kb_net_listener_t)(void *ctx);
void kb_net_add_listener(kb_net_listener_t cb, void *ctx);

// Setup has finished: the hotspot now only returns when the network is lost.
void kb_net_setup_done(void);

// mDNS. HAP names the responder's host when it starts: kb_homekit calls
// kb_net_mdns_refresh() afterwards to put the bridge's name back. Matter
// needs its own host name for its records, so kb_matter calls
// kb_net_mdns_delegate() instead: the bridge's name is then answered as an
// extra (delegated) host name with the bridge's address.
void kb_net_mdns_refresh(void);
void kb_net_mdns_delegate(void);

// Improv Wi-Fi over the serial console (setup-flow.md#wi-fi-from-the-installer).
void kb_net_improv_start(const char *firmware_name, const char *firmware_version, const char *chip);

#ifdef __cplusplus
}
#endif

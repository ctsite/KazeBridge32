// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wi-Fi: the station, the setup hotspot, scanning and joining.
//
// Joining classifies a failure as one of the three outcomes the setup page
// explains: wrong password, network not found, no IP address. During setup
// the hotspot stays up (AP+STA), so the page sees the outcome live. In
// AP+STA mode the hotspot follows the station's channel; the page survives
// the move by reconnecting and reading the status again.

#include "kb_net.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_config_gen.h"
#include "kb_net_priv.h"
#include "kb_settings.h"
#include "lwip/ip4_addr.h"

static const char *TAG = "wifi";

#define JOIN_ATTEMPTS 3
#define DHCP_TIMEOUT_US (20 * 1000 * 1000LL)
#define JOIN_TIMEOUT_US (60 * 1000 * 1000LL) // one attempt; no event tells of one that never began
#define LOST_HOTSPOT_AFTER_US (5 * 60 * 1000 * 1000LL)
#define SETUP_HOTSPOT_AFTER_JOIN_S (30 * 60)
#define MAX_NETWORKS 24

kb_net_t g_net;

const char *kb_wifi_phase_name(kb_wifi_phase_t p)
{
    switch (p) {
    case KB_WIFI_JOINING:
        return "joining";
    case KB_WIFI_DHCP:
        return "dhcp";
    case KB_WIFI_JOINED:
        return "joined";
    case KB_WIFI_FAILED:
        return "failed";
    default:
        return "idle";
    }
}

const char *kb_wifi_error_name(kb_wifi_error_t e)
{
    switch (e) {
    case KB_WIFI_ERR_WRONG_PASSWORD:
        return "wrong_password";
    case KB_WIFI_ERR_NOT_FOUND:
        return "not_found";
    case KB_WIFI_ERR_NO_IP:
        return "no_ip";
    default:
        return NULL;
    }
}

const char *kb_net_rssi_level(int rssi)
{
    if (rssi == 0) {
        return "weak";
    }
    if (rssi >= -50) {
        return "excellent";
    }
    if (rssi >= -60) {
        return "good";
    }
    if (rssi >= -70) {
        return "fair";
    }
    return "weak";
}

void net_notify(void)
{
    for (int i = 0; i < g_net.n_listeners; i++) {
        g_net.listeners[i].cb(g_net.listeners[i].ctx);
    }
}

void kb_net_add_listener(kb_net_listener_t cb, void *ctx)
{
    if (g_net.n_listeners < 4) {
        g_net.listeners[g_net.n_listeners].ctx = ctx;
        g_net.listeners[g_net.n_listeners].cb = cb;
        g_net.n_listeners++;
    }
}

// ---- Names -------------------------------------------------------------------

const char *kb_net_bridge_id(void)
{
    return g_net.bridge_id;
}

const char *kb_net_hotspot_ssid(void)
{
    return g_net.ap_ssid;
}

const char *kb_net_display_name(void)
{
    return g_net.display_name;
}

void kb_net_base_mac(uint8_t mac[6])
{
    memcpy(mac, g_net.mac, 6);
}

// ---- Hotspot -------------------------------------------------------------------

static void ap_set_config(uint8_t channel)
{
    wifi_config_t ap = {0};
    size_t n = strlen(g_net.ap_ssid);
    memcpy(ap.ap.ssid, g_net.ap_ssid, n);
    ap.ap.ssid_len = (uint8_t)n;
    ap.ap.channel = channel ? channel : 1;
    // Open unless the build options give the hotspot a password.
    if (KB_CFG_HOTSPOT_PASSWORD[0]) {
        strlcpy((char *)ap.ap.password, KB_CFG_HOTSPOT_PASSWORD, sizeof(ap.ap.password));
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap.ap.authmode = WIFI_AUTH_OPEN;
    }
    ap.ap.max_connection = 4;
    ap.ap.beacon_interval = 100;
    esp_wifi_set_config(WIFI_IF_AP, &ap);
}

static void hotspot_start(void)
{
    if (g_net.ap_on) {
        return;
    }
    wifi_mode_t mode = WIFI_MODE_STA;
    esp_wifi_get_mode(&mode);
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    ap_set_config(0);
    // DHCP option 114 points captive-portal-aware phones at the page.
    static char uri[] = "http://192.168.4.1/";
    esp_netif_dhcps_stop(g_net.ap);
    esp_netif_dhcps_option(g_net.ap, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, uri, strlen(uri));
    esp_netif_dhcps_start(g_net.ap);
    g_net.ap_on = true;
    net_dns_start();
    ESP_LOGI(TAG, "Setup hotspot %s is on", g_net.ap_ssid);
    net_notify();
}

static void hotspot_stop(void)
{
    if (!g_net.ap_on) {
        return;
    }
    net_dns_stop();
    esp_wifi_set_mode(WIFI_MODE_STA);
    g_net.ap_on = false;
    g_net.ap_off_at_us = 0;
    ESP_LOGI(TAG, "Setup hotspot is off");
    net_notify();
}

bool kb_net_hotspot_on(void)
{
    return g_net.ap_on;
}

static void hotspot_timer_cb(void *arg)
{
    (void)arg;
    hotspot_stop();
}

void kb_net_hotspot_stop_after(uint32_t seconds)
{
    esp_timer_stop(g_net.ap_timer);
    if (!g_net.ap_on) {
        return;
    }
    if (seconds == 0) {
        hotspot_stop();
        return;
    }
    g_net.ap_off_at_us = esp_timer_get_time() + (int64_t)seconds * 1000000;
    esp_timer_start_once(g_net.ap_timer, (uint64_t)seconds * 1000000);
    ESP_LOGI(TAG, "Setup hotspot turns off in %lu s", (unsigned long)seconds);
}

int kb_net_hotspot_off_in(void)
{
    if (!g_net.ap_on || !g_net.ap_off_at_us) {
        return -1;
    }
    int64_t left = (g_net.ap_off_at_us - esp_timer_get_time()) / 1000000;
    return left > 0 ? (int)left : 0;
}

bool kb_net_is_hotspot_client(uint32_t addr)
{
    if (!g_net.ap_on) {
        return false;
    }
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(g_net.ap, &ip) != ESP_OK) {
        return false;
    }
    return (addr & ip.netmask.addr) == (ip.ip.addr & ip.netmask.addr);
}

// ---- Station ----------------------------------------------------------------------

static esp_err_t set_sta_config(const char *ssid, const char *password)
{
    wifi_config_t sta = {0};
    // A 32-byte SSID, and a password given as the 64-digit hex key, fill
    // their fields without a terminating zero.
    memcpy(sta.sta.ssid, ssid, strnlen(ssid, sizeof(sta.sta.ssid)));
    if (password) {
        memcpy(sta.sta.password, password, strnlen(password, sizeof(sta.sta.password)));
    }
    sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    sta.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    sta.sta.threshold.authmode = WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;
    sta.sta.pmf_cfg.required = false;
    return esp_wifi_set_config(WIFI_IF_STA, &sta);
}

// Leave the network and connect to another. The driver refuses new details
// while it is connecting, and would go on with the old ones, so the event of
// this leaving must not connect again (`switching`) until the new connection
// is under way.
static esp_err_t switch_sta(const char *ssid, const char *password)
{
    esp_err_t err = ESP_FAIL;
    g_net.switching = true;
    g_net.linked = false;
    for (int i = 0; i < 10; i++) {
        esp_wifi_disconnect();
        err = set_sta_config(ssid, password);
        if (err != ESP_ERR_WIFI_STATE) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Setting the network failed: %s", esp_err_to_name(err));
    } else {
        net_ipv4_prepare(ssid);
        err = esp_wifi_connect();
        if (err == ESP_ERR_WIFI_CONN) {
            err = ESP_OK; // under way already
        }
    }
    g_net.switching = false;
    return err;
}

bool kb_net_saved_ssid(char *out, size_t len)
{
    return kb_settings_get_str("net", "ssid", out, len) && out[0];
}

// A passphrase of up to 63 characters, or the key itself as 64 hex digits.
static bool password_ok(const char *p)
{
    size_t n = p ? strlen(p) : 0;
    if (n <= 63) {
        return true;
    }
    if (n > 64) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!isxdigit((unsigned char)p[i])) {
            return false;
        }
    }
    return true;
}

static void join_failed(kb_wifi_error_t err);

esp_err_t kb_net_join(const char *ssid, const char *password)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || !password_ok(password)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(g_net.lock, portMAX_DELAY);
    strlcpy(g_net.join_ssid, ssid, sizeof(g_net.join_ssid));
    strlcpy(g_net.join_pass, password ? password : "", sizeof(g_net.join_pass));
    g_net.joining = true;
    g_net.on_saved = false;
    g_net.fell_back = false;
    g_net.attempts = 0;
    g_net.phase = KB_WIFI_JOINING;
    g_net.error = KB_WIFI_ERR_NONE;
    g_net.got_ip = false;
    xSemaphoreGive(g_net.lock);
    esp_timer_stop(g_net.dhcp_timer);
    ESP_LOGI(TAG, "Joining \"%s\"", ssid);
    esp_timer_stop(g_net.reconnect_timer);
    esp_timer_start_once(g_net.dhcp_timer, JOIN_TIMEOUT_US);
    if (switch_sta(ssid, password) != ESP_OK) {
        // Nothing was tried, so nothing may be saved as joined.
        join_failed(KB_WIFI_ERR_NOT_FOUND);
        return ESP_OK;
    }
    net_notify();
    return ESP_OK;
}

esp_err_t kb_net_change(const char *ssid, const char *password)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || !password_ok(password)) {
        return ESP_ERR_INVALID_ARG;
    }
    // The page may lose the bridge while it tries; the hotspot is the way
    // back if the old network can't be reached either.
    esp_timer_stop(g_net.ap_timer);
    g_net.ap_off_at_us = 0;
    hotspot_start();
    return kb_net_join(ssid, password);
}

kb_wifi_phase_t kb_net_phase(void)
{
    return g_net.phase;
}

kb_wifi_error_t kb_net_error(void)
{
    return g_net.error;
}

const char *kb_net_join_ssid(void)
{
    return g_net.join_ssid;
}

bool kb_net_current_ssid(char *out, size_t len)
{
    wifi_ap_record_t ap;
    if (!kb_net_connected() || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return false;
    }
    strlcpy(out, (const char *)ap.ssid, len);
    return true;
}

bool kb_net_connected(void)
{
    return g_net.got_ip;
}

bool kb_net_sta_ip(char *out, size_t len)
{
    esp_netif_ip_info_t ip;
    if (!g_net.got_ip || esp_netif_get_ip_info(g_net.sta, &ip) != ESP_OK || ip.ip.addr == 0) {
        if (len) {
            out[0] = '\0';
        }
        return false;
    }
    snprintf(out, len, IPSTR, IP2STR(&ip.ip));
    return true;
}

int kb_net_rssi(void)
{
    wifi_ap_record_t ap;
    if (!g_net.got_ip || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
}

static kb_wifi_error_t classify(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
    case WIFI_REASON_BEACON_TIMEOUT:
        return KB_WIFI_ERR_NOT_FOUND;
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_802_1X_AUTH_FAILED:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_ASSOC_FAIL:
        return KB_WIFI_ERR_WRONG_PASSWORD;
    default:
        return KB_WIFI_ERR_NONE; // not decisive; try again
    }
}

static void connect_later(void)
{
    esp_timer_stop(g_net.reconnect_timer);
    esp_timer_start_once(g_net.reconnect_timer, 30 * 1000 * 1000);
}

// Connect to the saved network. Every failure to connect ends in an event
// that starts the timer again, except a call that failed itself.
static void connect_saved(void)
{
    if (esp_wifi_connect() != ESP_OK) {
        connect_later();
    }
}

static void join_failed(kb_wifi_error_t err)
{
    xSemaphoreTake(g_net.lock, portMAX_DELAY);
    g_net.phase = KB_WIFI_FAILED;
    g_net.error = err;
    g_net.joining = false;
    xSemaphoreGive(g_net.lock);
    esp_timer_stop(g_net.dhcp_timer);
    ESP_LOGW(TAG, "Joining \"%s\" failed: %s", g_net.join_ssid, kb_wifi_error_name(err));
    net_improv_on_result(false);
    // Go back to the saved network, if there is one and it is another (or
    // the same one with its saved password, after Change Network).
    char saved[33], pass[65] = "";
    bool have = kb_net_saved_ssid(saved, sizeof(saved));
    if (have) {
        kb_settings_get_str("net", "pass", pass, sizeof(pass));
    }
    if (have) {
        ESP_LOGI(TAG, "Back to \"%s\"", saved);
        // The very same details failed: they worked once, so the network is
        // probably away, and joining it later isn't a failed change.
        g_net.fell_back = strcmp(saved, g_net.join_ssid) != 0 || strcmp(pass, g_net.join_pass) != 0;
        g_net.on_saved = true;
        if (!g_net.lost_since_us) {
            g_net.lost_since_us = esp_timer_get_time();
        }
        if (switch_sta(saved, pass) != ESP_OK) {
            connect_later();
        }
    } else {
        esp_wifi_disconnect();
    }
    memset(pass, 0, sizeof(pass));
    net_notify();
}

static void dhcp_timer_cb(void *arg)
{
    (void)arg;
    if (g_net.joining && !g_net.got_ip) {
        join_failed(g_net.phase == KB_WIFI_DHCP ? KB_WIFI_ERR_NO_IP : KB_WIFI_ERR_NOT_FOUND);
    }
}

static void offline_timer_cb(void *arg)
{
    (void)arg;
    if (!g_net.got_ip && !g_net.joining && !g_net.ap_on) {
        ESP_LOGW(TAG, "No address for 5 minutes; starting the setup hotspot");
        hotspot_start();
    }
}

// On the saved network without an address: no event may come any more, so a
// timer brings the hotspot back. One that runs already goes on: only an
// address stops it.
static void watch_address(void)
{
    if (!esp_timer_is_active(g_net.offline_timer)) {
        esp_timer_start_once(g_net.offline_timer, LOST_HOTSPOT_AFTER_US);
    }
}

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    if (!g_net.got_ip && !g_net.joining) {
        connect_saved();
    }
}

static void save_network(void)
{
    cJSON *doc = kb_settings_load_obj("net");
    if (!doc) {
        return;
    }
    const char *old_ssid = kb_json_str(doc, "ssid", "");
    const char *old_pass = kb_json_str(doc, "pass", "");
    if (strcmp(old_ssid, g_net.join_ssid) != 0 || strcmp(old_pass, g_net.join_pass) != 0) {
        if (strcmp(old_ssid, g_net.join_ssid) != 0) {
            net_ipv4_forget_other(g_net.join_ssid);
            cJSON_Delete(doc);
            doc = kb_settings_load_obj("net");
            if (!doc) {
                return;
            }
        }
        kb_json_set_str(doc, "ssid", g_net.join_ssid);
        kb_json_set_str(doc, "pass", g_net.join_pass);
        kb_settings_save("net", doc);
    }
    cJSON_Delete(doc);
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    switch (id) {
    case WIFI_EVENT_SCAN_DONE:
        net_scan_done();
        break;
    case WIFI_EVENT_STA_CONNECTED:
        // `lost_since_us` goes on until there is an address: a router that
        // gives none is as good as away.
        g_net.linked = true;
        if (g_net.joining) {
            g_net.phase = KB_WIFI_DHCP;
            esp_timer_stop(g_net.dhcp_timer);
            esp_timer_start_once(g_net.dhcp_timer, DHCP_TIMEOUT_US);
            net_notify();
        } else {
            watch_address();
        }
        break;
    case WIFI_EVENT_STA_DISCONNECTED: {
        wifi_event_sta_disconnected_t *ev = data;
        bool had_ip = g_net.got_ip;
        g_net.got_ip = false;
        g_net.linked = false;
        if (g_net.switching) {
            break;
        }
        if (g_net.joining && g_net.phase == KB_WIFI_JOINING &&
            (ev->reason == WIFI_REASON_ASSOC_LEAVE || ev->reason == WIFI_REASON_STA_LEAVING)) {
            // Our own leaving of the network before, told late: no attempt.
            // The new one is under way, and the driver then refuses this.
            esp_wifi_connect();
            break;
        }
        if (g_net.joining) {
            kb_wifi_error_t err = classify(ev->reason);
            g_net.attempts++;
            ESP_LOGI(TAG, "Join attempt %d: reason %d", g_net.attempts, ev->reason);
            if (g_net.attempts >= JOIN_ATTEMPTS || (err == KB_WIFI_ERR_WRONG_PASSWORD && g_net.attempts >= 2)) {
                join_failed(err != KB_WIFI_ERR_NONE ? err : KB_WIFI_ERR_NOT_FOUND);
            } else {
                g_net.phase = KB_WIFI_JOINING;
                esp_timer_stop(g_net.dhcp_timer);
                esp_timer_start_once(g_net.dhcp_timer, JOIN_TIMEOUT_US);
                esp_wifi_connect();
            }
            break;
        }
        if (had_ip) {
            ESP_LOGW(TAG, "Disconnected from \"%s\" (reason %d)", g_net.join_ssid, ev->reason);
            g_net.lost_since_us = esp_timer_get_time();
            g_net.backoff_ms = 1000;
            net_notify();
        }
        if (g_net.on_saved) {
            // Keep trying the saved network with a growing pause, whatever
            // `phase` still says of a change that failed before.
            uint32_t ms = g_net.backoff_ms ? g_net.backoff_ms : 1000;
            g_net.backoff_ms = ms * 2 > 30000 ? 30000 : ms * 2;
            esp_timer_stop(g_net.reconnect_timer);
            esp_timer_start_once(g_net.reconnect_timer, (uint64_t)ms * 1000);
            // The network seems gone for good (router replaced, password
            // changed): bring the hotspot back so the bridge can be reached.
            if (g_net.lost_since_us && !g_net.ap_on &&
                esp_timer_get_time() - g_net.lost_since_us > LOST_HOTSPOT_AFTER_US) {
                ESP_LOGW(TAG, "No network for 5 minutes; starting the setup hotspot");
                hotspot_start();
            }
        }
        break;
    }
    case WIFI_EVENT_AP_STACONNECTED:
        ESP_LOGI(TAG, "A device joined the setup hotspot");
        break;
    default:
        break;
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id != IP_EVENT_STA_GOT_IP) {
        if (id == IP_EVENT_STA_LOST_IP) {
            g_net.got_ip = false;
            if (!g_net.lost_since_us) {
                g_net.lost_since_us = esp_timer_get_time();
            }
            if (g_net.linked) {
                watch_address();
            }
            net_notify();
        }
        return;
    }
    // A static address is told as soon as it is set, while the network before
    // may still be up: only an address on a link says that joining worked.
    if (!g_net.linked) {
        return;
    }
    ip_event_got_ip_t *ev = data;
    esp_timer_stop(g_net.dhcp_timer);
    esp_timer_stop(g_net.offline_timer);
    g_net.got_ip = true;
    g_net.on_saved = true;
    g_net.lost_since_us = 0;
    g_net.backoff_ms = 0;
    bool was_joining = g_net.joining;
    g_net.joining = false;
    if (g_net.fell_back) {
        // Back on the saved network after a failed change: the page still
        // reads why the new one failed (http-api.md, wifi/status).
        g_net.fell_back = false;
        kb_net_saved_ssid(g_net.join_ssid, sizeof(g_net.join_ssid));
    } else {
        g_net.phase = KB_WIFI_JOINED;
        g_net.error = KB_WIFI_ERR_NONE;
    }
    ESP_LOGI(TAG, "Connected to \"%s\", address " IPSTR, g_net.join_ssid, IP2STR(&ev->ip_info.ip));
    if (was_joining) {
        save_network();
    }
    net_mdns_up();
    net_sntp_up();
    net_improv_on_result(true);
    // A hotspot that came back because the network was lost goes away
    // again once the network is back, unless setup still needs it.
    if (g_net.ap_on && g_net.setup_done && !g_net.ap_off_at_us) {
        kb_net_hotspot_stop_after(300);
    }
    // Setup continues on the home network; an open hotspot shouldn't stay
    // up for a setup that is never finished.
    if (g_net.ap_on && !g_net.setup_done && !g_net.ap_off_at_us) {
        kb_net_hotspot_stop_after(SETUP_HOTSPOT_AFTER_JOIN_S);
    }
    net_notify();
}

// ---- Life cycle -----------------------------------------------------------------------

esp_err_t kb_net_init(void)
{
    g_net.lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    g_net.sta = esp_netif_create_default_wifi_sta();
    g_net.ap = esp_netif_create_default_wifi_ap();

    esp_read_mac(g_net.mac, ESP_MAC_WIFI_STA);
    snprintf(g_net.bridge_id, sizeof(g_net.bridge_id), "%02X%02X", g_net.mac[4], g_net.mac[5]);
    snprintf(g_net.ap_ssid, sizeof(g_net.ap_ssid), "KazeBridge32-%s", g_net.bridge_id);
    snprintf(g_net.display_name, sizeof(g_net.display_name), "KazeBridge32 %s", g_net.bridge_id);
    net_cfg_load();
    esp_netif_set_hostname(g_net.sta, g_net.host);

    // The network is kept in the bridge's own settings; Wi-Fi itself
    // stores nothing, so it starts even when NVS can't be read.
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL);
    esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_ip_event, NULL);

    const esp_timer_create_args_t dhcp = {.callback = dhcp_timer_cb, .name = "kb_dhcp"};
    esp_timer_create(&dhcp, &g_net.dhcp_timer);
    const esp_timer_create_args_t off = {.callback = offline_timer_cb, .name = "kb_offline"};
    esp_timer_create(&off, &g_net.offline_timer);
    const esp_timer_create_args_t ap = {.callback = hotspot_timer_cb, .name = "kb_ap"};
    esp_timer_create(&ap, &g_net.ap_timer);
    const esp_timer_create_args_t rc = {.callback = reconnect_timer_cb, .name = "kb_reconn"};
    esp_timer_create(&rc, &g_net.reconnect_timer);

    net_tz_load();
    return ESP_OK;
}

esp_err_t kb_net_start(bool setup_done)
{
    g_net.setup_done = setup_done;
    char ssid[33] = "", pass[65] = "";
    bool saved = kb_net_saved_ssid(ssid, sizeof(ssid));
    if (saved) {
        kb_settings_get_str("net", "pass", pass, sizeof(pass));
    }
    esp_wifi_set_mode(saved && setup_done ? WIFI_MODE_STA : WIFI_MODE_APSTA);
    esp_err_t err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(err));
        return err;
    }
    if (!saved || !setup_done) {
        g_net.ap_on = false;
        hotspot_start();
    }
    if (saved) {
        strlcpy(g_net.join_ssid, ssid, sizeof(g_net.join_ssid));
        g_net.phase = KB_WIFI_IDLE;
        set_sta_config(ssid, pass);
        net_ipv4_prepare(ssid);
        ESP_LOGI(TAG, "Connecting to \"%s\"", ssid);
        g_net.lost_since_us = esp_timer_get_time();
        g_net.on_saved = true;
        connect_saved();
    } else {
        ESP_LOGI(TAG, "No network saved; waiting for setup");
    }
    memset(pass, 0, sizeof(pass));
    return ESP_OK;
}

void kb_net_setup_done(void)
{
    g_net.setup_done = true;
}

cJSON *kb_net_info_json(void)
{
    cJSON *o = cJSON_CreateObject();
    wifi_ap_record_t ap;
    bool have_ap = g_net.got_ip && esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    if (have_ap) {
        cJSON_AddStringToObject(o, "ssid", (const char *)ap.ssid);
        cJSON_AddNumberToObject(o, "rssi", ap.rssi);
        cJSON_AddStringToObject(o, "rssi_level", kb_net_rssi_level(ap.rssi));
        cJSON_AddNumberToObject(o, "channel", ap.primary);
        char bssid[18];
        snprintf(bssid, sizeof(bssid), MACSTR, MAC2STR(ap.bssid));
        cJSON_AddStringToObject(o, "bssid", bssid);
    } else {
        cJSON_AddNullToObject(o, "ssid");
        cJSON_AddNullToObject(o, "rssi");
        cJSON_AddNullToObject(o, "rssi_level");
        cJSON_AddNullToObject(o, "channel");
        cJSON_AddNullToObject(o, "bssid");
    }
    char host[48];
    kb_net_hostname(host, sizeof(host));
    cJSON_AddStringToObject(o, "hostname", host);
    esp_netif_ip_info_t ip;
    if (g_net.got_ip && esp_netif_get_ip_info(g_net.sta, &ip) == ESP_OK) {
        char buf[16];
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip.ip));
        cJSON_AddStringToObject(o, "ip", buf);
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip.netmask));
        cJSON_AddStringToObject(o, "netmask", buf);
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip.gw));
        cJSON_AddStringToObject(o, "gateway", buf);
        esp_netif_dns_info_t dns;
        if (esp_netif_get_dns_info(g_net.sta, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK) {
            snprintf(buf, sizeof(buf), IPSTR, IP2STR(&dns.ip.u_addr.ip4));
            cJSON_AddStringToObject(o, "dns", buf);
        } else {
            cJSON_AddNullToObject(o, "dns");
        }
    } else {
        cJSON_AddNullToObject(o, "ip");
        cJSON_AddNullToObject(o, "netmask");
        cJSON_AddNullToObject(o, "gateway");
        cJSON_AddNullToObject(o, "dns");
    }
    cJSON_AddBoolToObject(o, "hotspot", g_net.ap_on);
    return o;
}

// ---- Time ---------------------------------------------------------------------------

bool kb_net_time_synced(void)
{
    return time(NULL) > 1700000000;
}

void kb_net_set_time(int64_t epoch)
{
    if (g_net.sntp_synced || epoch < 1700000000) {
        return;
    }
    struct timeval tv = {.tv_sec = (time_t)epoch};
    settimeofday(&tv, NULL);
    ESP_LOGI("boot", "Clock set from the browser");
    kb_sys_clock_known();
}

void kb_net_set_tz_offset(int minutes_east)
{
    if (minutes_east < -14 * 60 || minutes_east > 14 * 60) {
        return;
    }
    // POSIX TZ strings count west of UTC as positive.
    int m = -minutes_east;
    char tz[24];
    snprintf(tz, sizeof(tz), "UTC%c%d:%02d", m < 0 ? '-' : '+', abs(m) / 60, abs(m) % 60);
    setenv("TZ", tz, 1);
    tzset();
}

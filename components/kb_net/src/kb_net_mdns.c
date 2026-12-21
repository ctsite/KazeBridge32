// SPDX-License-Identifier: GPL-3.0-or-later
//
// mDNS and SNTP. The bridge answers to kazebridge32-xxxx.local and
// announces its web page there. HAP and Matter share the same responder.

#include <string.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "kb_net_priv.h"
#include "kb_settings.h"
#include "mdns.h"

static const char *TAG = "wifi";

static bool s_mdns;
static bool s_delegate;
static bool s_delegate_added;

static bool ensure_mdns(void)
{
    if (!s_mdns) {
        esp_err_t err = mdns_init();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "mDNS start failed: %s", esp_err_to_name(err));
            return false;
        }
        s_mdns = true;
    }
    return true;
}

static void add_web_service(void)
{
    if (!mdns_service_exists("_http", "_tcp", NULL)) {
        mdns_service_add(g_net.display_name, "_http", "_tcp", 80, NULL, 0);
    }
}

static void update_delegate(void)
{
    esp_netif_ip_info_t ip;
    if (!g_net.got_ip || esp_netif_get_ip_info(g_net.sta, &ip) != ESP_OK) {
        return;
    }
    mdns_ip_addr_t addr = {0};
    addr.addr.type = ESP_IPADDR_TYPE_V4;
    addr.addr.u_addr.ip4.addr = ip.ip.addr;
    if (!s_delegate_added) {
        if (mdns_delegate_hostname_add(g_net.host, &addr) == ESP_OK) {
            s_delegate_added = true;
            ESP_LOGI(TAG, "Announced as %s.local", g_net.host);
        }
    } else {
        mdns_delegate_hostname_set_address(g_net.host, &addr);
    }
}

void net_mdns_up(void)
{
    if (!ensure_mdns()) {
        return;
    }
    if (s_delegate) {
        update_delegate();
    } else {
        kb_net_mdns_refresh();
    }
}

void kb_net_mdns_refresh(void)
{
    if (!ensure_mdns()) {
        return;
    }
    char current[64] = "";
    if (mdns_hostname_get(current) != ESP_OK || strcmp(current, g_net.host) != 0) {
        if (mdns_hostname_set(g_net.host) == ESP_OK) {
            mdns_instance_name_set(g_net.display_name);
            ESP_LOGI(TAG, "Announced as %s.local", g_net.host);
        }
    }
    add_web_service();
}

void kb_net_mdns_delegate(void)
{
    if (!ensure_mdns()) {
        return;
    }
    s_delegate = true;
    update_delegate();
    add_web_service();
}

void net_mdns_rename(const char *old_host)
{
    if (!s_mdns) {
        return; // the name is used once mDNS starts
    }
    if (s_delegate) {
        if (s_delegate_added) {
            mdns_delegate_hostname_remove(old_host);
            s_delegate_added = false;
        }
        update_delegate();
    } else {
        kb_net_mdns_refresh();
    }
}

void kb_net_hostname(char *out, size_t len)
{
    char current[64] = "";
    if (s_mdns && !s_delegate && mdns_hostname_get(current) == ESP_OK && current[0]) {
        snprintf(out, len, "%s.local", current);
    } else {
        snprintf(out, len, "%s.local", g_net.host);
    }
}

static void on_sync(struct timeval *tv)
{
    (void)tv;
    if (!g_net.sntp_synced) {
        g_net.sntp_synced = true;
        ESP_LOGI("boot", "Clock set by SNTP");
    }
    kb_sys_clock_known();
}

void net_sntp_up(void)
{
    if (g_net.sntp_started) {
        return;
    }
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.google.com"));
    cfg.sync_cb = on_sync;
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        g_net.sntp_started = true;
    }
}

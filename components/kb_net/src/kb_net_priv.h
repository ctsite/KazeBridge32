// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "kb_net.h"

typedef struct {
    SemaphoreHandle_t lock;
    esp_netif_t *sta;
    esp_netif_t *ap;
    uint8_t mac[6];
    char bridge_id[5];
    char ap_ssid[24];
    char display_name[24];
    char host[33];                // the bridge's name: its hostname
    char default_host[24];        // kazebridge32-xxxx
    bool static_ip;               // a static address is set on the station
    esp_timer_handle_t ipv4_timer;
    bool fell_back;               // a join failed and the saved network is being rejoined
    bool on_saved;                // the station is set to the saved network: keep reconnecting
    volatile bool switching;      // the station is being set to another network
    volatile bool linked;         // the station is on a network, with an address or not yet

    bool setup_done;
    bool ap_on;
    int64_t ap_off_at_us;
    esp_timer_handle_t ap_timer;

    bool joining;
    int attempts;
    kb_wifi_phase_t phase;
    kb_wifi_error_t error;
    char join_ssid[33];
    char join_pass[65];
    bool got_ip;
    int64_t lost_since_us;
    uint32_t backoff_ms;
    esp_timer_handle_t dhcp_timer;    // a join: until it is on the network, then until it has an address
    esp_timer_handle_t offline_timer; // on the saved network, but without an address
    esp_timer_handle_t reconnect_timer;

    bool sntp_started;
    bool sntp_synced;

    struct {
        kb_net_listener_t cb;
        void *ctx;
    } listeners[4];
    int n_listeners;
} kb_net_t;

extern kb_net_t g_net;

void net_notify(void);
void net_scan_done(void);
void net_dns_start(void);
void net_dns_stop(void);
void net_mdns_up(void);
void net_sntp_up(void);
void net_improv_on_result(bool ok);
void net_mdns_rename(const char *old_host);
void net_cfg_load(void);
void net_tz_load(void); // the stored time zone rule, or its offset
// Before joining `ssid`: its static address, or DHCP.
void net_ipv4_prepare(const char *ssid);
// A network other than `ssid` was saved: drop a static address of the old one.
void net_ipv4_forget_other(const char *ssid);


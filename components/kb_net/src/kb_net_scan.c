// SPDX-License-Identifier: GPL-3.0-or-later
//
// Scanning for networks. Results are grouped by SSID, keeping the
// strongest access point, and hidden networks are left out.

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_wifi.h"
#include "kb_net_priv.h"

static const char *TAG = "wifi";

#define MAX_RECORDS 32

static struct {
    bool scanning;
    wifi_ap_record_t *records;
    uint16_t count;
    int64_t done_us;
} s;

esp_err_t kb_net_scan_start(void)
{
    if (s.scanning) {
        return ESP_OK;
    }
    wifi_scan_config_t cfg = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active = {.min = 80, .max = 200},
    };
    esp_err_t err = esp_wifi_scan_start(&cfg, false);
    if (err == ESP_OK) {
        s.scanning = true;
        ESP_LOGI(TAG, "Scanning for networks");
    } else {
        ESP_LOGW(TAG, "Scan failed to start: %s", esp_err_to_name(err));
    }
    return err;
}

void net_scan_done(void)
{
    uint16_t n = MAX_RECORDS;
    wifi_ap_record_t *recs = calloc(MAX_RECORDS, sizeof(wifi_ap_record_t));
    if (!recs) {
        esp_wifi_clear_ap_list();
        s.scanning = false;
        return;
    }
    if (esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) {
        n = 0;
    }
    xSemaphoreTake(g_net.lock, portMAX_DELAY);
    free(s.records);
    s.records = recs;
    s.count = n;
    s.scanning = false;
    s.done_us = esp_timer_get_time();
    xSemaphoreGive(g_net.lock);
    ESP_LOGI(TAG, "Scan found %u access points", n);
    net_notify();
}

// Signal bars, 1 to 3, as the setup page draws them.
static int level(int rssi)
{
    return rssi >= -60 ? 3 : rssi >= -72 ? 2 : 1;
}

cJSON *kb_net_scan_json(void)
{
    cJSON *root = cJSON_CreateObject();
    xSemaphoreTake(g_net.lock, portMAX_DELAY);
    cJSON_AddBoolToObject(root, "scanning", s.scanning);
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (int i = 0; i < s.count; i++) {
        const wifi_ap_record_t *r = &s.records[i];
        const char *ssid = (const char *)r->ssid;
        if (!ssid[0]) {
            continue;
        }
        // Records come sorted by signal, so the first of an SSID is its strongest.
        bool dup = false;
        for (int j = 0; j < i; j++) {
            if (strcmp((const char *)s.records[j].ssid, ssid) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", ssid);
        cJSON_AddNumberToObject(o, "rssi", r->rssi);
        cJSON_AddNumberToObject(o, "level", level(r->rssi));
        cJSON_AddBoolToObject(o, "secure", r->authmode != WIFI_AUTH_OPEN && r->authmode != WIFI_AUTH_OWE);
        cJSON_AddNumberToObject(o, "channel", r->primary);
        cJSON_AddItemToArray(arr, o);
    }
    xSemaphoreGive(g_net.lock);
    return root;
}

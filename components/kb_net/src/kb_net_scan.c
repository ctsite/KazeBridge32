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

// What the page shows of a network, once per SSID: kept until the next
// scan, so a third of a driver record's size, and only as many as found.
typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t channel;
    bool secure;
} net_rec_t;

static struct {
    bool scanning;
    net_rec_t *records;
    uint16_t count;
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
    // Records come sorted by signal, so the first of an SSID is its
    // strongest; the rest are left out.
    uint16_t kept = 0;
    for (int i = 0; i < n; i++) {
        const char *ssid = (const char *)recs[i].ssid;
        bool dup = !ssid[0];
        for (int j = 0; j < kept && !dup; j++) {
            dup = strcmp((const char *)recs[j].ssid, ssid) == 0;
        }
        if (!dup) {
            recs[kept++] = recs[i];
        }
    }
    net_rec_t *list = kept ? calloc(kept, sizeof(net_rec_t)) : NULL;
    if (!list) {
        kept = 0;
    }
    for (int i = 0; i < kept; i++) {
        strlcpy(list[i].ssid, (const char *)recs[i].ssid, sizeof(list[i].ssid));
        list[i].rssi = recs[i].rssi;
        list[i].channel = recs[i].primary;
        list[i].secure = recs[i].authmode != WIFI_AUTH_OPEN && recs[i].authmode != WIFI_AUTH_OWE;
    }
    free(recs);
    xSemaphoreTake(g_net.lock, portMAX_DELAY);
    free(s.records);
    s.records = list;
    s.count = kept;
    s.scanning = false;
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
        const net_rec_t *r = &s.records[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", r->ssid);
        cJSON_AddNumberToObject(o, "rssi", r->rssi);
        cJSON_AddNumberToObject(o, "level", level(r->rssi));
        cJSON_AddBoolToObject(o, "secure", r->secure);
        cJSON_AddNumberToObject(o, "channel", r->channel);
        cJSON_AddItemToArray(arr, o);
    }
    xSemaphoreGive(g_net.lock);
    return root;
}

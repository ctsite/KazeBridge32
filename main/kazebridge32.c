// SPDX-License-Identifier: GPL-3.0-or-later
//
// Boot sequence: settings and logs first, then the network, the device
// core with every integration, the web UI, the chosen platform (HomeKit
// or Matter) and MQTT. docs/architecture.md describes the pieces.

#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "kb_button.h"
#include "kb_config_gen.h"
#include "kb_core.h"
#include "kb_homekit.h"
#include "kb_log.h"
#include "kb_mqtt.h"
#include "kb_net.h"
#include "kb_ota.h"
#include "kb_platform.h"
#include "kb_settings.h"
#include "kb_settings_doc.h"
#include "kb_web.h"
#include "sdkconfig.h"

#if CONFIG_KB_INT_DAIKIN
#include "kb_int_daikin.h"
#endif
#if CONFIG_KB_INT_PANASONIC
#include "kb_int_panasonic.h"
#endif
#if CONFIG_KB_INT_HITACHI
#include "kb_int_hitachi.h"
#endif
#if KB_HAVE_MATTER
#include "kb_matter.h"
#endif

static const char *TAG = "boot";

static bool setup_done(void)
{
    cJSON *setup = kb_settings_load_obj("setup");
    bool done = setup && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(setup, "done"));
    cJSON_Delete(setup);
    return done;
}

// Bridged accessory IDs start at 2; 1 is the bridge itself.
static void seed_platform_doc(void)
{
    cJSON *plat = kb_settings_load_obj("plat");
    if (plat && !cJSON_GetObjectItemCaseSensitive(plat, "next_aid")) {
        cJSON_AddNumberToObject(plat, "next_aid", 2);
        kb_settings_save("plat", plat);
    }
    cJSON_Delete(plat);
}

// Presets from the build options (config/user_config.h) seed a bridge
// that has no settings of its own yet. Saved settings always win, so a
// preset never undoes what someone changed on the bridge.
static void seed_presets(void)
{
    char ssid[33] = "";
    if (KB_CFG_WIFI_SSID[0] && (!kb_settings_get_str("net", "ssid", ssid, sizeof(ssid)) || !ssid[0])) {
        cJSON *net = kb_settings_load_obj("net");
        if (net) {
            kb_json_set_str(net, "ssid", KB_CFG_WIFI_SSID);
            kb_json_set_str(net, "pass", KB_CFG_WIFI_PASSWORD);
            if (kb_settings_save("net", net) == ESP_OK) {
                ESP_LOGI(TAG, "Wi-Fi network preset from the build options");
            }
        }
        cJSON_Delete(net);
    }
    if (KB_CFG_MQTT_HOST[0] && !kb_settings_exists("mqtt")) {
        cJSON *mq = cJSON_CreateObject();
        if (mq) {
            cJSON_AddBoolToObject(mq, "enabled", true);
            cJSON_AddStringToObject(mq, "host", KB_CFG_MQTT_HOST);
            cJSON_AddBoolToObject(mq, "tls", KB_CFG_MQTT_TLS != 0);
            cJSON_AddNumberToObject(mq, "port", KB_CFG_MQTT_PORT ? KB_CFG_MQTT_PORT : (KB_CFG_MQTT_TLS ? 8883 : 1883));
            cJSON_AddStringToObject(mq, "user", KB_CFG_MQTT_USER);
            cJSON_AddStringToObject(mq, "pass", KB_CFG_MQTT_PASSWORD);
            if (KB_CFG_MQTT_PREFIX[0]) {
                cJSON_AddStringToObject(mq, "prefix", KB_CFG_MQTT_PREFIX);
            }
            if (kb_settings_save("mqtt", mq) == ESP_OK) {
                ESP_LOGI(TAG, "MQTT preset from the build options");
            }
        }
        cJSON_Delete(mq);
    }
}

static void apply_time_zone(void)
{
    cJSON *ui = kb_settings_load_obj("ui");
    const cJSON *tz = ui ? cJSON_GetObjectItemCaseSensitive(ui, "tz") : NULL;
    if (cJSON_IsNumber(tz)) {
        kb_net_set_tz_offset(tz->valueint);
    }
    cJSON_Delete(ui);
}

void app_main(void)
{
    kb_log_init();
    // Without readable settings the bridge still starts, as a new one, so
    // the web UI and serial flashing stay reachable.
    if (kb_settings_init() != ESP_OK) {
        ESP_LOGE(TAG, "Starting without stored settings");
    }
    ESP_LOGI(TAG, "KazeBridge32 %s on %s, start %u, restart reason %s", kb_ota_version(), kb_ota_chip_name(),
             (unsigned)kb_sys_boot_count(), kb_sys_restart_reason());
    if (KB_CFG_CHANGED[0]) {
        ESP_LOGI(TAG, "Custom build options: %s", KB_CFG_CHANGED);
    }
    kb_ota_boot();

    seed_presets();
    ESP_ERROR_CHECK(kb_net_init());
    apply_time_zone();
    seed_platform_doc();
    ESP_ERROR_CHECK(kb_core_init());

#if CONFIG_KB_INT_DAIKIN
    kb_core_register(kb_int_daikin());
#endif
#if CONFIG_KB_INT_PANASONIC
    kb_core_register(kb_int_panasonic());
#endif
#if CONFIG_KB_INT_HITACHI
    kb_core_register(kb_int_hitachi());
#endif

    kb_platform_register(kb_homekit_platform());
#if KB_HAVE_MATTER
    kb_platform_register(kb_matter_platform());
#endif

    bool done = setup_done();
    ESP_ERROR_CHECK(kb_net_start(done));
    kb_net_improv_start(CONFIG_KB_FIRMWARE_NAME, kb_ota_version(), kb_ota_chip_name());
    ESP_ERROR_CHECK(kb_web_start());
    ESP_ERROR_CHECK(kb_core_start());
    if (kb_platform_chosen()) {
        kb_platform_start();
    }
    kb_mqtt_start();
    kb_button_start(kb_web_end_sessions);
    kb_ota_self_test_start();
    ESP_LOGI(TAG, "Started; setup %s", done ? "finished" : "not finished");
}

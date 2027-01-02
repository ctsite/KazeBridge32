// SPDX-License-Identifier: GPL-3.0-or-later
//
// Boot sequence: settings and logs first, then the network, the device
// core with every integration, the web UI, the chosen platform (HomeKit
// or Matter) and MQTT. docs/architecture.md describes the pieces.

#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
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
#include "kb_usage.h"
#include "kb_web.h"
#include "sdkconfig.h"

#if CONFIG_KB_INT_DAIKIN
#include "kb_int_daikin.h"
#endif
#if CONFIG_KB_INT_ONECTA
#include "kb_int_onecta.h"
#endif
#if CONFIG_KB_INT_SKYPORTHOME
#include "kb_int_skyporthome.h"
#endif
#if CONFIG_KB_INT_PANASONIC
#include "kb_int_panasonic.h"
#endif
#if CONFIG_KB_INT_COMFORTCLOUD
#include "kb_int_comfortcloud.h"
#endif
#if CONFIG_KB_INT_HITACHI
#include "kb_int_hitachi.h"
#endif
#if CONFIG_KB_INT_AIRCLOUD
#include "kb_int_aircloud.h"
#endif
#if CONFIG_KB_INT_EXOSITE
#include "kb_int_exosite.h"
#endif
#if CONFIG_KB_INT_MHI
#include "kb_int_mhi.h"
#endif
#if CONFIG_KB_INT_ECHONET
#include "kb_int_echonet.h"
#endif
#if CONFIG_KB_INT_AIRZONE
#include "kb_int_airzone.h"
#endif
#if CONFIG_KB_INT_DYSON
#include "kb_int_dyson.h"
#endif
#if CONFIG_KB_INT_AIRMON
#include "kb_int_airmon.h"
#endif
#if CONFIG_KB_INT_MIHOME
#include "kb_int_mihome.h"
#endif
#if CONFIG_KB_INT_MELECTW
#include "kb_int_melectw.h"
#endif
#if CONFIG_KB_INT_MELEC
#include "kb_int_melec.h"
#endif
#if CONFIG_KB_INT_KUMO
#include "kb_int_kumo.h"
#endif
#if KB_HAVE_MATTER
#include "kb_matter.h"
#endif

static const char *TAG = "boot";

// Allocations that fail are counted where they happen and reported from
// a timer: logging inside the allocator could itself need memory.
#define MEM_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
static volatile uint32_t s_fail_count, s_fail_size;
static const char *volatile s_fail_where;
static uint32_t s_fail_reported;

static void on_alloc_failed(size_t size, uint32_t caps, const char *fn)
{
    (void)caps;
    s_fail_count++;
    kb_core_alloc_failed();
    s_fail_size = size;
    s_fail_where = fn;
}

static void report_failed_allocs(void *arg)
{
    (void)arg;
    uint32_t n = s_fail_count;
    if (n != s_fail_reported) {
        ESP_LOGW(TAG, "Out of memory: %u allocations failed, the last of %u bytes in %s; %u bytes free, largest block %u",
                 (unsigned)(n - s_fail_reported), (unsigned)s_fail_size, s_fail_where ? s_fail_where : "?",
                 (unsigned)heap_caps_get_free_size(MEM_CAPS), (unsigned)heap_caps_get_largest_free_block(MEM_CAPS));
        s_fail_reported = n;
    }
}

static void on_net(void *ctx)
{
    (void)ctx;
    static bool was; // the listener also hears of other changes
    bool up = kb_net_connected();
    if (up && !was) {
        kb_core_network_up();
    }
    was = up;
}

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

// The button hold cleared the admin password: the sessions it guarded
// end, and a static address that can't be reached gives way to DHCP.
static void on_button_reset(void)
{
    kb_web_end_sessions();
    kb_net_reset_ipv4();
}

// cJSON builds settings, device lists and API answers from many small
// blocks, which malloc puts in internal RAM. With PSRAM they go there
// first, leaving internal RAM to TLS, task stacks and the network; free()
// returns a block from either.
static void *json_alloc(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void app_main(void)
{
    heap_caps_register_failed_alloc_callback(on_alloc_failed);
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) {
        cJSON_Hooks hooks = {.malloc_fn = json_alloc, .free_fn = free};
        cJSON_InitHooks(&hooks);
    }
    kb_log_init();
    // Without readable settings the bridge still starts, as a new one, so
    // the web UI and serial flashing stay reachable.
    if (kb_settings_init() != ESP_OK) {
        ESP_LOGE(TAG, "Starting without stored settings");
    }
    ESP_LOGI(TAG, "KazeBridge32 %s on %s, start %u, restart reason %s", kb_ota_version(), kb_ota_chip_name(),
             (unsigned)kb_sys_boot_count(), kb_sys_restart_reason());
    const kb_crash_t *crash = kb_sys_crash();
    if (crash) {
        char trace[KB_CRASH_TRACE * 11 + 1];
        kb_sys_crash_trace(trace, sizeof(trace));
        ESP_LOGE(TAG, "Crashed after %u s in task %s (core %u) at 0x%08x: %s", (unsigned)crash->uptime_s, crash->task,
                 crash->core, (unsigned)crash->pc, crash->why);
        if (trace[0]) {
            ESP_LOGE(TAG, "Backtrace: %s", trace);
        }
    }
    uint32_t brownouts = kb_sys_brownouts(NULL);
    if (brownouts) {
        ESP_LOGW(TAG, "%u low-voltage restart(s) since the power was connected: check the power supply and cable",
                 (unsigned)brownouts);
    }
    if (KB_CFG_CHANGED[0]) {
        ESP_LOGI(TAG, "Custom build options: %s", KB_CFG_CHANGED);
    }
    kb_ota_boot();

    seed_presets();
    ESP_ERROR_CHECK(kb_net_init()); // also applies the stored time zone
    seed_platform_doc();
    ESP_ERROR_CHECK(kb_core_init());

#if CONFIG_KB_INT_DAIKIN
    kb_core_register(kb_int_daikin());
#endif
    // A reduced bridge runs Daikin's DSIOT adapters only; units of the
    // others are kept for a full bridge. Integration IDs never change.
    bool full = kb_core_edition() == KB_EDITION_FULL;
#if CONFIG_KB_INT_ONECTA
    const kb_integration_t *onecta = full ? kb_int_onecta() : NULL;
    if (onecta) { // not in a build without its identifiers
        kb_core_register(onecta);
    }
#endif
#if CONFIG_KB_INT_SKYPORTHOME
    if (full) {
        kb_core_register(kb_int_skyporthome());
    }
#endif
#if CONFIG_KB_INT_PANASONIC
    if (full) {
        kb_core_register(kb_int_panasonic());
    }
#endif
#if CONFIG_KB_INT_COMFORTCLOUD
    if (full) {
        kb_core_register(kb_int_comfortcloud());
    }
#endif
#if CONFIG_KB_INT_HITACHI
    if (full) {
        kb_core_register(kb_int_hitachi());
    }
#endif
#if CONFIG_KB_INT_AIRCLOUD
    if (full) {
        kb_core_register(kb_int_aircloud());
    }
#endif
#if CONFIG_KB_INT_EXOSITE
    if (full) {
        kb_core_register(kb_int_exosite());
    }
#endif
#if CONFIG_KB_INT_MHI
    if (full) {
        kb_core_register(kb_int_mhi());
    }
#endif
#if CONFIG_KB_INT_ECHONET
    if (full) {
        kb_core_register(kb_int_echonet());
    }
#endif
#if CONFIG_KB_INT_AIRZONE
    if (full) {
        kb_core_register(kb_int_airzone());
    }
#endif
#if CONFIG_KB_INT_AIRMON
    if (full) {
        kb_core_register(kb_int_airmon());
    }
#endif
#if CONFIG_KB_INT_DYSON
    if (full) {
        kb_core_register(kb_int_dyson());
    }
#endif
#if CONFIG_KB_INT_MIHOME
    if (full) {
        kb_core_register(kb_int_mihome());
    }
#endif
#if CONFIG_KB_INT_MELECTW
    if (full) {
        kb_core_register(kb_int_melectw());
    }
#endif
#if CONFIG_KB_INT_MELEC
    if (full) {
        kb_core_register(kb_int_melec());
    }
#endif
#if CONFIG_KB_INT_KUMO
    if (full) {
        kb_core_register(kb_int_kumo());
    }
#endif
    if (!full) {
        kb_core_skip_integration("onecta");
        kb_core_skip_integration("skyporthome");
        kb_core_skip_integration("panasonic");
        kb_core_skip_integration("comfortcloud");
        kb_core_skip_integration("hitachi");
        kb_core_skip_integration("aircloud");
        kb_core_skip_integration("exosite");
        kb_core_skip_integration("mhi");
        kb_core_skip_integration("echonet");
        kb_core_skip_integration("airzone");
        kb_core_skip_integration("airmon");
        kb_core_skip_integration("dyson");
        kb_core_skip_integration("mihome");
        kb_core_skip_integration("melectw");
        kb_core_skip_integration("melec");
        kb_core_skip_integration("kumo");
    }

    kb_platform_register(kb_homekit_platform());
#if KB_HAVE_MATTER
    kb_platform_register(kb_matter_platform());
#endif

    bool done = setup_done();
    kb_net_add_listener(on_net, NULL);
    ESP_ERROR_CHECK(kb_net_start(done));
    kb_net_improv_start(CONFIG_KB_FIRMWARE_NAME, kb_ota_version(), kb_ota_chip_name());
    ESP_ERROR_CHECK(kb_web_start());
    ESP_ERROR_CHECK(kb_core_start());
    // During setup an image's only platform waits for `pair`, like a chosen one.
    if (kb_platform_chosen() && (done || kb_platform_stored())) {
        kb_platform_start();
    } else if (kb_platform_off()) {
        ESP_LOGI(TAG, "HomeKit and Matter are off");
    }
    kb_mqtt_start();
    kb_button_start(on_button_reset);
    kb_ota_self_test_start();
    kb_ota_look_start();
    kb_usage_start();
    ESP_LOGI(TAG, "Started; setup %s; %u bytes free, largest block %u", done ? "finished" : "not finished",
             (unsigned)heap_caps_get_free_size(MEM_CAPS), (unsigned)heap_caps_get_largest_free_block(MEM_CAPS));
    const esp_timer_create_args_t t = {.callback = report_failed_allocs, .name = "kb_mem"};
    esp_timer_handle_t timer;
    if (esp_timer_create(&t, &timer) == ESP_OK) {
        esp_timer_start_periodic(timer, 10 * 1000 * 1000);
    }
}

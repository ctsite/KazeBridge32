// SPDX-License-Identifier: GPL-3.0-or-later
//
// The JSON shapes of docs/http-api.md, and the plain-text blocks behind
// "Copy Information" and "Copy Debug Info".

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "kb_mqtt.h"
#include "kb_net.h"
#include "kb_ota.h"
#include "kb_platform.h"
#include "kb_settings.h"
#include "kb_usage.h"
#include "kb_web_priv.h"

static void add_num(cJSON *o, const char *name, float v)
{
    if (isnan(v)) {
        cJSON_AddNullToObject(o, name);
    } else {
        cJSON_AddNumberToObject(o, name, roundf(v * 10) / 10);
    }
}

// Energy in whole Wh: a lifetime total outgrows a float's precision.
static void add_wh(cJSON *o, const char *name, double v)
{
    if (isnan(v)) {
        cJSON_AddNullToObject(o, name);
    } else {
        cJSON_AddNumberToObject(o, name, round(v));
    }
}

static void add_str_or_null(cJSON *o, const char *name, const char *v)
{
    if (v && v[0]) {
        cJSON_AddStringToObject(o, name, v);
    } else {
        cJSON_AddNullToObject(o, name);
    }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

int json_controllers(void)
{
    const kb_platform_t *p = kb_platform_active();
    return p && p->controllers ? p->controllers() : 0;
}

static cJSON *state_json(const kb_unit_info_t *u)
{
    const kb_state_t *st = &u->state;
    const kb_caps_t *caps = &u->caps;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "power", st->power);
    if (u->kind == KB_KIND_CLIMATE) {
        cJSON_AddStringToObject(o, "mode", kb_mode_name((kb_mode_t)st->mode));
        cJSON_AddNullToObject(o, "mode_name");
    } else {
        cJSON_AddNullToObject(o, "mode");
        add_str_or_null(o, "mode_name", st->mode < caps->modes && st->mode < KB_MAX_MODES ? caps->mode_names[st->mode] : NULL);
    }
    add_num(o, "setpoint", u->kind == KB_KIND_CLIMATE && !u->caps.no_target ? kb_state_setpoint(st) : NAN);
    add_num(o, "room", caps->room_temp ? st->room_temp : NAN);
    add_num(o, "outdoor", caps->outdoor_temp ? st->outdoor_temp : NAN);
    add_num(o, "humidity", caps->humidity ? st->humidity : NAN);
    add_num(o, "target_humidity", caps->target_humidity_max ? st->target_humidity : NAN);
    if (caps->fan_control) {
        cJSON_AddStringToObject(o, "fan", kb_fan_name(st->fan));
    } else {
        cJSON_AddNullToObject(o, "fan");
    }
    cJSON_AddBoolToObject(o, "swing_v", st->swing_v);
    cJSON_AddBoolToObject(o, "swing_h", st->swing_h);
    cJSON_AddStringToObject(o, "activity", kb_activity_name(kb_activity(u->kind, st)));
    if (caps->pm25 && st->pm25 >= 0) {
        cJSON_AddNumberToObject(o, "pm25", st->pm25);
    } else {
        cJSON_AddNullToObject(o, "pm25");
    }
    // Readings only some units have, absent on the others.
    if (caps->pm10) {
        add_num(o, "pm10", st->pm10 >= 0 ? (double)st->pm10 : NAN);
    }
    if (caps->voc) {
        add_num(o, "voc", st->voc);
    }
    if (caps->no2) {
        add_num(o, "no2", st->no2);
    }
    if (caps->hcho) {
        add_num(o, "hcho", st->hcho);
    }
    cJSON_AddBoolToObject(o, "tank_full", st->tank_full);
    add_num(o, "power_w", caps->power_meter ? st->power_w : NAN);
    if (caps->energy) {
        add_wh(o, "energy_wh", st->energy_wh);
        add_wh(o, "energy_today_wh", st->energy_today_wh);
        add_wh(o, "energy_month_wh", st->energy_month_wh);
    }
    cJSON *f = cJSON_AddObjectToObject(o, "features");
    for (int b = 0; b < KB_FEAT_COUNT_; b++) {
        uint32_t bit = 1u << b;
        if (caps->features & bit) {
            cJSON_AddBoolToObject(f, kb_feature_name(bit), (st->features & bit) != 0);
        }
    }
    return o;
}

cJSON *json_unit_summary(const kb_unit_info_t *u)
{
    cJSON *o = cJSON_CreateObject();
    int64_t now = now_ms();
    cJSON_AddStringToObject(o, "id", u->id);
    cJSON_AddStringToObject(o, "name", u->name);
    cJSON_AddStringToObject(o, "brand", u->brand[0] ? u->brand : u->integration);
    cJSON_AddStringToObject(o, "kind", kb_kind_name(u->kind));
    add_str_or_null(o, "product", u->product);
    cJSON_AddStringToObject(o, "protocol", u->protocol);
    cJSON_AddBoolToObject(o, "cloud", u->cloud || u->health.via_cloud);
    cJSON_AddBoolToObject(o, "supported", u->supported);
    if (!u->supported && u->unsupported[0]) {
        cJSON_AddStringToObject(o, "reason", u->unsupported);
    } else {
        cJSON_AddNullToObject(o, "reason");
    }
    cJSON_AddStringToObject(o, "health", kb_health_name(u->health.state));
    if (u->health.last_ok_ms) {
        cJSON_AddNumberToObject(o, "updated_s", (double)((now - u->health.last_ok_ms) / 1000));
    } else {
        cJSON_AddNullToObject(o, "updated_s");
    }
    cJSON_AddNumberToObject(o, "errors_today", u->health.errors_today);
    if (u->health.state == KB_HEALTH_OFFLINE) {
        int64_t since = u->health.last_ok_ms ? u->health.last_ok_ms : 0;
        cJSON_AddNumberToObject(o, "silent_s", (double)((now - since) / 1000));
    } else {
        cJSON_AddNullToObject(o, "silent_s");
    }
    cJSON_AddBoolToObject(o, "cool_air", u->caps.cool_air);
    cJSON_AddBoolToObject(o, "bath", u->caps.bath);
    if (u->supported && u->state_valid) {
        cJSON_AddItemToObject(o, "state", state_json(u));
    } else {
        cJSON_AddNullToObject(o, "state");
    }
    return o;
}

static cJSON *caps_json(const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    cJSON *o = cJSON_CreateObject();
    cJSON *modes = cJSON_AddArrayToObject(o, "modes");
    cJSON *names = cJSON_AddArrayToObject(o, "mode_names");
    if (u->kind == KB_KIND_CLIMATE) {
        for (int m = 0; m < KB_MODE_COUNT; m++) {
            if (c->modes & KB_MODE_BIT(m)) {
                cJSON_AddItemToArray(modes, cJSON_CreateString(kb_mode_name((kb_mode_t)m)));
            }
        }
    } else {
        for (int m = 0; m < c->modes && m < KB_MAX_MODES; m++) {
            cJSON_AddItemToArray(names, cJSON_CreateString(c->mode_names[m]));
        }
    }
    cJSON *fan = cJSON_AddArrayToObject(o, "fan");
    if (c->fan_control) {
        if (c->fan_auto) {
            cJSON_AddItemToArray(fan, cJSON_CreateString("auto"));
        }
        if (c->fan_quiet) {
            cJSON_AddItemToArray(fan, cJSON_CreateString("quiet"));
        }
        for (int l = 1; l <= c->fan_levels && l <= KB_FAN_MAX_LEVELS; l++) {
            cJSON_AddItemToArray(fan, cJSON_CreateString(kb_fan_name((uint8_t)(KB_FAN_QUIET + l))));
        }
    }
    cJSON_AddBoolToObject(o, "swing_v", c->swing_v);
    cJSON_AddBoolToObject(o, "swing_h", c->swing_h);
    cJSON_AddBoolToObject(o, "room", c->room_temp);
    cJSON_AddBoolToObject(o, "outdoor", c->outdoor_temp);
    cJSON_AddBoolToObject(o, "humidity", c->humidity);
    cJSON_AddBoolToObject(o, "target", !c->no_target);
    cJSON_AddNumberToObject(o, "setpoint_min", c->setpoint_min);
    cJSON_AddNumberToObject(o, "setpoint_max", c->setpoint_max);
    cJSON_AddNumberToObject(o, "setpoint_step", c->setpoint_step);
    if (c->target_humidity_max) {
        cJSON_AddNumberToObject(o, "target_humidity_min", c->target_humidity_min);
        cJSON_AddNumberToObject(o, "target_humidity_max", c->target_humidity_max);
        cJSON_AddNumberToObject(o, "target_humidity_step", c->target_humidity_step ? c->target_humidity_step : 5);
    }
    cJSON *f = cJSON_AddArrayToObject(o, "features");
    for (int b = 0; b < KB_FEAT_COUNT_; b++) {
        if (c->features & (1u << b)) {
            cJSON_AddItemToArray(f, cJSON_CreateString(kb_feature_name(1u << b)));
        }
    }
    cJSON_AddBoolToObject(o, "pm25", c->pm25);
    cJSON_AddBoolToObject(o, "pm10", c->pm10);
    cJSON_AddBoolToObject(o, "voc", c->voc);
    cJSON_AddBoolToObject(o, "no2", c->no2);
    cJSON_AddBoolToObject(o, "hcho", c->hcho);
    cJSON_AddBoolToObject(o, "power_meter", c->power_meter);
    cJSON_AddBoolToObject(o, "energy", c->energy);
    return o;
}

cJSON *json_unit_detail(const kb_unit_info_t *u)
{
    cJSON *o = json_unit_summary(u);
    int64_t now = now_ms();
    add_str_or_null(o, "ip", u->ip);
    add_str_or_null(o, "mac", u->mac);
    add_str_or_null(o, "firmware", u->firmware);
    cJSON_AddStringToObject(o, "model", u->model);
    cJSON_AddStringToObject(o, "integration", u->integration);
    if (u->health.last_ok_ms && kb_net_time_synced()) {
        cJSON_AddNumberToObject(o, "updated_at", (double)(time(NULL) - (now - u->health.last_ok_ms) / 1000));
    } else {
        cJSON_AddNullToObject(o, "updated_at");
    }
    if (u->health.last_ok_ms) {
        cJSON_AddNumberToObject(o, "resp_ms", u->health.resp_ms);
    } else {
        cJSON_AddNullToObject(o, "resp_ms");
    }
    add_str_or_null(o, "last_error", u->health.last_error_ms ? u->health.last_error : NULL);
    if (u->health.last_error_ms) {
        cJSON_AddNumberToObject(o, "last_error_s", (double)((now - u->health.last_error_ms) / 1000));
    } else {
        cJSON_AddNullToObject(o, "last_error_s");
    }
    char device[40], topic[80];
    kb_mqtt_topic(device, sizeof(device));
    snprintf(topic, sizeof(topic), "%s/%s", device, u->mqtt);
    cJSON_AddStringToObject(o, "mqtt_topic", topic);
    cJSON_AddItemToObject(o, "caps", caps_json(u));
    if (u->mode_shared) {
        cJSON_AddStringToObject(o, "mode_by", u->mode_by);
    } else {
        cJSON_AddNullToObject(o, "mode_by");
    }
    add_str_or_null(o, "mode_by_id", u->mode_by_id);
    // The parts the running home app shows beside the main service, among
    // those the unit has and the app can show: {"humidity": false, "air": true}.
    cJSON *show = cJSON_AddObjectToObject(o, "show");
    const kb_platform_t *p = kb_platform_active();
    uint32_t has = kb_show_available(u->kind, &u->caps), shown = kb_platform_parts(p, u->kind, &u->caps, u->show_on, u->show_off);
    if (p && p->parts_opt_in && u->endpoint_outdoor && (p->parts_opt_in & KB_SHOW_OUTDOOR)) {
        // Matter keeps the sensor while the reading is missing, so its
        // switch stays too.
        has |= KB_SHOW_OUTDOOR;
        shown |= u->show_on & KB_SHOW_OUTDOOR;
    }
    has &= p && p->parts ? p->parts : ~0u;
    for (int b = 0; b < KB_SHOW_COUNT_; b++) {
        uint32_t bit = 1u << b;
        if (has & bit) {
            cJSON_AddBoolToObject(show, kb_show_name(bit), (shown & bit) != 0);
        }
    }
    if (kb_core_cool_only_offered(u)) {
        cJSON_AddBoolToObject(o, "cool_only", u->cool_only);
    }
    return o;
}

static const char *rssi_level_or_null(int rssi)
{
    return rssi ? kb_net_rssi_level(rssi) : NULL;
}

cJSON *json_bridge_status(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "version", kb_ota_version());
    cJSON_AddNumberToObject(o, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    int rssi = kb_net_rssi();
    if (rssi) {
        cJSON_AddNumberToObject(o, "rssi", rssi);
    } else {
        cJSON_AddNullToObject(o, "rssi");
    }
    add_str_or_null(o, "rssi_level", rssi_level_or_null(rssi));
    cJSON_AddNumberToObject(o, "heap_free", esp_get_free_heap_size());
    cJSON_AddNumberToObject(o, "heap_min", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(o, "heap_total", heap_caps_get_total_size(MALLOC_CAP_DEFAULT));
    add_str_or_null(o, "platform", kb_platform_choice());
    cJSON_AddNumberToObject(o, "controllers", json_controllers());
    cJSON_AddStringToObject(o, "mqtt", kb_mqtt_state_name(kb_mqtt_state()));
    cJSON_AddBoolToObject(o, "hotspot", kb_net_hotspot_on());
    return o;
}

// The account's user name (an email address or phone number) only goes to
// a signed-in page: /api/info answers anyone on the network or hotspot.
cJSON *json_account(const kb_integration_t *in, bool with_user)
{
    if (!in->account) {
        return cJSON_CreateNull();
    }
    cJSON *a = cJSON_CreateObject();
    char user[96];
    kb_account_state_t st = kb_core_account_state(in->id, user, sizeof(user));
    cJSON_AddStringToObject(a, "user_label", in->account->user_label ? in->account->user_label : "email");
    cJSON_AddStringToObject(a, "state", kb_account_state_name(st));
    cJSON_AddBoolToObject(a, "code", in->account->code_step);
    cJSON_AddBoolToObject(a, "link", in->account->link);
    cJSON_AddBoolToObject(a, "keeps_password", !in->account->token_only);
    cJSON_AddBoolToObject(a, "cloud", in->account->cloud_only);
    cJSON_AddNumberToObject(a, "units", kb_core_account_units(in->id));
    add_str_or_null(a, "user", with_user ? user : NULL);
    if (in->account->regions) {
        // ["AT", "AU", ...] and the one the account was signed in with.
        cJSON *rs = cJSON_AddArrayToObject(a, "regions");
        for (const char *p = in->account->regions; rs && strlen(p) >= 2;) {
            char r[3] = {p[0], p[1], 0};
            cJSON_AddItemToArray(rs, cJSON_CreateString(r));
            p = strchr(p, ',');
            if (!p) {
                break;
            }
            p++;
        }
        cJSON *doc = kb_core_account_doc(in->id);
        add_str_or_null(a, "region", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "region")));
        cJSON_Delete(doc);
    }
    return a;
}

static cJSON *integrations_json(bool with_probe, bool with_user)
{
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < kb_core_integration_count(); i++) {
        const kb_integration_t *in = kb_core_integration_get(i);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", in->id);
        cJSON_AddStringToObject(o, "brand", in->brand);
        if (with_probe) {
            cJSON_AddBoolToObject(o, "probe", in->probe != NULL);
        }
        cJSON_AddItemToObject(o, "account", json_account(in, with_user));
        cJSON_AddNumberToObject(o, "units", kb_core_integration_units(in->id));
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

cJSON *json_info(const web_ctx_t *ctx)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", "KazeBridge32");
    cJSON_AddStringToObject(o, "bridge_id", kb_net_bridge_id());
    char host[48];
    kb_net_hostname(host, sizeof(host));
    cJSON_AddStringToObject(o, "hostname", host);
    char ip[16], ssid[33];
    if (kb_net_sta_ip(ip, sizeof(ip))) {
        cJSON_AddStringToObject(o, "ip", ip);
        cJSON_AddStringToObject(o, "wifi_ssid", kb_net_current_ssid(ssid, sizeof(ssid)) ? ssid : kb_net_join_ssid());
    } else {
        cJSON_AddNullToObject(o, "ip");
        cJSON_AddNullToObject(o, "wifi_ssid");
    }
    add_str_or_null(o, "hotspot", kb_net_hotspot_on() ? kb_net_hotspot_ssid() : NULL);
    cJSON_AddStringToObject(o, "via", ctx->hotspot ? "hotspot" : "home");
    cJSON_AddStringToObject(o, "version", kb_ota_version());
    cJSON_AddStringToObject(o, "chip", kb_ota_chip_name());
    cJSON_AddStringToObject(o, "mode", ctx->setup ? "setup" : "normal");
    char screen[16] = "";
    kb_settings_get_str("setup", "screen", screen, sizeof(screen));
    add_str_or_null(o, "setup_screen", ctx->setup ? screen : NULL);
    char lang[KB_LANG_MAX + 1] = "";
    kb_settings_get_str("ui", "lang", lang, sizeof(lang));
    add_str_or_null(o, "lang", lang);
    add_str_or_null(o, "platform", kb_platform_choice());
    cJSON_AddStringToObject(o, "edition", kb_core_edition() == KB_EDITION_FULL ? "full" : "reduced");
    if (kb_core_edition_reason()) {
        cJSON_AddStringToObject(o, "edition_reason", kb_core_edition_reason());
    } else {
        cJSON_AddNullToObject(o, "edition_reason");
    }
    cJSON *plats = cJSON_AddArrayToObject(o, "platforms");
    cJSON *pk = cJSON_AddObjectToObject(o, "platform_kinds");
    // How many units may show the parts it shows only when turned on.
    cJSON *pm = cJSON_AddObjectToObject(o, "platform_parts_max");
    for (int i = 0; i < kb_platform_count(); i++) {
        const kb_platform_t *p = kb_platform_get(i);
        if (p->parts_max) {
            cJSON_AddNumberToObject(pm, p->id, p->parts_max);
        } else {
            cJSON_AddNullToObject(pm, p->id);
        }
    }
    for (int i = 0; i < kb_platform_count(); i++) {
        const kb_platform_t *p = kb_platform_get(i);
        cJSON_AddItemToArray(plats, cJSON_CreateString(p->id));
        // The kinds it shows, or null for every kind.
        if (!p->kinds) {
            cJSON_AddNullToObject(pk, p->id);
            continue;
        }
        cJSON *ks = cJSON_AddArrayToObject(pk, p->id);
        for (int k = KB_KIND_CLIMATE; k < 32; k++) {
            if ((p->kinds & KB_KIND_BIT(k)) && kb_kind_from_name(kb_kind_name((kb_kind_t)k)) == (kb_kind_t)k) {
                cJSON_AddItemToArray(ks, cJSON_CreateString(kb_kind_name((kb_kind_t)k)));
            }
        }
    }
    cJSON_AddStringToObject(o, "admin", auth_admin_name(auth_admin()));
    cJSON_AddBoolToObject(o, "admin_set", auth_admin_set());
    cJSON_AddBoolToObject(o, "logged_in", ctx->session);
    cJSON_AddItemToObject(o, "integrations", integrations_json(true, ctx->session));
    if (ctx->session) {
        char update[32];
        kb_ota_update(update, sizeof(update));
        add_str_or_null(o, "update", update);
        cJSON_AddNumberToObject(o, "stay", auth_stay_count());
    }
    // The question about usage statistics is for the bridge's owner, at home.
    cJSON *usage = ctx->session && !ctx->hotspot ? kb_usage_info_json() : NULL;
    if (usage) {
        cJSON_AddItemToObject(o, "usage", usage);
    }
    return o;
}

cJSON *json_bridge_info(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddItemToObject(o, "firmware", kb_ota_bridge_json());

    cJSON *run = cJSON_AddObjectToObject(o, "running");
    int64_t up = esp_timer_get_time() / 1000000;
    cJSON_AddNumberToObject(run, "uptime_s", (double)up);
    if (kb_net_time_synced()) {
        cJSON_AddNumberToObject(run, "started_at", (double)(time(NULL) - up));
    } else {
        cJSON_AddNullToObject(run, "started_at");
    }
    cJSON_AddStringToObject(run, "restart_reason", kb_sys_restart_reason());
    const kb_crash_t *crash = kb_sys_crash();
    if (crash) {
        char trace[KB_CRASH_TRACE * 11 + 1];
        kb_sys_crash_trace(trace, sizeof(trace));
        cJSON *c = cJSON_AddObjectToObject(run, "crash");
        cJSON_AddStringToObject(c, "task", crash->task);
        cJSON_AddStringToObject(c, "why", crash->why);
        cJSON_AddNumberToObject(c, "pc", crash->pc);
        cJSON_AddStringToObject(c, "trace", trace);
        cJSON_AddNumberToObject(c, "uptime_s", crash->uptime_s);
    }
    cJSON_AddNumberToObject(run, "boot_count", kb_sys_boot_count());
    int64_t bo_at = 0;
    cJSON_AddNumberToObject(run, "brownouts", kb_sys_brownouts(&bo_at));
    if (bo_at) {
        cJSON_AddNumberToObject(run, "brownout_at", (double)bo_at);
    } else {
        cJSON_AddNullToObject(run, "brownout_at");
    }
    cJSON_AddBoolToObject(run, "clock_synced", kb_net_time_synced());

    cJSON *hw = cJSON_AddObjectToObject(o, "hardware");
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    cJSON_AddStringToObject(hw, "chip", kb_ota_chip_name());
    char rev[8];
    snprintf(rev, sizeof(rev), "%d.%d", chip.revision / 100, chip.revision % 100);
    cJSON_AddStringToObject(hw, "revision", rev);
    cJSON_AddNumberToObject(hw, "cores", chip.cores);
    cJSON_AddNumberToObject(hw, "mhz", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    cJSON_AddNumberToObject(hw, "flash", flash);
    cJSON_AddNumberToObject(hw, "psram", heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    uint8_t mac[6];
    kb_net_base_mac(mac);
    char macs[18];
    snprintf(macs, sizeof(macs), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(hw, "mac", macs);
    cJSON_AddStringToObject(hw, "bridge_id", kb_net_bridge_id());

    cJSON *mem = cJSON_AddObjectToObject(o, "memory");
    cJSON_AddNumberToObject(mem, "heap_free", esp_get_free_heap_size());
    cJSON_AddNumberToObject(mem, "heap_min", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(mem, "heap_total", heap_caps_get_total_size(MALLOC_CAP_DEFAULT));
    cJSON_AddNumberToObject(mem, "heap_largest", heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) {
        cJSON_AddNumberToObject(mem, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    } else {
        cJSON_AddNullToObject(mem, "psram_free");
    }

    cJSON_AddItemToObject(o, "network", kb_net_info_json());

    cJSON *svc = cJSON_AddObjectToObject(o, "services");
    add_str_or_null(svc, "platform", kb_platform_choice());
    cJSON_AddNumberToObject(svc, "controllers", json_controllers());
    cJSON_AddItemToObject(svc, "mqtt", kb_mqtt_info_json());
    cJSON_AddItemToObject(svc, "integrations", integrations_json(false, true));
    return o;
}

// ---- Plain-text blocks -------------------------------------------------------------

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} sb_t;

static void sb_add(sb_t *sb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_add(sb_t *sb, const char *fmt, ...)
{
    va_list ap;
    for (int pass = 0; pass < 2; pass++) {
        size_t room = sb->cap - sb->len;
        va_start(ap, fmt);
        int n = vsnprintf(sb->buf ? sb->buf + sb->len : NULL, sb->buf ? room : 0, fmt, ap);
        va_end(ap);
        if (n < 0) {
            return;
        }
        if (sb->buf && (size_t)n < room) {
            sb->len += (size_t)n;
            return;
        }
        size_t want = sb->len + (size_t)n + 256;
        char *nb = realloc(sb->buf, want);
        if (!nb) {
            return;
        }
        sb->buf = nb;
        sb->cap = want;
    }
}

static const char *num_or_dash(char *tmp, size_t len, const cJSON *o, const char *name, const char *unit)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    if (cJSON_IsNumber(v)) {
        snprintf(tmp, len, "%g%s", v->valuedouble, unit);
    } else {
        strlcpy(tmp, "-", len);
    }
    return tmp;
}

char *text_bridge_debug(void)
{
    cJSON *b = json_bridge_info();
    sb_t sb = {0};
    const cJSON *fw = cJSON_GetObjectItem(b, "firmware");
    const cJSON *run = cJSON_GetObjectItem(b, "running");
    const cJSON *hw = cJSON_GetObjectItem(b, "hardware");
    const cJSON *mem = cJSON_GetObjectItem(b, "memory");
    const cJSON *net = cJSON_GetObjectItem(b, "network");
    const cJSON *svc = cJSON_GetObjectItem(b, "services");
    char t1[32], t2[16];
    sb_add(&sb, "KazeBridge32 %s\n", kb_json_str(fw, "version", "?"));
    sb_add(&sb, "Bridge ID: %s\n", kb_net_bridge_id());
    sb_add(&sb, "Slot: %s, built %s\n", kb_json_str(fw, "slot", "?"), kb_json_str(fw, "built", "?"));
    sb_add(&sb, "ESP-IDF %s, Matter %s, HomeKit %s\n", kb_json_str(fw, "idf", "?"), kb_json_str(fw, "matter", "-"),
           kb_json_str(fw, "homekit", "-"));
    sb_add(&sb, "Chip: %s rev %s, %d cores, %d MHz, flash %d bytes, PSRAM %d bytes\n", kb_json_str(hw, "chip", "?"),
           kb_json_str(hw, "revision", "?"), (int)kb_json_num(hw, "cores", 0), (int)kb_json_num(hw, "mhz", 0),
           (int)kb_json_num(hw, "flash", 0), (int)kb_json_num(hw, "psram", 0));
    sb_add(&sb, "Uptime: %d s, restart reason %s, boot %d\n", (int)kb_json_num(run, "uptime_s", 0),
           kb_json_str(run, "restart_reason", "?"), (int)kb_json_num(run, "boot_count", 0));
    sb_add(&sb, "Heap: free %d of %d, min %d, largest %d\n", (int)kb_json_num(mem, "heap_free", 0),
           (int)kb_json_num(mem, "heap_total", 0), (int)kb_json_num(mem, "heap_min", 0), (int)kb_json_num(mem, "heap_largest", 0));
    sb_add(&sb, "Wi-Fi: signal %s, channel %s, hotspot %s\n", num_or_dash(t1, sizeof(t1), net, "rssi", " dBm"),
           num_or_dash(t2, sizeof(t2), net, "channel", ""),
           kb_json_bool(net, "hotspot", false) ? "on" : "off");
    sb_add(&sb, "Platform: %s, controllers %d\n", kb_json_str(svc, "platform", "none"),
           (int)kb_json_num(svc, "controllers", 0));
    const cJSON *mq = cJSON_GetObjectItem(svc, "mqtt");
    sb_add(&sb, "MQTT: %s, TLS %s\n", kb_json_str(mq, "state", "off"), kb_json_bool(mq, "tls", false) ? "on" : "off");
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItem(svc, "integrations"))
    {
        const cJSON *acc = cJSON_GetObjectItem(it, "account");
        sb_add(&sb, "Integration %s: %d units%s%s\n", kb_json_str(it, "id", "?"), (int)kb_json_num(it, "units", 0),
               cJSON_IsObject(acc) ? ", account " : "", cJSON_IsObject(acc) ? kb_json_str(acc, "state", "?") : "");
    }
    // Units by number and integration only: their IDs carry adapter MACs
    // and host names, which this text leaves out.
    for (int i = 0; i < kb_core_unit_count(); i++) {
        kb_unit_info_t u;
        if (kb_core_unit_get(i, &u)) {
            int n = (int)strcspn(u.id, ":");
            sb_add(&sb, "Unit %d (%.*s): %s %s, %s, errors today %lu\n", i + 1, n, u.id, u.brand, u.protocol,
                   kb_health_name(u.health.state), (unsigned long)u.health.errors_today);
        }
    }
    cJSON_Delete(b);
    return sb.buf;
}

char *text_unit_debug(const kb_unit_info_t *u)
{
    cJSON *d = json_unit_detail(u);
    sb_t sb = {0};
    sb_add(&sb, "KazeBridge32 %s, bridge %s\n", kb_ota_version(), kb_net_bridge_id());
    sb_add(&sb, "Unit: %s (%s, %s)\n", u->id, u->brand, kb_kind_name(u->kind));
    sb_add(&sb, "Protocol: %s, firmware %s, model %s, cloud %s\n", u->protocol, u->firmware[0] ? u->firmware : "-",
           u->model[0] ? u->model : "-", (u->cloud || u->health.via_cloud) ? "yes" : "no");
    sb_add(&sb, "Health: %s, errors today %lu, response %lu ms\n", kb_health_name(u->health.state),
           (unsigned long)u->health.errors_today, (unsigned long)u->health.resp_ms);
    if (u->health.last_error_ms) {
        sb_add(&sb, "Last error: %s (%d s ago)\n", u->health.last_error,
               (int)((now_ms() - u->health.last_error_ms) / 1000));
    }
    cJSON *st = cJSON_DetachItemFromObject(d, "state");
    cJSON *caps = cJSON_DetachItemFromObject(d, "caps");
    char *s1 = st ? cJSON_PrintUnformatted(st) : NULL;
    char *s2 = caps ? cJSON_PrintUnformatted(caps) : NULL;
    sb_add(&sb, "State: %s\n", s1 ? s1 : "null");
    sb_add(&sb, "Capabilities: %s\n", s2 ? s2 : "null");
    free(s1);
    free(s2);
    cJSON_Delete(st);
    cJSON_Delete(caps);
    cJSON_Delete(d);
    return sb.buf;
}

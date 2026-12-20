// SPDX-License-Identifier: GPL-3.0-or-later
//
// The HAP bridge. Each unit is a bridged accessory with a stable
// accessory ID from its settings document:
//
//   climate       HeaterCooler (Active, target state limited to the unit's
//                 modes, thresholds, swing), Fan (speed 0 = auto,
//                 1 = quiet, 2..6 = levels 1..5), and an outdoor
//                 TemperatureSensor when the unit reports one.
//   dehumidifier  HumidifierDehumidifier (dehumidify only).
//   air_purifier  AirPurifier, and an AirQualitySensor with PM2.5.
//   ventilator    Fanv2 (Active, speed 1..levels, Auto/Manual when the unit
//   fan           has an automatic speed, SwingMode when it oscillates), and
//                 indoor and outdoor TemperatureSensors when the unit
//                 reports them.
//
// Accessories are built from the unit's capabilities, kept between runs;
// a unit never seen gets the full climate set until its first answer.
// When its capabilities change, its accessory is rebuilt under the same ID.

#include "kb_homekit.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hap.h"
#include "hap_apple_chars.h"
#include "hap_apple_servs.h"
#include "kb_core.h"
#include "kb_net.h"
#include "kb_ota.h"
#include "kb_settings.h"

static const char *TAG = "hap";

// HomeKit's fan speed scale, as the reference plugin uses it: the kb_fan_t
// values themselves (0 auto, 1 quiet, 2..6 levels 1..5).
#define FAN_STEPS 6

typedef struct {
    char id[KB_ID_LEN];
    uint16_t aid;
    kb_kind_t kind;
    hap_acc_t *acc;
    hap_serv_t *main;
    hap_serv_t *fan;
    hap_serv_t *outdoor;
    hap_serv_t *indoor;
    hap_serv_t *aq;
    uint32_t shape;     // what the accessory was built with
    uint8_t last_fan;   // last speed other than auto, for turning the fan on
    bool short_build;   // a service couldn't be created (no memory)
} hk_unit_t;

typedef enum {
    Q_STATE,
    Q_UNITS,
} q_type_t;

typedef struct {
    uint8_t type;
    char id[KB_ID_LEN];
} q_item_t;

static hk_unit_t *s_units[CONFIG_KB_MAX_UNITS];
static int s_n;
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_q;
static bool s_started;
static bool s_hap_init;              // hap_init ran: HAP can't be set up a second time
static volatile bool s_pairing_shut; // HAP closed pairing mode: 10 minutes passed unpaired

// Internal RAM HomeKit takes: its tasks, sockets and the bridge
// accessory, then each bridged accessory. Measured on a classic ESP32
// (about 34.5 KB and 2.4 KB), with some room on top.
#define HK_MEM_BASE (36 * 1024)
#define HK_MEM_PER_UNIT (2560)
static char s_code[11];
static char s_setup_id[5];
static bool s_factory;

// ---- Setup code -------------------------------------------------------------------

// HAP's Firmware Revision is "x[.y[.z]]", numbers only, so a beta
// ("0.5.0-beta.1") reports its release numbers ("0.5.0").
static char *fw_rev(void)
{
    static char rev[24];
    if (!rev[0]) {
        const char *v = kb_ota_version();
        size_t n = strcspn(v, "-+");
        snprintf(rev, sizeof(rev), "%.*s", (int)(n < sizeof(rev) ? n : sizeof(rev) - 1), v);
    }
    return rev;
}

static bool code_ok(const char d[8])
{
    bool same = true;
    for (int i = 1; i < 8; i++) {
        same &= d[i] == d[0];
    }
    return !same && memcmp(d, "12345678", 8) != 0 && memcmp(d, "87654321", 8) != 0;
}

static void load_codes(void)
{
    char src[8] = "";
    if (kb_fctry_get_str("hk_code", s_code, sizeof(s_code)) && strlen(s_code) == 10 &&
        kb_fctry_get_str("hk_id", s_setup_id, sizeof(s_setup_id)) && strlen(s_setup_id) == 4) {
        s_factory = !(kb_fctry_get_str("hk_src", src, sizeof(src)) && strcmp(src, "gen") == 0);
        return;
    }
    char d[8];
    do {
        for (int i = 0; i < 8; i++) {
            d[i] = (char)('0' + esp_random() % 10);
        }
    } while (!code_ok(d));
    snprintf(s_code, sizeof(s_code), "%.3s-%.2s-%.3s", d, d + 3, d + 5);
    static const char alnum[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    for (int i = 0; i < 4; i++) {
        s_setup_id[i] = alnum[esp_random() % 36];
    }
    s_setup_id[4] = '\0';
    if (kb_fctry_set_str("hk_code", s_code) != ESP_OK || kb_fctry_set_str("hk_id", s_setup_id) != ESP_OK ||
        kb_fctry_set_str("hk_src", "gen") != ESP_OK) {
        ESP_LOGE(TAG, "HomeKit setup code could not be stored; it will change at the next start");
    }
    s_factory = false;
    ESP_LOGI(TAG, "New HomeKit setup code made for this bridge");
}

// ---- Mapping --------------------------------------------------------------------------

static bool has_mode(const kb_caps_t *c, bool known, kb_mode_t m)
{
    return !known || !c->modes || (c->modes & KB_MODE_BIT(m));
}

// HeaterCooler target: 0 auto, 1 heat, 2 cool.
static uint8_t target_state(const kb_unit_info_t *u)
{
    bool known = u->caps_known;
    switch ((kb_mode_t)u->state.mode) {
    case KB_MODE_HEAT:
        return 1;
    case KB_MODE_COOL:
        return 2;
    case KB_MODE_AUTO:
        return 0;
    default:
        // Dry and fan have no HomeKit state: show one the accessory offers.
        if (has_mode(&u->caps, known, KB_MODE_AUTO)) {
            return 0;
        }
        return has_mode(&u->caps, known, KB_MODE_COOL) ? 2 : 1;
    }
}

static uint8_t current_state(const kb_unit_info_t *u)
{
    switch (kb_activity(u->kind, &u->state)) {
    case KB_ACT_OFF:
        return 0;
    case KB_ACT_HEATING:
        return 2;
    case KB_ACT_COOLING:
    case KB_ACT_DRYING:
        return 3;
    default:
        return 1;
    }
}

static float or_zero(float v)
{
    return isnan(v) ? 0 : v;
}

static float setpoint_for(const kb_unit_info_t *u, kb_mode_t m)
{
    float v = u->state.setpoint[m];
    if (isnan(v) && u->state.mode == KB_MODE_AUTO) {
        v = u->state.setpoint[KB_MODE_AUTO];
    }
    if (isnan(v)) {
        v = kb_state_setpoint(&u->state);
    }
    if (isnan(v)) {
        v = m == KB_MODE_HEAT ? 22 : 26;
    }
    return kb_caps_clamp_setpoint(&u->caps, v);
}

static uint32_t fnv(uint32_t h, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n--) {
        h = (h ^ *p++) * 16777619u;
    }
    return h;
}

#define FNV(h, v)                                                                                                     \
    do {                                                                                                              \
        __typeof__(v) v_ = (v);                                                                                       \
        (h) = fnv((h), &v_, sizeof(v_));                                                                              \
    } while (0)

// What decides the accessory's services and their limits; 0 while the
// capabilities are not known.
static uint32_t shape_of(const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    if (!u->caps_known) {
        return 0;
    }
    uint32_t h = 2166136261u;
    FNV(h, c->modes);
    FNV(h, c->fan_control);
    FNV(h, c->fan_auto);
    FNV(h, c->fan_levels);
    FNV(h, (bool)(c->swing_v || c->swing_h));
    FNV(h, c->room_temp);
    FNV(h, c->outdoor_temp);
    FNV(h, c->pm25);
    FNV(h, c->humidity);
    FNV(h, c->target_humidity_min);
    FNV(h, c->target_humidity_max);
    FNV(h, c->setpoint_min);
    FNV(h, c->setpoint_max);
    FNV(h, c->setpoint_step);
    // The device's names for the separate services are set when they are
    // made, so a new name rebuilds the accessory.
    h = fnv(h, c->name_fan, strlen(c->name_fan));
    h = fnv(h, c->name_room, strlen(c->name_room));
    h = fnv(h, c->name_outdoor, strlen(c->name_outdoor));
    return h | 1u;
}

// The device's name for a part, else the one given here, for devices that
// name none.
static char *part_name(const char *device, const char *fallback)
{
    return (char *)(device[0] ? device : fallback);
}

// ---- Callbacks ------------------------------------------------------------------------------

static int identify(hap_acc_t *ha)
{
    (void)ha;
    ESP_LOGI(TAG, "Identify requested");
    return HAP_SUCCESS;
}

static hk_unit_t *find_by_id(const char *id)
{
    for (int i = 0; i < s_n; i++) {
        if (strcmp(s_units[i]->id, id) == 0) {
            return s_units[i];
        }
    }
    return NULL;
}

// A write callback runs in HAP's task while the HomeKit task may remove
// the unit and free it, so it reaches the unit's fields only through
// these, under the lock, and only while the unit is still listed.
static uint8_t last_fan_of(void *serv_priv)
{
    uint8_t fan = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) {
        if (s_units[i] == serv_priv) {
            fan = s_units[i]->last_fan;
        }
    }
    xSemaphoreGive(s_lock);
    return fan;
}

static void set_last_fan(void *serv_priv, uint8_t fan)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n; i++) {
        if (s_units[i] == serv_priv) {
            s_units[i]->last_fan = fan;
        }
    }
    xSemaphoreGive(s_lock);
}

// The unit a service belongs to, if it is still on the bridge.
static bool unit_id_of(void *serv_priv, char id[KB_ID_LEN])
{
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n && !found; i++) {
        if (s_units[i] == serv_priv) {
            strlcpy(id, s_units[i]->id, KB_ID_LEN);
            found = true;
        }
    }
    xSemaphoreGive(s_lock);
    return found;
}

static int finish_writes(hap_write_data_t w[], int count, esp_err_t err)
{
    for (int i = 0; i < count; i++) {
        if (err == ESP_OK) {
            hap_char_update_val(w[i].hc, &w[i].val);
            *(w[i].status) = HAP_STATUS_SUCCESS;
        } else {
            *(w[i].status) = err == ESP_ERR_INVALID_ARG ? HAP_STATUS_VAL_INVALID : HAP_STATUS_COMM_ERR;
        }
    }
    return err == ESP_OK ? HAP_SUCCESS : HAP_FAIL;
}

static int write_climate(hap_write_data_t w[], int count, void *serv_priv, void *write_priv)
{
    (void)write_priv;
    char id[KB_ID_LEN];
    kb_unit_info_t *u = unit_id_of(serv_priv, id) ? malloc(sizeof(*u)) : NULL;
    if (!u || !kb_core_unit_find(id, u)) {
        free(u);
        return finish_writes(w, count, ESP_ERR_NOT_FOUND);
    }
    kb_change_t c;
    kb_change_init(&c);
    float cool = NAN, heat = NAN;
    for (int i = 0; i < count; i++) {
        const char *uuid = hap_char_get_type_uuid(w[i].hc);
        if (!strcmp(uuid, HAP_CHAR_UUID_ACTIVE)) {
            c.mask |= KB_CHG_POWER;
            c.power = w[i].val.u == 1;
        } else if (!strcmp(uuid, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE)) {
            static const kb_mode_t modes[] = {KB_MODE_AUTO, KB_MODE_HEAT, KB_MODE_COOL};
            if (w[i].val.u <= 2) {
                c.mask |= KB_CHG_MODE;
                c.mode = (uint8_t)modes[w[i].val.u];
            }
        } else if (!strcmp(uuid, HAP_CHAR_UUID_COOLING_THRESHOLD_TEMPERATURE)) {
            cool = w[i].val.f;
        } else if (!strcmp(uuid, HAP_CHAR_UUID_HEATING_THRESHOLD_TEMPERATURE)) {
            heat = w[i].val.f;
        } else if (!strcmp(uuid, HAP_CHAR_UUID_SWING_MODE)) {
            bool on = w[i].val.u == 1;
            if (u->caps.swing_v || !u->caps_known) {
                c.mask |= KB_CHG_SWING_V;
                c.swing_v = on;
            }
            if (u->caps.swing_h) {
                c.mask |= KB_CHG_SWING_H;
                c.swing_h = on;
            }
        }
    }
    kb_mode_t mode = (c.mask & KB_CHG_MODE) ? (kb_mode_t)c.mode : (kb_mode_t)u->state.mode;
    if (!isnan(cool) || !isnan(heat)) {
        c.mask |= KB_CHG_SETPOINT;
        if (mode == KB_MODE_AUTO) {
            c.setpoint_mode = KB_MODE_AUTO;
            c.setpoint = !isnan(cool) && !isnan(heat) ? (cool + heat) / 2 : (!isnan(cool) ? cool : heat);
        } else if (!isnan(heat) && (mode == KB_MODE_HEAT || isnan(cool))) {
            c.setpoint_mode = KB_MODE_HEAT;
            c.setpoint = heat;
        } else {
            c.setpoint_mode = KB_MODE_COOL;
            c.setpoint = cool;
        }
        c.setpoint = kb_caps_clamp_setpoint(&u->caps, c.setpoint);
    }
    esp_err_t err = c.mask ? kb_core_command(id, &c, NULL, NULL) : ESP_OK;
    free(u);
    return finish_writes(w, count, err);
}

static int write_fan(hap_write_data_t w[], int count, void *serv_priv, void *write_priv)
{
    (void)write_priv;
    char id[KB_ID_LEN];
    kb_unit_info_t *u = unit_id_of(serv_priv, id) ? malloc(sizeof(*u)) : NULL;
    if (!u || !kb_core_unit_find(id, u)) {
        free(u);
        return finish_writes(w, count, ESP_ERR_NOT_FOUND);
    }
    uint8_t last = last_fan_of(serv_priv);
    if (!last) {
        last = KB_FAN_AUTO;
    }
    int speed = -1;
    for (int i = 0; i < count; i++) {
        const char *uuid = hap_char_get_type_uuid(w[i].hc);
        if (!strcmp(uuid, HAP_CHAR_UUID_ROTATION_SPEED)) {
            speed = (int)lroundf(w[i].val.f);
        } else if (!strcmp(uuid, HAP_CHAR_UUID_ON) && speed < 0) {
            // Off means automatic speed; on brings back the last speed.
            speed = w[i].val.b ? last : KB_FAN_AUTO;
        }
    }
    esp_err_t err = ESP_OK;
    if (speed >= 0) {
        const kb_caps_t *c = &u->caps;
        if (speed == KB_FAN_QUIET && !c->fan_quiet) {
            speed = KB_FAN_QUIET + 1;
        }
        int top = KB_FAN_QUIET + (c->fan_levels ? c->fan_levels : 5);
        if (speed > top) {
            speed = top;
        }
        if (speed == KB_FAN_AUTO && !c->fan_auto && u->caps_known) {
            speed = KB_FAN_QUIET + 1;
        }
        kb_change_t ch;
        kb_change_init(&ch);
        ch.mask = KB_CHG_FAN;
        ch.fan = (uint8_t)speed;
        err = kb_core_command(id, &ch, NULL, NULL);
        if (err == ESP_OK && speed != KB_FAN_AUTO) {
            set_last_fan(serv_priv, (uint8_t)speed);
        }
    }
    free(u);
    return finish_writes(w, count, err);
}

static int write_other(hap_write_data_t w[], int count, void *serv_priv, void *write_priv)
{
    (void)write_priv;
    char id[KB_ID_LEN];
    if (!unit_id_of(serv_priv, id)) {
        return finish_writes(w, count, ESP_ERR_NOT_FOUND);
    }
    kb_change_t c;
    kb_change_init(&c);
    for (int i = 0; i < count; i++) {
        const char *uuid = hap_char_get_type_uuid(w[i].hc);
        if (!strcmp(uuid, HAP_CHAR_UUID_ACTIVE)) {
            c.mask |= KB_CHG_POWER;
            c.power = w[i].val.u == 1;
        } else if (!strcmp(uuid, HAP_CHAR_UUID_RELATIVE_HUMIDITY_DEHUMIDIFIER_THRESHOLD)) {
            c.mask |= KB_CHG_TARGET_HUMIDITY;
            c.target_humidity = w[i].val.f;
        }
        // Target dehumidifier and purifier states have one valid value; accept them.
    }
    esp_err_t err = c.mask ? kb_core_command(id, &c, NULL, NULL) : ESP_OK;
    return finish_writes(w, count, err);
}

// A Fanv2 speed on HomeKit's scale: 1..levels. Automatic shows the last
// manual speed, or the slowest.
static uint8_t fanv2_speed(uint8_t last_fan, uint8_t fan)
{
    if (fan >= KB_FAN_L1) {
        return (uint8_t)(fan - KB_FAN_L1 + 1);
    }
    if (fan == KB_FAN_QUIET) {
        return 1;
    }
    return last_fan >= KB_FAN_L1 ? (uint8_t)(last_fan - KB_FAN_L1 + 1) : 1;
}

static int write_fanv2(hap_write_data_t w[], int count, void *serv_priv, void *write_priv)
{
    (void)write_priv;
    char id[KB_ID_LEN];
    kb_unit_info_t *u = unit_id_of(serv_priv, id) ? malloc(sizeof(*u)) : NULL;
    if (!u || !kb_core_unit_find(id, u)) {
        free(u);
        return finish_writes(w, count, ESP_ERR_NOT_FOUND);
    }
    kb_change_t c;
    kb_change_init(&c);
    int speed = -1, target = -1;
    for (int i = 0; i < count; i++) {
        const char *uuid = hap_char_get_type_uuid(w[i].hc);
        if (!strcmp(uuid, HAP_CHAR_UUID_ACTIVE)) {
            c.mask |= KB_CHG_POWER;
            c.power = w[i].val.u == 1;
        } else if (!strcmp(uuid, HAP_CHAR_UUID_ROTATION_SPEED)) {
            speed = (int)lroundf(w[i].val.f);
        } else if (!strcmp(uuid, HAP_CHAR_UUID_TARGET_FAN_STATE)) {
            target = (int)w[i].val.u;
        } else if (!strcmp(uuid, HAP_CHAR_UUID_SWING_MODE)) {
            bool on = w[i].val.u == 1;
            if (u->caps.swing_h) {
                c.mask |= KB_CHG_SWING_H;
                c.swing_h = on;
            }
            if (u->caps.swing_v) {
                c.mask |= KB_CHG_SWING_V;
                c.swing_v = on;
            }
        }
    }
    const kb_caps_t *cp = &u->caps;
    int levels = cp->fan_levels;
    if (speed > 0 && levels) {
        // A speed of 0 comes with Active off, which the power change covers.
        c.mask |= KB_CHG_FAN;
        c.fan = KB_FAN_LEVEL(speed > levels ? levels : speed);
    } else if (target == 1 && cp->fan_auto) {
        c.mask |= KB_CHG_FAN;
        c.fan = KB_FAN_AUTO;
    } else if (target == 0 && levels && u->state.fan == KB_FAN_AUTO) {
        // Manual: the speed shown in the Home app.
        int shown = fanv2_speed(last_fan_of(serv_priv), KB_FAN_AUTO);
        c.mask |= KB_CHG_FAN;
        c.fan = KB_FAN_LEVEL(shown > levels ? levels : shown);
    }
    esp_err_t err = c.mask ? kb_core_command(id, &c, NULL, NULL) : ESP_OK;
    if (err == ESP_OK && (c.mask & KB_CHG_FAN) && c.fan >= KB_FAN_L1) {
        set_last_fan(serv_priv, c.fan);
    }
    free(u);
    return finish_writes(w, count, err);
}

static int read_any(hap_char_t *hc, hap_status_t *status, void *serv_priv, void *read_priv)
{
    (void)hc;
    (void)read_priv;
    char id[KB_ID_LEN];
    kb_unit_info_t *u = unit_id_of(serv_priv, id) ? malloc(sizeof(*u)) : NULL;
    bool offline = !u || !kb_core_unit_find(id, u) || u->health.state == KB_HEALTH_OFFLINE;
    free(u);
    // Values are pushed as they change; a unit that doesn't answer shows
    // as "No Response".
    *status = offline ? HAP_STATUS_COMM_ERR : HAP_STATUS_SUCCESS;
    return offline ? HAP_FAIL : HAP_SUCCESS;
}

// ---- Building accessories ----------------------------------------------------------------------

static void set_float(hap_serv_t *s, const char *uuid, float v)
{
    hap_char_t *hc = s ? hap_serv_get_char_by_uuid(s, uuid) : NULL;
    if (!hc) {
        return;
    }
    const hap_val_t *cur = hap_char_get_val(hc);
    if (cur && fabsf(cur->f - v) < 0.01f) {
        return;
    }
    hap_val_t val = {.f = v};
    hap_char_update_val(hc, &val);
}

static void set_u8(hap_serv_t *s, const char *uuid, uint8_t v)
{
    hap_char_t *hc = s ? hap_serv_get_char_by_uuid(s, uuid) : NULL;
    if (!hc) {
        return;
    }
    const hap_val_t *cur = hap_char_get_val(hc);
    if (cur && cur->u == v) {
        return;
    }
    hap_val_t val = {.u = v};
    hap_char_update_val(hc, &val);
}

static void set_bool(hap_serv_t *s, const char *uuid, bool v)
{
    hap_char_t *hc = s ? hap_serv_get_char_by_uuid(s, uuid) : NULL;
    if (!hc) {
        return;
    }
    const hap_val_t *cur = hap_char_get_val(hc);
    if (cur && cur->b == v) {
        return;
    }
    hap_val_t val = {.b = v};
    hap_char_update_val(hc, &val);
}

// The SDK stops in an endless loop (ESP_MFI_ASSERT) on a NULL
// characteristic or service, which only a failed allocation produces.
// These skip it instead, and build() then gives the accessory up.
static void float_limits(hap_char_t *hc, float min, float max, float step)
{
    if (hc) {
        hap_char_float_set_constraints(hc, min, max, step);
    }
}

static void add_serv(hk_unit_t *h, hap_serv_t *hs)
{
    if (hs) {
        hap_acc_add_serv(h->acc, hs);
    } else {
        h->short_build = true;
    }
}

static void build_climate(hk_unit_t *h, const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    bool known = u->caps_known;
    h->main = hap_serv_heater_cooler_create(u->state.power, or_zero(u->state.room_temp), current_state(u),
                                            target_state(u));
    hap_serv_add_char(h->main, hap_char_name_create((char *)u->name));
    float_limits(hap_serv_get_char_by_uuid(h->main, HAP_CHAR_UUID_CURRENT_TEMPERATURE), -100, 100,
                                   0.1f);
    uint8_t vals[3];
    size_t n = 0;
    bool aut = has_mode(c, known, KB_MODE_AUTO), heat = has_mode(c, known, KB_MODE_HEAT),
         cool = has_mode(c, known, KB_MODE_COOL);
    if (!aut && !heat && !cool) {
        aut = heat = cool = true;
    }
    if (aut) {
        vals[n++] = 0;
    }
    if (heat) {
        vals[n++] = 1;
    }
    if (cool) {
        vals[n++] = 2;
    }
    hap_char_add_valid_vals(hap_serv_get_char_by_uuid(h->main, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE), vals, n);
    float step = c->setpoint_step > 0 ? c->setpoint_step : 0.5f;
    if (cool || aut) {
        hap_char_t *t = hap_char_cooling_threshold_temperature_create(setpoint_for(u, KB_MODE_COOL));
        float_limits(t, c->setpoint_min, c->setpoint_max, step);
        hap_serv_add_char(h->main, t);
    }
    if (heat || aut) {
        hap_char_t *t = hap_char_heating_threshold_temperature_create(setpoint_for(u, KB_MODE_HEAT));
        float_limits(t, c->setpoint_min, c->setpoint_max, step);
        hap_serv_add_char(h->main, t);
    }
    if (!known || c->swing_v || c->swing_h) {
        hap_serv_add_char(h->main, hap_char_swing_mode_create(u->state.swing_v || u->state.swing_h));
    }
    hap_serv_set_write_cb(h->main, write_climate);
    hap_serv_set_read_cb(h->main, read_any);
    hap_serv_set_priv(h->main, h);
    add_serv(h, h->main);

    if (!known || c->fan_control) {
        h->fan = hap_serv_fan_create(u->state.fan != KB_FAN_AUTO);
        hap_serv_add_char(h->fan, hap_char_name_create(part_name(c->name_fan, "Fan")));
        hap_char_t *rs = hap_char_rotation_speed_create(u->state.fan);
        float_limits(rs, 0, FAN_STEPS, 1);
        hap_serv_add_char(h->fan, rs);
        hap_serv_set_write_cb(h->fan, write_fan);
        hap_serv_set_read_cb(h->fan, read_any);
        hap_serv_set_priv(h->fan, h);
        add_serv(h, h->fan);
    }
    if (known && c->outdoor_temp) {
        h->outdoor = hap_serv_temperature_sensor_create(or_zero(u->state.outdoor_temp));
        hap_serv_add_char(h->outdoor, hap_char_name_create(part_name(c->name_outdoor, "Outdoor")));
        float_limits(hap_serv_get_char_by_uuid(h->outdoor, HAP_CHAR_UUID_CURRENT_TEMPERATURE), -100,
                                       100, 0.1f);
        hap_serv_set_read_cb(h->outdoor, read_any);
        hap_serv_set_priv(h->outdoor, h);
        add_serv(h, h->outdoor);
    }
}

static void build_dehumidifier(hk_unit_t *h, const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    uint8_t cur = !u->state.power ? 0 : 3;
    h->main = hap_serv_humidifier_dehumidifier_create(u->state.power, or_zero(u->state.humidity), cur, 2);
    hap_serv_add_char(h->main, hap_char_name_create((char *)u->name));
    uint8_t only = 2;
    hap_char_add_valid_vals(hap_serv_get_char_by_uuid(h->main, HAP_CHAR_UUID_TARGET_HUMIDIFIER_DEHUMIDIFIER_STATE), &only,
                            1);
    hap_char_t *th = hap_char_relative_humidity_dehumidifier_threshold_create(
        isnan(u->state.target_humidity) ? 50 : u->state.target_humidity);
    if (c->target_humidity_max) {
        float_limits(th, c->target_humidity_min, c->target_humidity_max,
                                       c->target_humidity_step ? c->target_humidity_step : 5);
    }
    hap_serv_add_char(h->main, th);
    hap_serv_add_char(h->main, hap_char_water_level_create(u->state.tank_full ? 100 : 0));
    hap_serv_set_write_cb(h->main, write_other);
    hap_serv_set_read_cb(h->main, read_any);
    hap_serv_set_priv(h->main, h);
    add_serv(h, h->main);
}

static uint8_t pm25_quality(int32_t pm)
{
    if (pm < 0) {
        return 0;
    }
    return pm <= 12 ? 1 : pm <= 35 ? 2 : pm <= 55 ? 3 : pm <= 150 ? 4 : 5;
}

static void build_purifier(hk_unit_t *h, const kb_unit_info_t *u)
{
    h->main = hap_serv_air_purifier_create(u->state.power, u->state.power ? 2 : 0, 0);
    hap_serv_add_char(h->main, hap_char_name_create((char *)u->name));
    uint8_t only = 0;
    hap_char_add_valid_vals(hap_serv_get_char_by_uuid(h->main, HAP_CHAR_UUID_TARGET_AIR_PURIFIER_STATE), &only, 1);
    hap_serv_set_write_cb(h->main, write_other);
    hap_serv_set_read_cb(h->main, read_any);
    hap_serv_set_priv(h->main, h);
    add_serv(h, h->main);
    if (u->caps.pm25) {
        h->aq = hap_serv_air_quality_sensor_create(pm25_quality(u->state.pm25));
        hap_serv_add_char(h->aq, hap_char_pm_2_5_density_create(u->state.pm25 < 0 ? 0 : (float)u->state.pm25));
        hap_serv_set_read_cb(h->aq, read_any);
        hap_serv_set_priv(h->aq, h);
        add_serv(h, h->aq);
    }
}

static hap_serv_t *temp_sensor(hk_unit_t *h, const char *name, float v)
{
    hap_serv_t *s = hap_serv_temperature_sensor_create(or_zero(v));
    hap_serv_add_char(s, hap_char_name_create((char *)name));
    float_limits(hap_serv_get_char_by_uuid(s, HAP_CHAR_UUID_CURRENT_TEMPERATURE), -100, 100, 0.1f);
    hap_serv_set_read_cb(s, read_any);
    hap_serv_set_priv(s, h);
    add_serv(h, s);
    return s;
}

static void build_fanv2(hk_unit_t *h, const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    bool known = u->caps_known;
    h->main = hap_serv_fan_v2_create(u->state.power);
    hap_serv_add_char(h->main, hap_char_name_create((char *)u->name));
    if (known && c->fan_control && c->fan_levels) {
        hap_char_t *rs = hap_char_rotation_speed_create(fanv2_speed(h->last_fan, u->state.fan));
        float_limits(rs, 0, c->fan_levels, 1);
        hap_serv_add_char(h->main, rs);
        if (c->fan_auto) {
            hap_serv_add_char(h->main, hap_char_target_fan_state_create(u->state.fan == KB_FAN_AUTO));
        }
    }
    if (known && (c->swing_h || c->swing_v)) {
        hap_serv_add_char(h->main, hap_char_swing_mode_create(u->state.swing_h || u->state.swing_v));
    }
    hap_serv_set_write_cb(h->main, write_fanv2);
    hap_serv_set_read_cb(h->main, read_any);
    hap_serv_set_priv(h->main, h);
    add_serv(h, h->main);
    if (known && c->room_temp) {
        h->indoor = temp_sensor(h, part_name(c->name_room, "Indoor"), u->state.room_temp);
    }
    if (known && c->outdoor_temp) {
        h->outdoor = temp_sensor(h, part_name(c->name_outdoor, "Outdoor"), u->state.outdoor_temp);
    }
}

static hap_cid_t cid_for(kb_kind_t k)
{
    switch (k) {
    case KB_KIND_VENTILATOR:
    case KB_KIND_FAN:
        return HAP_CID_FAN;
    case KB_KIND_DEHUMIDIFIER:
        return HAP_CID_DEHUMIDIFIER;
    case KB_KIND_AIR_PURIFIER:
        return HAP_CID_AIR_PURIFIER;
    default:
        return HAP_CID_AIR_CONDITIONER;
    }
}

static bool build(hk_unit_t *h, const kb_unit_info_t *u)
{
    char serial[24];
    strlcpy(serial, u->mac[0] ? u->mac : strchr(u->id, ':') ? strchr(u->id, ':') + 1 : u->id, sizeof(serial));
    hap_acc_cfg_t cfg = {
        .name = (char *)u->name,
        .manufacturer = (char *)(u->brand[0] ? u->brand : u->integration),
        .model = (char *)(u->model[0] ? u->model : u->protocol[0] ? u->protocol : "Unit"),
        .serial_num = serial,
        .fw_rev = fw_rev(),
        .hw_rev = NULL,
        .pv = "1.1.0",
        .cid = cid_for(u->kind),
        .identify_routine = identify,
    };
    // Cleared first: on a rebuild they point into the accessory just
    // deleted, and a failed create must not leave them for push_state.
    h->main = h->fan = h->outdoor = h->indoor = h->aq = NULL;
    h->short_build = false;
    h->acc = hap_acc_create(&cfg);
    if (!h->acc) {
        return false;
    }
    h->kind = u->kind;
    switch (u->kind) {
    case KB_KIND_DEHUMIDIFIER:
        build_dehumidifier(h, u);
        break;
    case KB_KIND_AIR_PURIFIER:
        build_purifier(h, u);
        break;
    case KB_KIND_VENTILATOR:
    case KB_KIND_FAN:
        build_fanv2(h, u);
        break;
    default:
        build_climate(h, u);
        break;
    }
    if (!h->main || h->short_build) {
        hap_acc_delete(h->acc);
        h->acc = NULL;
        h->main = h->fan = h->outdoor = h->indoor = h->aq = NULL;
        return false;
    }
    h->shape = shape_of(u);
    return true;
}

static void add_unit(const kb_unit_info_t *u)
{
    if (!u->supported || !u->aid || s_n >= CONFIG_KB_MAX_UNITS || find_by_id(u->id)) {
        return;
    }
    hk_unit_t *h = calloc(1, sizeof(*h));
    if (!h) {
        return;
    }
    strlcpy(h->id, u->id, sizeof(h->id));
    h->aid = u->aid;
    if (!build(h, u)) {
        free(h);
        ESP_LOGW(TAG, "%s: no memory for its accessory", u->name);
        return;
    }
    hap_add_bridged_accessory(h->acc, h->aid);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_units[s_n++] = h;
    xSemaphoreGive(s_lock);
}

// HAP sends a changed value from its own task a moment later, through a
// queue of characteristic pointers, so an accessory taken off the bridge
// is deleted only once that has surely happened. HomeKit task only.
#define DEAD_HOLD_MS 10000
#define DEAD_MAX CONFIG_KB_MAX_UNITS // a sign-out can remove every unit at once
static struct {
    hap_acc_t *acc;
    int64_t at_ms;
} s_dead[DEAD_MAX];
static int s_n_dead;

static void reap(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    for (int i = 0; i < DEAD_MAX; i++) {
        if (s_dead[i].acc && now - s_dead[i].at_ms >= DEAD_HOLD_MS) {
            hap_acc_delete(s_dead[i].acc);
            s_dead[i].acc = NULL;
            s_n_dead--;
        }
    }
}

static void delete_later(hap_acc_t *acc)
{
    if (!acc) {
        return;
    }
    int slot = 0;
    for (int i = 0; i < DEAD_MAX; i++) {
        if (!s_dead[i].acc) {
            slot = i;
            break;
        }
        if (s_dead[i].at_ms < s_dead[slot].at_ms) {
            slot = i; // all held: the one held longest goes now
        }
    }
    if (s_dead[slot].acc) {
        hap_acc_delete(s_dead[slot].acc);
        s_n_dead--;
    }
    s_dead[slot].acc = acc;
    s_dead[slot].at_ms = esp_timer_get_time() / 1000;
    s_n_dead++;
}

static void remove_at(int i)
{
    hk_unit_t *h = s_units[i];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_units[i] = s_units[--s_n];
    hap_remove_bridged_accessory(h->acc);
    delete_later(h->acc);
    free(h);
    xSemaphoreGive(s_lock);
}

static void rebuild(hk_unit_t *h, const kb_unit_info_t *u)
{
    ESP_LOGI(TAG, "%s: capabilities known, accessory updated", u->name);
    hap_remove_bridged_accessory(h->acc);
    delete_later(h->acc);
    h->acc = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = build(h, u);
    xSemaphoreGive(s_lock);
    if (ok) {
        hap_add_bridged_accessory(h->acc, h->aid);
    }
}

// ---- Keeping values current ------------------------------------------------------------------

static void push_state(hk_unit_t *h, const kb_unit_info_t *u)
{
    if (!u->state_valid) {
        return;
    }
    const kb_state_t *st = &u->state;
    switch (h->kind) {
    case KB_KIND_DEHUMIDIFIER:
        set_u8(h->main, HAP_CHAR_UUID_ACTIVE, st->power);
        set_u8(h->main, HAP_CHAR_UUID_CURRENT_HUMIDIFIER_DEHUMIDIFIER_STATE, st->power ? 3 : 0);
        set_float(h->main, HAP_CHAR_UUID_CURRENT_RELATIVE_HUMIDITY, or_zero(st->humidity));
        if (!isnan(st->target_humidity)) {
            set_float(h->main, HAP_CHAR_UUID_RELATIVE_HUMIDITY_DEHUMIDIFIER_THRESHOLD, st->target_humidity);
        }
        set_float(h->main, HAP_CHAR_UUID_WATER_LEVEL, st->tank_full ? 100 : 0);
        break;
    case KB_KIND_AIR_PURIFIER:
        set_u8(h->main, HAP_CHAR_UUID_ACTIVE, st->power);
        set_u8(h->main, HAP_CHAR_UUID_CURRENT_AIR_PURIFIER_STATE, st->power ? 2 : 0);
        if (h->aq && st->pm25 >= 0) {
            set_u8(h->aq, HAP_CHAR_UUID_AIR_QUALITY, pm25_quality(st->pm25));
            set_float(h->aq, HAP_CHAR_UUID_PM_2_5_DENSITY, (float)st->pm25);
        }
        break;
    case KB_KIND_VENTILATOR:
    case KB_KIND_FAN:
        set_u8(h->main, HAP_CHAR_UUID_ACTIVE, st->power);
        if (st->fan >= KB_FAN_L1) {
            h->last_fan = st->fan;
        }
        set_float(h->main, HAP_CHAR_UUID_ROTATION_SPEED, fanv2_speed(h->last_fan, st->fan));
        set_u8(h->main, HAP_CHAR_UUID_TARGET_FAN_STATE, st->fan == KB_FAN_AUTO);
        set_u8(h->main, HAP_CHAR_UUID_SWING_MODE, st->swing_h || st->swing_v);
        if (h->indoor && !isnan(st->room_temp)) {
            set_float(h->indoor, HAP_CHAR_UUID_CURRENT_TEMPERATURE, st->room_temp);
        }
        if (h->outdoor && !isnan(st->outdoor_temp)) {
            set_float(h->outdoor, HAP_CHAR_UUID_CURRENT_TEMPERATURE, st->outdoor_temp);
        }
        break;
    default:
        set_u8(h->main, HAP_CHAR_UUID_ACTIVE, st->power);
        set_u8(h->main, HAP_CHAR_UUID_CURRENT_HEATER_COOLER_STATE, current_state(u));
        set_u8(h->main, HAP_CHAR_UUID_TARGET_HEATER_COOLER_STATE, target_state(u));
        if (!isnan(st->room_temp)) {
            set_float(h->main, HAP_CHAR_UUID_CURRENT_TEMPERATURE, st->room_temp);
        }
        set_float(h->main, HAP_CHAR_UUID_COOLING_THRESHOLD_TEMPERATURE, setpoint_for(u, KB_MODE_COOL));
        set_float(h->main, HAP_CHAR_UUID_HEATING_THRESHOLD_TEMPERATURE, setpoint_for(u, KB_MODE_HEAT));
        set_u8(h->main, HAP_CHAR_UUID_SWING_MODE, st->swing_v || st->swing_h);
        if (h->fan) {
            if (st->fan != KB_FAN_AUTO) {
                h->last_fan = st->fan;
            }
            set_bool(h->fan, HAP_CHAR_UUID_ON, st->fan != KB_FAN_AUTO);
            set_float(h->fan, HAP_CHAR_UUID_ROTATION_SPEED, st->fan);
        }
        if (h->outdoor && !isnan(st->outdoor_temp)) {
            set_float(h->outdoor, HAP_CHAR_UUID_CURRENT_TEMPERATURE, st->outdoor_temp);
        }
        break;
    }
}

static void sync_units(void)
{
    kb_unit_info_t *u = malloc(sizeof(*u));
    if (!u) {
        return;
    }
    for (int i = 0; i < s_n;) {
        if (!kb_core_unit_find(s_units[i]->id, u)) {
            ESP_LOGI(TAG, "Accessory %u removed", s_units[i]->aid);
            remove_at(i);
        } else {
            i++;
        }
    }
    for (int i = 0; i < kb_core_unit_count(); i++) {
        if (kb_core_unit_get(i, u) && !find_by_id(u->id)) {
            add_unit(u);
            ESP_LOGI(TAG, "%s added as accessory %u", u->name, u->aid);
        }
    }
    free(u);
}

static void hap_task(void *arg)
{
    (void)arg;
    q_item_t it;
    for (;;) {
        bool got = xQueueReceive(s_q, &it, s_n_dead ? pdMS_TO_TICKS(1000) : portMAX_DELAY) == pdTRUE;
        reap();
        if (!got) {
            continue;
        }
        if (it.type == Q_UNITS) {
            sync_units();
            continue;
        }
        hk_unit_t *h = find_by_id(it.id);
        kb_unit_info_t *u = malloc(sizeof(*u));
        if (h && u && kb_core_unit_find(it.id, u)) {
            if (u->caps_known && shape_of(u) != h->shape) {
                rebuild(h, u);
            }
            push_state(h, u);
        }
        free(u);
    }
}

static void on_core(kb_event_t ev, const char *unit_id, void *ctx)
{
    (void)ctx;
    q_item_t it = {0};
    if (ev == KB_EV_STATE && unit_id) {
        it.type = Q_STATE;
        strlcpy(it.id, unit_id, sizeof(it.id));
    } else if (ev == KB_EV_UNITS) {
        it.type = Q_UNITS;
    } else {
        return;
    }
    xQueueSend(s_q, &it, 0);
}

static void mdns_again(void *arg)
{
    (void)arg;
    kb_net_mdns_refresh();
}

// HAP accepts pair setup for 10 minutes after it starts, as its spec
// asks, then stops announcing itself. The pairing code shown again opens
// it again (hk_pairing).
static void on_hap_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (id == HAP_EVENT_PAIRING_MODE_TIMED_OUT) {
        s_pairing_shut = true;
        ESP_LOGI(TAG, "HomeKit pairing closed after 10 minutes; showing the pairing code opens it again");
    }
}

// ---- Platform ----------------------------------------------------------------------------------------

static esp_err_t hk_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    if (s_hap_init) {
        // An earlier start failed after HAP was set up; only a restart
        // gives it a clean state.
        ESP_LOGE(TAG, "HomeKit can start again only after a restart");
        return ESP_ERR_INVALID_STATE;
    }
    size_t need = HK_MEM_BASE + HK_MEM_PER_UNIT * (size_t)kb_core_unit_count();
    size_t free_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (free_now < need) {
        ESP_LOGE(TAG, "Not enough memory to start HomeKit (%u bytes free, %u needed)", (unsigned)free_now,
                 (unsigned)need);
        return ESP_ERR_NO_MEM;
    }
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (!s_q) {
        s_q = xQueueCreate(24, sizeof(q_item_t));
    }
    if (!s_lock || !s_q) {
        return ESP_ERR_NO_MEM;
    }
    load_codes();

    hap_cfg_t cfg;
    hap_get_config(&cfg);
    cfg.unique_param = UNIQUE_NONE;
    cfg.max_event_notif_chars = 16;
    cfg.task_stack_size = 6144;
    hap_set_config(&cfg);
    s_hap_init = true;
    if (hap_init(HAP_TRANSPORT_WIFI) != HAP_SUCCESS) {
        ESP_LOGE(TAG, "HomeKit failed to start");
        return ESP_FAIL;
    }

    static char serial[13];
    uint8_t mac[6];
    kb_net_base_mac(mac);
    snprintf(serial, sizeof(serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    hap_acc_cfg_t bridge = {
        .name = (char *)kb_net_display_name(),
        .manufacturer = "KazeBridge32",
        .model = "KazeBridge32",
        .serial_num = serial,
        .fw_rev = fw_rev(),
        .hw_rev = NULL,
        .pv = "1.1.0",
        .cid = HAP_CID_BRIDGE,
        .identify_routine = identify,
    };
    hap_acc_t *acc = hap_acc_create(&bridge);
    if (!acc) {
        return ESP_ERR_NO_MEM;
    }
    hap_add_accessory(acc);

    kb_unit_info_t *u = malloc(sizeof(*u));
    for (int i = 0; u && i < kb_core_unit_count(); i++) {
        if (kb_core_unit_get(i, u)) {
            add_unit(u);
        }
    }
    free(u);

    hap_set_setup_code(s_code);
    hap_set_setup_id(s_setup_id);
    if (hap_start() != HAP_SUCCESS) {
        ESP_LOGE(TAG, "HomeKit failed to start");
        return ESP_FAIL;
    }
    s_started = true;
    kb_net_mdns_refresh();
    // HAP renames the mDNS host as its services come up; take it back
    // once more after they settle.
    // One timer, kept: HomeKit starts once per boot.
    static esp_timer_handle_t timer;
    const esp_timer_create_args_t t = {.callback = mdns_again, .name = "kb_hap_mdns"};
    if (timer || esp_timer_create(&t, &timer) == ESP_OK) {
        esp_timer_start_once(timer, 3000000);
    }
    xTaskCreate(hap_task, "kb_hap", 4096, NULL, 4, NULL);
    esp_event_handler_register(HAP_EVENT, HAP_EVENT_PAIRING_MODE_TIMED_OUT, on_hap_event, NULL);
    kb_core_subscribe(on_core, NULL);
    // A unit may have answered while its accessory was being built.
    for (int i = 0; i < s_n; i++) {
        on_core(KB_EV_STATE, s_units[i]->id, NULL);
    }
    ESP_LOGI(TAG, "HomeKit bridge started with %d accessories, %d controllers paired", s_n,
             hap_get_paired_controller_count());
    return ESP_OK;
}

static esp_err_t hk_pairing(kb_pairing_t *out)
{
    if (!s_code[0]) {
        load_codes();
    }
    strlcpy(out->code, s_code, sizeof(out->code));
    char *uri = esp_hap_get_setup_payload(s_code, s_setup_id, false, HAP_CID_BRIDGE);
    if (uri) {
        strlcpy(out->setup_uri, uri, sizeof(out->setup_uri));
        free(uri);
    }
    out->factory = s_factory;
    out->controllers = s_started ? hap_get_paired_controller_count() : 0;
    out->paired = out->controllers > 0;
    if (s_started && s_pairing_shut && !out->paired) {
        s_pairing_shut = false;
        hap_pair_setup_re_enable();
        ESP_LOGI(TAG, "HomeKit pairing open again for 10 minutes");
    }
    return ESP_OK;
}

static int hk_controllers(void)
{
    return s_started ? hap_get_paired_controller_count() : 0;
}

// The HomeKit core forgets every controller and the bridge's own pairing
// identity, so no controller still takes it for paired, then restarts the
// bridge about a second later. HomeKit lists no pairings to remove one by
// one: its controllers are the people of the home, which the Home app
// manages.
static esp_err_t hk_unpair(int id, int *removed, bool *restarts)
{
    *removed = 0;
    *restarts = false;
    if (id >= 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    *removed = hap_get_paired_controller_count();
    *restarts = true;
    ESP_LOGW(TAG, "Removing %d HomeKit pairings from the settings page; the bridge restarts", *removed);
    return hap_reset_pairings() == HAP_SUCCESS ? ESP_OK : ESP_FAIL;
}

static const kb_platform_t s_platform = {
    .id = "homekit",
    .start = hk_start,
    .pairing = hk_pairing,
    .controllers = hk_controllers,
    .unpair = hk_unpair,
    .mem_base = HK_MEM_BASE,
    .mem_per_unit = HK_MEM_PER_UNIT,
};

const kb_platform_t *kb_homekit_platform(void)
{
    return &s_platform;
}

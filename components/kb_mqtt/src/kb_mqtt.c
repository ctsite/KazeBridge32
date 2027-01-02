// SPDX-License-Identifier: GPL-3.0-or-later
//
// MQTT with Tasmota's topic layout (docs/mqtt.md). The bridge has a device
// topic, <topic> (kaze_<bridge ID> unless set), and each unit is a level
// below it: <dt> is <topic>/<slug>.
//
//   cmnd/<dt>/<Command>   commands: Power, SetTemp, Mode, HAMode, FanSpeed,
//                         SwingV, SwingH, TargetHumidity, ModeName and one
//                         per feature (Econo, Comfort, ...). An empty
//                         payload asks for the state.
//   stat/<dt>/RESULT      {"<Command>": value} or {"Command": "Error", ...}
//   tele/<dt>/STATE       state JSON, after every change and every interval
//   tele/<dt>/LWT         Online / Offline: whether the unit answers
//   tele/<topic>/LWT      Online / Offline: the bridge (MQTT last will)
//
// 0.2 versions put units beside the bridge, <prefix>_<slug>; each new
// session clears those retained topics (clear_legacy).
//
// Home Assistant discovery (optional) publishes a climate, humidifier or
// fan entity per unit (fan for air purifiers, ventilators and fans), and sensors
// for indoor temperature (kinds other than climate), outdoor temperature
// and PM2.5.

#include "kb_mqtt.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_tls_errors.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kb_config_gen.h"
#include "kb_core.h"
#include "kb_net.h"
#include "kb_mqtt_rules.h"
#include "kb_settings.h"
#include "mqtt_client.h"

static const char *TAG = "mqtt";

#define MAX_TRACKED CONFIG_KB_MAX_UNITS

typedef struct {
    bool enabled;
    char host[64];
    int port;
    bool tls;
    char user[64];
    char pass[64];
    char topic[MQR_TOPIC_MAX + 1];
    char prefix[MQR_PREFIX_MAX + 1]; // what 0.2 versions used, for clear_legacy
    int tele_s;
    bool ha;
} cfg_t;

typedef enum {
    Q_UNIT,       // a unit's state or health changed
    Q_UNITS,      // units were added, removed or renamed
    Q_RECONFIG,   // settings changed
    Q_CONNECTED,
} q_type_t;

typedef struct {
    uint8_t type;
    char id[KB_ID_LEN];
} q_item_t;

typedef struct {
    char id[KB_ID_LEN];
    char dt[72];  // <topic>/<slug>: up to 32 + 1 + 32 characters
    char kind[16];
    bool online;
    bool lwt_sent;
    bool disc_sent;  // discovery config published in the current session
    uint32_t disc_caps; // disc_caps_of when it was published
    uint32_t sensors;   // sensor_bits then
    bool state_sent; // state_hash holds the last STATE published
    uint32_t state_hash;
} tracked_t;

static struct {
    cfg_t cfg;
    kb_mqtt_state_t state;
    char error[20];
    esp_mqtt_client_handle_t client;
    bool tls_slot;
    QueueHandle_t q;
    TaskHandle_t task;
    kb_mqtt_listener_t listener;
    void *listener_ctx;
    char bridge_dt[MQR_TOPIC_MAX + 1];
    tracked_t *units; // MAX_TRACKED of them, only while MQTT is on
    int n_units;
    int64_t next_tele_ms;
    int64_t disc_ms;   // when to publish discovery in a new session; 0: done
    int64_t retry_ms;  // when to try again after no TLS session was free; 0: never
} s;

// Guards s.units against the client's task, which looks up the unit of a
// command in it while the MQTT task changes it.
static portMUX_TYPE s_units_mux = portMUX_INITIALIZER_UNLOCKED;

// Uptime of the client's last try to connect, which it makes every ten
// seconds. Its own task writes it.
static volatile uint32_t s_tried_s;
#define TRIES_STOPPED_S 180

// ---- Settings ------------------------------------------------------------------

static void load_cfg(cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    cJSON *d = kb_settings_load("mqtt");
    c->enabled = kb_json_bool(d, "enabled", false);
    strlcpy(c->host, kb_json_str(d, "host", ""), sizeof(c->host));
    c->tls = kb_json_bool(d, "tls", false);
    c->port = (int)kb_json_num(d, "port", c->tls ? 8883 : 1883);
    strlcpy(c->user, kb_json_str(d, "user", ""), sizeof(c->user));
    strlcpy(c->pass, kb_json_str(d, "pass", ""), sizeof(c->pass));
    strlcpy(c->prefix, mqr_prefix(kb_json_str(d, "prefix", "")), sizeof(c->prefix));
    mqr_topic(kb_json_str(d, "topic", ""), c->prefix, kb_net_bridge_id(), c->topic, sizeof(c->topic));
    c->tele_s = (int)kb_json_num(d, "tele", 60);
    c->ha = kb_json_bool(d, "ha", true);
    cJSON_Delete(d);
    if (c->tele_s < 10) {
        c->tele_s = 10;
    }
}

void kb_mqtt_topic(char *out, size_t len)
{
    cJSON *d = kb_settings_load("mqtt"); // one read for both fields
    mqr_topic(kb_json_str(d, "topic", ""), kb_json_str(d, "prefix", ""), kb_net_bridge_id(), out, len);
    cJSON_Delete(d);
}

const char *kb_mqtt_state_name(kb_mqtt_state_t st)
{
    switch (st) {
    case KB_MQTT_CONNECTING:
        return "connecting";
    case KB_MQTT_CONNECTED:
        return "connected";
    case KB_MQTT_ERROR:
        return "error";
    default:
        return "off";
    }
}

kb_mqtt_state_t kb_mqtt_state(void)
{
    return s.state;
}

const char *kb_mqtt_error(void)
{
    return s.error[0] ? s.error : NULL;
}

void kb_mqtt_set_listener(kb_mqtt_listener_t cb, void *ctx)
{
    s.listener_ctx = ctx;
    s.listener = cb;
}

static void set_state(kb_mqtt_state_t st, const char *error)
{
    bool changed = st != s.state || strcmp(s.error, error ? error : "") != 0;
    s.state = st;
    strlcpy(s.error, error ? error : "", sizeof(s.error));
    if (changed && s.listener) {
        s.listener(s.listener_ctx);
    }
}

cJSON *kb_mqtt_config_json(void)
{
    cfg_t c;
    load_cfg(&c);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "enabled", c.enabled);
    cJSON_AddStringToObject(o, "host", c.host);
    cJSON_AddNumberToObject(o, "port", c.port);
    cJSON_AddBoolToObject(o, "tls", c.tls);
    cJSON_AddStringToObject(o, "user", c.user);
    cJSON *pw = cJSON_AddObjectToObject(o, "password");
    cJSON_AddBoolToObject(pw, "set", c.pass[0] != '\0');
    cJSON_AddStringToObject(o, "topic", c.topic);
    char def[MQR_TOPIC_MAX + 1];
    mqr_topic(NULL, c.prefix, kb_net_bridge_id(), def, sizeof(def));
    cJSON_AddStringToObject(o, "topic_default", def);
    cJSON_AddNumberToObject(o, "telemetry_s", c.tele_s);
    cJSON_AddBoolToObject(o, "ha_discovery", c.ha);
    cJSON_AddStringToObject(o, "state", kb_mqtt_state_name(s.state));
    if (s.error[0]) {
        cJSON_AddStringToObject(o, "error", s.error);
    } else {
        cJSON_AddNullToObject(o, "error");
    }
    memset(&c, 0, sizeof(c));
    return o;
}

static esp_err_t start_task(void);

esp_err_t kb_mqtt_config_put(const cJSON *b, char *err, size_t err_len)
{
    cJSON *d = kb_settings_load_obj("mqtt");
    if (!d) {
        strlcpy(err, "storage", err_len);
        return ESP_FAIL;
    }
    const cJSON *v;
    esp_err_t res = ESP_OK;
#define FAIL(code)                         \
    do {                                   \
        strlcpy(err, code, err_len);       \
        res = ESP_ERR_INVALID_ARG;         \
        goto done;                         \
    } while (0)
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "enabled"))) {
        if (!cJSON_IsBool(v)) {
            FAIL("bad_request");
        }
        kb_json_set_bool(d, "enabled", cJSON_IsTrue(v));
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "host"))) {
        if (!cJSON_IsString(v) || strlen(v->valuestring) >= 64 || strchr(v->valuestring, '/')) {
            FAIL("bad_host");
        }
        kb_json_set_str(d, "host", v->valuestring);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "port"))) {
        if (!cJSON_IsNumber(v) || v->valueint < 1 || v->valueint > 65535) {
            FAIL("bad_port");
        }
        kb_json_set_num(d, "port", v->valueint);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "tls"))) {
        if (!cJSON_IsBool(v)) {
            FAIL("bad_request");
        }
        if (cJSON_IsTrue(v) && kb_core_edition() == KB_EDITION_REDUCED) {
            // A TLS connection keeps about 25 KB, which a reduced bridge
            // doesn't have (docs/architecture.md#full-and-reduced-bridges).
            FAIL("needs_full");
        }
        kb_json_set_bool(d, "tls", cJSON_IsTrue(v));
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "user"))) {
        if (!cJSON_IsString(v) || strlen(v->valuestring) >= 64) {
            FAIL("bad_request");
        }
        kb_json_set_str(d, "user", v->valuestring);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "password"))) {
        if (cJSON_IsNull(v)) {
            kb_json_set_str(d, "pass", "");
        } else if (cJSON_IsString(v) && strlen(v->valuestring) < 64) {
            kb_json_set_str(d, "pass", v->valuestring);
        } else {
            FAIL("bad_request");
        }
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "topic"))) {
        // Null, empty or the default itself: follow the default, so a
        // backup restored on another bridge takes that bridge's ID. A
        // stored "prefix" from 0.2 is kept for going back.
        char def[MQR_TOPIC_MAX + 1];
        mqr_topic(NULL, mqr_prefix(kb_json_str(d, "prefix", "")), kb_net_bridge_id(), def, sizeof(def));
        if (cJSON_IsNull(v) || (cJSON_IsString(v) && (!v->valuestring[0] || strcmp(v->valuestring, def) == 0))) {
            kb_json_set_str(d, "topic", NULL);
        } else if (cJSON_IsString(v) && mqr_name_ok(v->valuestring, MQR_TOPIC_MAX)) {
            kb_json_set_str(d, "topic", v->valuestring);
        } else {
            FAIL("bad_topic");
        }
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "telemetry_s"))) {
        if (!cJSON_IsNumber(v) || v->valueint < 10 || v->valueint > 3600) {
            FAIL("bad_request");
        }
        kb_json_set_num(d, "tele", v->valueint);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "ha_discovery"))) {
        if (!cJSON_IsBool(v)) {
            FAIL("bad_request");
        }
        kb_json_set_bool(d, "ha", cJSON_IsTrue(v));
    }
    if (kb_json_bool(d, "enabled", false) && !kb_json_str(d, "host", "")[0]) {
        FAIL("bad_host");
    }
    bool keeps = kb_json_bool(d, "enabled", false) && kb_json_bool(d, "tls", false);
    if (keeps && !kb_core_tls_keep_fits("mqtt")) {
        // Its connection would keep a TLS slot, and the accounts keep the
        // ones there are (docs/architecture.md#flash-and-memory).
        ESP_LOGW(TAG, "MQTT over TLS not saved: the connection limit is reached");
        FAIL("connection_limit");
    }
    if (kb_settings_save("mqtt", d) != ESP_OK) {
        FAIL("storage");
    }
    kb_core_tls_keeper("mqtt", keeps);
#undef FAIL
done:
    cJSON_Delete(d);
    if (res == ESP_OK && s.q) {
        if (s.task) {
            q_item_t it = {.type = Q_RECONFIG};
            xQueueSend(s.q, &it, pdMS_TO_TICKS(100));
        } else {
            // The task starts once MQTT is first enabled, and reads the
            // new settings itself.
            cfg_t *c = malloc(sizeof(*c));
            if (c) {
                load_cfg(c);
                if (c->enabled && start_task() != ESP_OK) {
                    res = ESP_ERR_NO_MEM;
                    strlcpy(err, "no_memory", err_len);
                }
                free(c);
            }
        }
    }
    return res;
}

cJSON *kb_mqtt_info_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "state", kb_mqtt_state_name(s.state));
    if (s.cfg.enabled && s.cfg.host[0]) {
        char broker[80];
        snprintf(broker, sizeof(broker), "%s:%d", s.cfg.host, s.cfg.port);
        cJSON_AddStringToObject(o, "broker", broker);
        cJSON_AddBoolToObject(o, "tls", s.cfg.tls);
        cJSON_AddStringToObject(o, "client_id", s.bridge_dt);
    } else {
        cJSON_AddNullToObject(o, "broker");
        cJSON_AddBoolToObject(o, "tls", false);
        cJSON_AddNullToObject(o, "client_id");
    }
    return o;
}

// ---- Publishing --------------------------------------------------------------------

static void pub(const char *topic, const char *payload, bool retain)
{
    if (s.client && s.state == KB_MQTT_CONNECTED) {
        esp_mqtt_client_publish(s.client, topic, payload, 0, retain ? 1 : 0, retain);
    }
}

static void pub_json(const char *topic, cJSON *o, bool retain)
{
    char *t = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (t) {
        pub(topic, t, retain);
        free(t);
    }
}

static void unit_dt(const kb_unit_info_t *u, char *out, size_t len)
{
    snprintf(out, len, "%s/%s", s.cfg.topic, u->mqtt);
}

// Clears what a unit leaves retained under dt: its LWT and its discovery
// configs (the main entity and its sensors).
static const char *const SENSORS[] = {"_temp", "_outdoor", "_pm25",  "_humidity",     "_pm10",
                                      "_voc",  "_no2",     "_hcho",  "_power",        "_energy",
                                      "_energy_today", "_energy_month"};

static void clear_unit_topics(const char *dt, const char *component, int qos)
{
    if (!s.client || s.state != KB_MQTT_CONNECTED) {
        return;
    }
    char topic[176];
    snprintf(topic, sizeof(topic), "tele/%s/LWT", dt);
    esp_mqtt_client_publish(s.client, topic, "", 0, qos, 1);
    snprintf(topic, sizeof(topic), "homeassistant/%s/%s/config", component, dt);
    esp_mqtt_client_publish(s.client, topic, "", 0, qos, 1);
    for (size_t i = 0; i < sizeof(SENSORS) / sizeof(SENSORS[0]); i++) {
        snprintf(topic, sizeof(topic), "homeassistant/sensor/%s%s/config", dt, SENSORS[i]);
        esp_mqtt_client_publish(s.client, topic, "", 0, qos, 1);
    }
}

static const char *on_off(bool v)
{
    return v ? "ON" : "OFF";
}

static void cap_name(const char *in, char *out, size_t len)
{
    // "econo" -> "Econo"
    strlcpy(out, in, len);
    out[0] = (char)toupper((unsigned char)out[0]);
}

// Home Assistant's mode, among those the config lists: a mode the unit
// doesn't offer (Heat set from the remote on a unit marked as cooling
// only) shows as Cool there; STATE keeps the unit's own.
static const char *ha_mode(const kb_unit_info_t *u)
{
    if (!u->state.power) {
        return "off";
    }
    kb_mode_t mode = (kb_mode_t)u->state.mode;
    uint32_t modes = u->caps_known ? u->caps.modes : 0;
    if (modes && !(modes & KB_MODE_BIT(mode)) && (modes & KB_MODE_BIT(KB_MODE_COOL))) {
        return "cool";
    }
    switch (mode) {
    case KB_MODE_COOL:
        return "cool";
    case KB_MODE_HEAT:
        return "heat";
    case KB_MODE_DRY:
        return "dry";
    case KB_MODE_FAN:
        return "fan_only";
    default:
        return "auto";
    }
}

static void add_num(cJSON *o, const char *name, float v)
{
    if (!isnan(v)) {
        cJSON_AddNumberToObject(o, name, roundf(v * 10) / 10);
    }
}

// Energy in kWh, to the Wh.
static void add_kwh(cJSON *o, const char *name, double wh)
{
    if (!isnan(wh)) {
        cJSON_AddNumberToObject(o, name, round(wh) / 1000);
    }
}

static cJSON *state_json(const kb_unit_info_t *u)
{
    const kb_state_t *st = &u->state;
    const kb_caps_t *c = &u->caps;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Power", on_off(st->power));
    if (u->kind == KB_KIND_CLIMATE) {
        cJSON_AddStringToObject(o, "Mode", kb_mode_name((kb_mode_t)st->mode));
        cJSON_AddStringToObject(o, "HAMode", ha_mode(u));
        add_num(o, "SetTemp", c->no_target ? NAN : kb_state_setpoint(st));
    } else if (st->mode < c->modes && st->mode < KB_MAX_MODES) {
        cJSON_AddStringToObject(o, "ModeName", c->mode_names[st->mode]);
    }
    if (c->room_temp) {
        add_num(o, "Temp", st->room_temp);
    }
    if (c->outdoor_temp) {
        add_num(o, "OutdoorTemp", st->outdoor_temp);
    }
    if (c->humidity) {
        add_num(o, "Humidity", st->humidity);
    }
    if (c->target_humidity_max) {
        add_num(o, "TargetHumidity", st->target_humidity);
    }
    if (c->fan_control) {
        cJSON_AddStringToObject(o, "FanSpeed", kb_fan_name(st->fan));
    }
    if (c->swing_v) {
        cJSON_AddStringToObject(o, "SwingV", on_off(st->swing_v));
    }
    if (c->swing_h) {
        cJSON_AddStringToObject(o, "SwingH", on_off(st->swing_h));
    }
    for (int b = 0; b < KB_FEAT_COUNT_; b++) {
        uint32_t bit = 1u << b;
        if (c->features & bit) {
            char name[16];
            cap_name(kb_feature_name(bit), name, sizeof(name));
            cJSON_AddStringToObject(o, name, on_off(st->features & bit));
        }
    }
    if (c->pm25 && st->pm25 >= 0) {
        cJSON_AddNumberToObject(o, "PM25", st->pm25);
    }
    if (c->pm10 && st->pm10 >= 0) {
        cJSON_AddNumberToObject(o, "PM10", st->pm10);
    }
    if (c->voc) {
        add_num(o, "VOC", st->voc);
    }
    if (c->no2) {
        add_num(o, "NO2", st->no2);
    }
    if (c->hcho && !isnan(st->hcho)) {
        // mg/m³ to three places: 0.002 must not round to 0.
        cJSON_AddNumberToObject(o, "HCHO", roundf(st->hcho * 1000) / 1000);
    }
    if (u->kind == KB_KIND_DEHUMIDIFIER) {
        cJSON_AddStringToObject(o, "TankFull", on_off(st->tank_full));
    }
    if (c->power_meter) {
        add_num(o, "PowerW", st->power_w);
    }
    if (c->energy) {
        add_kwh(o, "EnergyTotal", st->energy_wh);
        add_kwh(o, "EnergyToday", st->energy_today_wh);
        add_kwh(o, "EnergyMonth", st->energy_month_wh);
    }
    cJSON_AddStringToObject(o, "Activity", kb_activity_name(kb_activity(u->kind, st)));
    return o;
}

static tracked_t *track(const kb_unit_info_t *u);

// FNV-1a, to tell a STATE from the one published before it.
static uint32_t text_hash(const char *t)
{
    uint32_t h = 2166136261u;
    for (; *t; t++) {
        h = (h ^ (uint8_t)*t) * 16777619u;
    }
    return h;
}

// A poll that changed nothing publishes nothing: STATE goes out when it
// differs from the last one, and every telemetry interval (force).
static void publish_state(const kb_unit_info_t *u, bool force)
{
    if (!u->supported || !u->state_valid || !s.client || s.state != KB_MQTT_CONNECTED) {
        return;
    }
    cJSON *o = state_json(u);
    char *text = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    if (!text) {
        return;
    }
    uint32_t h = text_hash(text);
    tracked_t *t = track(u);
    if (force || !t || !t->state_sent || t->state_hash != h) {
        char dt[72], topic[144];
        unit_dt(u, dt, sizeof(dt));
        snprintf(topic, sizeof(topic), "tele/%s/STATE", dt);
        pub(topic, text, false);
        if (t) {
            t->state_sent = true;
            t->state_hash = h;
        }
    }
    free(text);
}

static tracked_t *track(const kb_unit_info_t *u)
{
    for (int i = 0; i < s.n_units; i++) {
        if (strcmp(s.units[i].id, u->id) == 0) {
            return &s.units[i];
        }
    }
    if (!s.units || s.n_units >= MAX_TRACKED) {
        return NULL;
    }
    tracked_t n = {0};
    strlcpy(n.id, u->id, sizeof(n.id));
    unit_dt(u, n.dt, sizeof(n.dt));
    strlcpy(n.kind, kb_kind_name(u->kind), sizeof(n.kind));
    taskENTER_CRITICAL(&s_units_mux);
    tracked_t *t = &s.units[s.n_units];
    *t = n;
    s.n_units++;
    taskEXIT_CRITICAL(&s_units_mux);
    return t;
}

// Commands for every unit come through one filter, cmnd/<topic>/+/+;
// the bridge's own topic takes none.
static void subscribe(void)
{
    char topic[MQR_TOPIC_MAX + 16];
    snprintf(topic, sizeof(topic), "cmnd/%s/+/+", s.bridge_dt);
    esp_mqtt_client_subscribe(s.client, topic, 0);
}

static void publish_lwt(const kb_unit_info_t *u, bool force)
{
    tracked_t *t = track(u);
    if (!t) {
        return;
    }
    bool online = u->health.state == KB_HEALTH_ONLINE || u->health.state == KB_HEALTH_ERRORS;
    if (force || !t->lwt_sent || online != t->online) {
        char topic[144];
        snprintf(topic, sizeof(topic), "tele/%s/LWT", t->dt);
        pub(topic, online ? "Online" : "Offline", true);
        t->online = online;
        t->lwt_sent = true;
    }
}

// ---- Home Assistant discovery ----------------------------------------------------------

static cJSON *ha_device(const kb_unit_info_t *u, const char *uid)
{
    cJSON *d = cJSON_CreateObject();
    cJSON *ids = cJSON_AddArrayToObject(d, "identifiers");
    cJSON_AddItemToArray(ids, cJSON_CreateString(uid));
    cJSON_AddStringToObject(d, "name", u->name);
    cJSON_AddStringToObject(d, "manufacturer", u->brand[0] ? u->brand : u->integration);
    cJSON_AddStringToObject(d, "model", u->model[0] ? u->model : u->protocol);
    if (u->firmware[0]) {
        cJSON_AddStringToObject(d, "sw_version", u->firmware);
    }
    char via[48];
    snprintf(via, sizeof(via), "kazebridge32_%s", kb_net_bridge_id());
    cJSON_AddStringToObject(d, "via_device", via);
    return d;
}

static void ha_common(cJSON *o, const kb_unit_info_t *u, const char *dt, const char *uid, const char *suffix)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "%s%s", uid, suffix);
    cJSON_AddStringToObject(o, "unique_id", buf);
    cJSON *av = cJSON_AddArrayToObject(o, "availability");
    cJSON *a1 = cJSON_CreateObject();
    snprintf(buf, sizeof(buf), "tele/%s/LWT", dt);
    cJSON_AddStringToObject(a1, "topic", buf);
    cJSON_AddStringToObject(a1, "payload_available", "Online");
    cJSON_AddStringToObject(a1, "payload_not_available", "Offline");
    cJSON_AddItemToArray(av, a1);
    cJSON *a2 = cJSON_CreateObject();
    snprintf(buf, sizeof(buf), "tele/%s/LWT", s.bridge_dt);
    cJSON_AddStringToObject(a2, "topic", buf);
    cJSON_AddStringToObject(a2, "payload_available", "Online");
    cJSON_AddStringToObject(a2, "payload_not_available", "Offline");
    cJSON_AddItemToArray(av, a2);
    cJSON_AddStringToObject(o, "availability_mode", "all");
    cJSON_AddItemToObject(o, "device", ha_device(u, uid));
}

static void topic_into(cJSON *o, const char *key, const char *dir, const char *dt, const char *leaf)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "%s/%s/%s", dir, dt, leaf);
    cJSON_AddStringToObject(o, key, buf);
}

static void ha_sensor_class(const kb_unit_info_t *u, const char *dt, const char *uid, const char *suffix,
                            const char *name, const char *dev_class, const char *unit, const char *field, bool present,
                            const char *state_class)
{
    char topic[176];
    snprintf(topic, sizeof(topic), "homeassistant/sensor/%s%s/config", dt, suffix);
    if (!present) {
        pub(topic, "", true);
        return;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", name);
    // Indexes have neither a class nor a unit in Home Assistant.
    if (dev_class) {
        cJSON_AddStringToObject(o, "device_class", dev_class);
    }
    if (unit) {
        cJSON_AddStringToObject(o, "unit_of_measurement", unit);
    }
    cJSON_AddStringToObject(o, "state_class", state_class);
    topic_into(o, "state_topic", "tele", dt, "STATE");
    char tmpl[64];
    snprintf(tmpl, sizeof(tmpl), "{{ value_json.%s }}", field);
    cJSON_AddStringToObject(o, "value_template", tmpl);
    ha_common(o, u, dt, uid, suffix);
    pub_json(topic, o, true);
}

static void ha_sensor(const kb_unit_info_t *u, const char *dt, const char *uid, const char *suffix, const char *name,
                      const char *dev_class, const char *unit, const char *field, bool present)
{
    ha_sensor_class(u, dt, uid, suffix, name, dev_class, unit, field, present, "measurement");
}

static void ha_climate(const kb_unit_info_t *u, const char *dt, const char *uid, cJSON *o)
{
    const kb_caps_t *c = &u->caps;
    cJSON *modes = cJSON_AddArrayToObject(o, "modes");
    cJSON_AddItemToArray(modes, cJSON_CreateString("off"));
    static const char *ha[] = {"auto", "cool", "heat", "dry", "fan_only"};
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (c->modes & KB_MODE_BIT(m)) {
            cJSON_AddItemToArray(modes, cJSON_CreateString(ha[m]));
        }
    }
    topic_into(o, "mode_command_topic", "cmnd", dt, "HAMode");
    topic_into(o, "mode_state_topic", "tele", dt, "STATE");
    cJSON_AddStringToObject(o, "mode_state_template", "{{ value_json.HAMode }}");
    if (!c->no_target) {
        topic_into(o, "temperature_command_topic", "cmnd", dt, "SetTemp");
        topic_into(o, "temperature_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "temperature_state_template", "{{ value_json.SetTemp }}");
    }
    if (c->room_temp) {
        topic_into(o, "current_temperature_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "current_temperature_template", "{{ value_json.Temp }}");
    }
    if (c->humidity) {
        topic_into(o, "current_humidity_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "current_humidity_template", "{{ value_json.Humidity }}");
    }
    if (c->fan_control) {
        cJSON *fans = cJSON_AddArrayToObject(o, "fan_modes");
        if (c->fan_auto) {
            cJSON_AddItemToArray(fans, cJSON_CreateString("auto"));
        }
        if (c->fan_quiet) {
            cJSON_AddItemToArray(fans, cJSON_CreateString("quiet"));
        }
        for (int l = 1; l <= c->fan_levels && l <= KB_FAN_MAX_LEVELS; l++) {
            cJSON_AddItemToArray(fans, cJSON_CreateString(kb_fan_name((uint8_t)(KB_FAN_QUIET + l))));
        }
        topic_into(o, "fan_mode_command_topic", "cmnd", dt, "FanSpeed");
        topic_into(o, "fan_mode_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "fan_mode_state_template", "{{ value_json.FanSpeed }}");
    }
    if (c->swing_v) {
        cJSON *sw = cJSON_AddArrayToObject(o, "swing_modes");
        cJSON_AddItemToArray(sw, cJSON_CreateString("on"));
        cJSON_AddItemToArray(sw, cJSON_CreateString("off"));
        topic_into(o, "swing_mode_command_topic", "cmnd", dt, "SwingV");
        topic_into(o, "swing_mode_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "swing_mode_state_template", "{{ value_json.SwingV | lower }}");
    }
    topic_into(o, "action_topic", "tele", dt, "STATE");
    cJSON_AddStringToObject(o, "action_template", "{{ value_json.Activity }}");
    cJSON_AddNumberToObject(o, "min_temp", c->setpoint_min);
    cJSON_AddNumberToObject(o, "max_temp", c->setpoint_max);
    cJSON_AddNumberToObject(o, "temp_step", c->setpoint_step);
    cJSON_AddNumberToObject(o, "precision", 0.5);
    cJSON_AddStringToObject(o, "temperature_unit", "C");
    (void)uid;
}

static void ha_humidifier(const kb_unit_info_t *u, const char *dt, cJSON *o)
{
    const kb_caps_t *c = &u->caps;
    cJSON_AddStringToObject(o, "device_class", "dehumidifier");
    topic_into(o, "command_topic", "cmnd", dt, "Power");
    topic_into(o, "state_topic", "tele", dt, "STATE");
    cJSON_AddStringToObject(o, "state_value_template", "{{ value_json.Power }}");
    cJSON_AddStringToObject(o, "payload_on", "ON");
    cJSON_AddStringToObject(o, "payload_off", "OFF");
    topic_into(o, "target_humidity_command_topic", "cmnd", dt, "TargetHumidity");
    topic_into(o, "target_humidity_state_topic", "tele", dt, "STATE");
    cJSON_AddStringToObject(o, "target_humidity_state_template", "{{ value_json.TargetHumidity }}");
    if (c->humidity) {
        topic_into(o, "current_humidity_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "current_humidity_template", "{{ value_json.Humidity }}");
    }
    if (c->target_humidity_max) {
        cJSON_AddNumberToObject(o, "min_humidity", c->target_humidity_min);
        cJSON_AddNumberToObject(o, "max_humidity", c->target_humidity_max);
    }
    if (c->modes) {
        cJSON *m = cJSON_AddArrayToObject(o, "modes");
        for (int i = 0; i < c->modes && i < KB_MAX_MODES; i++) {
            cJSON_AddItemToArray(m, cJSON_CreateString(c->mode_names[i]));
        }
        topic_into(o, "mode_command_topic", "cmnd", dt, "ModeName");
        topic_into(o, "mode_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "mode_state_template", "{{ value_json.ModeName }}");
    }
}

static void ha_fan(const kb_unit_info_t *u, const char *dt, cJSON *o)
{
    const kb_caps_t *c = &u->caps;
    topic_into(o, "command_topic", "cmnd", dt, "Power");
    topic_into(o, "state_topic", "tele", dt, "STATE");
    cJSON_AddStringToObject(o, "state_value_template", "{{ value_json.Power }}");
    cJSON_AddStringToObject(o, "payload_on", "ON");
    cJSON_AddStringToObject(o, "payload_off", "OFF");
    if (c->modes) {
        cJSON *m = cJSON_AddArrayToObject(o, "preset_modes");
        for (int i = 0; i < c->modes && i < KB_MAX_MODES; i++) {
            cJSON_AddItemToArray(m, cJSON_CreateString(c->mode_names[i]));
        }
        topic_into(o, "preset_mode_command_topic", "cmnd", dt, "ModeName");
        topic_into(o, "preset_mode_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "preset_mode_value_template", "{{ value_json.ModeName }}");
    }
    if (c->fan_control && c->fan_levels) {
        // Home Assistant sends the level 1..levels, which FanSpeed takes as
        // it is; automatic and quiet show as no percentage.
        topic_into(o, "percentage_command_topic", "cmnd", dt, "FanSpeed");
        topic_into(o, "percentage_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "percentage_value_template",
                                "{{ value_json.FanSpeed | int(0) if value_json.FanSpeed | int(0) > 0 else 'None' }}");
        cJSON_AddNumberToObject(o, "speed_range_min", 1);
        cJSON_AddNumberToObject(o, "speed_range_max", c->fan_levels);
    }
    if (c->swing_h || c->swing_v) {
        // A fan entity has one oscillation switch: the side-to-side swing
        // when the unit has one, else the up-and-down one.
        const char *cmd = c->swing_h ? "SwingH" : "SwingV";
        char tmpl[40];
        snprintf(tmpl, sizeof(tmpl), "{{ value_json.%s }}", cmd);
        topic_into(o, "oscillation_command_topic", "cmnd", dt, cmd);
        topic_into(o, "oscillation_state_topic", "tele", dt, "STATE");
        cJSON_AddStringToObject(o, "oscillation_value_template", tmpl);
        cJSON_AddStringToObject(o, "payload_oscillation_on", "ON");
        cJSON_AddStringToObject(o, "payload_oscillation_off", "OFF");
    }
}

static const char *ha_component(kb_kind_t k)
{
    switch (k) {
    case KB_KIND_DEHUMIDIFIER:
        return "humidifier";
    case KB_KIND_AIR_PURIFIER:
    case KB_KIND_VENTILATOR:
    case KB_KIND_FAN:
        return "fan";
    default:
        return "climate";
    }
}

// What of the capabilities the climate config carries: when it changes (a
// unit marked as cooling only), Home Assistant gets the config again.
static uint32_t disc_caps_of(const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    uint32_t v[] = {c->modes,
                    (uint32_t)c->room_temp | (uint32_t)c->humidity << 1 | (uint32_t)c->fan_control << 2 |
                        (uint32_t)c->fan_auto << 3 | (uint32_t)c->fan_quiet << 4 | (uint32_t)c->swing_v << 5 |
                        (uint32_t)c->swing_h << 6 | (uint32_t)c->no_target << 7 | (uint32_t)c->fan_levels << 8,
                    (uint32_t)lroundf(c->setpoint_min * 10), (uint32_t)lroundf(c->setpoint_max * 10),
                    (uint32_t)lroundf(c->setpoint_step * 10)};
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        h = (h ^ v[i]) * 16777619u;
    }
    return h;
}

// The readings with a sensor of their own. One that appears later, such as
// the power of a unit that was off when it was added, needs the discovery
// again; one that goes missing doesn't, or it would come and go.
static uint32_t sensor_bits(const kb_unit_info_t *u)
{
    const kb_caps_t *c = &u->caps;
    return (uint32_t)c->outdoor_temp | (uint32_t)c->room_temp << 1 | (uint32_t)c->humidity << 2 |
           (uint32_t)c->pm25 << 3 | (uint32_t)c->pm10 << 4 | (uint32_t)c->voc << 5 | (uint32_t)c->no2 << 6 |
           (uint32_t)c->hcho << 7 | (uint32_t)c->power_meter << 8 | (uint32_t)c->energy << 9;
}

static void publish_discovery(const kb_unit_info_t *u, bool remove)
{
    char dt[72], uid[64], topic[176];
    unit_dt(u, dt, sizeof(dt));
    snprintf(uid, sizeof(uid), "kazebridge32_%s_%s", kb_net_bridge_id(), u->mqtt);
    snprintf(topic, sizeof(topic), "homeassistant/%s/%s/config", ha_component(u->kind), dt);
    bool present = !remove && s.cfg.ha && u->supported;
    if (present && !u->state_valid) {
        return; // capabilities come with the first answer
    }
    tracked_t *t = track(u);
    if (t) {
        t->disc_sent = true;
        t->disc_caps = disc_caps_of(u);
        t->sensors = sensor_bits(u);
    }
    if (!present) {
        pub(topic, "", true);
        for (size_t i = 0; i < sizeof(SENSORS) / sizeof(SENSORS[0]); i++) {
            ha_sensor(u, dt, uid, SENSORS[i], NULL, NULL, NULL, NULL, false);
        }
        return;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNullToObject(o, "name");
    ha_common(o, u, dt, uid, "");
    switch (u->kind) {
    case KB_KIND_DEHUMIDIFIER:
        ha_humidifier(u, dt, o);
        break;
    case KB_KIND_AIR_PURIFIER:
    case KB_KIND_VENTILATOR:
    case KB_KIND_FAN:
        ha_fan(u, dt, o);
        break;
    default:
        ha_climate(u, dt, uid, o);
        break;
    }
    pub_json(topic, o, true);
    // A climate entity shows the room temperature itself. Sensors take the
    // device's own name for them when it gives one; the names below are
    // for devices that don't, and keep indoor apart from outdoor.
    const kb_caps_t *c = &u->caps;
    ha_sensor(u, dt, uid, "_temp", c->name_room[0] ? c->name_room : "Indoor temperature", "temperature", "°C", "Temp",
              u->kind != KB_KIND_CLIMATE && c->room_temp);
    ha_sensor(u, dt, uid, "_outdoor", c->name_outdoor[0] ? c->name_outdoor : "Outdoor temperature", "temperature",
              "°C", "OutdoorTemp", c->outdoor_temp);
    ha_sensor(u, dt, uid, "_pm25", c->name_pm25[0] ? c->name_pm25 : "PM2.5", "pm25", "µg/m³", "PM25", c->pm25);
    // Climate and humidifier entities show the humidity themselves.
    bool fanlike = u->kind == KB_KIND_AIR_PURIFIER || u->kind == KB_KIND_VENTILATOR || u->kind == KB_KIND_FAN;
    ha_sensor(u, dt, uid, "_humidity", "Humidity", "humidity", "%", "Humidity", fanlike && c->humidity);
    ha_sensor(u, dt, uid, "_pm10", "PM10", "pm10", "µg/m³", "PM10", c->pm10);
    ha_sensor(u, dt, uid, "_voc", "VOC index", NULL, NULL, "VOC", c->voc);
    ha_sensor(u, dt, uid, "_no2", "NO2 index", NULL, NULL, "NO2", c->no2);
    ha_sensor(u, dt, uid, "_hcho", "Formaldehyde", NULL, "mg/m³", "HCHO", c->hcho);
    ha_sensor(u, dt, uid, "_power", "Power", "power", "W", "PowerW", c->power_meter);
    // The total feeds Home Assistant's energy dashboard; a day and a month
    // start again from zero, which total_increasing reads as a new cycle.
    ha_sensor_class(u, dt, uid, "_energy", "Energy", "energy", "kWh", "EnergyTotal", c->energy, "total_increasing");
    ha_sensor_class(u, dt, uid, "_energy_today", "Energy today", "energy", "kWh", "EnergyToday", c->energy,
                    "total_increasing");
    ha_sensor_class(u, dt, uid, "_energy_month", "Energy this month", "energy", "kWh", "EnergyMonth", c->energy,
                    "total_increasing");
}

// ---- Commands -----------------------------------------------------------------------

static void result(const char *dt, const char *cmd, const char *value, const char *error)
{
    char topic[144];
    snprintf(topic, sizeof(topic), "stat/%.72s/RESULT", dt);
    cJSON *o = cJSON_CreateObject();
    if (error) {
        cJSON_AddStringToObject(o, "Command", "Error");
        cJSON_AddStringToObject(o, "Error", error);
        cJSON_AddStringToObject(o, "Input", cmd);
    } else {
        cJSON_AddStringToObject(o, cmd, value);
    }
    pub_json(topic, o, false);
}

static int parse_on_off(const char *v, bool current)
{
    if (!strcasecmp(v, "ON") || !strcmp(v, "1") || !strcasecmp(v, "true")) {
        return 1;
    }
    if (!strcasecmp(v, "OFF") || !strcmp(v, "0") || !strcasecmp(v, "false")) {
        return 0;
    }
    if (!strcasecmp(v, "TOGGLE") || !strcmp(v, "2")) {
        return current ? 0 : 1;
    }
    return -1;
}

// Runs in the client's task, while the MQTT task may change the list.
static void handle_command(const char *dt, const char *cmd, const char *val)
{
    char id[KB_ID_LEN] = "";
    taskENTER_CRITICAL(&s_units_mux);
    for (int i = 0; i < s.n_units; i++) {
        if (strcmp(s.units[i].dt, dt) == 0) {
            strlcpy(id, s.units[i].id, sizeof(id));
        }
    }
    taskEXIT_CRITICAL(&s_units_mux);
    if (!id[0]) {
        return;
    }
    kb_unit_info_t *u = malloc(sizeof(*u));
    if (!u || !kb_core_unit_find(id, u)) {
        free(u);
        return;
    }
    if (!val[0]) {
        // Asked for: the client's task, so no state_hash bookkeeping.
        if (u->supported && u->state_valid) {
            char topic[144];
            snprintf(topic, sizeof(topic), "tele/%s/STATE", dt);
            pub_json(topic, state_json(u), false);
        }
        free(u);
        return;
    }
    kb_change_t c;
    kb_change_init(&c);
    const char *bad = NULL;
    const kb_caps_t *caps = &u->caps;
    if (!strcasecmp(cmd, "Power")) {
        int v = parse_on_off(val, u->state.power);
        if (v < 0) {
            bad = "bad_value";
        } else {
            c.mask = KB_CHG_POWER;
            c.power = v;
        }
    } else if (!strcasecmp(cmd, "SetTemp")) {
        char *end;
        float f = strtof(val, &end);
        if (end == val || u->kind != KB_KIND_CLIMATE || caps->no_target) {
            bad = "bad_value";
        } else {
            c.mask = KB_CHG_SETPOINT;
            c.setpoint = kb_caps_clamp_setpoint(caps, f);
            c.setpoint_mode = -1;
        }
    } else if (!strcasecmp(cmd, "Mode") || !strcasecmp(cmd, "HAMode")) {
        char low[16];
        strlcpy(low, val, sizeof(low));
        for (char *p = low; *p; p++) {
            *p = (char)tolower((unsigned char)*p);
        }
        if (!strcmp(low, "off")) {
            c.mask = KB_CHG_POWER;
            c.power = false;
        } else {
            int m = kb_mode_from_name(!strcmp(low, "fan_only") ? "fan" : low);
            if (m < 0 || u->kind != KB_KIND_CLIMATE || !(caps->modes & KB_MODE_BIT(m))) {
                bad = "bad_value";
            } else {
                c.mask = KB_CHG_MODE | (!strcasecmp(cmd, "HAMode") ? KB_CHG_POWER : 0);
                c.mode = (uint8_t)m;
                c.power = true;
            }
        }
    } else if (!strcasecmp(cmd, "ModeName")) {
        int found = -1;
        for (int i = 0; i < caps->modes && i < KB_MAX_MODES; i++) {
            if (!strcmp(caps->mode_names[i], val)) {
                found = i;
            }
        }
        if (found < 0 || u->kind == KB_KIND_CLIMATE) {
            bad = "bad_value";
        } else {
            c.mask = KB_CHG_MODE;
            c.mode = (uint8_t)found;
        }
    } else if (!strcasecmp(cmd, "FanSpeed")) {
        char low[8];
        strlcpy(low, val, sizeof(low));
        for (char *p = low; *p; p++) {
            *p = (char)tolower((unsigned char)*p);
        }
        int f = kb_fan_from_name(low);
        if (f < 0 || !caps->fan_control) {
            bad = "bad_value";
        } else {
            c.mask = KB_CHG_FAN;
            c.fan = (uint8_t)f;
        }
    } else if (!strcasecmp(cmd, "SwingV") || !strcasecmp(cmd, "SwingH")) {
        bool vert = !strcasecmp(cmd, "SwingV");
        int v = parse_on_off(val, vert ? u->state.swing_v : u->state.swing_h);
        if (v < 0 || !(vert ? caps->swing_v : caps->swing_h)) {
            bad = "bad_value";
        } else if (vert) {
            c.mask = KB_CHG_SWING_V;
            c.swing_v = v;
        } else {
            c.mask = KB_CHG_SWING_H;
            c.swing_h = v;
        }
    } else if (!strcasecmp(cmd, "TargetHumidity")) {
        char *end;
        float f = strtof(val, &end);
        if (end == val || !caps->target_humidity_max) {
            bad = "bad_value";
        } else {
            if (f < caps->target_humidity_min) {
                f = caps->target_humidity_min;
            }
            if (f > caps->target_humidity_max) {
                f = caps->target_humidity_max;
            }
            c.mask = KB_CHG_TARGET_HUMIDITY;
            c.target_humidity = f;
        }
    } else {
        char low[16];
        strlcpy(low, cmd, sizeof(low));
        for (char *p = low; *p; p++) {
            *p = (char)tolower((unsigned char)*p);
        }
        uint32_t bit = kb_feature_from_name(low);
        if (!bit || !(caps->features & bit)) {
            bad = "unknown_command";
        } else {
            int v = parse_on_off(val, (u->state.features & bit) != 0);
            if (v < 0) {
                bad = "bad_value";
            } else {
                c.mask = KB_CHG_FEATURES;
                c.feature_mask = bit;
                c.feature_values = v ? bit : 0;
            }
        }
    }
    if (!bad) {
        esp_err_t err = kb_core_command(u->id, &c, NULL, NULL);
        if (err == ESP_ERR_INVALID_STATE) {
            bad = "offline";
        } else if (err != ESP_OK) {
            bad = "unsupported";
        }
    }
    if (bad) {
        ESP_LOGW(TAG, "%s: %s %s refused (%s)", u->name, cmd, val, bad);
    }
    result(dt, cmd, val, bad);
    free(u);
}

// ---- Connection ------------------------------------------------------------------------

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED: {
        ESP_LOGI(TAG, "Connected to %s:%d", s.cfg.host, s.cfg.port);
        set_state(KB_MQTT_CONNECTED, NULL);
        char topic[MQR_TOPIC_MAX + 16];
        snprintf(topic, sizeof(topic), "tele/%s/LWT", s.bridge_dt);
        esp_mqtt_client_publish(s.client, topic, "Online", 0, 1, 1);
        q_item_t it = {.type = Q_CONNECTED};
        xQueueSend(s.q, &it, 0);
        break;
    }
    case MQTT_EVENT_DISCONNECTED:
        if (s.state == KB_MQTT_CONNECTED) {
            ESP_LOGW(TAG, "Disconnected");
        }
        if (s.state != KB_MQTT_ERROR) {
            set_state(KB_MQTT_CONNECTING, NULL);
        }
        break;
    case MQTT_EVENT_ERROR: {
        const char *code = "unreachable";
        if (ev->error_handle) {
            if (ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
                code = ev->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_BAD_USERNAME ||
                               ev->error_handle->connect_return_code == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED
                           ? "auth"
                           : "refused";
            } else if (ev->error_handle->esp_tls_last_esp_err == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
                code = "dns";
            } else if (ev->error_handle->esp_tls_stack_err || ev->error_handle->esp_tls_cert_verify_flags) {
                code = "tls";
            }
        }
        if (strcmp(s.error, code) != 0) {
            ESP_LOGW(TAG, "Connection to %s:%d failed: %s", s.cfg.host, s.cfg.port, code);
        }
        set_state(KB_MQTT_ERROR, code);
        break;
    }
    case MQTT_EVENT_BEFORE_CONNECT:
        s_tried_s = (uint32_t)(esp_timer_get_time() / 1000000);
        break;
    case MQTT_EVENT_DATA: {
        // cmnd/<topic>/<slug>/<Command>. One the broker kept comes again
        // with every connection, long after it was meant.
        if (ev->retain) {
            break;
        }
        if (ev->topic_len < 6 || ev->topic_len > 120 || ev->data_len > 64 || ev->current_data_offset) {
            break;
        }
        char topic[128], val[72], slug[sizeof(((kb_unit_info_t *)0)->mqtt)], dt[72];
        const char *cmd;
        memcpy(topic, ev->topic, ev->topic_len);
        topic[ev->topic_len] = '\0';
        memcpy(val, ev->data, ev->data_len);
        val[ev->data_len] = '\0';
        if (!mqr_split_cmnd(topic, s.bridge_dt, slug, sizeof(slug), &cmd)) {
            break;
        }
        snprintf(dt, sizeof(dt), "%s/%s", s.bridge_dt, slug);
        handle_command(dt, cmd, val);
        break;
    }
    default:
        break;
    }
}

static void stop_client(void)
{
    if (s.client) {
        char topic[MQR_TOPIC_MAX + 16];
        snprintf(topic, sizeof(topic), "tele/%s/LWT", s.bridge_dt);
        if (s.state == KB_MQTT_CONNECTED) {
            if (s.bridge_dt[0]) {
                esp_mqtt_client_publish(s.client, topic, "Offline", 0, 1, 1);
            }
            // Wait, up to 3 s, for the broker to acknowledge what was sent.
            // Closing with its replies unread resets the connection: what
            // is still unsent is lost and the broker fires the last will.
            for (int i = 0; i < 60 && esp_mqtt_client_get_outbox_size(s.client) > 0; i++) {
                vTaskDelay(pdMS_TO_TICKS(50));
            }
        }
        esp_mqtt_client_stop(s.client);
        esp_mqtt_client_destroy(s.client);
        s.client = NULL;
    }
    if (s.tls_slot) {
        kb_core_tls_release();
        s.tls_slot = false;
    }
    taskENTER_CRITICAL(&s_units_mux);
    s.n_units = 0;
    taskEXIT_CRITICAL(&s_units_mux);
    s.retry_ms = 0;
    s.disc_ms = 0;
    set_state(KB_MQTT_OFF, NULL);
}

// The client or its task didn't fit in memory: give back what it held and
// try again later.
static void start_failed(void)
{
    if (s.client) {
        esp_mqtt_client_destroy(s.client);
        s.client = NULL;
    }
    if (s.tls_slot) {
        // No client holds it, and nothing would give it back.
        kb_core_tls_release();
        s.tls_slot = false;
    }
    if (strcmp(s.error, "no_memory") != 0) {
        ESP_LOGW(TAG, "Not enough memory for the MQTT client; it tries again in 30 s");
    }
    set_state(KB_MQTT_ERROR, "no_memory");
    s.retry_ms = esp_timer_get_time() / 1000 + 30000;
}

static void start_client(void)
{
    load_cfg(&s.cfg);
    strlcpy(s.bridge_dt, s.cfg.topic, sizeof(s.bridge_dt));
    if (!s.cfg.enabled || !s.cfg.host[0]) {
        free(s.units); // no client uses it, and none is started
        s.units = NULL;
        return;
    }
    if (!s.units) {
        s.units = calloc(MAX_TRACKED, sizeof(*s.units));
        if (!s.units) {
            start_failed();
            return;
        }
    }
    if (s.cfg.tls && kb_core_edition() == KB_EDITION_REDUCED) {
        // Kept from a full bridge or a backup: say why it stays off.
        if (strcmp(s.error, "needs_full") != 0) {
            ESP_LOGW(TAG, "MQTT over TLS needs a full bridge; MQTT stays off");
        }
        set_state(KB_MQTT_ERROR, "needs_full");
        return;
    }
    if (s.cfg.tls) {
        s.tls_slot = kb_core_tls_acquire(10000);
        if (!s.tls_slot) {
            // Other TLS users (cloud integrations, an update) hold every
            // session; try again shortly rather than give up.
            if (strcmp(s.error, "tls") != 0) {
                ESP_LOGW(TAG, "No TLS session free; MQTT tries again in 30 s");
            }
            set_state(KB_MQTT_ERROR, "tls");
            s.retry_ms = esp_timer_get_time() / 1000 + 30000;
            return;
        }
    }
    char lwt[MQR_TOPIC_MAX + 16];
    snprintf(lwt, sizeof(lwt), "tele/%s/LWT", s.bridge_dt);
    esp_mqtt_client_config_t cfg = {
        .broker.address.hostname = s.cfg.host,
        .broker.address.port = (uint32_t)s.cfg.port,
        .broker.address.transport = s.cfg.tls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP,
        .credentials.client_id = s.bridge_dt,
        .credentials.username = s.cfg.user[0] ? s.cfg.user : NULL,
        .credentials.authentication.password = s.cfg.pass[0] ? s.cfg.pass : NULL,
        .session.last_will.topic = lwt,
        .session.last_will.msg = "Offline",
        .session.last_will.qos = 1,
        .session.last_will.retain = true,
        .session.keepalive = 60,
        .network.reconnect_timeout_ms = 10000,
        .buffer.size = 2048,
        .buffer.out_size = 2048,
        .task.stack_size = 6144,
    };
    if (s.cfg.tls) {
        // A broker with a self-signed certificate is checked against the CA
        // from the build options; any other against the public CAs.
        if (KB_CFG_MQTT_CA_PEM) {
            cfg.broker.verification.certificate = KB_CFG_MQTT_CA_PEM;
        } else {
            cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
        }
    }
    s.client = esp_mqtt_client_init(&cfg);
    if (!s.client) {
        start_failed();
        return;
    }
    // A line or two for every try, every ten seconds while the broker is
    // away, would push the rest out of the log; on_event says it once.
    esp_log_level_set("mqtt_client", ESP_LOG_NONE);
    esp_log_level_set("transport_base", ESP_LOG_NONE);
    s_tried_s = (uint32_t)(esp_timer_get_time() / 1000000);
    esp_mqtt_client_register_event(s.client, MQTT_EVENT_ANY, on_event, NULL);
    set_state(KB_MQTT_CONNECTING, NULL);
    ESP_LOGI(TAG, "Connecting to %s:%d%s", s.cfg.host, s.cfg.port, s.cfg.tls ? " (TLS)" : "");
    if (esp_mqtt_client_start(s.client) != ESP_OK) {
        start_failed();
    }
}

// ---- The task ---------------------------------------------------------------------------

// lwt: publish every unit's LWT again, as a new session does; otherwise
// only those that changed or were never sent.
static void sync_all(bool discovery, bool lwt)
{
    kb_unit_info_t *u = malloc(sizeof(*u));
    if (!u) {
        return;
    }
    // Units that went away: clear their retained topics.
    for (int i = 0; i < s.n_units;) {
        if (!kb_core_unit_find(s.units[i].id, u)) {
            clear_unit_topics(s.units[i].dt, ha_component(kb_kind_from_name(s.units[i].kind)), 1);
            taskENTER_CRITICAL(&s_units_mux);
            s.units[i] = s.units[--s.n_units];
            taskEXIT_CRITICAL(&s_units_mux);
        } else {
            i++;
        }
    }
    for (int i = 0; i < kb_core_unit_count(); i++) {
        if (!kb_core_unit_get(i, u)) {
            continue;
        }
        publish_lwt(u, lwt);
        if (discovery) {
            publish_discovery(u, false);
        }
        publish_state(u, true);
    }
    free(u);
}

// 0.2 versions published each unit beside the bridge, <prefix>_<slug>.
// Their retained LWT and discovery configs would leave Home Assistant
// with a second entity under the same unique ID, which it refuses, so
// every session clears them (QoS 0: nothing waits in the outbox), and
// discovery waits two seconds so they are gone first. The same goes for
// a bridge downgraded to 0.2 and upgraded again.
static void clear_legacy(void)
{
    kb_unit_info_t *u = malloc(sizeof(*u));
    if (!u) {
        return;
    }
    char dt[72];
    for (int i = 0; i < kb_core_unit_count(); i++) {
        if (kb_core_unit_get(i, u)) {
            snprintf(dt, sizeof(dt), "%s_%s", s.cfg.prefix, u->mqtt);
            // Never the bridge's own LWT, should a topic set by hand equal it.
            if (strcmp(dt, s.bridge_dt) != 0) {
                clear_unit_topics(dt, ha_component(u->kind), 0);
            }
        }
    }
    free(u);
}

// The retained topics under the old name, when the device topic changes
// while connected: the units' and the bridge's LWT and the discovery
// configs. Changed while disconnected, they stay on the broker.
static void clear_renamed(void)
{
    for (int i = 0; i < s.n_units; i++) {
        clear_unit_topics(s.units[i].dt, ha_component(kb_kind_from_name(s.units[i].kind)), 1);
    }
    char topic[MQR_TOPIC_MAX + 16];
    snprintf(topic, sizeof(topic), "tele/%s/LWT", s.bridge_dt);
    esp_mqtt_client_publish(s.client, topic, "", 0, 1, 1);
    s.bridge_dt[0] = '\0'; // no "Offline" under the old name
}

static void publish_discovery_all(void)
{
    kb_unit_info_t *u = malloc(sizeof(*u));
    if (!u) {
        return;
    }
    for (int i = 0; i < kb_core_unit_count(); i++) {
        if (kb_core_unit_get(i, u)) {
            publish_discovery(u, false);
        }
    }
    free(u);
}

static void publish_bridge_tele(void)
{
    char topic[MQR_TOPIC_MAX + 16];
    snprintf(topic, sizeof(topic), "tele/%s/STATE", s.bridge_dt);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "UptimeSec", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(o, "Heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(o, "RSSI", kb_net_rssi());
    cJSON_AddNumberToObject(o, "Units", kb_core_unit_count());
    pub_json(topic, o, false);
}

static void mqtt_task(void *arg)
{
    (void)arg;
    start_client();
    bool discovered = false;
    while (true) {
        q_item_t it;
        int64_t now = esp_timer_get_time() / 1000;
        // Disconnected or off, only the queue and the timers below wake it.
        int64_t wait = s.state != KB_MQTT_CONNECTED ? 60000 : s.next_tele_ms > now ? s.next_tele_ms - now : 0;
        if (s.retry_ms && s.retry_ms - now < wait) {
            wait = s.retry_ms > now ? s.retry_ms - now : 0;
        }
        if (s.disc_ms && s.disc_ms - now < wait) {
            wait = s.disc_ms > now ? s.disc_ms - now : 0;
        }
        if (xQueueReceive(s.q, &it, pdMS_TO_TICKS(wait > 60000 ? 60000 : wait)) == pdTRUE) {
            switch (it.type) {
            case Q_RECONFIG: {
                char next[MQR_TOPIC_MAX + 1];
                kb_mqtt_topic(next, sizeof(next));
                if (s.state == KB_MQTT_CONNECTED && strcmp(next, s.bridge_dt) != 0) {
                    clear_renamed();
                }
                stop_client();
                discovered = false;
                start_client();
                break;
            }
            case Q_CONNECTED:
                // A new session starts without subscriptions, and publishes
                // discovery again once the old layout is cleared.
                for (int i = 0; i < s.n_units; i++) {
                    s.units[i].disc_sent = false;
                }
                subscribe();
                clear_legacy();
                sync_all(false, true);
                discovered = false;
                s.disc_ms = esp_timer_get_time() / 1000 + 2000;
                s.next_tele_ms = esp_timer_get_time() / 1000 + (int64_t)s.cfg.tele_s * 1000;
                break;
            case Q_UNITS:
                if (s.state == KB_MQTT_CONNECTED) {
                    sync_all(discovered, false);
                }
                break;
            case Q_UNIT:
                if (s.state == KB_MQTT_CONNECTED) {
                    kb_unit_info_t *u = malloc(sizeof(*u));
                    if (u && kb_core_unit_find(it.id, u)) {
                        tracked_t *t = track(u);
                        publish_lwt(u, false);
                        // A unit that first answers after the session
                        // started gets its config now, and one whose
                        // capabilities changed gets it again.
                        if (discovered && t && (!t->disc_sent || t->disc_caps != disc_caps_of(u) ||
                                                (sensor_bits(u) & ~t->sensors))) {
                            publish_discovery(u, false);
                        }
                        publish_state(u, false);
                    }
                    free(u);
                }
                break;
            }
        }
        now = esp_timer_get_time() / 1000;
        if (s.disc_ms && now >= s.disc_ms) {
            s.disc_ms = 0;
            if (s.state == KB_MQTT_CONNECTED) {
                publish_discovery_all();
                discovered = true;
            }
        }
        if (s.retry_ms && now >= s.retry_ms) {
            s.retry_ms = 0;
            start_client();
        }
        if (s.client && s.state != KB_MQTT_CONNECTED && (uint32_t)(now / 1000) - s_tried_s > TRIES_STOPPED_S) {
            // The client ends its task without a word when it finds no
            // memory for a new connection: start another.
            ESP_LOGW(TAG, "The MQTT client stopped trying; it is started again");
            stop_client();
            discovered = false;
            start_client();
        }
        if (s.state == KB_MQTT_CONNECTED && now >= s.next_tele_ms) {
            s.next_tele_ms = now + (int64_t)s.cfg.tele_s * 1000;
            publish_bridge_tele();
            sync_all(false, false);
        }
    }
}

static void on_core(kb_event_t ev, const char *unit_id, void *ctx)
{
    (void)ctx;
    if (!s.q || s.state != KB_MQTT_CONNECTED) {
        return;
    }
    q_item_t it = {0};
    if (ev == KB_EV_STATE || ev == KB_EV_HEALTH) {
        it.type = Q_UNIT;
        strlcpy(it.id, unit_id ? unit_id : "", sizeof(it.id));
    } else if (ev == KB_EV_UNITS) {
        it.type = Q_UNITS;
    } else {
        return;
    }
    xQueueSend(s.q, &it, 0);
}

static esp_err_t start_task(void)
{
    if (s.task) {
        return ESP_OK;
    }
    if (xTaskCreate(mqtt_task, "kb_mqtt", 4608, NULL, 3, &s.task) != pdPASS) {
        s.task = NULL;
        ESP_LOGE(TAG, "No memory for the MQTT task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t kb_mqtt_start(void)
{
    if (s.q) {
        return ESP_OK;
    }
    s.q = xQueueCreate(16, sizeof(q_item_t));
    if (!s.q) {
        return ESP_ERR_NO_MEM;
    }
    kb_core_subscribe(on_core, NULL);
    // A bridge that doesn't use MQTT has no task for it.
    cfg_t *c = malloc(sizeof(*c));
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    load_cfg(c);
    bool enabled = c->enabled;
    // Counted against the connection limit from the start; nothing stored
    // is refused at boot, even past the limit.
    kb_core_tls_keeper("mqtt", c->enabled && c->tls);
    free(c);
    return enabled ? start_task() : ESP_OK;
}

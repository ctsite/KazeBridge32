// SPDX-License-Identifier: GPL-3.0-or-later
//
// Dyson protocol pieces without ESP-IDF (dyson_proto.h).

#include "dyson_proto.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- Products --------------------------------------------------------------

// Topic roots and what each type does (docs/dyson-protocols.md#products).
// A root with a variant letter comes before its bare type.
static const dy_product_t PRODUCTS[] = {
    {"475", "TP02", DY_LINK},
    {"469", "DP01", DY_LINK},
    {"455", "HP02", DY_LINK | DY_HEAT},
    {"438E", "TP07", 0},
    {"438K", "TP09", 0},
    {"438M", "TP11", 0},
    {"438", "TP04", 0},
    {"520", "DP04", 0},
    {"527E", "HP07", DY_HEAT},
    {"527K", "HP09", DY_HEAT},
    {"527M", "HP1", DY_HEAT},
    {"527", "HP04", DY_HEAT},
    {"358E", "PH03", DY_HUMID},
    {"358K", "PH04", DY_HUMID},
    {"358M", "PH05", DY_HUMID},
    {"358", "PH01", DY_HUMID},
    {"664", "BP", 0},
    {"635", "HF1", DY_HEAT | DY_FAN_ONLY},
    {"897", "HJ10", DY_AUTO_FNSP},
};

const dy_product_t *dy_product(const char *root)
{
    if (!root || !root[0]) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(PRODUCTS) / sizeof(PRODUCTS[0]); i++) {
        if (strcmp(PRODUCTS[i].root, root) == 0) {
            return &PRODUCTS[i];
        }
    }
    // A variant this table doesn't list behaves as its type.
    for (size_t i = 0; i < sizeof(PRODUCTS) / sizeof(PRODUCTS[0]); i++) {
        if (strlen(PRODUCTS[i].root) == 3 && strncmp(PRODUCTS[i].root, root, 3) == 0) {
            return &PRODUCTS[i];
        }
    }
    return NULL;
}

kb_kind_t dy_kind(const dy_product_t *p)
{
    // Hot+Cool heaters are air conditioners in the home apps (user's
    // request); every other type here purifies the air it moves.
    return p && (p->flags & DY_HEAT) ? KB_KIND_CLIMATE : KB_KIND_AIR_PURIFIER;
}

const char *dy_product_name(const dy_product_t *p)
{
    if (!p) {
        return "";
    }
    if (p->flags & DY_HEAT) {
        // The HF1 only heats and moves air: it has no filter to purify it.
        return p->flags & DY_FAN_ONLY ? "Hot+Cool" : "Purifier Hot+Cool";
    }
    return p->flags & DY_HUMID ? "Purifier Humidify+Cool" : "Purifier Cool";
}

bool dy_listed(const char *category, const char *root)
{
    // Robots, lamps, hair care, floor care and wearables stay out of the
    // list (user's decision, 2026-12-21).
    return dy_product(root) != NULL || (category && strcmp(category, "ec") == 0);
}

static bool serial_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
}

bool dy_instance_parse(const char *instance, char *type, size_t type_len, char *serial, size_t serial_len)
{
    const char *u = instance ? strchr(instance, '_') : NULL;
    if (!u) {
        return false;
    }
    size_t tn = (size_t)(u - instance), sn = strlen(u + 1);
    if (tn < 3 || tn >= type_len || sn < 8 || sn >= serial_len) {
        return false;
    }
    for (size_t i = 0; i < sn; i++) {
        if (!serial_char(u[1 + i])) {
            return false;
        }
    }
    memcpy(type, instance, tn);
    type[tn] = '\0';
    memcpy(serial, u + 1, sn + 1);
    return true;
}

// ---- MQTT 3.1 -----------------------------------------------------------------

static size_t put_len(uint8_t *p, size_t n)
{
    size_t i = 0;
    do {
        uint8_t b = n % 128;
        n /= 128;
        p[i++] = (uint8_t)(b | (n ? 0x80 : 0));
    } while (n && i < 4);
    return i;
}

static size_t len_bytes(size_t n)
{
    return n < 128 ? 1 : n < 16384 ? 2 : n < 2097152 ? 3 : 4;
}

static uint8_t *put_str(uint8_t *p, const char *s, size_t n)
{
    p[0] = (uint8_t)(n >> 8);
    p[1] = (uint8_t)n;
    memcpy(p + 2, s, n);
    return p + 2 + n;
}

size_t dy_mq_connect(uint8_t *buf, size_t cap, const char *client_id, const char *user, const char *pass,
                     uint16_t keepalive_s)
{
    size_t ci = strlen(client_id), un = strlen(user), pn = strlen(pass);
    size_t rem = 2 + 6 + 1 + 1 + 2 + 2 + ci + 2 + un + 2 + pn;
    size_t total = 1 + len_bytes(rem) + rem;
    if (total > cap) {
        return 0;
    }
    uint8_t *p = buf;
    *p++ = 0x10;
    p += put_len(p, rem);
    p = put_str(p, "MQIsdp", 6);
    *p++ = 3;    // MQTT 3.1
    *p++ = 0xC2; // user name, password, clean session
    *p++ = (uint8_t)(keepalive_s >> 8);
    *p++ = (uint8_t)keepalive_s;
    p = put_str(p, client_id, ci);
    p = put_str(p, user, un);
    p = put_str(p, pass, pn);
    return (size_t)(p - buf);
}

size_t dy_mq_subscribe(uint8_t *buf, size_t cap, uint16_t packet_id, const char *topic)
{
    size_t tn = strlen(topic), rem = 2 + 2 + tn + 1;
    size_t total = 1 + len_bytes(rem) + rem;
    if (total > cap) {
        return 0;
    }
    uint8_t *p = buf;
    *p++ = 0x82;
    p += put_len(p, rem);
    *p++ = (uint8_t)(packet_id >> 8);
    *p++ = (uint8_t)packet_id;
    p = put_str(p, topic, tn);
    *p++ = 0; // QoS 0
    return (size_t)(p - buf);
}

size_t dy_mq_publish(uint8_t *buf, size_t cap, const char *topic, const char *payload, size_t payload_len)
{
    size_t tn = strlen(topic), rem = 2 + tn + payload_len;
    size_t total = 1 + len_bytes(rem) + rem;
    if (total > cap) {
        return 0;
    }
    uint8_t *p = buf;
    *p++ = 0x30; // QoS 0
    p += put_len(p, rem);
    p = put_str(p, topic, tn);
    memcpy(p, payload, payload_len);
    return (size_t)(p + payload_len - buf);
}

size_t dy_mq_pingreq(uint8_t *buf, size_t cap)
{
    if (cap < 2) {
        return 0;
    }
    buf[0] = 0xC0;
    buf[1] = 0;
    return 2;
}

size_t dy_mq_disconnect(uint8_t *buf, size_t cap)
{
    if (cap < 2) {
        return 0;
    }
    buf[0] = 0xE0;
    buf[1] = 0;
    return 2;
}

int dy_mq_frame(const uint8_t *buf, size_t len, uint8_t *type, size_t *total, size_t *body_at)
{
    if (len < 2) {
        return 0;
    }
    size_t rem = 0, mult = 1, i = 1;
    for (;; i++) {
        if (i > 4) {
            return -1;
        }
        if (i >= len) {
            return 0;
        }
        rem += (size_t)(buf[i] & 0x7F) * mult;
        mult *= 128;
        if (!(buf[i] & 0x80)) {
            break;
        }
    }
    *type = buf[0] >> 4;
    *body_at = i + 1;
    *total = i + 1 + rem;
    return len >= *total ? 1 : 0;
}

bool dy_mq_publish_parse(const uint8_t *hdr, const uint8_t *body, size_t body_len, const char **topic,
                         size_t *topic_len, const char **payload, size_t *payload_len)
{
    if (body_len < 2) {
        return false;
    }
    size_t tn = ((size_t)body[0] << 8) | body[1];
    size_t at = 2 + tn + (((*hdr >> 1) & 3) ? 2 : 0); // a packet id follows the topic at QoS 1 and 2
    if (at > body_len) {
        return false;
    }
    *topic = (const char *)body + 2;
    *topic_len = tn;
    *payload = (const char *)body + at;
    *payload_len = body_len - at;
    return true;
}

// ---- State ---------------------------------------------------------------------

void dy_stat_init(dy_stat_t *s)
{
    memset(s, 0, sizeof(*s));
    s->hmax_c = NAN;
    s->temp_c = NAN;
    s->humidity = NAN;
    s->pm25 = s->pm10 = -1;
    s->voc = s->no2 = s->hcho = NAN;
}

// A STATE-CHANGE value is a pair [old, new]; CURRENT-STATE has the value.
static const char *val(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsArray(v)) {
        v = cJSON_GetArrayItem(v, cJSON_GetArraySize(v) - 1);
    }
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

// A reading's digits; false for the sensor words (OFF, INIT, FAIL, NONE).
static bool digits(const char *v, long *out)
{
    if (!v || !v[0]) {
        return false;
    }
    char *end;
    long n = strtol(v, &end, 10);
    if (*end || n < 0) {
        return false;
    }
    *out = n;
    return true;
}

static bool is_on(const char *v)
{
    return v && (!strcmp(v, "ON") || !strcmp(v, "OION"));
}

static void parse_state(const cJSON *ps, dy_stat_t *s)
{
    const char *v;
    long n;
    if ((v = val(ps, "fnsp"))) {
        if (!strcmp(v, "AUTO")) {
            s->auto_on = true;
        } else if (digits(v, &n) && n >= 1 && n <= 10) {
            s->speed = (uint8_t)n;
            s->auto_on = false;
        }
    }
    if ((v = val(ps, "fmod"))) {
        s->link = true;
        s->power = strcmp(v, "OFF") != 0;
        s->auto_on = !strcmp(v, "AUTO");
    }
    if ((v = val(ps, "fpwr"))) {
        s->power = is_on(v);
    }
    if ((v = val(ps, "auto"))) {
        s->auto_on = is_on(v);
    }
    if ((v = val(ps, "fnst"))) {
        s->fan_moving = !strcmp(v, "FAN");
    }
    if ((v = val(ps, "oson"))) {
        s->osc_key = true;
        s->osc = is_on(v);
        s->osc_oi = !strncmp(v, "OI", 2);
    }
    if ((v = val(ps, "nmod"))) {
        s->night_key = true;
        s->night = is_on(v);
    }
    if ((v = val(ps, "ffoc"))) {
        s->focus_key = s->focus_ffoc = true;
        s->focus = is_on(v);
    } else if ((v = val(ps, "fdir")) && !s->focus_ffoc) {
        s->focus_key = true;
        s->focus = is_on(v);
    }
    if ((v = val(ps, "rhtm"))) {
        s->monitor_key = true;
        s->monitor = is_on(v);
    }
    if ((v = val(ps, "hmod"))) {
        s->heat_key = true;
        s->heat = !strcmp(v, "HEAT");
    }
    if ((v = val(ps, "hsta"))) {
        s->heating = !strcmp(v, "HEAT");
    }
    if ((v = val(ps, "hmax")) && digits(v, &n) && n > 2730) {
        // Kelvin × 10, with 273 as the Dyson app and other clients use.
        s->hmax_c = roundf((float)n / 10.0f - 273.0f);
    }
}

static void reading(const cJSON *d, const char *key, const char *alt, bool *has, long *out, bool *ok)
{
    const char *v = val(d, key);
    if (!v && alt) {
        v = val(d, alt);
    }
    if (v) {
        *has = true;
        *ok = digits(v, out);
    } else {
        *ok = false;
    }
}

static void parse_env(const cJSON *d, dy_stat_t *s)
{
    long n;
    bool ok;
    reading(d, "tact", NULL, &s->temp_key, &n, &ok);
    if (s->temp_key) {
        // Kelvin × 10 to tenths of °C, in whole numbers so it rounds alike
        // everywhere: 2977 is 24.55 °C, shown as 24.6.
        long centi = n * 10 - 27315;
        s->temp_c = ok ? (float)((centi >= 0 ? centi + 5 : centi - 5) / 10) / 10.0f : NAN;
    }
    reading(d, "hact", NULL, &s->hum_key, &n, &ok);
    if (s->hum_key) {
        s->humidity = ok && n <= 100 ? (float)n : NAN;
    }
    reading(d, "p25r", "pm25", &s->pm25_key, &n, &ok);
    if (s->pm25_key) {
        s->pm25 = ok ? (int32_t)n : -1;
    }
    reading(d, "p10r", "pm10", &s->pm10_key, &n, &ok);
    if (s->pm10_key) {
        s->pm10 = ok ? (int32_t)n : -1;
    }
    // VOC and NO2 are indexes × 10 (va10, noxl); Link units send vact as
    // the index itself.
    bool has_va10 = val(d, "va10") != NULL;
    reading(d, has_va10 ? "va10" : "vact", NULL, &s->voc_key, &n, &ok);
    if (s->voc_key) {
        s->voc = ok ? (has_va10 ? (float)n / 10.0f : (float)n) : NAN;
    }
    reading(d, "noxl", NULL, &s->no2_key, &n, &ok);
    if (s->no2_key) {
        s->no2 = ok ? (float)n / 10.0f : NAN;
    }
    reading(d, "hchr", NULL, &s->hcho_key, &n, &ok);
    if (s->hcho_key) {
        s->hcho = ok ? (float)n / 1000.0f : NAN;
    }
}

dy_msg_t dy_parse(const char *json, size_t len, dy_stat_t *s)
{
    cJSON *o = cJSON_ParseWithLength(json, len);
    if (!o) {
        return DY_MSG_OTHER;
    }
    dy_msg_t r = DY_MSG_OTHER;
    const char *msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "msg"));
    if (msg && (!strcmp(msg, "CURRENT-STATE") || !strcmp(msg, "STATE-CHANGE"))) {
        const cJSON *ps = cJSON_GetObjectItemCaseSensitive(o, "product-state");
        if (cJSON_IsObject(ps)) {
            parse_state(ps, s);
            s->have_state = s->have_state || !strcmp(msg, "CURRENT-STATE");
            r = DY_MSG_STATE;
        }
    } else if (msg && !strcmp(msg, "ENVIRONMENTAL-CURRENT-SENSOR-DATA")) {
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(o, "data");
        if (cJSON_IsObject(d)) {
            parse_env(d, s);
            s->have_env = true;
            r = DY_MSG_ENV;
        }
    }
    cJSON_Delete(o);
    return r;
}

void dy_to_kb(const dy_stat_t *s, const dy_product_t *p, kb_state_t *st, kb_caps_t *caps)
{
    bool climate = dy_kind(p) == KB_KIND_CLIMATE;
    kb_caps_init(caps);
    st->power = s->power;
    st->fan = s->auto_on || !s->speed ? KB_FAN_AUTO : KB_FAN_LEVEL(s->speed);
    st->swing_h = s->osc;
    st->swing_v = false;
    st->room_temp = s->temp_c;
    st->humidity = s->humidity;
    st->pm25 = s->pm25;
    st->pm10 = s->pm10;
    st->voc = s->voc;
    st->no2 = s->no2;
    st->hcho = s->hcho;
    st->features = (s->night ? KB_FEAT_NIGHT : 0) | (s->focus ? KB_FEAT_FOCUS : 0) | (s->monitor ? KB_FEAT_MONITOR : 0);
    if (climate) {
        // Dyson's own words: Hot mode heats to the target, Cool mode moves
        // air only. Cooling counts while the fan turns.
        st->mode = s->heat ? KB_MODE_HEAT : KB_MODE_COOL;
        for (int i = 0; i < KB_MODE_COUNT; i++) {
            st->setpoint[i] = NAN;
        }
        st->setpoint[KB_MODE_HEAT] = s->hmax_c;
        st->setpoint[KB_MODE_COOL] = s->hmax_c;
        bool running = s->heat ? s->heating : s->fan_moving;
        st->compressor = running ? KB_COMPRESSOR_RUNNING : KB_COMPRESSOR_STOPPED;
        caps->modes = KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_COOL);
        caps->cool_air = true;
        caps->setpoint_min = 1;
        caps->setpoint_max = 37;
        caps->setpoint_step = 1;
    }
    caps->fan_control = true;
    caps->fan_auto = !(p && (p->flags & DY_FAN_ONLY));
    caps->fan_levels = 10;
    caps->swing_h = s->osc_key;
    caps->room_temp = s->temp_key;
    caps->humidity = s->hum_key;
    caps->pm25 = s->pm25_key;
    caps->pm10 = s->pm10_key;
    caps->voc = s->voc_key;
    caps->no2 = s->no2_key;
    caps->hcho = s->hcho_key;
    caps->features = (s->night_key ? KB_FEAT_NIGHT : 0) | (s->focus_key ? KB_FEAT_FOCUS : 0) |
                     (s->monitor_key ? KB_FEAT_MONITOR : 0);
    // Like the Dyson app shows them: temperature, humidity and air quality.
    caps->show_default_set = true;
    caps->show_default = KB_SHOW_TEMP | KB_SHOW_HUMIDITY | KB_SHOW_AIR;
}

static void put(cJSON *d, const char *key, const char *v)
{
    cJSON_DeleteItemFromObjectCaseSensitive(d, key);
    cJSON_AddStringToObject(d, key, v);
}

static void put4(cJSON *d, const char *key, long n)
{
    char b[12];
    snprintf(b, sizeof(b), "%04ld", n);
    put(d, key, b);
}

cJSON *dy_state_set_data(const dy_stat_t *s, const dy_product_t *p, const kb_change_t *c)
{
    cJSON *d = cJSON_CreateObject();
    if (!d) {
        return NULL;
    }
    uint32_t f = p ? p->flags : 0;
    bool link = s->link || (f & DY_LINK);
    bool power = (c->mask & KB_CHG_POWER) ? c->power : s->power;
    bool fan = (c->mask & KB_CHG_FAN) != 0;
    bool want_auto = fan ? c->fan == KB_FAN_AUTO : s->auto_on;
    int speed = fan && c->fan >= KB_FAN_L1 ? c->fan - KB_FAN_L1 + 1 : 0;
    if (speed > 10) {
        speed = 10;
    }
    if (fan && c->fan == KB_FAN_QUIET) {
        speed = 1;
    }
    if (link) {
        if (c->mask & (KB_CHG_POWER | KB_CHG_FAN)) {
            put(d, "fmod", !power ? "OFF" : want_auto ? "AUTO" : "FAN");
        }
        if (speed) {
            put4(d, "fnsp", speed);
        }
    } else {
        if (c->mask & KB_CHG_POWER) {
            put(d, "fpwr", power ? "ON" : "OFF");
        }
        if (fan && want_auto && !(f & DY_FAN_ONLY)) {
            put(d, "auto", "ON");
            if (f & DY_AUTO_FNSP) {
                put(d, "fnsp", "AUTO");
            }
        } else if (speed) {
            put(d, "auto", "OFF");
            put4(d, "fnsp", speed);
        }
    }
    // Switching a heater on leaves heating off unless asked for, as the
    // Dyson app does, so a heater never starts heating unseen.
    if ((c->mask & KB_CHG_POWER) && power && !s->power && (f & DY_HEAT) && !(c->mask & KB_CHG_MODE)) {
        put(d, "hmod", "OFF");
    }
    if ((c->mask & KB_CHG_MODE) && (f & DY_HEAT)) {
        put(d, "hmod", c->mode == KB_MODE_HEAT ? "HEAT" : "OFF");
    }
    if ((c->mask & KB_CHG_SETPOINT) && (f & DY_HEAT) && !isnan(c->setpoint)) {
        float t = c->setpoint < 1 ? 1 : c->setpoint > 37 ? 37 : c->setpoint;
        put4(d, "hmax", lroundf((t + 273.0f) * 10.0f));
    }
    if ((c->mask & KB_CHG_SWING_H) && s->osc_key) {
        put(d, "oson", c->swing_h ? (s->osc_oi ? "OION" : "ON") : (s->osc_oi ? "OIOF" : "OFF"));
    }
    if (c->mask & KB_CHG_FEATURES) {
        uint32_t m = c->feature_mask, v = c->feature_values;
        if ((m & KB_FEAT_NIGHT) && s->night_key) {
            put(d, "nmod", (v & KB_FEAT_NIGHT) ? "ON" : "OFF");
        }
        if ((m & KB_FEAT_FOCUS) && s->focus_key) {
            put(d, s->focus_ffoc ? "ffoc" : "fdir", (v & KB_FEAT_FOCUS) ? "ON" : "OFF");
        }
        if ((m & KB_FEAT_MONITOR) && s->monitor_key) {
            put(d, "rhtm", (v & KB_FEAT_MONITOR) ? "ON" : "OFF");
            // The unit reads monitoring together with its power key.
            if (!cJSON_GetObjectItemCaseSensitive(d, link ? "fmod" : "fpwr")) {
                put(d, link ? "fmod" : "fpwr", link ? (!power ? "OFF" : want_auto ? "AUTO" : "FAN") : power ? "ON" : "OFF");
            }
        }
    }
    if (!d->child) {
        cJSON_Delete(d);
        return NULL;
    }
    return d;
}

char *dy_message(const char *msg, const char *time, cJSON *data)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        cJSON_Delete(data);
        return NULL;
    }
    cJSON_AddStringToObject(o, "msg", msg);
    cJSON_AddStringToObject(o, "time", time);
    if (data) {
        cJSON_AddStringToObject(o, "mode-reason", "LAPP");
        cJSON_AddItemToObject(o, "data", data);
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

// ---- Account manifest ----------------------------------------------------------

static void copy(char *dst, size_t n, const cJSON *o, const char *key)
{
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, key));
    snprintf(dst, n, "%s", v ? v : "");
}

int dy_manifest_parse(const char *json, void (*each)(const dy_device_t *d, void *ctx), void *ctx)
{
    cJSON *a = cJSON_Parse(json);
    const cJSON *list = cJSON_IsArray(a) ? a : NULL;
    int n = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, list)
    {
        dy_device_t d;
        memset(&d, 0, sizeof(d));
        copy(d.serial, sizeof(d.serial), e, "serialNumber");
        if (!d.serial[0]) {
            continue;
        }
        copy(d.name, sizeof(d.name), e, "name");
        copy(d.model, sizeof(d.model), e, "model");
        copy(d.category, sizeof(d.category), e, "category");
        const cJSON *cc = cJSON_GetObjectItemCaseSensitive(e, "connectedConfiguration");
        const cJSON *mq = cJSON_GetObjectItemCaseSensitive(cc, "mqtt");
        copy(d.root, sizeof(d.root), mq, "mqttRootTopicLevel");
        if (!d.root[0]) {
            char type[5], variant[3];
            copy(type, sizeof(type), e, "type");
            copy(variant, sizeof(variant), e, "variant");
            strlcpy(d.root, type, sizeof(d.root));
            strlcat(d.root, variant, sizeof(d.root));
        }
        copy(d.cred, sizeof(d.cred), mq, "localBrokerCredentials");
        copy(d.firmware, sizeof(d.firmware), cJSON_GetObjectItemCaseSensitive(cc, "firmware"), "version");
        each(&d, ctx);
        n++;
    }
    cJSON_Delete(a);
    return n;
}

bool dy_cred_password(const char *plain, size_t len, char *pass, size_t pass_len)
{
    cJSON *o = cJSON_ParseWithLength(plain, len);
    const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "apPasswordHash"));
    bool ok = p && p[0] && strlen(p) < pass_len;
    if (ok) {
        strcpy(pass, p);
    }
    cJSON_Delete(o);
    return ok;
}

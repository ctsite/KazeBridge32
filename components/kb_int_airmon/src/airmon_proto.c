// SPDX-License-Identifier: GPL-3.0-or-later
//
// AIRMON cloud messages. See airmon_proto.h and docs/airmon-protocols.md.

#include "airmon_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- Helpers ----------------------------------------------------------------

static const cJSON *item(const cJSON *o, const char *name)
{
    return cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, name) : NULL;
}

static void copy_str(char *dst, size_t len, const cJSON *v)
{
    if (len) {
        dst[0] = '\0';
    }
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(dst, len, "%s", v->valuestring);
    }
}

// A number, or a string holding one; NAN otherwise.
static double number(const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        return v->valuedouble;
    }
    if (cJSON_IsString(v) && v->valuestring && v->valuestring[0]) {
        char *end;
        double d = strtod(v->valuestring, &end);
        if (end != v->valuestring && *end == '\0') {
            return d;
        }
    }
    return NAN;
}

static int boolean(const cJSON *v)
{
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v) ? 1 : 0;
    }
    if (cJSON_IsNumber(v)) {
        return v->valueint != 0;
    }
    return -1;
}

static char *body(cJSON *o)
{
    char *s = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return s;
}

// ---- Sign-in -------------------------------------------------------------

char *am_auth_body(const char *email, const char *password)
{
    cJSON *o = cJSON_CreateObject();
    if (!o || !cJSON_AddStringToObject(o, "email", email ? email : "") ||
        !cJSON_AddStringToObject(o, "password", password ? password : "") ||
        !cJSON_AddStringToObject(o, "grant_type", "password") ||
        !cJSON_AddStringToObject(o, "client_id", AM_CLIENT_ID)) {
        cJSON_Delete(o);
        return NULL;
    }
    return body(o);
}

char *am_refresh_body(const char *refresh_token)
{
    cJSON *o = cJSON_CreateObject();
    if (!o || !cJSON_AddStringToObject(o, "grant_type", "refresh_token") ||
        !cJSON_AddStringToObject(o, "refresh_token", refresh_token ? refresh_token : "") ||
        !cJSON_AddStringToObject(o, "client_id", AM_CLIENT_ID)) {
        cJSON_Delete(o);
        return NULL;
    }
    return body(o);
}

// Overwrite a secret string held by a parsed tree before it is freed.
static void wipe_item(cJSON *v)
{
    if (cJSON_IsString(v) && v->valuestring) {
        memset(v->valuestring, 0, strlen(v->valuestring));
    }
}

bool am_parse_tokens(const char *reply, char **access, char **refresh)
{
    *access = NULL;
    *refresh = NULL;
    cJSON *o = reply ? cJSON_Parse(reply) : NULL;
    cJSON *a = cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, "access_token") : NULL;
    cJSON *r = cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, "refresh_token") : NULL;
    bool ok = false;
    if (cJSON_IsString(a) && a->valuestring[0]) {
        *access = strdup(a->valuestring);
        ok = *access != NULL;
        if (ok && cJSON_IsString(r) && r->valuestring[0]) {
            *refresh = strdup(r->valuestring);
            ok = *refresh != NULL;
        }
    }
    wipe_item(a);
    wipe_item(r);
    cJSON_Delete(o);
    if (!ok) {
        free(*access);
        free(*refresh);
        *access = NULL;
        *refresh = NULL;
    }
    return ok;
}

static int b64url_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '-' || c == '+') {
        return 62;
    }
    if (c == '_' || c == '/') {
        return 63;
    }
    return -1;
}

// The decoded payload (second part) of a JWT, parsed; NULL when unreadable.
static cJSON *jwt_payload(const char *jwt)
{
    const char *a = jwt ? strchr(jwt, '.') : NULL;
    const char *b = a ? strchr(a + 1, '.') : NULL;
    if (!b || b - a - 1 > 8192 || b - a - 1 < 2) {
        return NULL;
    }
    size_t n = (size_t)(b - a - 1);
    char *json = malloc(n * 3 / 4 + 4);
    if (!json) {
        return NULL;
    }
    size_t out = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        char c = a[1 + i];
        if (c == '=') {
            break;
        }
        int v = b64url_value(c);
        if (v < 0) {
            free(json);
            return NULL;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            json[out++] = (char)((acc >> bits) & 0xFF);
        }
    }
    json[out] = '\0';
    cJSON *o = cJSON_Parse(json);
    free(json);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

bool am_jwt_times(const char *jwt, int64_t *iat, int64_t *exp)
{
    *iat = 0;
    *exp = 0;
    cJSON *o = jwt_payload(jwt);
    if (!o) {
        return false;
    }
    double i = number(item(o, "iat")), e = number(item(o, "exp"));
    if (!isnan(i) && i > 0) {
        *iat = (int64_t)i;
    }
    if (!isnan(e) && e > 0) {
        *exp = (int64_t)e;
    }
    cJSON_Delete(o);
    return true;
}

// Compare the hex digits of two MACs, ignoring case and separators.
static bool same_mac(const char *a, size_t a_len, const char *b)
{
    size_t i = 0;
    const char *p = b;
    for (;;) {
        while (i < a_len && !isxdigit((unsigned char)a[i])) {
            i++;
        }
        while (*p && !isxdigit((unsigned char)*p)) {
            p++;
        }
        if (i >= a_len || !*p) {
            return i >= a_len && !*p;
        }
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)*p)) {
            return false;
        }
        i++;
        p++;
    }
}

// Whether one ACL text lists "devices/<mac>/#" for this MAC. The text is
// one entry or several in a row: every "devices/" in it is tried.
static bool acl_text_covers(const char *s, const char *mac)
{
    static const char pre[] = "devices/";
    for (const char *p = strstr(s, pre); p; p = strstr(p + 1, pre)) {
        const char *hex = p + sizeof(pre) - 1;
        size_t n = 0;
        while (isxdigit((unsigned char)hex[n])) {
            n++;
        }
        if (n && hex[n] == '/' && hex[n + 1] == '#' && same_mac(hex, n, mac)) {
            return true;
        }
    }
    return false;
}

// The acl.all claim: a list of entries, or one text.
static const cJSON *acl_all(const cJSON *payload)
{
    const cJSON *all = item(item(payload, "acl"), "all");
    return cJSON_IsArray(all) || cJSON_IsString(all) ? all : NULL;
}

bool am_jwt_has_acl(const char *jwt)
{
    cJSON *o = jwt_payload(jwt);
    bool has = acl_all(o) != NULL;
    cJSON_Delete(o);
    return has;
}

bool am_jwt_acl_covers(const char *jwt, const char *mac)
{
    if (!mac || !mac[0]) {
        return false;
    }
    cJSON *o = jwt_payload(jwt);
    const cJSON *all = acl_all(o);
    bool found = cJSON_IsString(all) && acl_text_covers(all->valuestring, mac);
    const cJSON *list = cJSON_IsArray(all) ? all : NULL;
    const cJSON *e;
    cJSON_ArrayForEach(e, list)
    {
        if (!found && cJSON_IsString(e)) {
            found = acl_text_covers(e->valuestring, mac);
        }
    }
    cJSON_Delete(o);
    return found;
}

bool am_parse_profile(const char *reply, int64_t *id, char *email, size_t email_len)
{
    *id = 0;
    if (email_len) {
        email[0] = '\0';
    }
    cJSON *o = reply ? cJSON_Parse(reply) : NULL;
    // The profile is the reply itself; some APIs wrap it, so look one level in too.
    const cJSON *p = o;
    if (cJSON_IsObject(o) && !item(o, "id")) {
        const cJSON *inner = item(o, "user");
        if (!cJSON_IsObject(inner)) {
            inner = item(o, "data");
        }
        if (cJSON_IsObject(inner)) {
            p = inner;
        }
    }
    double v = number(item(p, "id"));
    copy_str(email, email_len, item(p, "email"));
    bool ok = !isnan(v) && v > 0;
    if (ok) {
        *id = (int64_t)v;
    }
    cJSON_Delete(o);
    return ok;
}

// ---- Units ------------------------------------------------------------------

void am_local_id(const char *mac, char out[AM_LOCAL_ID_MAX + 1])
{
    size_t n = 0;
    for (const char *p = mac ? mac : ""; *p && n < AM_LOCAL_ID_MAX; p++) {
        if (isxdigit((unsigned char)*p)) {
            out[n++] = (char)tolower((unsigned char)*p);
        }
    }
    out[n] = '\0';
}

void am_mac_display(const char *mac, char out[18])
{
    char hex[AM_LOCAL_ID_MAX + 1];
    am_local_id(mac, hex);
    out[0] = '\0';
    if (strlen(hex) != 12) {
        return;
    }
    snprintf(out, 18, "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", hex, hex + 2, hex + 4, hex + 6, hex + 8, hex + 10);
}

bool am_topic(char *out, size_t len, const char *mac, const char *leaf)
{
    if (!mac || !mac[0] || strchr(mac, '/') || strchr(mac, '+') || strchr(mac, '#')) {
        return false;
    }
    int n = snprintf(out, len, "devices/%s/%s", mac, leaf);
    return n > 0 && (size_t)n < len;
}

bool am_topic_status_mac(const char *topic, size_t topic_len, char *mac, size_t mac_len)
{
    static const char pre[] = "devices/", post[] = "/status/json";
    size_t a = sizeof(pre) - 1, b = sizeof(post) - 1;
    if (!topic || topic_len <= a + b || strncmp(topic, pre, a) != 0 ||
        strncmp(topic + topic_len - b, post, b) != 0) {
        return false;
    }
    size_t n = topic_len - a - b;
    if (n >= mac_len || memchr(topic + a, '/', n)) {
        return false;
    }
    memcpy(mac, topic + a, n);
    mac[n] = '\0';
    return true;
}

static void read_device(const cJSON *d, am_device_t *dev)
{
    memset(dev, 0, sizeof(*dev));
    double id = number(item(d, "id"));
    dev->id = !isnan(id) && id > 0 ? (int64_t)id : 0;
    copy_str(dev->mac, sizeof(dev->mac), item(d, "mac"));
    copy_str(dev->name, sizeof(dev->name), item(d, "name"));
    copy_str(dev->model, sizeof(dev->model), item(d, "model"));
    copy_str(dev->firmware, sizeof(dev->firmware), item(d, "firmware"));
    dev->online = boolean(item(d, "isOnline"));
}

bool am_devices_none(int status, const char *body)
{
    if (status != 504) {
        return false;
    }
    for (const char *p = body; p && *p; p++) {
        if (!isspace((unsigned char)*p)) {
            return false;
        }
    }
    return true;
}

int am_parse_devices(const char *reply, am_device_t *out, int max)
{
    cJSON *o = reply ? cJSON_Parse(reply) : NULL;
    const cJSON *list = cJSON_IsArray(o) ? o : item(o, "devices");
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(o);
        return -1;
    }
    int n = 0;
    const cJSON *d;
    cJSON_ArrayForEach(d, list)
    {
        if (n >= max) {
            break;
        }
        if (!cJSON_IsObject(d)) {
            continue;
        }
        read_device(d, &out[n]);
        if (out[n].mac[0]) {
            n++;
        }
    }
    cJSON_Delete(o);
    return n;
}

bool am_parse_full(const char *reply, am_device_t *dev, cJSON **status, float *room)
{
    *status = NULL;
    *room = NAN;
    memset(dev, 0, sizeof(*dev));
    dev->online = -1;
    cJSON *o = reply ? cJSON_Parse(reply) : NULL;
    cJSON *st = cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, "status") : NULL;
    if (!cJSON_IsObject(st)) {
        cJSON_Delete(o);
        return false;
    }
    read_device(o, dev);
    double r = number(item(o, "roomTemperature"));
    *room = isnan(r) ? NAN : (float)r;
    *status = cJSON_DetachItemViaPointer(o, st);
    cJSON_DeleteItemFromObjectCaseSensitive(*status, "action");
    cJSON_Delete(o);
    return true;
}

// Keys beside the status in the app's full state; a flat status message
// that carries them keeps them out of the status the bridge sends back.
static const char *const NOT_STATUS[] = {
    "id",     "mac",       "name",     "firmware",       "model",         "iuVer",     "hwVer",
    "group",  "family",    "homeLeave", "silentMode",    "features",      "isOnline",  "roomTemperature",
    "acErrorCode", "filterExpired", "confirmed", "confirmation", "action",
};

cJSON *am_parse_push(const char *payload, size_t len, float *room, int *online)
{
    *room = NAN;
    *online = -1;
    cJSON *o = payload ? cJSON_ParseWithLength(payload, len) : NULL;
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return NULL;
    }
    double r = number(item(o, "roomTemperature"));
    *room = isnan(r) ? NAN : (float)r;
    *online = boolean(item(o, "isOnline"));
    cJSON *st = cJSON_GetObjectItemCaseSensitive(o, "status");
    cJSON *out = NULL;
    if (cJSON_IsObject(st)) {
        out = cJSON_DetachItemViaPointer(o, st);
        cJSON_DeleteItemFromObjectCaseSensitive(out, "action");
        cJSON_Delete(o);
    } else if (item(o, "energySaving") || item(o, "operation") || item(o, "operationMode")) {
        // The status on its own (the app accepts it when it has energySaving).
        for (size_t i = 0; i < sizeof(NOT_STATUS) / sizeof(NOT_STATUS[0]); i++) {
            cJSON_DeleteItemFromObjectCaseSensitive(o, NOT_STATUS[i]);
        }
        out = o;
    } else {
        cJSON_Delete(o);
    }
    return out;
}

void am_status_merge(cJSON *into, const cJSON *from)
{
    if (!cJSON_IsObject(into) || !cJSON_IsObject(from)) {
        return;
    }
    const cJSON *e;
    cJSON_ArrayForEach(e, from)
    {
        if (!e->string || !strcmp(e->string, "action")) {
            continue;
        }
        cJSON *copy = cJSON_Duplicate(e, true);
        if (!copy) {
            continue;
        }
        if (cJSON_GetObjectItemCaseSensitive(into, e->string)) {
            cJSON_ReplaceItemInObjectCaseSensitive(into, e->string, copy);
        } else {
            cJSON_AddItemToObject(into, e->string, copy);
        }
    }
}

const char *am_status_str(const cJSON *status, const char *key)
{
    const cJSON *v = item(status, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

void am_status_keys(const cJSON *status, char *buf, size_t len)
{
    if (!len) {
        return;
    }
    buf[0] = '\0';
    size_t n = 0;
    const cJSON *obj = cJSON_IsObject(status) ? status : NULL;
    const cJSON *e;
    cJSON_ArrayForEach(e, obj)
    {
        if (!e->string) {
            continue;
        }
        int w = snprintf(buf + n, len - n, "%s%s", n ? "," : "", e->string);
        if (w < 0 || (size_t)w >= len - n) {
            buf[n] = '\0';
            break;
        }
        n += (size_t)w;
    }
}

// The cloud's operating modes, in kb_mode_t order.
static const char *const MODES[KB_MODE_COUNT] = {"AUTO", "COOLING", "HEATING", "DRY", "FAN"};

// The cloud's fan speeds and kb_core's scale.
static const struct {
    const char *name;
    uint8_t fan;
} FANS[] = {
    {"AUTO", KB_FAN_AUTO},
    {"LOW", KB_FAN_LEVEL(1)},
    {"MID", KB_FAN_LEVEL(2)},
    {"HI", KB_FAN_LEVEL(3)},
    {"POWERFUL", KB_FAN_LEVEL(4)},
};

static bool str_is(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

void am_to_kb(const cJSON *status, float room, kb_state_t *state, kb_caps_t *caps)
{
    kb_state_init(state);
    kb_caps_init(caps);
    caps->modes = KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                  KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN);
    caps->setpoint_min = AM_SETPOINT_MIN;
    caps->setpoint_max = AM_SETPOINT_MAX;
    caps->setpoint_step = 0.5f;

    const char *op = am_status_str(status, "operation");
    state->power = str_is(op, "OPERATION");

    const char *mode = am_status_str(status, "operationMode");
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (str_is(mode, MODES[m])) {
            state->mode = (uint8_t)m;
        }
    }

    // One target for every mode but fan.
    double sp = number(item(status, "setPoint"));
    if (!isnan(sp) && sp >= 10 && sp <= 40) {
        float v = (float)sp;
        state->setpoint[KB_MODE_AUTO] = v;
        state->setpoint[KB_MODE_COOL] = v;
        state->setpoint[KB_MODE_HEAT] = v;
        state->setpoint[KB_MODE_DRY] = v;
    }

    const char *fan = am_status_str(status, "fanSpeed");
    if (item(status, "fanSpeed")) {
        caps->fan_control = true;
        caps->fan_auto = true;
        caps->fan_levels = 4;
        for (size_t i = 0; i < sizeof(FANS) / sizeof(FANS[0]); i++) {
            if (str_is(fan, FANS[i].name)) {
                state->fan = FANS[i].fan;
            }
        }
    }
    if (item(status, "louverSwinging")) {
        caps->swing_v = true;
        state->swing_v = str_is(am_status_str(status, "louverSwinging"), "ON");
    }
    if (item(status, "leftRightSwing")) {
        caps->swing_h = true;
        state->swing_h = str_is(am_status_str(status, "leftRightSwing"), "ON");
    }
    if (!isnan(room) && room > -40 && room < 70) {
        caps->room_temp = true;
        state->room_temp = room;
    }
}

// ---- Commands ---------------------------------------------------------------

static float clamp_setpoint(float t)
{
    float v = roundf(t * 2.0f) / 2.0f;
    if (v < AM_SETPOINT_MIN) {
        v = AM_SETPOINT_MIN;
    }
    if (v > AM_SETPOINT_MAX) {
        v = AM_SETPOINT_MAX;
    }
    return v;
}

static const char *fan_name(uint8_t fan)
{
    switch (fan) {
    case KB_FAN_AUTO:
        return "AUTO";
    case KB_FAN_QUIET:
    case KB_FAN_L1:
        return "LOW";
    case KB_FAN_L2:
        return "MID";
    case KB_FAN_L3:
        return "HI";
    default:
        return "POWERFUL";
    }
}

static bool set_item(cJSON *o, const char *key, cJSON *v)
{
    if (!v) {
        return false;
    }
    bool ok = cJSON_GetObjectItemCaseSensitive(o, key) ? cJSON_ReplaceItemInObjectCaseSensitive(o, key, v)
                                                      : cJSON_AddItemToObject(o, key, v);
    if (!ok) {
        cJSON_Delete(v);
    }
    return ok;
}

static bool set_str(cJSON *o, const char *key, const char *value)
{
    return set_item(o, key, cJSON_CreateString(value));
}

// The setpoint in the form the status had it: a number, or a string with
// one decimal.
static cJSON *setpoint_value(const cJSON *was, float t)
{
    if (cJSON_IsString(was)) {
        char s[16];
        snprintf(s, sizeof(s), "%.1f", (double)t);
        return cJSON_CreateString(s);
    }
    return cJSON_CreateNumber((double)t);
}

// The text of one message: `work` plus an action naming key and value.
static char *message(const cJSON *work, const char *key, int64_t user_id, int64_t device_id)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(work, key);
    cJSON *m = v ? cJSON_Duplicate(work, true) : NULL;
    if (!m) {
        return NULL;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(m, "action");
    cJSON *a = cJSON_CreateObject();
    if (!a) {
        cJSON_Delete(m);
        return NULL;
    }
    if (!cJSON_AddItemToObject(m, "action", a)) {
        cJSON_Delete(a);
        cJSON_Delete(m);
        return NULL;
    }
    // From here `a` belongs to `m`.
    char *s = NULL;
    if (cJSON_AddStringToObject(a, "key", key) && set_item(a, "status", cJSON_Duplicate(v, true)) &&
        cJSON_AddNumberToObject(a, "userId", (double)user_id) &&
        cJSON_AddNumberToObject(a, "deviceId", (double)device_id)) {
        s = cJSON_PrintUnformatted(m);
    }
    cJSON_Delete(m);
    return s;
}

int am_change_messages(const cJSON *status, const kb_state_t *current, const kb_change_t *chg, int64_t user_id,
                       int64_t device_id, char *out[AM_MAX_MESSAGES], const char *keys[AM_MAX_MESSAGES])
{
    for (int i = 0; i < AM_MAX_MESSAGES; i++) {
        out[i] = NULL;
        keys[i] = NULL;
    }
    if (!cJSON_IsObject(status) || !chg) {
        return 0;
    }
    cJSON *work = cJSON_Duplicate(status, true);
    if (!work) {
        return -1;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(work, "action");
    int n = 0;
    bool fail = false;
#define EMIT(k)                                                                                                        \
    do {                                                                                                               \
        char *s_ = message(work, (k), user_id, device_id);                                                             \
        if (!s_) {                                                                                                     \
            fail = true;                                                                                               \
        } else if (n < AM_MAX_MESSAGES) {                                                                              \
            keys[n] = (k);                                                                                             \
            out[n++] = s_;                                                                                             \
        } else {                                                                                                       \
            free(s_);                                                                                                  \
        }                                                                                                              \
    } while (0)

    if (chg->mask & KB_CHG_POWER) {
        fail = !set_str(work, "operation", chg->power ? "OPERATION" : "STOP");
        if (!fail) {
            EMIT("operation");
        }
    }
    int mode = -1;
    for (int m = 0; current && m < KB_MODE_COUNT; m++) {
        if (m == current->mode) {
            mode = m;
        }
    }
    if (!fail && (chg->mask & KB_CHG_MODE) && chg->mode < KB_MODE_COUNT) {
        mode = chg->mode;
        fail = !set_str(work, "operationMode", MODES[chg->mode]);
        // Picking a mode in the app ends the special modes.
        fail = fail || !set_str(work, "powerfulMode", "NORMAL") || !set_str(work, "energySaving", "NORMAL") ||
               !set_str(work, "mode3DAuto", "OFF");
        if (!fail) {
            EMIT("operationMode");
        }
    }
    if (!fail && (chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        // One target serves every mode but fan, so a target meant for
        // another mode than the one the unit will be in is left alone,
        // except in auto, where HomeKit's two thresholds are this one value.
        bool applies = mode != KB_MODE_FAN &&
                       (chg->setpoint_mode < 0 || mode < 0 || chg->setpoint_mode == mode || mode == KB_MODE_AUTO);
        if (applies) {
            fail = !set_item(work, "setPoint",
                             setpoint_value(cJSON_GetObjectItemCaseSensitive(work, "setPoint"),
                                            clamp_setpoint(chg->setpoint)));
            if (!fail) {
                EMIT("setPoint");
            }
        }
    }
    if (!fail && (chg->mask & KB_CHG_FAN) && cJSON_GetObjectItemCaseSensitive(work, "fanSpeed")) {
        fail = !set_str(work, "fanSpeed", fan_name(chg->fan));
        if (!fail) {
            EMIT("fanSpeed");
        }
    }
    if (!fail && (chg->mask & KB_CHG_SWING_V) && cJSON_GetObjectItemCaseSensitive(work, "louverSwinging")) {
        fail = !set_str(work, "louverSwinging", chg->swing_v ? "ON" : "OFF");
        if (!fail) {
            EMIT("louverSwinging");
        }
    }
    if (!fail && (chg->mask & KB_CHG_SWING_H) && cJSON_GetObjectItemCaseSensitive(work, "leftRightSwing")) {
        fail = !set_str(work, "leftRightSwing", chg->swing_h ? "ON" : "OFF");
        if (!fail) {
            EMIT("leftRightSwing");
        }
    }
#undef EMIT
    cJSON_Delete(work);
    if (fail) {
        for (int i = 0; i < n; i++) {
            free(out[i]);
            out[i] = NULL;
            keys[i] = NULL;
        }
        return -1;
    }
    return n;
}

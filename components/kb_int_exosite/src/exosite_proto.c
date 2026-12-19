// SPDX-License-Identifier: GPL-3.0-or-later
//
// Exosite phone API messages. See exosite_proto.h and
// docs/exosite-protocols.md.

#include "exosite_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const ex_app_t EX_APPS[] = {
    // HOTAI Smart Home (published by Karo's Industrial): Hotai's
    // dehumidifiers.
    {"hotai", "karos.apps.exosite.io"},
};
const int EX_N_APPS = (int)(sizeof(EX_APPS) / sizeof(EX_APPS[0]));

const char *ex_app_host(const char *app)
{
    for (int i = 0; app && i < EX_N_APPS; i++) {
        if (!strcmp(EX_APPS[i].app, app)) {
            return EX_APPS[i].host;
        }
    }
    return NULL;
}

// The value that means "no reading" in the phone API.
#define EX_NO_VALUE (-32767)

// Target humidity range of the dehumidifiers seen so far (the solution's
// model for Hotai's units declares 30-80 % in steps of 1).
#define EX_HUMIDITY_MIN 30
#define EX_HUMIDITY_MAX 80

static const uint8_t FIELD_CODE[EX_F_COUNT] = {
    [EX_F_POWER] = 0x00,
    [EX_F_MODE] = 0x01,
    [EX_F_TIMER] = 0x02,
    [EX_F_TARGET_HUMIDITY] = 0x03,
    [EX_F_ROOM_TEMP] = 0x06,
    [EX_F_HUMIDITY] = 0x07,
    [EX_F_TANK] = 0x0A,
    [EX_F_FAN] = 0x0E,
    [EX_F_ERROR] = 0x12,
};

// "H03" -> EX_F_TARGET_HUMIDITY; -1 for names the bridge doesn't use.
static int field_of(const char *name)
{
    if (!name || name[0] != 'H' || !isxdigit((unsigned char)name[1]) || !isxdigit((unsigned char)name[2]) ||
        name[3]) {
        return -1;
    }
    unsigned code = (unsigned)strtoul(name + 1, NULL, 16);
    for (int f = 0; f < EX_F_COUNT; f++) {
        if (FIELD_CODE[f] == code) {
            return f;
        }
    }
    return -1;
}

static void field_name(int f, char out[4])
{
    snprintf(out, 4, "H%02X", FIELD_CODE[f]);
}

static const char *str_item(const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(it) && it->valuestring ? it->valuestring : NULL;
}

static void copy(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src ? src : "");
}

// ---- Sign-in -------------------------------------------------------------

char *ex_session_body(const char *email, const char *password)
{
    cJSON *o = cJSON_CreateObject();
    if (!o || !cJSON_AddStringToObject(o, "email", email ? email : "") ||
        !cJSON_AddStringToObject(o, "password", password ? password : "")) {
        cJSON_Delete(o);
        return NULL;
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

bool ex_session_token(const char *reply, char *token, size_t len)
{
    cJSON *o = reply ? cJSON_Parse(reply) : NULL;
    const char *t = str_item(o, "token");
    bool ok = t && t[0] && strlen(t) < len;
    if (ok) {
        strcpy(token, t);
    }
    cJSON_Delete(o);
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

int64_t ex_token_expiry(const char *token)
{
    const char *a = token ? strchr(token, '.') : NULL;
    const char *b = a ? strchr(a + 1, '.') : NULL;
    if (!b || b - a - 1 > 2048) {
        return 0;
    }
    size_t n = (size_t)(b - a - 1);
    char *json = malloc(n * 3 / 4 + 4);
    if (!json) {
        return 0;
    }
    size_t out = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64url_value(a[1 + i]);
        if (v < 0) {
            break;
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
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(o, "exp");
    int64_t r = cJSON_IsNumber(exp) && exp->valuedouble > 0 ? (int64_t)exp->valuedouble : 0;
    cJSON_Delete(o);
    return r;
}

// ---- Requests ------------------------------------------------------------------

static char *request(int id, const char *name, const char *device, cJSON *data)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        cJSON_Delete(data);
        return NULL;
    }
    cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddStringToObject(o, "request", name);
    if (device) {
        cJSON_AddStringToObject(o, "device", device);
    }
    if (data) {
        cJSON_AddItemToObject(o, "data", data);
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

char *ex_req_login(int id, const char *token)
{
    cJSON *d = cJSON_CreateObject();
    if (!d || !cJSON_AddStringToObject(d, "token", token ? token : "")) {
        cJSON_Delete(d);
        return NULL;
    }
    return request(id, "login", NULL, d);
}

char *ex_req_list(int id)
{
    return request(id, "lst_device", NULL, NULL);
}

char *ex_req_get(int id, const char *device)
{
    return request(id, "get", device, NULL);
}

char *ex_req_set(int id, const char *device, const cJSON *data)
{
    cJSON *d = cJSON_Duplicate(data, true);
    return d ? request(id, "set", device, d) : NULL;
}

// ---- Incoming --------------------------------------------------------------------

bool ex_parse_msg(const char *text, size_t len, cJSON **root, ex_msg_t *m)
{
    memset(m, 0, sizeof(*m));
    m->id = -1;
    *root = cJSON_ParseWithLength(text, len);
    if (!cJSON_IsObject(*root)) {
        cJSON_Delete(*root);
        *root = NULL;
        return false;
    }
    const cJSON *o = *root;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(o, "data");
    m->data = data;
    const char *event = str_item(o, "event");
    if (event) {
        m->kind = EX_MSG_EVENT;
        copy(m->name, sizeof(m->name), event);
        copy(m->device, sizeof(m->device), str_item(data, "device"));
        return true;
    }
    const char *status = str_item(o, "status");
    const char *response = str_item(o, "response");
    if (!status && !response) {
        m->kind = EX_MSG_OTHER;
        return true;
    }
    m->kind = EX_MSG_REPLY;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(o, "id");
    if (cJSON_IsNumber(id)) {
        m->id = id->valueint;
    }
    m->ok = status && !strcasecmp(status, "ok");
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(o, "code");
    if (cJSON_IsNumber(code)) {
        m->code = code->valueint;
    }
    copy(m->name, sizeof(m->name), response);
    return true;
}

int ex_parse_devices(const cJSON *data, ex_listed_t *out, int max)
{
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, data)
    {
        if (n >= max) {
            break;
        }
        const char *dev = str_item(it, "device");
        if (!dev || !dev[0] || strlen(dev) >= EX_DEVICE_LEN) {
            continue;
        }
        ex_listed_t *l = &out[n++];
        memset(l, 0, sizeof(*l));
        strcpy(l->device, dev);
        const cJSON *props = cJSON_GetObjectItemCaseSensitive(it, "properties");
        copy(l->name, sizeof(l->name), str_item(props, "displayName"));
        const char *role = str_item(it, "role");
        l->owner = !role || !strcmp(role, "owner");
    }
    return n;
}

void ex_merge_status(const cJSON *status, ex_status_t *st)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, status)
    {
        int f = field_of(it->string);
        if (f < 0 || !cJSON_IsNumber(it)) {
            continue;
        }
        int32_t v = (int32_t)it->valuedouble;
        if (v == EX_NO_VALUE) {
            st->has &= ~EX_FIELD_BIT(f);
            continue;
        }
        if (f == EX_F_ROOM_TEMP && v > 127 && v < 256) {
            v -= 256; // a signed byte sent unsigned
        }
        st->v[f] = v;
        st->has |= EX_FIELD_BIT(f);
    }
}

static void mac_from_hex(const char *hex, char out[18])
{
    out[0] = '\0';
    if (!hex || strlen(hex) != 12) {
        return;
    }
    for (int i = 0; i < 12; i++) {
        if (!isxdigit((unsigned char)hex[i])) {
            return;
        }
    }
    snprintf(out, 18, "%c%c:%c%c:%c%c:%c%c:%c%c:%c%c", tolower((unsigned char)hex[0]), tolower((unsigned char)hex[1]),
             tolower((unsigned char)hex[2]), tolower((unsigned char)hex[3]), tolower((unsigned char)hex[4]),
             tolower((unsigned char)hex[5]), tolower((unsigned char)hex[6]), tolower((unsigned char)hex[7]),
             tolower((unsigned char)hex[8]), tolower((unsigned char)hex[9]), tolower((unsigned char)hex[10]),
             tolower((unsigned char)hex[11]));
}

void ex_parse_get(const cJSON *data, ex_info_t *info, ex_status_t *st)
{
    memset(info, 0, sizeof(*info));
    info->cls = -1;
    info->connected = -1;
    const cJSON *profile = cJSON_GetObjectItemCaseSensitive(data, "profile");
    const cJSON *esh = cJSON_GetObjectItemCaseSensitive(profile, "esh");
    const cJSON *module = cJSON_GetObjectItemCaseSensitive(profile, "module");
    copy(info->model, sizeof(info->model), str_item(esh, "model"));
    copy(info->brand, sizeof(info->brand), str_item(esh, "brand"));
    const cJSON *cls = cJSON_GetObjectItemCaseSensitive(esh, "device_id");
    if (cJSON_IsString(cls) && cls->valuestring[0]) {
        // The app reads it as hexadecimal.
        info->cls = (int)strtol(cls->valuestring, NULL, 16);
    } else if (cJSON_IsNumber(cls)) {
        info->cls = cls->valueint;
    }
    copy(info->firmware, sizeof(info->firmware), str_item(module, "firmware_version"));
    mac_from_hex(str_item(module, "mac_address"), info->mac);
    const cJSON *conn = cJSON_GetObjectItemCaseSensitive(data, "connected");
    if (cJSON_IsNumber(conn)) {
        info->connected = conn->valueint ? 1 : 0;
    } else if (cJSON_IsBool(conn)) {
        info->connected = cJSON_IsTrue(conn) ? 1 : 0;
    }

    memset(st, 0, sizeof(*st));
    ex_merge_status(cJSON_GetObjectItemCaseSensitive(data, "status"), st);

    const cJSON *fields = cJSON_GetObjectItemCaseSensitive(data, "fields");
    const cJSON *it;
    cJSON_ArrayForEach(it, fields)
    {
        int f = cJSON_IsString(it) ? field_of(it->valuestring) : -1;
        if (f >= 0) {
            info->fields |= EX_FIELD_BIT(f);
        }
    }
    if (!cJSON_IsArray(fields)) {
        info->fields = st->has; // no declaration: what it reports
    }
}

bool ex_parse_change(const cJSON *changes, ex_status_t *st, int *connected)
{
    bool changed = false;
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(changes, "status");
    if (cJSON_IsObject(status)) {
        ex_status_t before = *st;
        ex_merge_status(status, st);
        changed = memcmp(&before, st, sizeof(before)) != 0;
    }
    const cJSON *conn = cJSON_GetObjectItemCaseSensitive(changes, "connected");
    if (cJSON_IsNumber(conn) || cJSON_IsBool(conn)) {
        int c = cJSON_IsNumber(conn) ? (conn->valueint ? 1 : 0) : (cJSON_IsTrue(conn) ? 1 : 0);
        if (*connected != c) {
            *connected = c;
            changed = true;
        }
    }
    return changed;
}

// ---- kb_core -----------------------------------------------------------------------

kb_kind_t ex_kind(const ex_info_t *info)
{
    switch (info->cls) {
    case EX_CLASS_DEHUMIDIFIER:
        return KB_KIND_DEHUMIDIFIER;
    case EX_CLASS_AIR_CONDITIONER:
        return KB_KIND_CLIMATE;
    default:
        return KB_KIND_UNKNOWN;
    }
}

bool ex_supported(const ex_info_t *info)
{
    uint32_t need = EX_FIELD_BIT(EX_F_POWER) | EX_FIELD_BIT(EX_F_TARGET_HUMIDITY);
    return info->cls == EX_CLASS_DEHUMIDIFIER && (info->fields & need) == need;
}

static bool declares(const ex_info_t *info, ex_field_t f)
{
    return (info->fields & EX_FIELD_BIT(f)) != 0;
}

void ex_to_kb(const ex_info_t *info, const ex_status_t *st, kb_state_t *state, kb_caps_t *caps)
{
    kb_caps_init(caps);
    caps->modes = 0;
    caps->humidity = declares(info, EX_F_HUMIDITY);
    caps->room_temp = declares(info, EX_F_ROOM_TEMP);
    caps->target_humidity_min = EX_HUMIDITY_MIN;
    caps->target_humidity_max = EX_HUMIDITY_MAX;
    caps->target_humidity_step = 1;
    if (declares(info, EX_F_FAN)) {
        caps->fan_control = true;
        caps->fan_auto = true;
        caps->fan_levels = 3;
    }

#define HAS(f) ((st->has & EX_FIELD_BIT(f)) != 0)
    if (HAS(EX_F_POWER)) {
        state->power = st->v[EX_F_POWER] != 0;
    }
    state->mode = 0;
    state->target_humidity = HAS(EX_F_TARGET_HUMIDITY) ? (float)st->v[EX_F_TARGET_HUMIDITY] : NAN;
    state->humidity = HAS(EX_F_HUMIDITY) ? (float)st->v[EX_F_HUMIDITY] : NAN;
    state->room_temp = HAS(EX_F_ROOM_TEMP) ? (float)st->v[EX_F_ROOM_TEMP] : NAN;
    state->tank_full = HAS(EX_F_TANK) && st->v[EX_F_TANK] == 1;
    if (HAS(EX_F_FAN)) {
        int32_t f = st->v[EX_F_FAN];
        state->fan = f >= 1 && f <= 3 ? KB_FAN_LEVEL(f) : KB_FAN_AUTO;
    }
#undef HAS
}

int ex_change_to_set(const ex_info_t *info, const kb_change_t *chg, cJSON *data)
{
    int n = 0;
    char name[4];
    if ((chg->mask & KB_CHG_POWER) && declares(info, EX_F_POWER)) {
        field_name(EX_F_POWER, name);
        cJSON_AddNumberToObject(data, name, chg->power ? 1 : 0);
        n++;
    }
    if ((chg->mask & KB_CHG_TARGET_HUMIDITY) && declares(info, EX_F_TARGET_HUMIDITY) &&
        !isnan(chg->target_humidity)) {
        int h = (int)lroundf(chg->target_humidity);
        h = h < EX_HUMIDITY_MIN ? EX_HUMIDITY_MIN : h > EX_HUMIDITY_MAX ? EX_HUMIDITY_MAX : h;
        field_name(EX_F_TARGET_HUMIDITY, name);
        cJSON_AddNumberToObject(data, name, h);
        n++;
    }
    if ((chg->mask & KB_CHG_FAN) && declares(info, EX_F_FAN)) {
        int v = 0; // automatic; quiet isn't offered
        if (chg->fan >= KB_FAN_L1) {
            v = chg->fan - KB_FAN_L1 + 1;
            v = v > 3 ? 3 : v;
        }
        field_name(EX_F_FAN, name);
        cJSON_AddNumberToObject(data, name, v);
        n++;
    }
    return n;
}

// The fault bits of the Hotai units' H12, as the solution's model labels
// them.
static const char *const FAULTS[] = {
    "room too hot",
    "room too cold",
    "anti-freeze fault",
    "intake temperature sensor fault",
    "outlet temperature sensor fault",
    "fan failure",
    "humidity sensor fault",
    "outlet overheat protection",
    "high-pressure switch tripped",
    "low-pressure switch tripped",
    "drain pump or water level switch fault",
};

const char *ex_fault_text(uint32_t bits, char *buf, size_t len)
{
    size_t used = 0;
    buf[0] = '\0';
    for (unsigned i = 0; i < sizeof(FAULTS) / sizeof(FAULTS[0]) && used < len; i++) {
        if (bits & (1u << i)) {
            int w = snprintf(buf + used, len - used, "%s%s", used ? ", " : "", FAULTS[i]);
            used += w > 0 ? (size_t)w : 0;
        }
    }
    uint32_t unknown = bits & ~((1u << (sizeof(FAULTS) / sizeof(FAULTS[0]))) - 1);
    if (unknown && used < len) {
        snprintf(buf + used, len - used, "%sfault bits 0x%x", used ? ", " : "", (unsigned)unknown);
    }
    return buf;
}

void ex_local_id(const char *device, char out[EX_LOCAL_ID_MAX + 1])
{
    size_t i = 0;
    for (; device && device[i] && i < EX_LOCAL_ID_MAX; i++) {
        out[i] = (char)tolower((unsigned char)device[i]);
    }
    out[i] = '\0';
}

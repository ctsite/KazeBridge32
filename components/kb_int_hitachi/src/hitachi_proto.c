// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Hitachi AirCloud Home cloud protocol. See hitachi_proto.h.

#include "hitachi_proto.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- Helpers ----------------------------------------------------------------

static char *dup_str(const char *s)
{
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s);
    char *d = malloc(n + 1);
    if (d) {
        memcpy(d, s, n + 1);
    }
    return d;
}

// Copy UTF-8 text, cutting at a character boundary when it doesn't fit.
static void copy_utf8(char *dst, size_t dst_len, const char *src)
{
    if (!dst_len) {
        return;
    }
    size_t n = src ? strlen(src) : 0;
    if (n >= dst_len) {
        n = dst_len - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    if (n) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static const char *json_str(const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(it) ? it->valuestring : NULL;
}

// A number, a numeric string ("1", as the device list sends DeviceType) or a
// boolean.
static bool json_number(const cJSON *it, double *out)
{
    if (cJSON_IsNumber(it)) {
        if (!isfinite(it->valuedouble)) {
            return false;
        }
        *out = it->valuedouble;
        return true;
    }
    if (cJSON_IsString(it) && it->valuestring[0]) {
        char *end = NULL;
        double d = strtod(it->valuestring, &end);
        if (end == it->valuestring || *end || !isfinite(d)) {
            return false;
        }
        *out = d;
        return true;
    }
    if (cJSON_IsBool(it)) {
        *out = cJSON_IsTrue(it) ? 1 : 0;
        return true;
    }
    return false;
}

static char *print_and_free(cJSON *root)
{
    char *s = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    return s;
}

// ---- Cognito ----------------------------------------------------------------

void hi_tokens_free(hi_tokens_t *t)
{
    if (!t) {
        return;
    }
    // Tokens are credentials: clear them before handing the memory back.
    char *p[] = {t->access_token, t->id_token, t->refresh_token};
    for (size_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) {
        if (p[i]) {
            memset(p[i], 0, strlen(p[i]));
            free(p[i]);
        }
    }
    memset(t, 0, sizeof(*t));
}

static char *auth_body(const char *flow, const char *k1, const char *v1, const char *k2, const char *v2)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "AuthFlow", flow);
    cJSON *params = cJSON_AddObjectToObject(root, "AuthParameters");
    if (params) {
        cJSON_AddStringToObject(params, k1, v1);
        if (k2) {
            cJSON_AddStringToObject(params, k2, v2);
        }
    }
    cJSON_AddStringToObject(root, "ClientId", HI_COGNITO_CLIENT_ID);
    return print_and_free(root);
}

char *hi_cognito_password_body(const char *user, const char *password)
{
    return auth_body("USER_PASSWORD_AUTH", "USERNAME", user ? user : "", "PASSWORD", password ? password : "");
}

char *hi_cognito_refresh_body(const char *refresh_token)
{
    return auth_body("REFRESH_TOKEN_AUTH", "REFRESH_TOKEN", refresh_token ? refresh_token : "", NULL, NULL);
}

char *hi_cognito_get_user_body(const char *access_token)
{
    cJSON *root = cJSON_CreateObject();
    if (root) {
        cJSON_AddStringToObject(root, "AccessToken", access_token ? access_token : "");
    }
    return print_and_free(root);
}

char *hi_cognito_credentials_body(const char *identity_id, const char *id_token)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "IdentityId", identity_id ? identity_id : "");
    cJSON *logins = cJSON_AddObjectToObject(root, "Logins");
    if (logins) {
        cJSON_AddStringToObject(logins, HI_COGNITO_IDP_HOST "/" HI_COGNITO_USER_POOL_ID, id_token ? id_token : "");
    }
    return print_and_free(root);
}

hi_auth_result_t hi_cognito_error(int http_status, const char *body, char *err, size_t err_len)
{
    char type[48] = "";
    char msg[96] = "";
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (root) {
        const char *t = json_str(root, "__type");
        if (t) {
            // Some services prefix the type with a namespace and '#'.
            const char *hash = strrchr(t, '#');
            copy_utf8(type, sizeof(type), hash ? hash + 1 : t);
        }
        const char *m = json_str(root, "message");
        if (!m) {
            m = json_str(root, "Message");
        }
        if (m) {
            copy_utf8(msg, sizeof(msg), m);
        }
        cJSON_Delete(root);
    }

    hi_auth_result_t r = HI_AUTH_ERROR;
    if (!strcmp(type, "NotAuthorizedException")) {
        // Cognito answers a locked-out login with the same type.
        r = strstr(msg, "attempts exceeded") ? HI_AUTH_THROTTLED : HI_AUTH_REJECTED;
    } else if (!strcmp(type, "UserNotFoundException") || !strcmp(type, "UserNotConfirmedException") ||
               !strcmp(type, "PasswordResetRequiredException")) {
        r = HI_AUTH_REJECTED;
    } else if (!strcmp(type, "TooManyRequestsException") || !strcmp(type, "LimitExceededException") ||
               !strcmp(type, "TooManyFailedAttemptsException")) {
        r = HI_AUTH_THROTTLED;
    }

    if (err && err_len) {
        if (type[0]) {
            snprintf(err, err_len, "%s%s%s", type, msg[0] ? ": " : "", msg);
        } else {
            snprintf(err, err_len, "HTTP %d", http_status);
        }
    }
    return r;
}

hi_auth_result_t hi_cognito_parse_auth(int http_status, const char *body, hi_tokens_t *out, char *err,
                                       size_t err_len)
{
    memset(out, 0, sizeof(*out));
    if (http_status != 200) {
        return hi_cognito_error(http_status, body, err, err_len);
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (!root) {
        snprintf(err, err_len, "malformed sign-in reply");
        return HI_AUTH_ERROR;
    }
    hi_auth_result_t r = HI_AUTH_OK;
    const cJSON *ar = cJSON_GetObjectItemCaseSensitive(root, "AuthenticationResult");
    const char *access = cJSON_IsObject(ar) ? json_str(ar, "AccessToken") : NULL;
    const char *id = cJSON_IsObject(ar) ? json_str(ar, "IdToken") : NULL;
    if (!cJSON_IsObject(ar)) {
        const char *challenge = json_str(root, "ChallengeName");
        if (challenge) {
            snprintf(err, err_len, "sign-in needs %s", challenge);
            r = HI_AUTH_CHALLENGE;
        } else {
            snprintf(err, err_len, "no AuthenticationResult");
            r = HI_AUTH_ERROR;
        }
    } else if (!access || !id || !access[0] || !id[0]) {
        snprintf(err, err_len, "tokens missing in sign-in reply");
        r = HI_AUTH_ERROR;
    } else {
        out->access_token = dup_str(access);
        out->id_token = dup_str(id);
        const char *refresh = json_str(ar, "RefreshToken");
        if (refresh && refresh[0]) {
            out->refresh_token = dup_str(refresh);
        }
        double exp = 3600;
        json_number(cJSON_GetObjectItemCaseSensitive(ar, "ExpiresIn"), &exp);
        out->expires_in = exp > 0 && exp < 864000 ? (int32_t)exp : 3600;
        if (!out->access_token || !out->id_token || (refresh && refresh[0] && !out->refresh_token)) {
            hi_tokens_free(out);
            snprintf(err, err_len, "out of memory");
            r = HI_AUTH_ERROR;
        }
    }
    cJSON_Delete(root);
    return r;
}

bool hi_parse_get_user(const char *body, hi_identity_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (!root) {
        return false;
    }
    const cJSON *attr;
    cJSON_ArrayForEach(attr, cJSON_GetObjectItemCaseSensitive(root, "UserAttributes"))
    {
        const char *name = json_str(attr, "Name");
        const char *value = json_str(attr, "Value");
        if (!name || !value) {
            continue;
        }
        if (!strcmp(name, "custom:cognito_identity_id") && strlen(value) < sizeof(out->identity_id)) {
            strcpy(out->identity_id, value);
        } else if (!strcmp(name, "custom:host_identity_id") && strlen(value) < sizeof(out->host_identity_id)) {
            strcpy(out->host_identity_id, value);
        }
    }
    cJSON_Delete(root);
    return out->identity_id[0] != '\0';
}

bool hi_identity_is_host(const hi_identity_t *id)
{
    return id->identity_id[0] && !strcmp(id->identity_id, id->host_identity_id);
}

void hi_aws_creds_free(hi_aws_creds_t *c)
{
    if (!c) {
        return;
    }
    char *p[] = {c->access_key_id, c->secret_key, c->session_token};
    for (size_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) {
        if (p[i]) {
            memset(p[i], 0, strlen(p[i]));
            free(p[i]);
        }
    }
    memset(c, 0, sizeof(*c));
}

bool hi_parse_credentials(const char *body, hi_aws_creds_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (!root) {
        return false;
    }
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(root, "Credentials");
    const char *akid = json_str(c, "AccessKeyId");
    const char *secret = json_str(c, "SecretKey");
    const char *token = json_str(c, "SessionToken");
    bool ok = akid && secret && token && akid[0] && secret[0] && token[0];
    if (ok) {
        out->access_key_id = dup_str(akid);
        out->secret_key = dup_str(secret);
        out->session_token = dup_str(token);
        double exp = 0;
        if (json_number(cJSON_GetObjectItemCaseSensitive(c, "Expiration"), &exp) && exp > 0) {
            out->expiration = (int64_t)exp;
        }
        ok = out->access_key_id && out->secret_key && out->session_token;
        if (!ok) {
            hi_aws_creds_free(out);
        }
    }
    cJSON_Delete(root);
    return ok;
}

// ---- Device list ------------------------------------------------------------

int hi_parse_devices(const char *body, hi_thing_info_t *out, int max, int *skipped)
{
    if (skipped) {
        *skipped = 0;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (!root) {
        return -1;
    }
    const cJSON *things = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "results"), "Things");
    if (!cJSON_IsArray(things)) {
        cJSON_Delete(root);
        return -1;
    }
    int n = 0;
    const cJSON *t;
    cJSON_ArrayForEach(t, things)
    {
        if (n >= max) {
            break;
        }
        const char *thing = json_str(t, "ThingName");
        if (!thing || !thing[0] || strlen(thing) >= HI_THING_LEN || strchr(thing, '/') || strchr(thing, '+') ||
            strchr(thing, '#')) {
            if (skipped) {
                (*skipped)++; // can't be addressed in a topic
            }
            continue;
        }
        hi_thing_info_t *o = &out[n++];
        memset(o, 0, sizeof(*o));
        strcpy(o->thing, thing);
        copy_utf8(o->name, sizeof(o->name), json_str(t, "CustomDeviceName"));
        double type = 0;
        if (json_number(cJSON_GetObjectItemCaseSensitive(t, "DeviceType"), &type) && type > 0 && type < 1000) {
            o->type = (int)type;
        }
    }
    cJSON_Delete(root);
    return n;
}

kb_kind_t hi_kind_for_type(int type)
{
    switch (type) {
    case HI_TYPE_CLIMATE:
        return KB_KIND_CLIMATE;
    case HI_TYPE_DEHUMIDIFIER:
        return KB_KIND_DEHUMIDIFIER;
    case HI_TYPE_AIR_PURIFIER:
        return KB_KIND_AIR_PURIFIER;
    default:
        return KB_KIND_UNKNOWN;
    }
}

bool hi_type_supported(int type)
{
    return type == HI_TYPE_CLIMATE;
}

void hi_local_id(const char *thing, char out[HI_LOCAL_ID_MAX + 1])
{
    size_t n = strlen(thing);
    bool plain = n > 0 && n <= HI_LOCAL_ID_MAX;
    for (size_t i = 0; plain && i < n; i++) {
        char c = thing[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == ':' || c == '-')) {
            plain = false;
        }
        out[i] = c;
    }
    if (plain) {
        out[n] = '\0';
        return;
    }
    uint64_t h = 0xcbf29ce484222325ull; // FNV-1a, 64 bits
    for (const unsigned char *p = (const unsigned char *)thing; *p; p++) {
        h ^= *p;
        h *= 0x100000001b3ull;
    }
    snprintf(out, HI_LOCAL_ID_MAX + 1, "x%016" PRIx64, h);
}

// ---- MQTT -------------------------------------------------------------------

bool hi_topic(char *out, size_t len, const char *host_identity, const char *thing, const char *action,
              const char *dir)
{
    int n = snprintf(out, len, "%s/%s/%s/%s", host_identity, thing, action, dir);
    return n > 0 && (size_t)n < len;
}

bool hi_topic_filter(char *out, size_t len, const char *host_identity)
{
    int n = snprintf(out, len, "%s/+/+/response", host_identity);
    return n > 0 && (size_t)n < len;
}

bool hi_topic_parse(const char *topic, size_t topic_len, char *thing, size_t thing_len, char *action,
                    size_t action_len)
{
    const char *part[4];
    size_t plen[4];
    int n = 0;
    const char *start = topic;
    for (size_t i = 0; i <= topic_len; i++) {
        if (i == topic_len || topic[i] == '/') {
            if (n == 4) {
                return false;
            }
            part[n] = start;
            plen[n] = (size_t)(topic + i - start);
            n++;
            start = topic + i + 1;
        }
    }
    if (n != 4 || plen[3] != 8 || memcmp(part[3], "response", 8) != 0) {
        return false;
    }
    if (plen[1] == 0 || plen[1] >= thing_len || plen[2] == 0 || plen[2] >= action_len) {
        return false;
    }
    memcpy(thing, part[1], plen[1]);
    thing[plen[1]] = '\0';
    memcpy(action, part[2], plen[2]);
    action[plen[2]] = '\0';
    return true;
}

char *hi_request_payload(int64_t timestamp)
{
    cJSON *root = cJSON_CreateObject();
    if (root) {
        cJSON_AddNumberToObject(root, "Timestamp", (double)timestamp);
    }
    return print_and_free(root);
}

char *hi_control_payload(const char *thing, uint32_t task_id, int64_t timestamp, const char *field, int value)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    // Field order as the vendor's clients send it.
    cJSON *cond = cJSON_AddObjectToObject(root, "Condition");
    if (cond) {
        cJSON_AddStringToObject(cond, "ThingName", thing);
        cJSON_AddNumberToObject(cond, "Index", 0);
        cJSON *geo = cJSON_AddObjectToObject(cond, "Geofencing");
        if (geo) {
            cJSON_AddNullToObject(geo, "Arrive");
            cJSON_AddNullToObject(geo, "Leave");
        }
    }
    cJSON_AddNumberToObject(root, "TaskID", task_id);
    cJSON_AddNumberToObject(root, "Timestamp", (double)timestamp);
    cJSON_AddNumberToObject(root, field, value);
    return print_and_free(root);
}

int64_t hi_parse_task_id(const char *json, size_t len)
{
    cJSON *root = json ? cJSON_ParseWithLength(json, len) : NULL;
    double v = -1;
    if (!root || !json_number(cJSON_GetObjectItemCaseSensitive(root, "TaskID"), &v) || v < 0) {
        v = -1;
    }
    cJSON_Delete(root);
    return (int64_t)v;
}

// ---- Status -----------------------------------------------------------------

static const char *const s_status_names[HI_ST_COUNT] = {
    [HI_ST_SWITCH] = "Switch",
    [HI_ST_MODE] = "Mode",
    [HI_ST_SETPOINT] = "TemperatureSetting",
    [HI_ST_INDOOR_TEMP] = "IndoorTemperature",
    [HI_ST_HUMIDITY] = "IndoorHumidity",
    [HI_ST_PM25] = "PM25",
    [HI_ST_FAN] = "FanSpeed",
    [HI_ST_QUICK] = "QuickMode",
    [HI_ST_CLEAN_NOTIFICATION] = "CleanNotification",
    [HI_ST_CLEAN_SWITCH] = "CleanSwitch",
};

const char *hi_status_field_name(hi_status_field_t f)
{
    return (unsigned)f < HI_ST_COUNT ? s_status_names[f] : "";
}

bool hi_parse_status(const char *json, size_t len, hi_status_t *st)
{
    cJSON *root = json ? cJSON_ParseWithLength(json, len) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    for (int f = 0; f < HI_ST_COUNT; f++) {
        double v;
        if (json_number(cJSON_GetObjectItemCaseSensitive(root, s_status_names[f]), &v) && v > -1e6 && v < 1e6) {
            st->v[f] = (int32_t)lround(v);
            st->present |= 1u << f;
        }
    }
    cJSON_Delete(root);
    return true;
}

bool hi_parse_registration(const char *json, size_t len, hi_registration_t *reg)
{
    cJSON *root = json ? cJSON_ParseWithLength(json, len) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    double packed;
    if (json_number(cJSON_GetObjectItemCaseSensitive(root, "TemperatureSetting"), &packed) && packed > 0 &&
        packed < 65536) {
        // The range is packed into one number: minimum in the high byte, maximum in the low one.
        int v = (int)packed;
        int lo = (v >> 8) & 255, hi = v & 255;
        reg->range_valid = lo >= 5 && hi <= 45 && hi > lo;
        if (reg->range_valid) {
            reg->setpoint_min = (uint8_t)lo;
            reg->setpoint_max = (uint8_t)hi;
        }
    }
    const char *s = json_str(root, "Model");
    if (s && s[0]) {
        copy_utf8(reg->model, sizeof(reg->model), s);
    }
    s = json_str(root, "FirmwareVersion");
    if (s && s[0]) {
        copy_utf8(reg->firmware, sizeof(reg->firmware), s);
    }
    cJSON_Delete(root);
    return true;
}

int hi_mode_to_kb(int hi_mode)
{
    switch (hi_mode) {
    case HI_MODE_COOL:
        return KB_MODE_COOL;
    case HI_MODE_DRY:
        return KB_MODE_DRY;
    case HI_MODE_FAN:
        return KB_MODE_FAN;
    case HI_MODE_AUTO:
        return KB_MODE_AUTO;
    case HI_MODE_HEAT:
        return KB_MODE_HEAT;
    default:
        return -1;
    }
}

int hi_mode_from_kb(int kb_mode)
{
    switch (kb_mode) {
    case KB_MODE_COOL:
        return HI_MODE_COOL;
    case KB_MODE_DRY:
        return HI_MODE_DRY;
    case KB_MODE_FAN:
        return HI_MODE_FAN;
    case KB_MODE_AUTO:
        return HI_MODE_AUTO;
    case KB_MODE_HEAT:
        return HI_MODE_HEAT;
    default:
        return -1;
    }
}

static bool has(const hi_status_t *st, hi_status_field_t f)
{
    return (st->present >> f) & 1u;
}

static void setpoint_range(const hi_registration_t *reg, float *min, float *max)
{
    *min = 16;
    *max = 32;
    if (reg && reg->range_valid) {
        *min = reg->setpoint_min;
        *max = reg->setpoint_max;
    }
}

void hi_status_to_kb(const hi_status_t *st, const hi_registration_t *reg, bool host_account, kb_state_t *state,
                     kb_caps_t *caps)
{
    kb_state_init(state);
    kb_caps_init(caps);

    float min, max;
    setpoint_range(reg, &min, &max);
    caps->setpoint_min = min;
    caps->setpoint_max = max;
    caps->setpoint_step = 1;
    caps->modes = KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                  KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN);

    if (has(st, HI_ST_SWITCH)) {
        state->power = st->v[HI_ST_SWITCH] != 0;
    }
    if (has(st, HI_ST_MODE)) {
        int m = hi_mode_to_kb(st->v[HI_ST_MODE]);
        if (m >= 0) {
            state->mode = (uint8_t)m;
        }
    }
    if (has(st, HI_ST_SETPOINT)) {
        // One target for every mode. A value outside the range (some units
        // report one in fan mode) means there is none.
        float sp = (float)st->v[HI_ST_SETPOINT];
        if (sp >= min && sp <= max) {
            state->setpoint[KB_MODE_AUTO] = sp;
            state->setpoint[KB_MODE_COOL] = sp;
            state->setpoint[KB_MODE_HEAT] = sp;
        }
    }
    if (has(st, HI_ST_INDOOR_TEMP)) {
        caps->room_temp = true;
        int32_t t = st->v[HI_ST_INDOOR_TEMP];
        if (t > -50 && t < 100) {
            state->room_temp = (float)t;
        }
    }
    if (has(st, HI_ST_HUMIDITY)) {
        caps->humidity = true;
        int32_t h = st->v[HI_ST_HUMIDITY];
        if (h > 0 && h <= 100) {
            state->humidity = (float)h;
        }
    }
    if (has(st, HI_ST_PM25)) {
        caps->pm25 = true;
        int32_t p = st->v[HI_ST_PM25];
        if (p >= 0 && p < 1000) {
            state->pm25 = p;
        }
    }
    if (has(st, HI_ST_FAN)) {
        // The cloud's seven speeds (auto, silent, low, medium, high, rapid,
        // express) are kb_core's scale one to one.
        caps->fan_control = true;
        caps->fan_auto = true;
        caps->fan_quiet = true;
        caps->fan_levels = 5;
        int32_t f = st->v[HI_ST_FAN];
        if (f >= KB_FAN_AUTO && f <= KB_FAN_L5) {
            state->fan = (uint8_t)f;
        }
    }
    if (host_account && has(st, HI_ST_QUICK)) {
        caps->features |= KB_FEAT_POWERFUL;
        if (st->v[HI_ST_QUICK] != 0) {
            state->features |= KB_FEAT_POWERFUL;
        }
    }
}

// ---- Changes ----------------------------------------------------------------

int hi_change_to_controls(const kb_state_t *current, const kb_caps_t *caps, const kb_change_t *chg,
                          hi_control_t *out, int max)
{
    int n = 0;
#define ADD(f, val)                                                                                                    \
    do {                                                                                                               \
        if (n < max) {                                                                                                 \
            out[n].field = (f);                                                                                        \
            out[n].value = (val);                                                                                      \
            n++;                                                                                                       \
        }                                                                                                              \
    } while (0)

    bool power = (chg->mask & KB_CHG_POWER) != 0;
    if (power && chg->power) {
        ADD("Switch", 1);
    }
    int mode = current ? current->mode : KB_MODE_AUTO;
    if (chg->mask & KB_CHG_MODE) {
        int m = hi_mode_from_kb(chg->mode);
        if (m >= 0) {
            ADD("Mode", m);
            mode = chg->mode;
        }
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        // One target serves every mode, so a target meant for another mode
        // than the one the unit will be in is left alone, except in auto,
        // where both of HomeKit's thresholds are this one value.
        if (chg->setpoint_mode < 0 || chg->setpoint_mode == mode || mode == KB_MODE_AUTO) {
            kb_caps_t c;
            if (caps) {
                c = *caps;
            } else {
                kb_caps_init(&c);
            }
            c.setpoint_step = 1;
            ADD("TemperatureSetting", (int)lroundf(kb_caps_clamp_setpoint(&c, chg->setpoint)));
        }
    }
    if ((chg->mask & KB_CHG_FAN) && chg->fan <= KB_FAN_L5) {
        ADD("FanSpeed", chg->fan);
    }
    if ((chg->mask & KB_CHG_FEATURES) && (chg->feature_mask & KB_FEAT_POWERFUL) && caps &&
        (caps->features & KB_FEAT_POWERFUL)) {
        ADD("QuickMode", (chg->feature_values & KB_FEAT_POWERFUL) ? 1 : 0);
    }
    if (power && !chg->power) {
        ADD("Switch", 0);
    }
#undef ADD
    return n;
}

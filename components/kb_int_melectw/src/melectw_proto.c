// SPDX-License-Identifier: GPL-3.0-or-later

#include "melectw_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The setpoint range when a unit gives no lists.
#define SETPOINT_MIN 16.0f
#define SETPOINT_MAX 31.0f

// ACMode values in kb_mode_t order.
static const int AC_MODES[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = 0, [KB_MODE_COOL] = 1, [KB_MODE_HEAT] = 2, [KB_MODE_DRY] = 3, [KB_MODE_FAN] = 4,
};

static int kb_mode_of(int ac_mode)
{
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (AC_MODES[m] == ac_mode) {
            return m;
        }
    }
    return -1;
}

// ---- Reading -------------------------------------------------------------------

static const cJSON *item(const cJSON *o, const char *key)
{
    return cJSON_IsObject(o) ? cJSON_GetObjectItem(o, key) : NULL;
}

static const cJSON *array_or_null(const cJSON *v)
{
    return cJSON_IsArray(v) ? v : NULL;
}

static double number(const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        return v->valuedouble;
    }
    if (cJSON_IsString(v) && v->valuestring && v->valuestring[0]) {
        char *end;
        double d = strtod(v->valuestring, &end);
        return *end == '\0' ? d : NAN;
    }
    return NAN;
}

static int int_of(const cJSON *o, const char *key)
{
    double d = number(item(o, key));
    return isnan(d) || d < -1000000 || d > 1000000 ? -1 : (int)d;
}

static int bool_of(const cJSON *o, const char *key)
{
    const cJSON *v = item(o, key);
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v);
    }
    double d = number(v);
    return isnan(d) ? -1 : d != 0;
}

// A string or a number, as text.
static bool text_of(const cJSON *o, const char *key, char *out, size_t len)
{
    const cJSON *v = item(o, key);
    out[0] = '\0';
    if (cJSON_IsString(v) && v->valuestring) {
        size_t n = strlen(v->valuestring);
        if (n >= len) {
            return false;
        }
        memcpy(out, v->valuestring, n + 1);
        return n > 0;
    }
    if (cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble < 1e15) {
        snprintf(out, len, "%.0f", v->valuedouble);
        return true;
    }
    return false;
}

// A string that may be cut to fit.
static void copy_cut(const cJSON *o, const char *key, char *out, size_t len)
{
    const cJSON *v = item(o, key);
    out[0] = '\0';
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(out, len, "%s", v->valuestring);
    }
}

cJSON *me_reply_parse(const char *text, me_reply_t *out)
{
    memset(out, 0, sizeof(*out));
    out->success = true;
    cJSON *root = text ? cJSON_Parse(text) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    out->pascal = cJSON_GetObjectItemCaseSensitive(root, "Status") || cJSON_GetObjectItemCaseSensitive(root, "Data");
    const cJSON *st = item(root, "Status");
    if (cJSON_IsObject(st)) {
        out->has_status = true;
        int ok = bool_of(st, "Success");
        if (ok >= 0) {
            out->success = ok;
        }
        text_of(st, "Code", out->code, sizeof(out->code));
    }
    out->data = item(root, "Data");
    return root;
}

bool me_code_is_token(const char *code)
{
    return code && !strncmp(code, "401", 3);
}

bool me_refusal_no_family(int http_status, const char *code)
{
    return http_status == 403 && code && !strcmp(code, "40301");
}

// ---- Sign-in -------------------------------------------------------------------

static char *print_delete(cJSON *o)
{
    char *s = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return s;
}

char *me_login_body(const char *account, const char *password, const char *device_key, const char *version)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddNumberToObject(o, "brandType", ME_BRAND_TYPE);
    cJSON_AddNumberToObject(o, "loginType", 0); // phone number or email
    cJSON_AddStringToObject(o, "account", account ? account : "");
    cJSON_AddStringToObject(o, "password", password ? password : "");
    cJSON_AddStringToObject(o, "deviceKey", device_key ? device_key : "");
    cJSON_AddNumberToObject(o, "osType", 0);
    // The bridge names itself rather than pose as a phone.
    cJSON_AddStringToObject(o, "deviceModel", "KazeBridge32");
    cJSON_AddStringToObject(o, "deviceSystemVersion", version ? version : "");
    cJSON_AddStringToObject(o, "notifyToken", ""); // no push channel
    return print_delete(o);
}

char *me_refresh_body(const char *refresh_token, const char *device_key)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "refreshToken", refresh_token ? refresh_token : "");
    cJSON_AddStringToObject(o, "deviceKey", device_key ? device_key : "");
    return print_delete(o);
}

static char *dup_str(const cJSON *v)
{
    if (!cJSON_IsString(v) || !v->valuestring || !v->valuestring[0]) {
        return NULL;
    }
    size_t n = strlen(v->valuestring) + 1;
    char *s = malloc(n);
    if (s) {
        memcpy(s, v->valuestring, n);
    }
    return s;
}

bool me_parse_tokens(const cJSON *data, char **access, char **refresh)
{
    *access = dup_str(item(data, "AccessToken"));
    *refresh = dup_str(item(data, "RefreshToken"));
    if (!*access) {
        free(*refresh);
        *refresh = NULL;
        return false;
    }
    return true;
}

int me_parse_has_family(const cJSON *data)
{
    const cJSON *v = item(data, "HasGroup");
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : -1;
}

void me_uuid(const uint8_t random[16], char out[37])
{
    uint8_t b[16];
    memcpy(b, random, sizeof(b));
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40); // version 4
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80); // RFC 4122 variant
    snprintf(out, 37, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", b[0], b[1], b[2], b[3],
             b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

// ---- Device lists ------------------------------------------------------------------

int me_parse_devices(const cJSON *data, me_device_t *out, int max)
{
    const cJSON *list = data;
    if (cJSON_IsObject(data)) {
        // Tolerate the list one level down.
        list = NULL;
        for (const cJSON *c = data->child; c && !list; c = c->next) {
            if (cJSON_IsArray(c)) {
                list = c;
            }
        }
    }
    int n = 0;
    const cJSON *e;
    const cJSON *arr = array_or_null(list);
    cJSON_ArrayForEach(e, arr)
    {
        if (n >= max) {
            break;
        }
        me_device_t *d = &out[n];
        memset(d, 0, sizeof(*d));
        if (!text_of(e, "DeviceId", d->id, sizeof(d->id))) {
            continue;
        }
        copy_cut(e, "DeviceName", d->name, sizeof(d->name));
        d->status = int_of(e, "DeviceStatus");
        d->machine = int_of(e, "MachineType");
        n++;
    }
    return n;
}

void me_local_id(const char *device_id, char out[ME_LOCAL_ID_MAX + 1])
{
    char clean[ME_DEVICE_ID_LEN];
    size_t n = 0;
    for (const char *p = device_id ? device_id : ""; *p && n < sizeof(clean) - 1; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_') {
            clean[n++] = (char)tolower(c);
        }
    }
    clean[n] = '\0';
    if (n <= ME_LOCAL_ID_MAX) {
        memcpy(out, clean, n + 1);
        return;
    }
    // Too long: the start, then a hash of the whole id (FNV-1a).
    uint32_t h = 2166136261u;
    for (const char *p = device_id; *p; p++) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    snprintf(out, ME_LOCAL_ID_MAX + 1, "%.30s-%08x", clean, (unsigned)h);
}

// ---- Status ------------------------------------------------------------------------

void me_ac_init(me_ac_t *ac)
{
    memset(ac, 0, sizeof(*ac));
    ac->status = ac->mode = ac->wind = ac->auto_air = ac->dir = -1;
    ac->set_temp = NAN;
    ac->cool.min = ac->cool.max = ac->heat.min = ac->heat.max = ac->autom.min = ac->autom.max = NAN;
}

static me_range_t range_of(const cJSON *o, const char *key)
{
    me_range_t r = {NAN, NAN};
    const cJSON *e;
    const cJSON *arr = array_or_null(item(o, key));
    cJSON_ArrayForEach(e, arr)
    {
        double d = number(e);
        if (isnan(d) || d < 0 || d > 50) {
            continue;
        }
        if (isnan(r.min) || d < r.min) {
            r.min = (float)d;
        }
        if (isnan(r.max) || d > r.max) {
            r.max = (float)d;
        }
    }
    return r;
}

static int ints_of(const cJSON *o, const char *key, int *out, int max)
{
    int n = 0;
    const cJSON *e;
    const cJSON *arr = array_or_null(item(o, key));
    cJSON_ArrayForEach(e, arr)
    {
        double d = number(e);
        if (n < max && !isnan(d) && d >= 0 && d < 100) {
            out[n++] = (int)d;
        }
    }
    // Ascending, so a level's place in the list is its number.
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && out[j - 1] > out[j]; j--) {
            int t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    }
    return n;
}

bool me_parse_ac(const cJSON *data, me_ac_t *ac)
{
    me_ac_init(ac);
    if (!cJSON_IsObject(data)) {
        return false;
    }
    ac->status = int_of(data, "DeviceStatus");
    ac->mode = int_of(data, "ACMode");
    int modes[ME_LIST_MAX];
    int nm = ints_of(data, "ACModeList", modes, ME_LIST_MAX);
    for (int i = 0; i < nm; i++) {
        if (modes[i] < 8) {
            ac->mode_list |= (uint8_t)(1u << modes[i]);
        }
    }
    double t = number(item(data, "SetTemp"));
    if (!isnan(t) && t >= 5 && t <= 40) {
        ac->set_temp = (float)t;
    }
    ac->half = bool_of(data, "SupportsHalfDegree") == 1;
    ac->cool = range_of(data, "CoolingTempList");
    ac->heat = range_of(data, "HeatingTempList");
    ac->autom = range_of(data, "AutoTempList");
    ac->wind = int_of(data, "WindSpeedMode");
    ac->n_winds = ints_of(data, "WindSpeedModeList", ac->winds, ME_LIST_MAX);
    ac->auto_air = bool_of(data, "IsAutomaticAirVolume");
    ac->dir = int_of(data, "WindDirectionMode");
    ac->n_dirs = ints_of(data, "WindDirectionModeList", ac->dirs, ME_LIST_MAX);
    copy_cut(data, "DeviceName", ac->name, sizeof(ac->name));
    copy_cut(data, "DeviceCode", ac->model, sizeof(ac->model));
    return true;
}

static bool has_int(const int *list, int n, int v)
{
    for (int i = 0; i < n; i++) {
        if (list[i] == v) {
            return true;
        }
    }
    return false;
}

static bool has_swing(const me_ac_t *ac)
{
    return ac->n_dirs ? has_int(ac->dirs, ac->n_dirs, ME_DIR_SWING) : ac->dir >= 0;
}

static void widen(float *lo, float *hi, me_range_t r)
{
    if (!isnan(r.min) && (isnan(*lo) || r.min < *lo)) {
        *lo = r.min;
    }
    if (!isnan(r.max) && (isnan(*hi) || r.max > *hi)) {
        *hi = r.max;
    }
}

// The range every mode's list spans together, or the default.
static void union_range(const me_ac_t *ac, float *lo, float *hi)
{
    *lo = *hi = NAN;
    widen(lo, hi, ac->cool);
    widen(lo, hi, ac->heat);
    widen(lo, hi, ac->autom);
    if (isnan(*lo) || isnan(*hi) || *lo >= *hi) {
        *lo = SETPOINT_MIN;
        *hi = SETPOINT_MAX;
    }
}

void me_ac_to_kb(const me_ac_t *ac, kb_state_t *state, kb_caps_t *caps)
{
    kb_state_init(state);
    kb_caps_init(caps);
    caps->modes = 0;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (!ac->mode_list || (ac->mode_list & (1u << AC_MODES[m]))) {
            caps->modes |= (uint8_t)KB_MODE_BIT(m);
        }
    }
    state->power = ac->status == 1;
    int m = kb_mode_of(ac->mode);
    if (m >= 0) {
        state->mode = (uint8_t)m;
    }

    // One target for every mode but fan.
    if (!isnan(ac->set_temp)) {
        state->setpoint[KB_MODE_AUTO] = ac->set_temp;
        state->setpoint[KB_MODE_COOL] = ac->set_temp;
        state->setpoint[KB_MODE_HEAT] = ac->set_temp;
        state->setpoint[KB_MODE_DRY] = ac->set_temp;
    }
    union_range(ac, &caps->setpoint_min, &caps->setpoint_max);
    caps->setpoint_step = ac->half ? 0.5f : 1.0f;

    if (ac->n_winds) {
        caps->fan_control = true;
        caps->fan_levels = (uint8_t)(ac->n_winds < KB_FAN_MAX_LEVELS ? ac->n_winds : KB_FAN_MAX_LEVELS);
        for (int i = 0; i < caps->fan_levels; i++) {
            if (ac->winds[i] == ac->wind) {
                state->fan = KB_FAN_LEVEL(i + 1);
            }
        }
    }
    if (ac->auto_air >= 0) {
        caps->fan_control = true;
        caps->fan_auto = true;
        if (ac->auto_air == 1) {
            state->fan = KB_FAN_AUTO;
        }
    }
    if (has_swing(ac)) {
        caps->swing_v = true;
        state->swing_v = ac->dir == ME_DIR_SWING;
    }
    // No room temperature: the cloud keeps it per room, and only for rooms
    // with the platform's sensor hub.
}

// ---- Commands ------------------------------------------------------------------------

static me_range_t mode_range(const me_ac_t *ac, int kb_mode)
{
    me_range_t r = kb_mode == KB_MODE_COOL ? ac->cool
                   : kb_mode == KB_MODE_HEAT ? ac->heat
                   : kb_mode == KB_MODE_AUTO ? ac->autom
                                             : (me_range_t){NAN, NAN};
    if (isnan(r.min) || isnan(r.max) || r.min > r.max) {
        union_range(ac, &r.min, &r.max);
    }
    return r;
}

static float clamp_setpoint(const me_ac_t *ac, int kb_mode, float t)
{
    float step = ac->half ? 0.5f : 1.0f;
    float v = roundf(t / step) * step;
    me_range_t r = mode_range(ac, kb_mode);
    if (v < r.min) {
        v = r.min;
    }
    if (v > r.max) {
        v = r.max;
    }
    return v;
}

bool me_command_body(const char *device_id, const me_ac_t *ac, const kb_change_t *chg, int last_dir, char **body,
                     me_ac_t *after)
{
    *body = NULL;
    me_ac_t a = *ac;
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return false;
    }
    cJSON_AddStringToObject(o, "deviceId", device_id);
    int n = 0;
    if (chg->mask & KB_CHG_POWER) {
        cJSON_AddBoolToObject(o, "isPower", chg->power);
        a.status = chg->power ? 1 : 2;
        n++;
    }
    if ((chg->mask & KB_CHG_MODE) && chg->mode < KB_MODE_COUNT &&
        (!ac->mode_list || (ac->mode_list & (1u << AC_MODES[chg->mode])))) {
        cJSON_AddNumberToObject(o, "acMode", AC_MODES[chg->mode]);
        a.mode = AC_MODES[chg->mode];
        n++;
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        // One setpoint: written when the change is for the mode the unit is
        // in afterwards (or for whatever mode that is), never in fan mode.
        int m = kb_mode_of(a.mode);
        bool for_now = chg->setpoint_mode < 0 || chg->setpoint_mode == m || m == KB_MODE_AUTO || m < 0;
        if (m != KB_MODE_FAN && for_now) {
            float v = clamp_setpoint(ac, m, chg->setpoint);
            cJSON_AddNumberToObject(o, "setTemp", v);
            a.set_temp = v;
            n++;
        }
    }
    if (chg->mask & KB_CHG_FAN) {
        if (chg->fan == KB_FAN_AUTO) {
            if (ac->auto_air >= 0) {
                cJSON_AddBoolToObject(o, "isAutomaticAirVolume", true);
                a.auto_air = 1;
                n++;
            }
        } else if (ac->n_winds) {
            // Quiet is the lowest level; a level past the unit's is its highest.
            int k = chg->fan <= KB_FAN_QUIET ? 1 : chg->fan - KB_FAN_L1 + 1;
            if (k > ac->n_winds) {
                k = ac->n_winds;
            }
            cJSON_AddNumberToObject(o, "windSpeedMode", ac->winds[k - 1]);
            a.wind = ac->winds[k - 1];
            if (ac->auto_air >= 0) {
                cJSON_AddBoolToObject(o, "isAutomaticAirVolume", false);
                a.auto_air = 0;
            }
            n++;
        }
    }
    if ((chg->mask & KB_CHG_SWING_V) && has_swing(ac)) {
        int dir = ME_DIR_SWING;
        if (!chg->swing_v) {
            // Back to where the vane was before swinging, else automatic.
            bool ok = last_dir >= 0 && last_dir < ME_DIR_SWING &&
                      (!ac->n_dirs || has_int(ac->dirs, ac->n_dirs, last_dir));
            dir = ok ? last_dir : 0;
        }
        cJSON_AddNumberToObject(o, "windDirectionMode", dir);
        a.dir = dir;
        n++;
    }
    if (!n) {
        cJSON_Delete(o);
        if (after) {
            *after = a;
        }
        return true;
    }
    *body = print_delete(o);
    if (!*body) {
        return false;
    }
    if (after) {
        *after = a;
    }
    return true;
}

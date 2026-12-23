// SPDX-License-Identifier: GPL-3.0-or-later

#include "cc_proto.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "kb_crypto.h"
#include "kb_webauth.h"

// ---- Requests --------------------------------------------------------------

// The request key's fixed parts. The app fetches them since version 5; the
// values it gets are still the ones older versions had built in.
#define KEY_APP "Comfort Cloud"
#define KEY_SALT "521325fb2dd486bf4831b47644317fca"
#define KEY_INSERT "cfc"
#define KEY_INSERT_AT 9

static void to_hex(const uint8_t *in, size_t len, char *out)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        *out++ = hex[in[i] >> 4];
        *out++ = hex[in[i] & 15];
    }
    *out = '\0';
}

void cc_timestamp(int64_t unix_s, char out[CC_TIMESTAMP_LEN])
{
    time_t t = (time_t)unix_s;
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, CC_TIMESTAMP_LEN, "%Y-%m-%d %H:%M:%S", &tm);
}

bool cc_api_key(int64_t unix_s, const char *access_token, char out[CC_KEY_LEN])
{
    char ms[24];
    snprintf(ms, sizeof(ms), "%lld000", (long long)unix_s);
    size_t cap = sizeof(KEY_APP KEY_SALT) + sizeof(ms) + sizeof("Bearer ") + strlen(access_token);
    char *text = malloc(cap);
    if (!text) {
        return false;
    }
    int n = snprintf(text, cap, KEY_APP KEY_SALT "%sBearer %s", ms, access_token);
    uint8_t h[KB_SHA256_LEN];
    bool ok = kb_sha256(text, (size_t)n, h);
    memset(text, 0, cap);
    free(text);
    if (!ok) {
        return false;
    }
    char hex[2 * KB_SHA256_LEN + 1];
    to_hex(h, sizeof(h), hex);
    snprintf(out, CC_KEY_LEN, "%.*s" KEY_INSERT "%s", KEY_INSERT_AT, hex, hex + KEY_INSERT_AT);
    return true;
}

bool cc_local_id(const char *guid, char out[33])
{
    uint8_t h[KB_SHA256_LEN];
    if (!kb_sha256(guid, strlen(guid), h)) {
        return false;
    }
    to_hex(h, 16, out);
    return true;
}

bool cc_guid_ok(const char *guid)
{
    if (!guid || !guid[0] || strlen(guid) >= CC_GUID_LEN) {
        return false;
    }
    for (const char *p = guid; *p; p++) {
        if (*p < 0x20 || *p > 0x7e) {
            return false;
        }
    }
    return true;
}

const char *cc_guid_serial(const char *guid)
{
    const char *plus = strrchr(guid, '+');
    return plus && plus != guid && strlen(plus + 1) > 1 ? plus + 1 : guid;
}

bool cc_guid_path(const char *guid, bool slash_encoded, char *out, size_t cap)
{
    char g[CC_GUID_LEN];
    if (!cc_guid_ok(guid)) {
        return false;
    }
    snprintf(g, sizeof(g), "%s", guid);
    for (char *p = g; *p && !slash_encoded; p++) {
        if (*p == '/') {
            *p = 'f';
        }
    }
    return kb_wa_url_encode(g, out, cap);
}

bool cc_client_id_parse(const char *json, char *out, size_t cap)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "clientId"));
    bool ok = id && id[0] && strlen(id) < cap;
    // It becomes a header: nothing that would end one.
    for (const char *p = id; ok && *p; p++) {
        ok = *p > 0x20 && *p < 0x7f;
    }
    if (ok) {
        strcpy(out, id);
    }
    cJSON_Delete(root);
    return ok;
}

// ---- The app's version -----------------------------------------------------------

static bool version_split(const char *v, int part[3])
{
    if (!v || strlen(v) >= CC_VERSION_LEN) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        int digits = 0;
        part[i] = 0;
        for (; *v >= '0' && *v <= '9'; v++, digits++) {
            part[i] = part[i] * 10 + (*v - '0');
        }
        if (!digits || digits > 4 || *v != (i < 2 ? '.' : '\0')) {
            return false;
        }
        v++;
    }
    return true;
}

bool cc_version_ok(const char *v)
{
    int p[3];
    return version_split(v, p);
}

int cc_version_cmp(const char *a, const char *b)
{
    int x[3], y[3];
    bool xo = version_split(a, x), yo = version_split(b, y);
    if (!xo || !yo) {
        return (int)xo - (int)yo;
    }
    for (int i = 0; i < 3; i++) {
        if (x[i] != y[i]) {
            return x[i] < y[i] ? -1 : 1;
        }
    }
    return 0;
}

bool cc_version_parse(const char *json, char out[CC_VERSION_LEN])
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *app = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(root, "results"), 0);
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(app, "version"));
    bool ok = cc_version_ok(v);
    if (ok) {
        snprintf(out, CC_VERSION_LEN, "%s", v);
    }
    cJSON_Delete(root);
    return ok;
}

// ---- Fields ------------------------------------------------------------------------

// A number, whether the service writes it as one, as text or as a boolean.
static bool number_of(const cJSON *v, double *out)
{
    if (cJSON_IsNumber(v)) {
        *out = v->valuedouble;
        return !isnan(*out);
    }
    if (cJSON_IsBool(v)) {
        *out = cJSON_IsTrue(v) ? 1 : 0;
        return true;
    }
    if (cJSON_IsString(v) && v->valuestring[0]) {
        char *end;
        *out = strtod(v->valuestring, &end);
        return !*end && !isnan(*out);
    }
    return false;
}

static int int_of(const cJSON *o, const char *key)
{
    double d;
    if (!number_of(cJSON_GetObjectItemCaseSensitive(o, key), &d) || d < 0 || d > 1000000) {
        return -1;
    }
    return (int)d;
}

// Something the unit has or hasn't.
static int flag_of(const cJSON *o, const char *key)
{
    int v = int_of(o, key);
    return v < 0 ? -1 : v > 0;
}

// 126 stands for "no reading".
#define NO_TEMP 126.0

static float temp_of(const cJSON *o, const char *key)
{
    double d;
    if (!number_of(cJSON_GetObjectItemCaseSensitive(o, key), &d) || d >= NO_TEMP || d < -60) {
        return NAN;
    }
    return (float)d;
}

static void copy_str(char *out, size_t cap, const cJSON *o, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, key));
    size_t n = s ? strlen(s) : 0;
    if (n >= cap) {
        // Cut between characters, not inside one.
        n = cap - 1;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) {
            n--;
        }
    }
    if (n) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
}

// ---- Answers -----------------------------------------------------------------

cc_answer_t cc_answer(int status, const char *body, int *code)
{
    int c = 0;
    if (status >= 200 && status < 300) {
        *code = 0;
        return CC_ANS_OK;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    int v = int_of(root, "code");
    c = v > 0 ? v : 0;
    cJSON_Delete(root);
    *code = c;
    if (c == 4106 || (status == 401 && !c && body && strstr(body, "4106"))) {
        return CC_ANS_VERSION;
    }
    if (c == 4103) {
        return CC_ANS_TERMS;
    }
    if (status == 429 || c == 42901) {
        return CC_ANS_LIMIT;
    }
    if (c == 5005) {
        return CC_ANS_NO_ANSWER;
    }
    if (status == 401) {
        return CC_ANS_TOKEN;
    }
    if (status == 403 || status == 404) {
        // The gateway in front of the service answers without a number.
        return c ? CC_ANS_DENIED : CC_ANS_PATH;
    }
    return CC_ANS_TROUBLE;
}

// ---- Devices -------------------------------------------------------------------

void cc_ac_init(cc_ac_t *ac)
{
    *ac = (cc_ac_t){
        .operate = -1, .mode = -1, .last_mode = -1, .fan = -1, .eco = -1, .fan_auto = -1, .ud = -1, .lr = -1,
        .air_dir = -1, .nanoe = -1, .econavi = -1, .eco_func = -1, .iauto = -1,
        .set_temp = NAN, .inside = NAN, .outside = NAN,
        .has_auto = -1, .has_cool = -1, .has_heat = -1, .has_dry = -1, .has_fan = -1, .has_quiet = -1,
        .has_powerful = -1, .has_lr = -1, .has_nanoe = -1, .has_econavi = -1, .has_eco_func = -1,
        .fan_steps = -1, .fan_dirs = -1, .temp_unit = -1, .type = -1,
    };
}

// The fields a status and an entry of the device list share, from the
// object that holds "parameters".
static bool fields_of(const cJSON *o, cc_ac_t *ac)
{
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(o, "parameters");
    if (!cJSON_IsObject(p)) {
        return false;
    }
    ac->operate = int_of(p, "operate");
    ac->mode = int_of(p, "operationMode");
    ac->last_mode = int_of(p, "lastSettingMode");
    ac->fan = int_of(p, "fanSpeed");
    ac->eco = int_of(p, "ecoMode");
    ac->fan_auto = int_of(p, "fanAutoMode");
    ac->ud = int_of(p, "airSwingUD");
    ac->lr = int_of(p, "airSwingLR");
    ac->air_dir = int_of(p, "airDirection");
    ac->nanoe = int_of(p, "nanoe");
    ac->econavi = int_of(p, "ecoNavi");
    ac->eco_func = int_of(p, "ecoFunctionData");
    ac->iauto = int_of(p, "iAuto");
    ac->set_temp = temp_of(p, "temperatureSet");
    if (ac->set_temp <= 0) {
        ac->set_temp = NAN;
    }
    ac->inside = temp_of(p, "insideTemperature");
    ac->outside = temp_of(p, "outTemperature");

    ac->has_auto = flag_of(o, "autoMode");
    ac->has_cool = flag_of(o, "coolMode");
    ac->has_heat = flag_of(o, "heatMode");
    ac->has_dry = flag_of(o, "dryMode");
    ac->has_fan = flag_of(o, "fanMode");
    ac->has_quiet = flag_of(o, "quietMode");
    ac->has_powerful = flag_of(o, "powerfulMode");
    ac->has_lr = flag_of(o, "airSwingLR");
    ac->has_nanoe = flag_of(o, "nanoe");
    ac->has_econavi = flag_of(o, "ecoNavi");
    ac->has_eco_func = flag_of(o, "ecoFunction");
    ac->fan_steps = int_of(o, "fanSpeedMode");
    ac->fan_dirs = int_of(o, "fanDirectionMode");
    ac->temp_unit = int_of(o, "temperatureUnit");
    return true;
}

// deviceType values that aren't room or ducted air conditioners.
#define TYPE_HEAT_PUMP 2
#define TYPE_HOT_WATER 11
#define TYPE_SWING_BY_FLAG 7 // its flag alone tells about horizontal louvres

static bool is_ducted(int type)
{
    return type == 4 || type == 5 || type == 6 || type == 8 || type == 9 || type == 10;
}

static void device_of(const cJSON *o, cc_device_t *d)
{
    memset(d, 0, sizeof(*d));
    cc_ac_init(&d->st);
    copy_str(d->guid, sizeof(d->guid), o, "deviceGuid");
    copy_str(d->name, sizeof(d->name), o, "deviceName");
    copy_str(d->model, sizeof(d->model), o, "deviceModuleNumber");
    bool params = fields_of(o, &d->st);
    d->st.type = int_of(o, "deviceType");
    d->ac = params && d->st.type != TYPE_HEAT_PUMP && d->st.type != TYPE_HOT_WATER && flag_of(o, "dhwFlg") != 1;
}

int cc_devices_parse(const char *json, cc_device_t *out, int max, int *total)
{
    *total = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *groups = cJSON_GetObjectItemCaseSensitive(root, "groupList");
    if (!cJSON_IsArray(groups)) {
        cJSON_Delete(root);
        return -1;
    }
    int n = 0;
    const cJSON *g, *d;
    cJSON_ArrayForEach(g, groups)
    {
        const cJSON *list = cJSON_GetObjectItemCaseSensitive(g, "deviceList");
        if (!cJSON_IsArray(list)) {
            list = cJSON_GetObjectItemCaseSensitive(g, "deviceIdList");
        }
        cJSON_ArrayForEach(d, list)
        {
            const char *guid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "deviceGuid"));
            if (!cc_guid_ok(guid)) {
                continue;
            }
            (*total)++;
            if (n < max) {
                device_of(d, &out[n++]);
            }
        }
    }
    cJSON_Delete(root);
    return n;
}

bool cc_status_parse(const char *json, int type, cc_ac_t *out)
{
    cc_ac_init(out);
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    bool ok = cJSON_IsObject(root) && fields_of(root, out) && out->operate >= 0;
    double ms;
    if (ok && number_of(cJSON_GetObjectItemCaseSensitive(root, "timestamp"), &ms) && ms > 0) {
        out->stamp_ms = (int64_t)ms;
    }
    out->type = type;
    cJSON_Delete(root);
    return ok;
}

// ---- kb_core's climate kind ------------------------------------------------------

#define SET_MIN 16.0f
#define SET_MAX 30.0f
#define ECO_NORMAL 0
#define ECO_POWERFUL 1
#define ECO_QUIET 2
#define POS_MIDDLE 2 // the one position every source agrees on, for both louvres
#define POS_UD_SWING 5
#define POS_LR_NONE 6
#define FEAT_OFF 1
#define FEAT_ON 2

void cc_mem_init(cc_mem_t *m)
{
    *m = (cc_mem_t){.on_fan = -1, .on_eco = -1, .nanoe_on = 0, .pending = -1};
}

void cc_mem_seen(cc_mem_t *m, const cc_ac_t *ac)
{
    if (ac->operate == 1) {
        m->on_fan = ac->fan;
        m->on_eco = ac->eco;
        m->pending = -1;
    }
    if (ac->nanoe >= FEAT_ON) {
        m->nanoe_on = ac->nanoe;
    }
}

static bool vertical_moves(const cc_ac_t *ac)
{
    return ac->fan_auto == 0 || ac->fan_auto == 2 || ac->ud == POS_UD_SWING;
}

static bool horizontal_moves(const cc_ac_t *ac)
{
    return ac->fan_auto == 0 || ac->fan_auto == 3;
}

static bool has_horizontal(const cc_ac_t *ac)
{
    if (ac->has_lr != 1 || ac->lr == POS_LR_NONE || is_ducted(ac->type)) {
        return false;
    }
    return ac->type == TYPE_SWING_BY_FLAG || (ac->air_dir != 1 && ac->air_dir != 3);
}

static bool has_vertical(const cc_ac_t *ac)
{
    return !is_ducted(ac->type) || (ac->fan_dirs != 0 && ac->fan_dirs != 3);
}

static bool has_quiet(const cc_ac_t *ac)
{
    return ac->has_quiet == 1 && !is_ducted(ac->type);
}

static bool has_powerful(const cc_ac_t *ac)
{
    return ac->has_powerful == 1 && !is_ducted(ac->type);
}

static bool has_nanoe(const cc_ac_t *ac)
{
    // Without the status' flag (the device list has none on some units) the
    // value tells: 0 stands for none.
    return !is_ducted(ac->type) && (ac->has_nanoe == 1 || (ac->has_nanoe < 0 && ac->nanoe > 0));
}

// The two ways of saving energy: the newer one where the unit has it.
static bool eco_by_func(const cc_ac_t *ac)
{
    return ac->has_eco_func == 1 || (ac->has_eco_func < 0 && ac->eco_func > 0);
}

static bool eco_by_navi(const cc_ac_t *ac)
{
    return ac->has_econavi == 1 || (ac->has_econavi < 0 && ac->econavi > 0);
}

// The numbered fan levels of a unit: five, or three on some ducted ones,
// which use the service's 1, 3 and 5. None when the speed is fixed.
static int fan_levels(const cc_ac_t *ac)
{
    if (is_ducted(ac->type)) {
        return ac->fan_steps == 0 ? 0 : ac->fan_steps == 3 ? 3 : 5;
    }
    return 5;
}

static int mode_shown(const cc_ac_t *ac, int mode)
{
    switch (mode) {
    case CC_MODE_AUTO:
        // iAUTO-X runs as Auto also on units that have no Auto mode, which
        // only cool.
        return ac->has_auto == 0 && ac->has_cool != 0 ? KB_MODE_COOL : KB_MODE_AUTO;
    case CC_MODE_DRY:
    case CC_MODE_CLOTHES:
        return KB_MODE_DRY;
    case CC_MODE_COOL:
        return KB_MODE_COOL;
    case CC_MODE_HEAT:
        return KB_MODE_HEAT;
    case CC_MODE_FAN:
    case CC_MODE_NANOE:
        return KB_MODE_FAN;
    default:
        return -1;
    }
}

void cc_to_state(const cc_ac_t *ac, const cc_mem_t *m, kb_state_t *state)
{
    kb_state_init(state);
    state->power = ac->operate == 1;
    int mode = mode_shown(ac, !state->power && m && m->pending >= 0 ? m->pending : ac->mode);
    if (mode >= 0) {
        state->mode = (uint8_t)mode;
    }
    // One target for every mode but fan.
    state->setpoint[KB_MODE_AUTO] = state->setpoint[KB_MODE_COOL] = state->setpoint[KB_MODE_HEAT] =
        state->setpoint[KB_MODE_DRY] = ac->set_temp;
    state->room_temp = ac->inside;
    state->outdoor_temp = ac->outside;
    // The fan speed keeps its last value under Quiet, so that comes first.
    if (ac->eco == ECO_QUIET && ac->has_quiet != 0 && !is_ducted(ac->type)) {
        state->fan = KB_FAN_QUIET;
    } else if (ac->fan > 0) {
        int level = ac->fan > 5 ? 5 : ac->fan;
        state->fan = KB_FAN_LEVEL(fan_levels(ac) == 3 ? (level + 1) / 2 : level);
    }
    state->swing_v = vertical_moves(ac);
    state->swing_h = horizontal_moves(ac) && ac->has_lr != 0;
    if (ac->eco == ECO_POWERFUL) {
        state->features |= KB_FEAT_POWERFUL;
    }
    if (ac->nanoe >= FEAT_ON) {
        state->features |= KB_FEAT_NANOE;
    }
    if ((eco_by_func(ac) ? ac->eco_func : ac->econavi) >= FEAT_ON) {
        state->features |= KB_FEAT_ECONO;
    }
}

void cc_to_caps(const cc_ac_t *ac, kb_caps_t *caps)
{
    bool room = caps->room_temp, outdoor = caps->outdoor_temp;
    kb_caps_init(caps);
    caps->room_temp = room || !isnan(ac->inside);
    caps->outdoor_temp = outdoor || !isnan(ac->outside);
    static const uint8_t MODES[] = {KB_MODE_AUTO, KB_MODE_COOL, KB_MODE_HEAT, KB_MODE_DRY, KB_MODE_FAN};
    const int has[] = {ac->has_auto, ac->has_cool, ac->has_heat, ac->has_dry, ac->has_fan};
    bool told = false;
    for (int i = 0; i < 5; i++) {
        told = told || has[i] >= 0;
        if (has[i] == 1) {
            caps->modes |= (uint8_t)KB_MODE_BIT(MODES[i]);
        }
    }
    if (!told) {
        // A status without any of the flags: what every unit has.
        caps->modes = KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY);
    }
    caps->setpoint_min = SET_MIN;
    caps->setpoint_max = SET_MAX;
    caps->setpoint_step = 0.5f;
    caps->fan_levels = (uint8_t)fan_levels(ac);
    caps->fan_control = caps->fan_auto = caps->fan_levels > 0;
    caps->fan_quiet = has_quiet(ac);
    caps->swing_v = has_vertical(ac);
    caps->swing_h = has_horizontal(ac);
    if (has_powerful(ac)) {
        caps->features |= KB_FEAT_POWERFUL;
    }
    if (has_nanoe(ac)) {
        caps->features |= KB_FEAT_NANOE;
    }
    if (eco_by_func(ac) || eco_by_navi(ac)) {
        caps->features |= KB_FEAT_ECONO;
    }
}

// ---- Commands ------------------------------------------------------------------------

static int mode_for(uint8_t kb_mode)
{
    static const int8_t M[KB_MODE_COUNT] = {
        [KB_MODE_AUTO] = CC_MODE_AUTO, [KB_MODE_COOL] = CC_MODE_COOL, [KB_MODE_HEAT] = CC_MODE_HEAT,
        [KB_MODE_DRY] = CC_MODE_DRY,   [KB_MODE_FAN] = CC_MODE_FAN,
    };
    return kb_mode < KB_MODE_COUNT ? M[kb_mode] : -1;
}

static bool lacks_mode(const cc_ac_t *ac, int mode)
{
    int has = mode == CC_MODE_AUTO   ? ac->has_auto
              : mode == CC_MODE_COOL ? ac->has_cool
              : mode == CC_MODE_HEAT ? ac->has_heat
              : mode == CC_MODE_DRY  ? ac->has_dry
                                     : ac->has_fan;
    return has == 0;
}

static float snap_setpoint(float t)
{
    float v = roundf(t * 2) / 2;
    return v < SET_MIN ? SET_MIN : v > SET_MAX ? SET_MAX : v;
}

static void set_operate(cc_command_t *c, int v)
{
    c->after.operate = v;
    c->sent |= CC_P_OPERATE;
}

static void set_mode(cc_command_t *c, int mode)
{
    if (c->after.iauto == FEAT_ON) {
        // iAUTO-X stays on through a change of mode unless told otherwise.
        c->after.iauto = FEAT_OFF;
        c->sent |= CC_P_IAUTO;
    }
    c->after.mode = mode;
    c->after.last_mode = -1;
    c->sent |= CC_P_MODE;
}

static void set_fan(cc_command_t *c, int speed)
{
    c->after.fan = speed;
    c->sent |= CC_P_FAN;
}

static void set_eco(cc_command_t *c, int eco)
{
    c->after.eco = eco;
    c->sent |= CC_P_ECO;
}

static void change_fan(cc_command_t *c, const cc_ac_t *ac, uint8_t fan)
{
    int levels = fan_levels(ac);
    if (!levels) {
        return;
    }
    if (fan == KB_FAN_QUIET && ac->has_quiet != 0 && !is_ducted(ac->type)) {
        set_eco(c, ECO_QUIET);
        return;
    }
    int speed = 0;
    if (fan != KB_FAN_AUTO) {
        int level = fan <= KB_FAN_L1 ? 1 : fan - KB_FAN_L1 + 1;
        level = level > levels ? levels : level;
        speed = levels == 3 ? 2 * level - 1 : level;
    }
    // Quiet and Powerful end with the speed, or they would hide it.
    set_eco(c, ECO_NORMAL);
    set_fan(c, speed);
}

static void change_swing(cc_command_t *c, const cc_ac_t *ac, const kb_change_t *chg)
{
    bool cv = (chg->mask & KB_CHG_SWING_V) && has_vertical(ac);
    bool ch = (chg->mask & KB_CHG_SWING_H) && ac->has_lr != 0 && ac->lr != POS_LR_NONE && !is_ducted(ac->type);
    if (!cv && !ch) {
        return;
    }
    // One field says for both louvres which of them move.
    bool v = cv ? chg->swing_v : vertical_moves(ac), h = ch ? chg->swing_h : horizontal_moves(ac);
    if (!cv && ac->ud == POS_UD_SWING && ac->fan_auto != 0 && ac->fan_auto != 2) {
        v = false; // it swings by its position, which stays
    }
    c->after.fan_auto = v ? (h ? 0 : 2) : (h ? 3 : 1);
    c->sent |= CC_P_FAN_AUTO;
    if (cv && !v) {
        c->after.ud = POS_MIDDLE;
        c->sent |= CC_P_UD;
    } else if (cv && c->after.ud == POS_UD_SWING) {
        c->after.ud = POS_MIDDLE; // meaningless while it moves by itself
    }
    if (ch && !h) {
        c->after.lr = POS_MIDDLE;
        c->sent |= CC_P_LR;
    }
}

static void change_features(cc_command_t *c, const cc_ac_t *ac, const kb_change_t *chg)
{
    uint32_t on = chg->feature_values & chg->feature_mask;
    if ((chg->feature_mask & KB_FEAT_POWERFUL) && ac->has_powerful != 0 && !is_ducted(ac->type)) {
        if (on & KB_FEAT_POWERFUL) {
            set_eco(c, ECO_POWERFUL);
        } else if (c->after.eco == ECO_POWERFUL) {
            set_eco(c, ECO_NORMAL);
        }
    }
    if ((chg->feature_mask & KB_FEAT_NANOE) && has_nanoe(ac)) {
        c->after.nanoe = !(on & KB_FEAT_NANOE) ? FEAT_OFF : c->mem.nanoe_on ? c->mem.nanoe_on : FEAT_ON;
        c->sent |= CC_P_NANOE;
    }
    if (chg->feature_mask & KB_FEAT_ECONO) {
        int v = on & KB_FEAT_ECONO ? FEAT_ON : FEAT_OFF;
        if (eco_by_func(ac)) {
            c->after.eco_func = v;
            c->sent |= CC_P_ECO_FUNC;
        } else if (eco_by_navi(ac)) {
            c->after.econavi = v;
            c->sent |= CC_P_ECONAVI;
        }
    }
}

static char *command_body(const char *guid, const cc_command_t *c)
{
    const cc_ac_t *a = &c->after;
    const struct {
        uint32_t bit;
        const char *name;
        double value;
    } f[] = {
        {CC_P_OPERATE, "operate", a->operate},
        {CC_P_MODE, "operationMode", a->mode},
        {CC_P_IAUTO, "iAuto", a->iauto},
        {CC_P_TEMP, "temperatureSet", a->set_temp},
        {CC_P_FAN, "fanSpeed", a->fan},
        {CC_P_ECO, "ecoMode", a->eco},
        {CC_P_FAN_AUTO, "fanAutoMode", a->fan_auto},
        {CC_P_UD, "airSwingUD", a->ud},
        {CC_P_LR, "airSwingLR", a->lr},
        {CC_P_NANOE, "nanoe", a->nanoe},
        {CC_P_ECO_FUNC, "ecoFunctionData", a->eco_func},
        {CC_P_ECONAVI, "ecoNavi", a->econavi},
    };
    cJSON *o = cJSON_CreateObject();
    cJSON *p = o ? cJSON_AddObjectToObject(o, "parameters") : NULL;
    bool ok = p && cJSON_AddStringToObject(o, "deviceGuid", guid);
    for (size_t i = 0; ok && i < sizeof(f) / sizeof(f[0]); i++) {
        ok = !(c->sent & f[i].bit) || cJSON_AddNumberToObject(p, f[i].name, f[i].value);
    }
    char *text = ok ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return text;
}

bool cc_command(const char *guid, const cc_ac_t *ac, const cc_mem_t *m, const kb_change_t *chg, cc_command_t *c)
{
    memset(c, 0, sizeof(*c));
    c->after = *ac;
    c->mem = *m;
    bool is_on = ac->operate == 1;
    bool turns_on = (chg->mask & KB_CHG_POWER) && chg->power && !is_on;
    bool on_after = (chg->mask & KB_CHG_POWER) ? chg->power : is_on;

    if (chg->mask & KB_CHG_POWER) {
        set_operate(c, chg->power ? 1 : 0);
    }
    int mode = (chg->mask & KB_CHG_MODE) ? mode_for(chg->mode) : -1;
    if (mode >= 0 && lacks_mode(ac, mode)) {
        mode = -1;
    }
    if (mode >= 0 && !on_after) {
        c->mem.pending = mode; // sending it could start the unit
        mode = -1;
    } else if (on_after) {
        if (mode < 0 && c->mem.pending >= 0) {
            mode = c->mem.pending;
        }
        c->mem.pending = -1;
    }
    if (mode >= 0) {
        set_mode(c, mode);
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        // One setpoint: written when the change is for the mode the unit is
        // in afterwards (or for whatever mode that is), never in fan mode.
        int now = mode_shown(&c->after, c->mem.pending >= 0 ? c->mem.pending : c->after.mode);
        bool for_now = chg->setpoint_mode < 0 || chg->setpoint_mode == now || now == KB_MODE_AUTO || now < 0;
        if (now != KB_MODE_FAN && for_now) {
            c->after.set_temp = snap_setpoint(chg->setpoint);
            c->sent |= CC_P_TEMP;
        }
    }
    if (turns_on && m->on_fan >= 0 && fan_levels(ac)) {
        // The service forgets both when a unit is turned off. Powerful is
        // for the moment, so it doesn't come back.
        set_eco(c, m->on_eco == ECO_QUIET ? ECO_QUIET : ECO_NORMAL);
        set_fan(c, m->on_fan);
    }
    if (chg->mask & KB_CHG_FAN) {
        change_fan(c, ac, chg->fan);
    }
    change_swing(c, ac, chg);
    if (chg->mask & KB_CHG_FEATURES) {
        change_features(c, ac, chg);
    }

    if (c->after.operate == 1 || (c->sent & (CC_P_FAN | CC_P_ECO))) {
        c->mem.on_fan = c->after.fan;
        c->mem.on_eco = c->after.eco;
    }
    if (c->sent) {
        c->body = command_body(guid, c);
        return c->body != NULL;
    }
    return true;
}

void cc_overlay(cc_ac_t *ac, const cc_ac_t *sent, uint32_t fields)
{
#define LAY(bit, field)                                                                            \
    if (fields & (bit)) {                                                                          \
        ac->field = sent->field;                                                                   \
    }
    LAY(CC_P_OPERATE, operate)
    LAY(CC_P_MODE, mode)
    LAY(CC_P_MODE, last_mode)
    LAY(CC_P_TEMP, set_temp)
    LAY(CC_P_FAN, fan)
    LAY(CC_P_ECO, eco)
    LAY(CC_P_FAN_AUTO, fan_auto)
    LAY(CC_P_UD, ud)
    LAY(CC_P_LR, lr)
    LAY(CC_P_NANOE, nanoe)
    LAY(CC_P_ECONAVI, econavi)
    LAY(CC_P_ECO_FUNC, eco_func)
    LAY(CC_P_IAUTO, iauto)
#undef LAY
}

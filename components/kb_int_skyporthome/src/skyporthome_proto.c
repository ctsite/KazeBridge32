// SPDX-License-Identifier: GPL-3.0-or-later

#include "skyporthome_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

// The indoor units of the app, by the model the account's list gives them.
#define MODEL_MINI "DENEB"

#define VANE_SWING 15
#define FAN_CODE_AUTO 10
#define FAN_CODE_QUIET 11
#define FAN_CODE_L1 3                   // 3 to 7: five levels
#define FAN_LEVELS 5

// iduOperatingMode in kb_mode_t order. 4 isn't used.
static const int MODE_CODE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = 3, [KB_MODE_COOL] = 2, [KB_MODE_HEAT] = 1, [KB_MODE_DRY] = 5, [KB_MODE_FAN] = 0,
};

// The temperatures Daikin's units take, by mode.
static const struct {
    float min, max;
} RANGE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = {18, 30}, [KB_MODE_COOL] = {18, 32}, [KB_MODE_HEAT] = {10, 30},
};

typedef enum { T_BOOL, T_INT, T_TEMP } type_t;

static const struct {
    const char *key;
    type_t type;
} SETTINGS[SK_SETTINGS] = {
    [SK_POWER] = {"iduOnOff", T_BOOL},
    [SK_MODE] = {"iduOperatingMode", T_INT},
    [SK_ECONO] = {"iduEconoModeSetting", T_BOOL},
    [SK_POWERFUL] = {"oduPowerfulOperationRequest", T_BOOL},
    [SK_SETPOINT + KB_MODE_AUTO] = {"iduAutoSetpoint", T_TEMP},
    [SK_SETPOINT + KB_MODE_COOL] = {"iduCoolSetpoint", T_TEMP},
    [SK_SETPOINT + KB_MODE_HEAT] = {"iduHeatSetpoint", T_TEMP},
    [SK_FAN + KB_MODE_AUTO] = {"iduAutoFanSpeed", T_INT},
    [SK_FAN + KB_MODE_COOL] = {"iduCoolFanSpeed", T_INT},
    [SK_FAN + KB_MODE_HEAT] = {"iduHeatFanSpeed", T_INT},
    [SK_FAN + KB_MODE_DRY] = {"iduDryFanSpeed", T_INT},
    [SK_FAN + KB_MODE_FAN] = {"iduFanModeFanSpeed", T_INT},
    [SK_VANE_V + KB_MODE_AUTO] = {"iduAutoAirDirectionUpDown", T_INT},
    [SK_VANE_V + KB_MODE_COOL] = {"iduCoolAirDirectionUpDown", T_INT},
    [SK_VANE_V + KB_MODE_HEAT] = {"iduHeatAirDirectionUpDown", T_INT},
    [SK_VANE_V + KB_MODE_DRY] = {"iduDryAirDirectionUpDown", T_INT},
    [SK_VANE_V + KB_MODE_FAN] = {"iduFanAirDirectionUpDown", T_INT},
    [SK_VANE_H + KB_MODE_AUTO] = {"iduAutoAirDirectionLeftRight", T_INT},
    [SK_VANE_H + KB_MODE_COOL] = {"iduCoolAirDirectionLeftRight", T_INT},
    [SK_VANE_H + KB_MODE_HEAT] = {"iduHeatAirDirectionLeftRight", T_INT},
    [SK_VANE_H + KB_MODE_DRY] = {"iduDryAirDirectionLeftRight", T_INT},
    [SK_VANE_H + KB_MODE_FAN] = {"iduFanAirDirectionLeftRight", T_INT},
};

// ---- Reading -------------------------------------------------------------------

static const cJSON *item(const cJSON *o, const char *key)
{
    return cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, key) : NULL;
}

static float number(const cJSON *o, const char *key, float lo, float hi)
{
    const cJSON *v = item(o, key);
    return cJSON_IsNumber(v) && v->valuedouble >= lo && v->valuedouble <= hi ? (float)v->valuedouble : NAN;
}

// Copy a text, cut between characters when it is too long.
static void text(const cJSON *o, const char *key, char *out, size_t cap)
{
    const char *s = cJSON_GetStringValue(item(o, key));
    size_t n = s ? strlen(s) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)s[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    if (n) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
}

// Versions come as "3_2_0".
static void version(const cJSON *o, const char *key, char *out, size_t cap)
{
    text(o, key, out, cap);
    for (char *p = out; *p; p++) {
        if (*p == '_') {
            *p = '.';
        }
    }
}

// ---- Answers -------------------------------------------------------------------

sk_answer_t sk_answer(int status, const char *body, char why[SK_WHY_LEN])
{
    why[0] = '\0';
    if (status >= 200 && status < 300) {
        return SK_ANSWER_OK;
    }
    cJSON *o = body ? cJSON_Parse(body) : NULL;
    const char *m = cJSON_GetStringValue(item(o, "message"));
    size_t n = 0;
    for (; m && *m && n < SK_WHY_LEN - 1; m++) {
        if (*m >= ' ' && *m < 0x7F) {
            why[n++] = *m;
        }
    }
    why[n] = '\0';
    cJSON_Delete(o);
    static const struct {
        const char *word;
        sk_answer_t means;
    } WORDS[] = {
        {"NotAuthorized", SK_ANSWER_REFUSED},   {"UserNotFound", SK_ANSWER_REFUSED},
        {"TooManyRequests", SK_ANSWER_LIMITED}, {"LimitExceeded", SK_ANSWER_LIMITED},
        {"PasswordReset", SK_ANSWER_APP},       {"UserNotConfirmed", SK_ANSWER_APP},
        {"Offline", SK_ANSWER_OFFLINE},
    };
    for (size_t i = 0; i < sizeof(WORDS) / sizeof(WORDS[0]) && status < 500; i++) {
        if (strstr(why, WORDS[i].word)) {
            return WORDS[i].means;
        }
    }
    return status == 401                                     ? SK_ANSWER_REFUSED
           : status == 429                                   ? SK_ANSWER_LIMITED
           : status >= 400 && status < 500 && status != 408 ? SK_ANSWER_UNCLEAR
                                                             : SK_ANSWER_DOWN;
}

// ---- Sign-in -------------------------------------------------------------------

// Both the bodies and the answers hold secrets: nothing of them stays in
// memory that is given back.
static void wipe_delete(cJSON *o)
{
    cJSON *e;
    cJSON_ArrayForEach(e, o)
    {
        if (cJSON_IsString(e)) {
            memset(e->valuestring, 0, strlen(e->valuestring));
        }
    }
    cJSON_Delete(o);
}

static char *two(const char *k1, const char *v1, const char *k2, const char *v2)
{
    cJSON *o = cJSON_CreateObject();
    char *s = NULL;
    if (cJSON_AddStringToObject(o, k1, v1 ? v1 : "") && cJSON_AddStringToObject(o, k2, v2 ? v2 : "")) {
        // Room for every character escaped, so that no smaller buffer is
        // filled and left behind.
        s = cJSON_PrintBuffered(o, (int)(6 * (strlen(v1 ? v1 : "") + strlen(v2 ? v2 : "")) + 128), false);
    }
    wipe_delete(o);
    return s;
}

char *sk_login_body(const char *email, const char *password)
{
    return two("email", email, "password", password);
}

char *sk_renew_body(const char *email, const char *refresh)
{
    return two("email", email, "refreshToken", refresh);
}

static char *dup_text(const cJSON *v)
{
    const char *s = cJSON_GetStringValue(v);
    size_t n = s ? strlen(s) : 0;
    char *d = n ? malloc(n + 1) : NULL;
    if (d) {
        memcpy(d, s, n + 1);
    }
    return d;
}

bool sk_parse_tokens(const char *body, sk_tokens_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *o = body ? cJSON_Parse(body) : NULL;
    out->access = dup_text(item(o, "accessToken"));
    if (out->access) {
        out->refresh = dup_text(item(o, "refreshToken"));
        float s = number(o, "accessTokenExpiresIn", 60, 86400);
        out->seconds = isnan(s) ? 3600 : (int)s;
    }
    wipe_delete(o);
    return out->access != NULL;
}

// ---- The account's list ----------------------------------------------------------

bool sk_id_ok(const char *id)
{
    size_t n = id ? strlen(id) : 0;
    if (!n || n >= SK_CLOUD_ID_LEN) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_') {
            return false;
        }
    }
    return true;
}

int sk_parse_devices(const char *body, sk_device_t *out, int max, int *total)
{
    cJSON *list = body ? cJSON_Parse(body) : NULL;
    int n = 0;
    *total = 0;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(list);
        return -1;
    }
    const cJSON *e;
    cJSON_ArrayForEach(e, list)
    {
        const char *id = cJSON_GetStringValue(item(e, "id"));
        if (!sk_id_ok(id)) {
            continue;
        }
        (*total)++;
        if (n >= max) {
            continue;
        }
        sk_device_t *d = &out[n++];
        memset(d, 0, sizeof(*d));
        strcpy(d->id, id);
        text(e, "name", d->name, sizeof(d->name));
        text(e, "model", d->model, sizeof(d->model));
        version(e, "firmwareVersion", d->firmware, sizeof(d->firmware));
        d->mini = !strcmp(d->model, MODEL_MINI);
    }
    cJSON_Delete(list);
    return n;
}

void sk_local_of_cloud(const char *cloud_id, char out[SK_LOCAL_ID_LEN])
{
    size_t n = 0;
    for (const char *p = cloud_id; *p && n < 32; p++) {
        if (isalnum((unsigned char)*p)) {
            out[n++] = (char)tolower((unsigned char)*p);
        }
    }
    out[n] = '\0';
}

// ---- A unit ----------------------------------------------------------------------

static void mac_of(const cJSON *o, sk_unit_t *u)
{
    const char *s = cJSON_GetStringValue(item(o, "adptMACaddress"));
    char hex[13];
    int n = 0;
    for (; s && *s; s++) {
        if (isxdigit((unsigned char)*s) && n < 12) {
            hex[n++] = (char)tolower((unsigned char)*s);
        } else if (*s != ':' && *s != '-') {
            return;
        }
    }
    hex[n] = '\0';
    if (n != 12 || !strcmp(hex, "000000000000") || !strcmp(hex, "ffffffffffff")) {
        return;
    }
    strcpy(u->local, hex);
    snprintf(u->mac, sizeof(u->mac), "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", hex, hex + 2, hex + 4, hex + 6, hex + 8,
             hex + 10);
}

bool sk_parse_unit(const char *body, sk_unit_t *u)
{
    memset(u, 0, sizeof(*u));
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    const cJSON *o = root;
    if (!item(o, SETTINGS[SK_POWER].key) && item(root, "data")) {
        o = item(root, "data"); // as in the list of all units' readings
    }
    if (!cJSON_IsBool(item(o, SETTINGS[SK_POWER].key)) || !cJSON_IsNumber(item(o, SETTINGS[SK_MODE].key))) {
        cJSON_Delete(root);
        return false;
    }
    for (int i = 0; i < SK_SETTINGS; i++) {
        if (!SETTINGS[i].key) {
            continue;
        }
        if (SETTINGS[i].type == T_BOOL) {
            const cJSON *v = item(o, SETTINGS[i].key);
            if (cJSON_IsBool(v)) {
                u->set.has |= SK_BIT(i);
                u->set.v[i] = cJSON_IsTrue(v);
            }
            continue;
        }
        float v = number(o, SETTINGS[i].key, 0, SETTINGS[i].type == T_TEMP ? 50 : 255);
        if (!isnan(v)) {
            u->set.has |= SK_BIT(i);
            u->set.v[i] = v;
        }
    }
    // A sensor without a value reads 127.5, 65535 or 655350.
    u->room = number(o, "iduRoomTemp", -40, 80);
    u->humidity = number(o, "iduRoomHum", 0, 100);
    u->outdoor = number(o, "oduOutdoorTemp", -60, 80);
    const cJSON *active = item(o, "iduThermoState");
    u->active = cJSON_IsBool(active) ? cJSON_IsTrue(active) : -1;
    mac_of(o, u);
    text(o, "adptDeviceName", u->name, sizeof(u->name));
    version(o, "adptSWversion", u->firmware, sizeof(u->firmware));
    text(o, "iduErrorCode", u->fault, sizeof(u->fault));
    if (!strcmp(u->fault, "00-00")) {
        u->fault[0] = '\0';
    }
    cJSON_Delete(root);
    return true;
}

static bool has(const sk_unit_t *u, int setting)
{
    return u->set.has & SK_BIT(setting);
}

static bool on(const sk_unit_t *u, int setting)
{
    return has(u, setting) && u->set.v[setting] != 0;
}

static int mode_of(const sk_unit_t *u)
{
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (has(u, SK_MODE) && (int)u->set.v[SK_MODE] == MODE_CODE[m]) {
            return m;
        }
    }
    return -1;
}

void sk_memory_init(sk_memory_t *m)
{
    memset(m, -1, sizeof(*m));
}

bool sk_remember(sk_memory_t *m, const sk_unit_t *u)
{
    for (int axis = 0; axis < 2; axis++) {
        for (int i = 0; i < KB_MODE_COUNT; i++) {
            int s = (axis ? SK_VANE_H : SK_VANE_V) + i;
            if (has(u, s) && u->set.v[s] != VANE_SWING && u->set.v[s] <= INT8_MAX) {
                m->vane[axis][i] = (int8_t)u->set.v[s];
            }
        }
    }
    int mode = mode_of(u);
    if (!on(u, SK_POWER) || mode < 0 || mode == m->mode) {
        return false;
    }
    m->mode = (int8_t)mode;
    return true;
}

int sk_mode(const sk_unit_t *u, const sk_memory_t *m)
{
    int mode = mode_of(u);
    if (!on(u, SK_POWER) && (mode < 0 || mode == KB_MODE_AUTO) && m->mode >= 0) {
        return m->mode;
    }
    return mode < 0 ? KB_MODE_AUTO : mode;
}

static uint8_t fan_of(float code)
{
    int c = (int)code;
    return c == FAN_CODE_QUIET                                   ? KB_FAN_QUIET
           : c >= FAN_CODE_L1 && c < FAN_CODE_L1 + FAN_LEVELS ? KB_FAN_LEVEL(c - FAN_CODE_L1 + 1)
                                                                 : KB_FAN_AUTO;
}

// The unit gives no list of its modes: each has settings of its own, which
// a unit without the mode is taken not to have.
static bool has_mode(const sk_unit_t *u, int m)
{
    return has(u, (m == KB_MODE_DRY || m == KB_MODE_FAN ? SK_FAN : SK_SETPOINT) + m);
}

void sk_unit_to_kb(const sk_unit_t *u, const sk_memory_t *mem, bool cool_only, kb_state_t *state, kb_caps_t *caps)
{
    kb_state_init(state);
    kb_caps_init(caps);
    float lo = NAN, hi = NAN;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (has(u, SK_SETPOINT + m)) {
            state->setpoint[m] = u->set.v[SK_SETPOINT + m];
        }
        if (!has_mode(u, m) || (cool_only && (m == KB_MODE_HEAT || m == KB_MODE_AUTO))) {
            continue;
        }
        caps->modes |= (uint8_t)KB_MODE_BIT(m);
        if (RANGE[m].max > 0) {
            lo = isnan(lo) || RANGE[m].min < lo ? RANGE[m].min : lo;
            hi = isnan(hi) || RANGE[m].max > hi ? RANGE[m].max : hi;
        }
        caps->fan_control |= has(u, SK_FAN + m);
        caps->swing_v |= has(u, SK_VANE_V + m);
        caps->swing_h |= has(u, SK_VANE_H + m);
    }
    if (!isnan(lo)) {
        caps->setpoint_min = lo;
        caps->setpoint_max = hi;
    }
    caps->setpoint_step = 0.5f;
    if (caps->fan_control) {
        caps->fan_auto = caps->fan_quiet = true;
        caps->fan_levels = FAN_LEVELS;
    }
    caps->features = (has(u, SK_ECONO) ? KB_FEAT_ECONO : 0) | (has(u, SK_POWERFUL) ? KB_FEAT_POWERFUL : 0);

    int mode = sk_mode(u, mem);
    state->power = on(u, SK_POWER);
    state->mode = (uint8_t)mode;
    if (has(u, SK_FAN + mode)) {
        state->fan = fan_of(u->set.v[SK_FAN + mode]);
    }
    state->swing_v = has(u, SK_VANE_V + mode) && u->set.v[SK_VANE_V + mode] == VANE_SWING;
    state->swing_h = has(u, SK_VANE_H + mode) && u->set.v[SK_VANE_H + mode] == VANE_SWING;
    state->features = (on(u, SK_ECONO) ? KB_FEAT_ECONO : 0) | (on(u, SK_POWERFUL) ? KB_FEAT_POWERFUL : 0);
    state->compressor = u->active < 0 ? KB_COMPRESSOR_UNKNOWN
                        : u->active   ? KB_COMPRESSOR_RUNNING
                                      : KB_COMPRESSOR_STOPPED;
    state->room_temp = u->room;
    state->humidity = u->humidity;
    state->outdoor_temp = u->outdoor;
    caps->room_temp = !isnan(u->room);
    caps->humidity = !isnan(u->humidity);
    caps->outdoor_temp = !isnan(u->outdoor);
}

// ---- Commands ----------------------------------------------------------------------

static void put(const sk_unit_t *u, sk_settings_t *w, int setting, float v)
{
    if (has(u, setting)) {
        w->has |= SK_BIT(setting);
        w->v[setting] = v;
    }
}

sk_plan_t sk_plan(const sk_unit_t *u, const sk_memory_t *mem, const kb_change_t *chg, sk_settings_t *w)
{
    memset(w, 0, sizeof(*w));
    int mode = sk_mode(u, mem);
    if (chg->mask & KB_CHG_MODE) {
        if (chg->mode >= KB_MODE_COUNT || !has_mode(u, chg->mode)) {
            return SK_PLAN_NO_MODE;
        }
        mode = chg->mode;
        put(u, w, SK_MODE, MODE_CODE[mode]);
    }
    if (chg->mask & KB_CHG_POWER) {
        put(u, w, SK_POWER, chg->power);
        // Switched off, the unit's mode reads auto, so it is sent along with
        // the power, as the app does.
        if (chg->power && !on(u, SK_POWER) && mem->mode >= 0) {
            put(u, w, SK_MODE, MODE_CODE[mode]);
        }
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int m = chg->setpoint_mode >= 0 && chg->setpoint_mode < KB_MODE_COUNT ? chg->setpoint_mode : mode;
        if (RANGE[m].max > 0) {
            float v = roundf(chg->setpoint * 2) / 2;
            put(u, w, SK_SETPOINT + m, fminf(fmaxf(v, RANGE[m].min), RANGE[m].max));
        }
    }
    if (chg->mask & KB_CHG_FAN) {
        int level = chg->fan - KB_FAN_L1;
        put(u, w, SK_FAN + mode, chg->fan == KB_FAN_AUTO    ? FAN_CODE_AUTO
                                 : chg->fan == KB_FAN_QUIET ? FAN_CODE_QUIET
                                                            : FAN_CODE_L1 + (level < FAN_LEVELS ? level : FAN_LEVELS - 1));
    }
    for (int axis = 0; axis < 2; axis++) {
        if (!(chg->mask & (axis ? KB_CHG_SWING_H : KB_CHG_SWING_V))) {
            continue;
        }
        // Stopping puts the vane back where it stood, or at 0, its value in
        // the modes where nobody has moved it.
        int still = mem->vane[axis][mode] >= 0 ? mem->vane[axis][mode] : 0;
        put(u, w, (axis ? SK_VANE_H : SK_VANE_V) + mode, (axis ? chg->swing_h : chg->swing_v) ? VANE_SWING : still);
    }
    if (chg->mask & KB_CHG_FEATURES) {
        static const struct {
            uint32_t bit;
            int setting, other;
        } F[] = {{KB_FEAT_ECONO, SK_ECONO, SK_POWERFUL}, {KB_FEAT_POWERFUL, SK_POWERFUL, SK_ECONO}};
        for (int i = 0; i < 2; i++) {
            bool want = chg->feature_values & F[i].bit;
            if (!(chg->feature_mask & F[i].bit) || (want && F[i].bit == KB_FEAT_ECONO && mode == KB_MODE_FAN)) {
                continue; // Econo isn't offered in fan mode
            }
            put(u, w, F[i].setting, want);
            if (want) {
                put(u, w, F[i].other, 0); // the unit keeps one of the two
            }
        }
    }
    return w->has ? SK_PLAN_OK : SK_PLAN_NOTHING;
}

bool sk_write_body(const sk_settings_t *w, char *out, size_t cap)
{
    size_t n = 0;
    for (int i = 0; i < SK_SETTINGS; i++) {
        if (!(w->has & SK_BIT(i)) || !SETTINGS[i].key) {
            continue;
        }
        char v[16];
        if (SETTINGS[i].type == T_BOOL) {
            strcpy(v, w->v[i] != 0 ? "true" : "false");
        } else {
            snprintf(v, sizeof(v), "%g", (double)w->v[i]);
        }
        int k = snprintf(out + n, cap - n, "%c\"%s\":%s", n ? ',' : '{', SETTINGS[i].key, v);
        if (k < 0 || (size_t)k >= cap - n) {
            return false;
        }
        n += (size_t)k;
    }
    if (!n || n + 2 > cap) {
        return false;
    }
    strcpy(out + n, "}");
    return true;
}

void sk_lay(const sk_settings_t *w, sk_settings_t *over)
{
    for (int i = 0; i < SK_SETTINGS; i++) {
        if (w->has & SK_BIT(i)) {
            over->has |= SK_BIT(i);
            over->v[i] = w->v[i];
        }
    }
}

void sk_sent(sk_unit_t *u, sk_memory_t *m, const sk_settings_t *w, sk_settings_t *pending)
{
    sk_lay(w, &u->set);
    sk_lay(w, pending);
    int mode = mode_of(u);
    if ((w->has & SK_BIT(SK_MODE)) && mode >= 0) {
        m->mode = (int8_t)mode;
    }
    if (!on(u, SK_POWER)) {
        pending->has &= ~SK_BIT(SK_MODE); // it reads auto whatever was written
    }
}

bool sk_shown(const sk_settings_t *w, const sk_settings_t *read)
{
    for (int i = 0; i < SK_SETTINGS; i++) {
        if ((w->has & SK_BIT(i)) && (!(read->has & SK_BIT(i)) || read->v[i] != w->v[i])) {
            return false;
        }
    }
    return true;
}

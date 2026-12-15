// SPDX-License-Identifier: GPL-3.0-or-later
//
// BRP069 family codec: control info to state, full-state writes, the
// half-degree retry, special modes.

#include "daikin_brp069_codec.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// Setpoints strictly between these are valid in cool, heat and auto alike,
// so a half degree refused in there is refused for being a half degree.
#define WHOLE_RETRY_MIN 18.0f
#define WHOLE_RETRY_MAX 30.0f

// No range metadata on these units: the limits of the remotes.
#define SETPOINT_MIN 10.0f
#define SETPOINT_MAX 32.0f

typedef struct {
    const char *wire;
    int mode;
} mode_map_t;

// BRP069: 0/1/7 auto, 2 dry, 3 cool, 4 heat, 6 fan.
static const mode_map_t BRP069_MODES[] = {
    {"0", KB_MODE_AUTO}, {"1", KB_MODE_AUTO}, {"7", KB_MODE_AUTO}, {"2", KB_MODE_DRY},
    {"3", KB_MODE_COOL}, {"4", KB_MODE_HEAT}, {"6", KB_MODE_FAN},
};
// AirBase: 0 fan, 1 heat, 2 cool, 3 auto, 7 dry.
static const mode_map_t AIRBASE_MODES[] = {
    {"0", KB_MODE_FAN}, {"1", KB_MODE_HEAT}, {"2", KB_MODE_COOL}, {"3", KB_MODE_AUTO}, {"7", KB_MODE_DRY},
};

// What a mode is written as (the first match above is not always it).
static const char *const BRP069_WRITE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "0", [KB_MODE_COOL] = "3", [KB_MODE_HEAT] = "4", [KB_MODE_DRY] = "2", [KB_MODE_FAN] = "6",
};
static const char *const AIRBASE_WRITE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "3", [KB_MODE_COOL] = "2", [KB_MODE_HEAT] = "1", [KB_MODE_DRY] = "7", [KB_MODE_FAN] = "0",
};

// Per-mode setpoint memory keys; fan mode has none.
static const char *const BRP069_SP_KEY[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "dt1", [KB_MODE_COOL] = "dt3", [KB_MODE_HEAT] = "dt4", [KB_MODE_DRY] = "dt2", [KB_MODE_FAN] = NULL,
};
static const char *const AIRBASE_SP_KEY[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "dt3", [KB_MODE_COOL] = "dt2", [KB_MODE_HEAT] = "dt1", [KB_MODE_DRY] = "dt7", [KB_MODE_FAN] = NULL,
};

// Special modes in control info `adv`, '/'-joined ("2/13").
#define ADV_POWERFUL "2"
#define ADV_ECONO "12"
#define ADV_STREAMER "13"

int brp_mode_from_wire(brp_dialect_t d, const char *code)
{
    if (!code) {
        return -1;
    }
    const mode_map_t *map = d == BRP_AIRBASE ? AIRBASE_MODES : BRP069_MODES;
    size_t n = d == BRP_AIRBASE ? sizeof(AIRBASE_MODES) / sizeof(AIRBASE_MODES[0])
                                : sizeof(BRP069_MODES) / sizeof(BRP069_MODES[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(map[i].wire, code) == 0) {
            return map[i].mode;
        }
    }
    return -1;
}

const char *brp_mode_to_wire(brp_dialect_t d, int mode)
{
    if (mode < 0 || mode >= KB_MODE_COUNT) {
        return NULL;
    }
    return d == BRP_AIRBASE ? AIRBASE_WRITE[mode] : BRP069_WRITE[mode];
}

const char *brp_setpoint_key(brp_dialect_t d, int mode)
{
    if (mode < 0 || mode >= KB_MODE_COUNT) {
        return NULL;
    }
    return d == BRP_AIRBASE ? AIRBASE_SP_KEY[mode] : BRP069_SP_KEY[mode];
}

static char flag_of(const dk_kv_t *a, const dk_kv_t *b, const char *key)
{
    const char *v = a ? dk_kv_get(a, key) : NULL;
    if (!v && b) {
        v = dk_kv_get(b, key);
    }
    return v && v[0] ? v[0] : 0;
}

void brp_static_from(brp_dialect_t d, const dk_kv_t *basic, const dk_kv_t *model, brp_static_t *s)
{
    memset(s, 0, sizeof(*s));
    const char *mac = basic ? dk_kv_get(basic, "mac") : NULL;
    if (mac) {
        int n = 0;
        bool bad = false;
        for (const char *p = mac; *p; p++) {
            char c = *p;
            if (c == ':' || c == '-') {
                continue;
            }
            bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (!hex || n >= 12) {
                bad = true;
                break;
            }
            s->mac[n++] = (char)(c >= 'A' && c <= 'F' ? c - 'A' + 'a' : c);
        }
        s->mac[bad || n != 12 ? 0 : 12] = '\0';
    }
    const char *ver = basic ? dk_kv_get(basic, "ver") : NULL;
    snprintf(s->firmware, sizeof(s->firmware), "%s", ver ? ver : "");
    for (char *p = s->firmware; *p; p++) {
        if (*p == '_') {
            *p = '.';
        }
    }
    const char *m = model ? dk_kv_get(model, "model") : NULL;
    if (m && m[0] && strcmp(m, "NOTSUPPORT") != 0) {
        snprintf(s->model, sizeof(s->model), "%s", m);
    } else if (d == BRP_AIRBASE) {
        snprintf(s->model, sizeof(s->model), "AirBase BRP15B61");
    } else {
        const char *type = basic ? dk_kv_get(basic, "type") : NULL;
        snprintf(s->model, sizeof(s->model), "%s", type ? type : "");
    }
    const char *led = basic ? dk_kv_get(basic, "led") : NULL;
    s->led_known = led != NULL;
    s->led_on = led && strcmp(led, "1") == 0;
    // AirBase flags live in model_info on the units known so far, in
    // basic_info or control info on others.
    s->en_frate = flag_of(model, basic, "en_frate");
    s->en_linear_zone = flag_of(model, basic, "en_linear_zone");
    s->en_frate_auto = flag_of(model, basic, "en_frate_auto");
    s->frate_steps = flag_of(model, basic, "frate_steps");
}

static char airbase_flag(const brp_static_t *s, const dk_kv_t *ctrl, char known, const char *key)
{
    (void)s;
    return known ? known : flag_of(ctrl, NULL, key);
}

static bool airbase_fan_control(const brp_static_t *s, const dk_kv_t *ctrl)
{
    return airbase_flag(s, ctrl, s->en_frate, "en_frate") != '0' &&
           airbase_flag(s, ctrl, s->en_linear_zone, "en_linear_zone") != '1';
}

static bool airbase_fan_auto(const brp_static_t *s, const dk_kv_t *ctrl)
{
    return airbase_fan_control(s, ctrl) && airbase_flag(s, ctrl, s->en_frate_auto, "en_frate_auto") != '0';
}

static int airbase_levels(const brp_static_t *s, const dk_kv_t *ctrl)
{
    return airbase_flag(s, ctrl, s->frate_steps, "frate_steps") == '2' ? 2 : 3;
}

static bool adv_has(const char *adv, const char *code)
{
    if (!adv) {
        return false;
    }
    size_t n = strlen(code);
    const char *p = adv;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == n && strncmp(p, code, n) == 0) {
            return true;
        }
        if (!slash) {
            break;
        }
        p = slash + 1;
    }
    return false;
}

uint32_t brp_features(const dk_kv_t *ctrl, const brp_static_t *s)
{
    uint32_t f = 0;
    // Units whose control info has `adv` take the special modes (model
    // info's en_spmode is not reliable).
    if (dk_kv_get(ctrl, "adv")) {
        f |= KB_FEAT_ECONO | KB_FEAT_POWERFUL | KB_FEAT_STREAMER;
    }
    if (s->led_known) {
        f |= KB_FEAT_LED;
    }
    return f;
}

static uint8_t fan_from_ctrl(brp_dialect_t d, const dk_kv_t *ctrl, const brp_static_t *s)
{
    const char *rate = dk_kv_get(ctrl, "f_rate");
    if (d == BRP_AIRBASE) {
        if (dk_kv_is(ctrl, "f_auto", "1") || !rate) {
            return KB_FAN_AUTO;
        }
        int levels = airbase_levels(s, ctrl);
        if (strcmp(rate, "1") == 0) {
            return KB_FAN_LEVEL(1);
        }
        if (strcmp(rate, "3") == 0) {
            return KB_FAN_LEVEL(2);
        }
        if (strcmp(rate, "5") == 0) {
            return KB_FAN_LEVEL(levels);
        }
        return KB_FAN_AUTO;
    }
    if (!rate) {
        return KB_FAN_AUTO;
    }
    if (strcmp(rate, "A") == 0) {
        return KB_FAN_AUTO;
    }
    if (strcmp(rate, "B") == 0) {
        return KB_FAN_QUIET;
    }
    if (rate[0] >= '3' && rate[0] <= '7' && rate[1] == '\0') {
        return KB_FAN_LEVEL(rate[0] - '2');
    }
    return KB_FAN_AUTO;
}

void brp_fill(brp_dialect_t d, const dk_kv_t *ctrl, const dk_kv_t *sensor, const brp_static_t *s, brp_step_t step,
              bool *seen_running, kb_state_t *st, kb_caps_t *caps)
{
    kb_caps_init(caps);
    caps->modes = KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                  KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN);
    if (d == BRP_AIRBASE) {
        caps->fan_control = airbase_fan_control(s, ctrl);
        caps->fan_auto = airbase_fan_auto(s, ctrl);
        caps->fan_quiet = false;
        caps->fan_levels = caps->fan_control ? (uint8_t)airbase_levels(s, ctrl) : 0;
        // Ducted: the firmware echoes f_dir but has no vanes.
        caps->swing_v = false;
        caps->swing_h = false;
    } else {
        caps->fan_control = dk_kv_get(ctrl, "f_rate") != NULL;
        caps->fan_auto = caps->fan_control;
        caps->fan_quiet = caps->fan_control;
        caps->fan_levels = caps->fan_control ? 5 : 0;
        caps->swing_v = dk_kv_get(ctrl, "f_dir_ud") || dk_kv_get(ctrl, "f_dir");
        caps->swing_h = dk_kv_get(ctrl, "f_dir_lr") || dk_kv_get(ctrl, "f_dir");
    }
    caps->setpoint_min = SETPOINT_MIN;
    caps->setpoint_max = SETPOINT_MAX;
    caps->setpoint_step = step == BRP_STEP_WHOLE ? 1.0f : 0.5f;
    caps->features = brp_features(ctrl, s);

    st->power = dk_kv_is(ctrl, "pow", "1");
    int mode = brp_mode_from_wire(d, dk_kv_get(ctrl, "mode"));
    st->mode = mode >= 0 ? (uint8_t)mode : KB_MODE_AUTO;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        const char *key = brp_setpoint_key(d, m);
        float v;
        st->setpoint[m] = key && dk_kv_num(ctrl, key, &v) ? v : NAN;
    }
    float v;
    if (mode >= 0 && brp_setpoint_key(d, mode) && dk_kv_num(ctrl, "stemp", &v)) {
        st->setpoint[mode] = v;
    }
    st->fan = fan_from_ctrl(d, ctrl, s);
    if (d == BRP_AIRBASE) {
        st->swing_v = false;
        st->swing_h = false;
    } else {
        const char *ud = dk_kv_get(ctrl, "f_dir_ud");
        const char *lr = dk_kv_get(ctrl, "f_dir_lr");
        const char *dir = dk_kv_get(ctrl, "f_dir");
        st->swing_v = ud ? strcmp(ud, "S") == 0 : (dir && (strcmp(dir, "1") == 0 || strcmp(dir, "3") == 0));
        st->swing_h = lr ? strcmp(lr, "S") == 0 : (dir && (strcmp(dir, "2") == 0 || strcmp(dir, "3") == 0));
    }

    st->room_temp = sensor && dk_kv_num(sensor, "htemp", &v) ? v : NAN;
    caps->room_temp = !isnan(st->room_temp);
    st->humidity = sensor && dk_kv_num(sensor, "hhum", &v) ? v : NAN;
    caps->humidity = !isnan(st->humidity);
    st->outdoor_temp = sensor && dk_kv_num(sensor, "otemp", &v) ? v : NAN;
    caps->outdoor_temp = d == BRP_AIRBASE ? !isnan(st->outdoor_temp) : (sensor && dk_kv_get(sensor, "otemp"));

    // Only "stopped" is reported: nothing says whether the outdoor unit
    // runs for another indoor unit.
    st->compressor = KB_COMPRESSOR_UNKNOWN;
    if (sensor && dk_kv_num(sensor, "cmpfreq", &v)) {
        if (v > 0) {
            *seen_running = true;
        } else if (v == 0 && *seen_running) {
            st->compressor = KB_COMPRESSOR_STOPPED;
        }
    }

    const char *adv = dk_kv_get(ctrl, "adv");
    uint32_t f = 0;
    if (adv_has(adv, ADV_POWERFUL)) {
        f |= KB_FEAT_POWERFUL;
    }
    if (adv_has(adv, ADV_ECONO)) {
        f |= KB_FEAT_ECONO;
    }
    if (adv_has(adv, ADV_STREAMER)) {
        f |= KB_FEAT_STREAMER;
    }
    if (s->led_on) {
        f |= KB_FEAT_LED;
    }
    st->features = f;
    st->power_w = NAN;
}

// ---- Parameters ------------------------------------------------------------------

void brp_params_set(brp_params_t *p, const char *key, const char *val)
{
    for (int i = 0; i < p->n; i++) {
        if (strcmp(p->key[i], key) == 0) {
            snprintf(p->val[i], sizeof(p->val[i]), "%s", val);
            return;
        }
    }
    if (p->n >= BRP_PARAM_MAX) {
        return;
    }
    snprintf(p->key[p->n], sizeof(p->key[p->n]), "%s", key);
    snprintf(p->val[p->n], sizeof(p->val[p->n]), "%s", val);
    p->n++;
}

const char *brp_params_get(const brp_params_t *p, const char *key)
{
    for (int i = 0; i < p->n; i++) {
        if (strcmp(p->key[i], key) == 0) {
            return p->val[i];
        }
    }
    return NULL;
}

void brp_format_setpoint(float t, bool whole, char *out, size_t cap)
{
    float step = whole ? 1.0f : 0.5f;
    // Rounded half up, like the remotes and the reference behaviour.
    float v = floorf(t / step + 0.5f) * step;
    snprintf(out, cap, "%.1f", (double)v);
}

static void note(char *why, size_t why_len, const char *text)
{
    if (!why || !why_len) {
        return;
    }
    size_t n = strlen(why);
    if (n && n + 2 < why_len) {
        strcat(why, "; ");
        n += 2;
    }
    if (n < why_len) {
        snprintf(why + n, why_len - n, "%s", text);
    }
}

int brp_overrides(brp_dialect_t d, const dk_kv_t *ctrl, const brp_static_t *s, brp_step_t step, const kb_change_t *chg,
                  brp_params_t *ovr, char *why, size_t why_len)
{
    memset(ovr, 0, sizeof(*ovr));
    char text[64];
    int unit_mode = brp_mode_from_wire(d, dk_kv_get(ctrl, "mode"));
    int mode = unit_mode;

    if (chg->mask & KB_CHG_POWER) {
        brp_params_set(ovr, "pow", chg->power ? "1" : "0");
    }
    if (chg->mask & KB_CHG_MODE) {
        const char *w = brp_mode_to_wire(d, chg->mode);
        if (!w) {
            note(why, why_len, "unknown mode");
        } else {
            brp_params_set(ovr, "mode", w);
            mode = chg->mode;
            // Choosing a mode switches the unit on, as the reference
            // behaviour does, unless the change says otherwise.
            if (!(chg->mask & KB_CHG_POWER)) {
                brp_params_set(ovr, "pow", "1");
            }
        }
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int m = chg->setpoint_mode >= 0 ? chg->setpoint_mode : mode;
        if (m != mode) {
            // Only the setpoint of the mode the unit runs in can be set.
            snprintf(text, sizeof(text), "the %s setpoint can only be set in %s mode", kb_mode_name((kb_mode_t)m),
                     kb_mode_name((kb_mode_t)m));
            note(why, why_len, text);
        } else if (!brp_setpoint_key(d, m)) {
            snprintf(text, sizeof(text), "the unit has no %s setpoint", kb_mode_name((kb_mode_t)m));
            note(why, why_len, text);
        } else {
            char sp[16];
            brp_format_setpoint(chg->setpoint, step == BRP_STEP_WHOLE, sp, sizeof(sp));
            brp_params_set(ovr, "stemp", sp);
        }
    }
    if (chg->mask & KB_CHG_FAN) {
        if (d == BRP_AIRBASE) {
            if (!airbase_fan_control(s, ctrl)) {
                note(why, why_len, "the fan speed is fixed on this unit");
            } else if (chg->fan == KB_FAN_AUTO) {
                if (!airbase_fan_auto(s, ctrl)) {
                    note(why, why_len, "the unit has no automatic fan speed");
                } else {
                    // The current base rate stays; only the flag goes up.
                    brp_params_set(ovr, "f_auto", "1");
                }
            } else {
                int levels = airbase_levels(s, ctrl);
                int level = chg->fan == KB_FAN_QUIET ? 1 : chg->fan - KB_FAN_L1 + 1;
                const char *rate = level <= 1 ? "1" : (levels == 2 || level >= 3) ? "5" : "3";
                brp_params_set(ovr, "f_rate", rate);
                brp_params_set(ovr, "f_auto", "0");
            }
        } else if (!dk_kv_get(ctrl, "f_rate")) {
            note(why, why_len, "the fan speed can't be set on this unit");
        } else {
            static const char *const RATE[] = {"A", "B", "3", "4", "5", "6", "7"};
            if (chg->fan < sizeof(RATE) / sizeof(RATE[0])) {
                brp_params_set(ovr, "f_rate", RATE[chg->fan]);
            }
        }
    }
    if (chg->mask & (KB_CHG_SWING_V | KB_CHG_SWING_H)) {
        const char *ud = dk_kv_get(ctrl, "f_dir_ud");
        const char *lr = dk_kv_get(ctrl, "f_dir_lr");
        const char *dir = dk_kv_get(ctrl, "f_dir");
        bool v = (chg->mask & KB_CHG_SWING_V) ? chg->swing_v
                 : ud                         ? strcmp(ud, "S") == 0
                                              : (dir && (strcmp(dir, "1") == 0 || strcmp(dir, "3") == 0));
        bool h = (chg->mask & KB_CHG_SWING_H) ? chg->swing_h
                 : lr                         ? strcmp(lr, "S") == 0
                                              : (dir && (strcmp(dir, "2") == 0 || strcmp(dir, "3") == 0));
        if (d == BRP_AIRBASE) {
            note(why, why_len, "the unit has no swing");
        } else if (ud || lr) {
            brp_params_set(ovr, "f_dir_ud", v ? "S" : "0");
            brp_params_set(ovr, "f_dir_lr", h ? "S" : "0");
        } else if (dir) {
            char val[4];
            snprintf(val, sizeof(val), "%d", (v ? 1 : 0) + (h ? 2 : 0));
            brp_params_set(ovr, "f_dir", val);
        } else {
            note(why, why_len, "the unit has no swing");
        }
    }
    if (chg->mask & KB_CHG_TARGET_HUMIDITY) {
        note(why, why_len, "the unit has no target humidity");
    }
    return ovr->n;
}

// A value of the merged state: the override, else the per-mode memory,
// else the current control info.
static const char *merged(brp_dialect_t d, const dk_kv_t *ctrl, const brp_params_t *ovr, const char *key)
{
    const char *v = brp_params_get(ovr, key);
    if (v) {
        return v;
    }
    const char *mode = brp_params_get(ovr, "mode");
    if (!mode) {
        mode = dk_kv_get(ctrl, "mode");
    }
    static const struct {
        const char *key;
        const char *prefix;
    } MEMORY[] = {{"stemp", "dt"}, {"shum", "dh"}, {"f_rate", "dfr"}};
    for (unsigned i = 0; mode && i < sizeof(MEMORY) / sizeof(MEMORY[0]); i++) {
        if (strcmp(key, MEMORY[i].key) == 0) {
            char mk[12];
            snprintf(mk, sizeof(mk), "%s%s", MEMORY[i].prefix, mode);
            const char *m = dk_kv_get(ctrl, mk);
            if (m) {
                return m;
            }
        }
    }
    if (d == BRP_AIRBASE && mode && strcmp(key, "f_auto") == 0 && dk_kv_get(ctrl, "f_auto") &&
        !brp_params_get(ovr, "f_rate")) {
        char mk[12];
        snprintf(mk, sizeof(mk), "auto%s", mode);
        const char *m = dk_kv_get(ctrl, mk);
        if (m) {
            return m;
        }
    }
    return dk_kv_get(ctrl, key);
}

int brp_build(brp_dialect_t d, const dk_kv_t *ctrl, const brp_params_t *ovr, brp_params_t *params)
{
    memset(params, 0, sizeof(*params));
    if (!dk_kv_get(ctrl, "pow") || !dk_kv_get(ctrl, "mode") || !dk_kv_get(ctrl, "stemp")) {
        return -1;
    }
    if (d == BRP_AIRBASE) {
        // The AirBase firmware wants exactly this set on every call.
        const char *v;
        brp_params_set(params, "f_airside", (v = merged(d, ctrl, ovr, "f_airside")) ? v : "0");
        brp_params_set(params, "f_auto", (v = merged(d, ctrl, ovr, "f_auto")) ? v : "0");
        brp_params_set(params, "f_dir", (v = merged(d, ctrl, ovr, "f_dir")) ? v : "0");
        char rate[2] = {'1', '\0'};
        v = merged(d, ctrl, ovr, "f_rate");
        if (v && v[0]) {
            rate[0] = v[0];
        }
        brp_params_set(params, "f_rate", rate);
        brp_params_set(params, "lpw", "");
        brp_params_set(params, "mode", merged(d, ctrl, ovr, "mode"));
        brp_params_set(params, "pow", merged(d, ctrl, ovr, "pow"));
        brp_params_set(params, "shum", (v = merged(d, ctrl, ovr, "shum")) ? v : "--");
        brp_params_set(params, "stemp", merged(d, ctrl, ovr, "stemp"));
        return 0;
    }
    static const char *const BASE[] = {"pow", "mode", "stemp", "shum"};
    for (unsigned i = 0; i < sizeof(BASE) / sizeof(BASE[0]); i++) {
        const char *v = merged(d, ctrl, ovr, BASE[i]);
        if (v) {
            brp_params_set(params, BASE[i], v);
        }
    }
    // Only echo the fan and vane fields the unit reports.
    if (dk_kv_get(ctrl, "f_rate")) {
        brp_params_set(params, "f_rate", merged(d, ctrl, ovr, "f_rate"));
    }
    if (dk_kv_get(ctrl, "f_dir_ud") && dk_kv_get(ctrl, "f_dir_lr")) {
        brp_params_set(params, "f_dir_ud", merged(d, ctrl, ovr, "f_dir_ud"));
        brp_params_set(params, "f_dir_lr", merged(d, ctrl, ovr, "f_dir_lr"));
    } else if (dk_kv_get(ctrl, "f_dir")) {
        brp_params_set(params, "f_dir", merged(d, ctrl, ovr, "f_dir"));
    }
    return 0;
}

int brp_query(const brp_params_t *p, char *out, size_t cap)
{
    if (!cap) {
        return -1;
    }
    out[0] = '\0';
    for (int i = 0; i < p->n; i++) {
        if (!dk_query_append(out, cap, p->key[i], p->val[i])) {
            return -1;
        }
    }
    return (int)strlen(out);
}

static bool is_half(float t)
{
    float f = t - floorf(t);
    return fabsf(f - 0.5f) < 0.01f;
}

bool brp_may_retry_whole(brp_dialect_t d, const dk_kv_t *ctrl, const brp_params_t *ovr, brp_step_t step)
{
    float target, current;
    int mode = brp_mode_from_wire(d, dk_kv_get(ctrl, "mode"));
    return step != BRP_STEP_HALF && ovr->n == 1 && dk_parse_num(brp_params_get(ovr, "stemp"), &target) && mode >= 0 &&
           mode != KB_MODE_DRY && mode != KB_MODE_FAN && dk_kv_num(ctrl, "stemp", &current) && is_half(target) &&
           target > WHOLE_RETRY_MIN && target < WHOLE_RETRY_MAX;
}

bool brp_still_same(const dk_kv_t *before, const dk_kv_t *fresh, const brp_params_t *params)
{
    for (int i = 0; i < params->n; i++) {
        const char *b = dk_kv_get(before, params->key[i]);
        if (!b) {
            continue;
        }
        const char *f = dk_kv_get(fresh, params->key[i]);
        if (!f || strcmp(b, f) != 0) {
            return false;
        }
    }
    return true;
}

void brp_round_whole(brp_params_t *params)
{
    float t;
    if (dk_parse_num(brp_params_get(params, "stemp"), &t)) {
        char sp[16];
        snprintf(sp, sizeof(sp), "%.1f", (double)floorf(t + 0.5f));
        brp_params_set(params, "stemp", sp);
    }
}

brp_step_t brp_learn(brp_dialect_t d, const brp_learn_t *l, const dk_kv_t *ctrl, brp_step_t step)
{
    if (!l->pending) {
        return step;
    }
    int mode = brp_mode_from_wire(d, l->mode);
    float stemp;
    // Fan mode takes and ignores any stemp, which proves nothing.
    if (mode < 0 || mode == KB_MODE_DRY || mode == KB_MODE_FAN || !dk_kv_is(ctrl, "mode", l->mode) ||
        !dk_kv_num(ctrl, "stemp", &stemp) || fabsf(stemp - l->stemp) > 0.01f) {
        return step;
    }
    if (l->retried) {
        return BRP_STEP_WHOLE;
    }
    if (is_half(l->stemp)) {
        return BRP_STEP_HALF;
    }
    return step;
}

int brp_feature_requests(const dk_kv_t *ctrl, const brp_static_t *s, const kb_change_t *chg, brp_feature_req_t out[4],
                         char *why, size_t why_len)
{
    int n = 0;
    if (!(chg->mask & KB_CHG_FEATURES)) {
        return 0;
    }
    uint32_t have = brp_features(ctrl, s);
    char text[64];
    for (uint32_t bit = 1; bit && bit < (1u << KB_FEAT_COUNT_); bit <<= 1) {
        if (!(chg->feature_mask & bit)) {
            continue;
        }
        if (!(have & bit)) {
            snprintf(text, sizeof(text), "the unit has no %s", kb_feature_name(bit));
            note(why, why_len, text);
            continue;
        }
        if (n >= 4) {
            break;
        }
        const char *on = (chg->feature_values & bit) ? "1" : "0";
        brp_feature_req_t *r = &out[n];
        switch (bit) {
        case KB_FEAT_LED:
            r->path = BRP_SET_LED;
            snprintf(r->query, sizeof(r->query), "led=%s", on);
            break;
        case KB_FEAT_POWERFUL:
            r->path = BRP_SET_SPECIAL;
            snprintf(r->query, sizeof(r->query), "spmode_kind=1&set_spmode=%s", on);
            break;
        case KB_FEAT_ECONO:
            r->path = BRP_SET_SPECIAL;
            snprintf(r->query, sizeof(r->query), "spmode_kind=2&set_spmode=%s", on);
            break;
        case KB_FEAT_STREAMER:
            r->path = BRP_SET_SPECIAL;
            snprintf(r->query, sizeof(r->query), "en_streamer=%s", on);
            break;
        default:
            continue;
        }
        n++;
    }
    return n;
}

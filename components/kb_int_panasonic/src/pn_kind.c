// SPDX-License-Identifier: GPL-3.0-or-later
//
// Translation between Panasonic status registers and kb_core's device
// kinds. The registers mean the same whether the module reported them on
// the local network or the cloud relayed them.
//
// Codes (Smart App CommandType = TaiSEIA service id):
//   every kind      0x00 power (1 on)
//   climate         0x01 mode (0 cool, 1 dry, 2 fan, 3 auto, 4 heat), 0x02 fan,
//                   0x03 setpoint, 0x04 room temperature, 0x21 outdoor,
//                   0x11 vertical and 0x0F horizontal louvre, 0x08 nanoeX,
//                   0x1A powerful, 0x37 PM2.5
//   dehumidifier    0x01 mode, 0x04 target humidity, 0x07 humidity, 0x0A tank,
//                   0x0E fan, 0x18 buzzer (0 on), 0x0D nanoe
//   air purifier    fan, nanoe and PM2.5 resolved by name from the command
//                   list (current models 0x01, 0x07, 0x50; older 0x0E, 0x0D, 0x53)
//   heat exchanger  fan speed, ventilation mode and the indoor and outdoor
//                   temperatures resolved from the command list (FY-ZY: 0x56,
//                   0x15, 0x04, 0x05; TaiSEIA's generic 0x02 and 0x01)
//   fan             speed, oscillation, mode and nanoe resolved from the
//                   command list (TaiSEIA's fan registers: 0x02, 0x05, 0x01)

#include <math.h>
#include <string.h>

#include "pn_proto.h"

static const kb_mode_t CLIMATE_MODE[5] = {KB_MODE_COOL, KB_MODE_DRY, KB_MODE_FAN, KB_MODE_AUTO, KB_MODE_HEAT};

static int add_code(uint8_t *codes, int n, int max, uint8_t code)
{
    if (code == PN_NONE || n >= max) {
        return n;
    }
    for (int i = 0; i < n; i++) {
        if (codes[i] == code) {
            return n;
        }
    }
    codes[n] = code;
    return n + 1;
}

int pn_status_codes(const pn_profile_t *p, uint8_t *codes, int max)
{
    int n = 0;
    n = add_code(codes, n, max, 0x00);
    switch (p->type) {
    case PN_TYPE_CLIMATE:
        n = add_code(codes, n, max, p->mode_code);
        n = add_code(codes, n, max, 0x03);
        n = add_code(codes, n, max, 0x04);
        n = add_code(codes, n, max, p->outdoor);
        n = add_code(codes, n, max, p->fan.code);
        n = add_code(codes, n, max, p->swing_v.code);
        n = add_code(codes, n, max, p->swing_h.code);
        n = add_code(codes, n, max, p->nanoe);
        n = add_code(codes, n, max, p->powerful);
        n = add_code(codes, n, max, p->pm25);
        break;
    case PN_TYPE_DEHUMIDIFIER:
        n = add_code(codes, n, max, p->mode_code);
        n = add_code(codes, n, max, p->fan.code);
        n = add_code(codes, n, max, p->buzzer);
        n = add_code(codes, n, max, p->nanoe);
        n = add_code(codes, n, max, p->hum_code);
        n = add_code(codes, n, max, 0x07);
        n = add_code(codes, n, max, 0x0A);
        n = add_code(codes, n, max, p->pm25);
        break;
    case PN_TYPE_AIR_PURIFIER:
        n = add_code(codes, n, max, p->fan.code);
        n = add_code(codes, n, max, p->nanoe);
        n = add_code(codes, n, max, p->pm25);
        break;
    case PN_TYPE_ERV:
        n = add_code(codes, n, max, p->mode_code);
        n = add_code(codes, n, max, p->fan.code);
        n = add_code(codes, n, max, p->indoor);
        n = add_code(codes, n, max, p->outdoor);
        break;
    case PN_TYPE_FAN:
        n = add_code(codes, n, max, p->mode_code);
        n = add_code(codes, n, max, p->fan.code);
        n = add_code(codes, n, max, p->swing_h.code);
        n = add_code(codes, n, max, p->swing_v.code);
        n = add_code(codes, n, max, p->nanoe);
        break;
    default:
        break;
    }
    return n;
}

bool pn_status_useful(const pn_profile_t *p, const pn_status_t *st)
{
    uint8_t codes[16];
    int n = pn_status_codes(p, codes, 16);
    for (int i = 0; i < n; i++) {
        if (pn_status_has(st, codes[i])) {
            return true;
        }
    }
    return false;
}

// ---- Fan speeds -------------------------------------------------------------
//
// kb_core's scale has up to 5 numbered levels. A command with more steps
// is mapped onto 5 of them, spread evenly, slowest and fastest included.

static int fan_levels(const pn_fan_t *f)
{
    return f->code == PN_NONE ? 0 : f->n < 5 ? f->n : 5;
}

static int level_to_step(const pn_fan_t *f, int level) // level 1..levels
{
    int levels = fan_levels(f);
    if (level < 1) {
        level = 1;
    }
    if (level > levels) {
        level = levels;
    }
    if (f->n <= 5) {
        return level - 1;
    }
    return (int)lroundf((float)(level - 1) * (float)(f->n - 1) / 4.0f);
}

static int step_to_level(const pn_fan_t *f, int step)
{
    if (f->n <= 5) {
        return step + 1;
    }
    return (int)lroundf((float)step * 4.0f / (float)(f->n - 1)) + 1;
}

static bool fan_from_value(const pn_fan_t *f, int value, uint8_t *out)
{
    if (f->auto_value >= 0 && value == f->auto_value) {
        *out = KB_FAN_AUTO;
        return true;
    }
    for (int i = 0; i < f->n; i++) {
        if (f->steps[i] == value) {
            *out = KB_FAN_LEVEL(step_to_level(f, i));
            return true;
        }
    }
    return false;
}

static bool fan_to_value(const pn_fan_t *f, uint8_t fan, uint16_t *out)
{
    if (f->code == PN_NONE || !f->n) {
        return false;
    }
    if (fan == KB_FAN_AUTO) {
        if (f->auto_value < 0) {
            return false;
        }
        *out = (uint16_t)f->auto_value;
        return true;
    }
    int level = fan == KB_FAN_QUIET ? 1 : fan - KB_FAN_L1 + 1;
    *out = (uint16_t)f->steps[level_to_step(f, level)];
    return true;
}

// ---- Capabilities and state ----------------------------------------------------

static void fan_caps(const pn_fan_t *f, kb_caps_t *caps)
{
    caps->fan_levels = (uint8_t)fan_levels(f);
    caps->fan_control = caps->fan_levels > 0;
    caps->fan_auto = caps->fan_control && f->auto_value >= 0;
    caps->fan_quiet = false;
}

static bool has(uint8_t code, const pn_status_t *st)
{
    return code != PN_NONE && st && pn_status_has(st, code);
}

static int16_t sval(const pn_status_t *st, uint8_t code)
{
    return (int16_t)pn_status_get(st, code);
}

void pn_caps(const pn_profile_t *p, const pn_status_t *st, kb_caps_t *caps)
{
    kb_caps_init(caps);
    switch (p->type) {
    case PN_TYPE_CLIMATE:
        caps->modes = p->climate_modes;
        fan_caps(&p->fan, caps);
        caps->swing_v = p->swing_v.code != PN_NONE;
        caps->swing_h = p->swing_h.code != PN_NONE;
        caps->room_temp = true;
        caps->outdoor_temp = has(0x21, st) && sval(st, 0x21) > -50 && sval(st, 0x21) < 70;
        caps->setpoint_min = p->sp_min;
        caps->setpoint_max = p->sp_max;
        caps->setpoint_step = 1.0f;
        if (p->nanoe != PN_NONE) {
            caps->features |= KB_FEAT_NANOE;
        }
        if (p->powerful != PN_NONE) {
            caps->features |= KB_FEAT_POWERFUL;
        }
        caps->pm25 = p->pm25 != PN_NONE;
        break;
    case PN_TYPE_DEHUMIDIFIER:
        caps->modes = p->mode_n;
        for (int i = 0; i < p->mode_n; i++) {
            memcpy(caps->mode_names[i], p->mode_names[i], KB_MODE_NAME_LEN);
        }
        fan_caps(&p->fan, caps);
        caps->humidity = true;
        if (p->hum_code != PN_NONE && p->hum_n) {
            uint8_t lo = 100, hi = 0;
            for (int i = 0; i < p->hum_n; i++) {
                lo = p->hum_pct[i] < lo ? p->hum_pct[i] : lo;
                hi = p->hum_pct[i] > hi ? p->hum_pct[i] : hi;
            }
            caps->target_humidity_min = lo;
            caps->target_humidity_max = hi;
            caps->target_humidity_step = p->hum_n > 1 ? (uint8_t)((hi - lo) / (p->hum_n - 1)) : 5;
            if (!caps->target_humidity_step) {
                caps->target_humidity_step = 1;
            }
        }
        if (p->buzzer != PN_NONE) {
            caps->features |= KB_FEAT_BUZZER;
        }
        if (p->nanoe != PN_NONE) {
            caps->features |= KB_FEAT_NANOE;
        }
        caps->pm25 = p->pm25 != PN_NONE;
        break;
    case PN_TYPE_AIR_PURIFIER:
        fan_caps(&p->fan, caps);
        if (p->nanoe != PN_NONE) {
            caps->features |= KB_FEAT_NANOE;
        }
        caps->pm25 = p->pm25 != PN_NONE;
        break;
    case PN_TYPE_ERV:
        caps->modes = p->mode_n;
        for (int i = 0; i < p->mode_n; i++) {
            memcpy(caps->mode_names[i], p->mode_names[i], KB_MODE_NAME_LEN);
        }
        fan_caps(&p->fan, caps);
        caps->room_temp = p->indoor != PN_NONE;
        caps->outdoor_temp = p->outdoor != PN_NONE;
        break;
    case PN_TYPE_FAN:
        caps->modes = p->mode_n;
        for (int i = 0; i < p->mode_n; i++) {
            memcpy(caps->mode_names[i], p->mode_names[i], KB_MODE_NAME_LEN);
        }
        fan_caps(&p->fan, caps);
        caps->swing_h = p->swing_h.code != PN_NONE;
        caps->swing_v = p->swing_v.code != PN_NONE;
        if (p->nanoe != PN_NONE) {
            caps->features |= KB_FEAT_NANOE;
        }
        break;
    default:
        break;
    }
    // The command list's names, for the parts shown separately.
    if (caps->fan_control) {
        memcpy(caps->name_fan, p->name_fan, KB_MODE_NAME_LEN);
    }
    if (caps->room_temp && p->indoor != PN_NONE) {
        memcpy(caps->name_room, p->name_indoor, KB_MODE_NAME_LEN);
    }
    if (caps->outdoor_temp) {
        memcpy(caps->name_outdoor, p->name_outdoor, KB_MODE_NAME_LEN);
    }
    if (caps->pm25) {
        memcpy(caps->name_pm25, p->name_pm25, KB_MODE_NAME_LEN);
    }
}

static void set_feature(kb_state_t *s, uint32_t bit, bool on)
{
    if (on) {
        s->features |= bit;
    } else {
        s->features &= ~bit;
    }
}

static void read_fan(const pn_profile_t *p, const pn_status_t *st, kb_state_t *s)
{
    uint8_t fan;
    if (has(p->fan.code, st) && fan_from_value(&p->fan, pn_status_get(st, p->fan.code), &fan)) {
        s->fan = fan;
    }
}

static void read_mode_index(const pn_profile_t *p, const pn_status_t *st, kb_state_t *s)
{
    if (has(p->mode_code, st)) {
        int v = pn_status_get(st, p->mode_code);
        for (int i = 0; i < p->mode_n; i++) {
            if (p->mode_values[i] == v) {
                s->mode = (uint8_t)i;
                break;
            }
        }
    }
}

// A temperature register, signed whole degrees; NAN when out of range.
static void read_temp(const pn_status_t *st, uint8_t code, float *out)
{
    if (has(code, st)) {
        int t = sval(st, code);
        *out = t > -50 && t < 100 ? (float)t : NAN;
    }
}

static void read_pm25(const pn_profile_t *p, const pn_status_t *st, kb_state_t *s)
{
    if (has(p->pm25, st)) {
        int v = sval(st, p->pm25);
        s->pm25 = v < 0 ? -1 : v > 999 ? 999 : v;
    }
}

void pn_state(const pn_profile_t *p, const pn_status_t *st, kb_state_t *s)
{
    if (has(0x00, st)) {
        s->power = pn_status_get(st, 0x00) == 1;
    }
    switch (p->type) {
    case PN_TYPE_CLIMATE: {
        if (has(p->mode_code, st)) {
            int v = pn_status_get(st, p->mode_code);
            if (v >= 0 && v < 5) {
                s->mode = (uint8_t)CLIMATE_MODE[v];
            }
        }
        if (has(0x03, st)) {
            float sp = sval(st, 0x03);
            if (sp >= 5 && sp <= 40) {
                // One setpoint for every mode that uses one.
                s->setpoint[KB_MODE_COOL] = sp;
                s->setpoint[KB_MODE_HEAT] = sp;
                s->setpoint[KB_MODE_AUTO] = sp;
                s->setpoint[KB_MODE_DRY] = sp;
                s->setpoint[KB_MODE_FAN] = NAN;
            }
        }
        if (has(0x04, st)) {
            int t = sval(st, 0x04);
            s->room_temp = t > -30 && t < 70 ? (float)t : NAN;
        }
        if (has(0x21, st)) {
            int t = sval(st, 0x21);
            s->outdoor_temp = t > -50 && t < 70 ? (float)t : NAN;
        }
        read_fan(p, st, s);
        if (has(p->swing_v.code, st)) {
            s->swing_v = pn_status_get(st, p->swing_v.code) == (uint16_t)p->swing_v.auto_value;
        }
        if (has(p->swing_h.code, st)) {
            s->swing_h = pn_status_get(st, p->swing_h.code) == (uint16_t)p->swing_h.auto_value;
        }
        if (has(p->nanoe, st)) {
            set_feature(s, KB_FEAT_NANOE, pn_status_get(st, p->nanoe) == 1);
        }
        if (has(p->powerful, st)) {
            set_feature(s, KB_FEAT_POWERFUL, pn_status_get(st, p->powerful) == 1);
        }
        read_pm25(p, st, s);
        break;
    }
    case PN_TYPE_DEHUMIDIFIER:
        read_mode_index(p, st, s);
        if (has(p->hum_code, st)) {
            int v = pn_status_get(st, p->hum_code);
            for (int i = 0; i < p->hum_n; i++) {
                if (p->hum_values[i] == v) {
                    s->target_humidity = p->hum_pct[i];
                    break;
                }
            }
        }
        if (has(0x07, st)) {
            int h = sval(st, 0x07);
            s->humidity = h >= 0 && h <= 100 ? (float)h : NAN;
        }
        if (has(0x0A, st)) {
            s->tank_full = pn_status_get(st, 0x0A) == 1;
        }
        read_fan(p, st, s);
        if (has(p->buzzer, st)) {
            uint16_t v = pn_status_get(st, p->buzzer);
            set_feature(s, KB_FEAT_BUZZER, p->buzzer_inverted ? v == 0 : v == 1);
        }
        if (has(p->nanoe, st)) {
            set_feature(s, KB_FEAT_NANOE, pn_status_get(st, p->nanoe) == 1);
        }
        read_pm25(p, st, s);
        break;
    case PN_TYPE_AIR_PURIFIER:
        read_fan(p, st, s);
        if (has(p->nanoe, st)) {
            set_feature(s, KB_FEAT_NANOE, pn_status_get(st, p->nanoe) == 1);
        }
        read_pm25(p, st, s);
        break;
    case PN_TYPE_ERV:
        read_mode_index(p, st, s);
        read_fan(p, st, s);
        read_temp(st, p->indoor, &s->room_temp);
        read_temp(st, p->outdoor, &s->outdoor_temp);
        break;
    case PN_TYPE_FAN:
        read_mode_index(p, st, s);
        read_fan(p, st, s);
        // Oscillating is anything but the off value, which also covers
        // models that list several angles.
        if (has(p->swing_h.code, st)) {
            s->swing_h = pn_status_get(st, p->swing_h.code) != (uint16_t)p->swing_h.fixed_value;
        }
        if (has(p->swing_v.code, st)) {
            s->swing_v = pn_status_get(st, p->swing_v.code) != (uint16_t)p->swing_v.fixed_value;
        }
        if (has(p->nanoe, st)) {
            set_feature(s, KB_FEAT_NANOE, pn_status_get(st, p->nanoe) == 1);
        }
        break;
    default:
        break;
    }
}

// ---- Changes -------------------------------------------------------------------

static int push(pn_write_t *out, int n, int max, uint8_t code, uint16_t value)
{
    if (code == PN_NONE || n >= max) {
        return n;
    }
    out[n].code = code;
    out[n].value = value;
    return n + 1;
}

int pn_writes(const pn_profile_t *p, const kb_state_t *cur, const kb_change_t *chg, pn_write_t *out, int max)
{
    int n = 0;
    (void)cur;
    bool power = chg->mask & KB_CHG_POWER;
    if (power && chg->power) {
        n = push(out, n, max, 0x00, 1);
    }
    if (chg->mask & KB_CHG_MODE) {
        if (p->type == PN_TYPE_CLIMATE) {
            for (int v = 0; v < 5; v++) {
                if (CLIMATE_MODE[v] == chg->mode && (p->climate_modes & KB_MODE_BIT(chg->mode))) {
                    n = push(out, n, max, p->mode_code, (uint16_t)v);
                }
            }
        } else if (chg->mode < p->mode_n) {
            n = push(out, n, max, p->mode_code, (uint16_t)p->mode_values[chg->mode]);
        }
    }
    if ((chg->mask & KB_CHG_SETPOINT) && p->type == PN_TYPE_CLIMATE && !isnan(chg->setpoint)) {
        // The unit keeps one setpoint, whole degrees, for every mode.
        long sp = lroundf(chg->setpoint);
        sp = sp < p->sp_min ? p->sp_min : sp > p->sp_max ? p->sp_max : sp;
        n = push(out, n, max, 0x03, (uint16_t)sp);
    }
    uint16_t v;
    if ((chg->mask & KB_CHG_FAN) && fan_to_value(&p->fan, chg->fan, &v)) {
        n = push(out, n, max, p->fan.code, v);
    }
    if ((chg->mask & KB_CHG_SWING_V) && p->swing_v.code != PN_NONE) {
        n = push(out, n, max, p->swing_v.code,
                 (uint16_t)(chg->swing_v ? p->swing_v.auto_value : p->swing_v.fixed_value));
    }
    if ((chg->mask & KB_CHG_SWING_H) && p->swing_h.code != PN_NONE) {
        n = push(out, n, max, p->swing_h.code,
                 (uint16_t)(chg->swing_h ? p->swing_h.auto_value : p->swing_h.fixed_value));
    }
    if (chg->mask & KB_CHG_FEATURES) {
        uint32_t m = chg->feature_mask, on = chg->feature_values;
        if (m & KB_FEAT_NANOE) {
            n = push(out, n, max, p->nanoe, (on & KB_FEAT_NANOE) ? 1 : 0);
        }
        if (m & KB_FEAT_POWERFUL) {
            n = push(out, n, max, p->powerful, (on & KB_FEAT_POWERFUL) ? 1 : 0);
        }
        if (m & KB_FEAT_BUZZER) {
            bool b = on & KB_FEAT_BUZZER;
            n = push(out, n, max, p->buzzer, (uint16_t)(p->buzzer_inverted ? !b : b));
        }
    }
    if ((chg->mask & KB_CHG_TARGET_HUMIDITY) && p->hum_code != PN_NONE && p->hum_n && !isnan(chg->target_humidity)) {
        int best = 0;
        float bd = 1e9f;
        for (int i = 0; i < p->hum_n; i++) {
            float d = fabsf((float)p->hum_pct[i] - chg->target_humidity);
            if (d < bd) {
                bd = d;
                best = i;
            }
        }
        n = push(out, n, max, p->hum_code, (uint16_t)p->hum_values[best]);
    }
    if (power && !chg->power) {
        n = push(out, n, max, 0x00, 0);
    }
    return n;
}

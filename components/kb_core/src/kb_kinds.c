// SPDX-License-Identifier: GPL-3.0-or-later
//
// Device kinds: names, defaults, merging and applying changes. No ESP-IDF
// headers here, so the host tests build it as is.

#include "kb_kinds.h"

#include <math.h>
#include <string.h>

static const char *const KIND_NAMES[] = {"unknown", "climate", "dehumidifier", "air_purifier", "ventilator", "fan"};
static const char *const MODE_NAMES[KB_MODE_COUNT] = {"auto", "cool", "heat", "dry", "fan"};
static const char *const FAN_NAMES[] = {"auto", "quiet", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10"};
static const char *const ACT_NAMES[] = {"off", "idle", "heating", "cooling", "drying", "fan"};
static const char *const FEATURE_NAMES[KB_FEAT_COUNT_] = {
    "econo", "comfort", "streamer", "led", "powerful", "nanoe", "buzzer", "night", "focus", "monitor",
};
static const char *const SHOW_NAMES[KB_SHOW_COUNT_] = {
    "outdoor", "temp", "humidity", "air", "night", "focus", "monitor",
};

const char *kb_kind_name(kb_kind_t kind)
{
    if ((unsigned)kind >= sizeof(KIND_NAMES) / sizeof(KIND_NAMES[0])) {
        return KIND_NAMES[0];
    }
    return KIND_NAMES[kind];
}

kb_kind_t kb_kind_from_name(const char *name)
{
    if (!name) {
        return KB_KIND_UNKNOWN;
    }
    for (unsigned i = 1; i < sizeof(KIND_NAMES) / sizeof(KIND_NAMES[0]); i++) {
        if (strcmp(name, KIND_NAMES[i]) == 0) {
            return (kb_kind_t)i;
        }
    }
    return KB_KIND_UNKNOWN;
}

const char *kb_mode_name(kb_mode_t mode)
{
    return (unsigned)mode < KB_MODE_COUNT ? MODE_NAMES[mode] : "auto";
}

int kb_mode_from_name(const char *name)
{
    for (int i = 0; name && i < KB_MODE_COUNT; i++) {
        if (strcmp(name, MODE_NAMES[i]) == 0) {
            return i;
        }
    }
    return -1;
}

const char *kb_fan_name(uint8_t fan)
{
    return fan < sizeof(FAN_NAMES) / sizeof(FAN_NAMES[0]) ? FAN_NAMES[fan] : "auto";
}

int kb_fan_from_name(const char *name)
{
    for (unsigned i = 0; name && i < sizeof(FAN_NAMES) / sizeof(FAN_NAMES[0]); i++) {
        if (strcmp(name, FAN_NAMES[i]) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const char *kb_activity_name(kb_activity_t a)
{
    return (unsigned)a < sizeof(ACT_NAMES) / sizeof(ACT_NAMES[0]) ? ACT_NAMES[a] : "off";
}

const char *kb_feature_name(uint32_t single_bit)
{
    for (int i = 0; i < KB_FEAT_COUNT_; i++) {
        if (single_bit == (1u << i)) {
            return FEATURE_NAMES[i];
        }
    }
    return "";
}

uint32_t kb_feature_from_name(const char *name)
{
    for (int i = 0; name && i < KB_FEAT_COUNT_; i++) {
        if (strcmp(name, FEATURE_NAMES[i]) == 0) {
            return 1u << i;
        }
    }
    return 0;
}

void kb_state_init(kb_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->mode = KB_MODE_AUTO;
    for (int i = 0; i < KB_MODE_COUNT; i++) {
        st->setpoint[i] = NAN;
    }
    st->fan = KB_FAN_AUTO;
    st->room_temp = NAN;
    st->outdoor_temp = NAN;
    st->humidity = NAN;
    st->target_humidity = NAN;
    st->compressor = KB_COMPRESSOR_UNKNOWN;
    st->pm25 = -1;
    st->power_w = NAN;
    st->pm10 = -1;
    st->voc = NAN;
    st->no2 = NAN;
    st->hcho = NAN;
    st->energy_wh = NAN;
    st->energy_today_wh = NAN;
    st->energy_month_wh = NAN;
}

void kb_meter_init(kb_meter_t *m)
{
    m->base = 0;
    m->last = NAN;
}

double kb_meter_total(kb_meter_t *m, double reading)
{
    if (isnan(reading) || reading < 0) {
        return isnan(m->last) ? NAN : m->base + m->last;
    }
    if (!isnan(m->last) && reading < m->last) {
        if (reading > m->last / 2) {
            return m->base + m->last;
        }
        m->base += m->last;
    }
    m->last = reading;
    return m->base + reading;
}

const char *kb_show_name(uint32_t single_bit)
{
    for (int i = 0; i < KB_SHOW_COUNT_; i++) {
        if (single_bit == (1u << i)) {
            return SHOW_NAMES[i];
        }
    }
    return "";
}

uint32_t kb_show_from_name(const char *name)
{
    for (int i = 0; name && i < KB_SHOW_COUNT_; i++) {
        if (strcmp(name, SHOW_NAMES[i]) == 0) {
            return 1u << i;
        }
    }
    return 0;
}

// What a main service shows already isn't offered again: an air
// conditioner's room temperature, a dehumidifier's humidity.
uint32_t kb_show_available(kb_kind_t kind, const kb_caps_t *caps)
{
    uint32_t a = 0;
    if (kind == KB_KIND_UNKNOWN) {
        return 0;
    }
    if (caps->outdoor_temp) {
        a |= KB_SHOW_OUTDOOR;
    }
    if (caps->room_temp && kind != KB_KIND_CLIMATE) {
        a |= KB_SHOW_TEMP;
    }
    if (caps->humidity && kind != KB_KIND_DEHUMIDIFIER) {
        a |= KB_SHOW_HUMIDITY;
    }
    if (caps->pm25 || caps->pm10 || caps->voc || caps->no2 || caps->hcho) {
        a |= KB_SHOW_AIR;
    }
    if (caps->features & KB_FEAT_NIGHT) {
        a |= KB_SHOW_NIGHT;
    }
    if (caps->features & KB_FEAT_FOCUS) {
        a |= KB_SHOW_FOCUS;
    }
    if (caps->features & KB_FEAT_MONITOR) {
        a |= KB_SHOW_MONITOR;
    }
    return a;
}

// Without the integration's own default, each kind shows what 0.5.0
// showed, so accessories already in a home keep their services: an air
// conditioner its outdoor temperature, a fan or ventilator its indoor and
// outdoor temperatures, an air purifier its air quality.
static uint32_t show_default(kb_kind_t kind, const kb_caps_t *caps)
{
    if (caps->show_default_set) {
        return caps->show_default;
    }
    switch (kind) {
    case KB_KIND_CLIMATE:
        return KB_SHOW_OUTDOOR;
    case KB_KIND_FAN:
    case KB_KIND_VENTILATOR:
        return KB_SHOW_OUTDOOR | KB_SHOW_TEMP;
    case KB_KIND_AIR_PURIFIER:
        return KB_SHOW_AIR;
    default:
        return 0;
    }
}

uint32_t kb_show_effective(kb_kind_t kind, const kb_caps_t *caps, uint32_t on, uint32_t off)
{
    return ((show_default(kind, caps) | on) & ~off) & kb_show_available(kind, caps);
}

void kb_caps_init(kb_caps_t *caps)
{
    memset(caps, 0, sizeof(*caps));
    caps->setpoint_min = 16.0f;
    caps->setpoint_max = 32.0f;
    caps->setpoint_step = 0.5f;
    caps->target_humidity_min = 40;
    caps->target_humidity_max = 70;
    caps->target_humidity_step = 5;
}

void kb_change_init(kb_change_t *chg)
{
    memset(chg, 0, sizeof(*chg));
    chg->setpoint = NAN;
    chg->setpoint_mode = -1;
    chg->target_humidity = NAN;
}

void kb_change_merge(kb_change_t *into, const kb_change_t *later)
{
    if (later->mask & KB_CHG_POWER) {
        into->power = later->power;
    }
    if (later->mask & KB_CHG_MODE) {
        into->mode = later->mode;
    }
    if (later->mask & KB_CHG_SETPOINT) {
        into->setpoint = later->setpoint;
        into->setpoint_mode = later->setpoint_mode;
    }
    if (later->mask & KB_CHG_FAN) {
        into->fan = later->fan;
    }
    if (later->mask & KB_CHG_SWING_V) {
        into->swing_v = later->swing_v;
    }
    if (later->mask & KB_CHG_SWING_H) {
        into->swing_h = later->swing_h;
    }
    if (later->mask & KB_CHG_FEATURES) {
        uint32_t keep = (into->mask & KB_CHG_FEATURES) ? into->feature_mask & ~later->feature_mask : 0;
        into->feature_values = (into->feature_values & keep) | (later->feature_values & later->feature_mask);
        into->feature_mask = keep | later->feature_mask;
    }
    if (later->mask & KB_CHG_TARGET_HUMIDITY) {
        into->target_humidity = later->target_humidity;
    }
    into->mask |= later->mask;
}

int64_t kb_change_due(const kb_change_t *chg, int64_t first_ms, int64_t last_ms)
{
    if (chg->mask & ~(uint32_t)(KB_CHG_SETPOINT | KB_CHG_TARGET_HUMIDITY)) {
        return first_ms;
    }
    int64_t quiet = last_ms + KB_SETTLE_MS;
    int64_t latest = first_ms + KB_SETTLE_MAX_MS;
    return quiet < latest ? quiet : latest;
}

void kb_state_apply(kb_state_t *st, const kb_change_t *chg)
{
    if (chg->mask & KB_CHG_POWER) {
        st->power = chg->power;
    }
    if (chg->mask & KB_CHG_MODE) {
        st->mode = chg->mode;
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int m = chg->setpoint_mode >= 0 ? chg->setpoint_mode : st->mode;
        if (m >= 0 && m < KB_MODE_COUNT) {
            st->setpoint[m] = chg->setpoint;
        }
    }
    if (chg->mask & KB_CHG_FAN) {
        st->fan = chg->fan;
    }
    if (chg->mask & KB_CHG_SWING_V) {
        st->swing_v = chg->swing_v;
    }
    if (chg->mask & KB_CHG_SWING_H) {
        st->swing_h = chg->swing_h;
    }
    if (chg->mask & KB_CHG_FEATURES) {
        st->features = (st->features & ~chg->feature_mask) | (chg->feature_values & chg->feature_mask);
    }
    if ((chg->mask & KB_CHG_TARGET_HUMIDITY) && !isnan(chg->target_humidity)) {
        st->target_humidity = chg->target_humidity;
    }
}

float kb_state_setpoint(const kb_state_t *st)
{
    return st->mode < KB_MODE_COUNT ? st->setpoint[st->mode] : NAN;
}

kb_activity_t kb_activity(kb_kind_t kind, const kb_state_t *st)
{
    if (!st->power) {
        return KB_ACT_OFF;
    }
    if (kind == KB_KIND_DEHUMIDIFIER) {
        return KB_ACT_DRYING;
    }
    if (kind == KB_KIND_AIR_PURIFIER || kind == KB_KIND_VENTILATOR || kind == KB_KIND_FAN) {
        return KB_ACT_FAN;
    }
    switch (st->mode) {
    case KB_MODE_DRY:
        return KB_ACT_DRYING;
    case KB_MODE_FAN:
        return KB_ACT_FAN;
    default:
        break;
    }
    if (st->compressor == KB_COMPRESSOR_STOPPED) {
        return KB_ACT_IDLE;
    }
    if (st->compressor == KB_COMPRESSOR_RUNNING) {
        if (st->mode == KB_MODE_HEAT) {
            return KB_ACT_HEATING;
        }
        if (st->mode == KB_MODE_COOL) {
            return KB_ACT_COOLING;
        }
    }
    // No compressor reading: compare the room with the target, like the
    // remote's own display does.
    float target = kb_state_setpoint(st);
    if (isnan(target) || isnan(st->room_temp)) {
        return st->mode == KB_MODE_HEAT ? KB_ACT_HEATING : KB_ACT_COOLING;
    }
    switch (st->mode) {
    case KB_MODE_HEAT:
        return st->room_temp < target ? KB_ACT_HEATING : KB_ACT_IDLE;
    case KB_MODE_COOL:
        return st->room_temp > target ? KB_ACT_COOLING : KB_ACT_IDLE;
    default:
        if (st->room_temp < target - 0.5f) {
            return KB_ACT_HEATING;
        }
        if (st->room_temp > target + 0.5f) {
            return KB_ACT_COOLING;
        }
        return KB_ACT_IDLE;
    }
}

bool kb_caps_air_only(const kb_caps_t *caps)
{
    // No modes at all: the unit hasn't said which.
    return caps->modes && !(caps->modes & (KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_COOL)));
}

float kb_caps_clamp_setpoint(const kb_caps_t *caps, float value)
{
    if (isnan(value)) {
        return value;
    }
    float step = caps->setpoint_step > 0 ? caps->setpoint_step : 0.5f;
    float v = roundf(value / step) * step;
    if (caps->setpoint_max > caps->setpoint_min) {
        if (v < caps->setpoint_min) {
            v = caps->setpoint_min;
        }
        if (v > caps->setpoint_max) {
            v = caps->setpoint_max;
        }
    }
    return v;
}

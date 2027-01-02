// SPDX-License-Identifier: GPL-3.0-or-later
//
// Brand-neutral device kinds: state, capabilities and changes.
//
// Plain C with no ESP-IDF headers, so integrations and their host tests can
// use it. Every integration translates its protocol into these types at its
// own boundary; HomeKit, Matter, MQTT and the web UI only ever see these.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_KIND_UNKNOWN = 0,
    KB_KIND_CLIMATE,
    KB_KIND_DEHUMIDIFIER,
    KB_KIND_AIR_PURIFIER,
    KB_KIND_VENTILATOR,                        // heat or energy recovery ventilator (ERV)
    KB_KIND_FAN,                               // electric fan
} kb_kind_t;

// Names are stored in unit documents and used in the API and MQTT: append
// new kinds, never rename one.
const char *kb_kind_name(kb_kind_t kind);      // "climate", "dehumidifier", "air_purifier", "ventilator", "fan"
kb_kind_t kb_kind_from_name(const char *name); // KB_KIND_UNKNOWN when not known

// Climate operating modes. Other kinds use `mode` as an index into
// kb_caps_t.mode_names instead (a ventilator's ventilation modes, for one).
typedef enum {
    KB_MODE_AUTO = 0,
    KB_MODE_COOL,
    KB_MODE_HEAT,
    KB_MODE_DRY,
    KB_MODE_FAN,
    KB_MODE_COUNT,
} kb_mode_t;

#define KB_MODE_BIT(m) (1u << (m))

const char *kb_mode_name(kb_mode_t mode);       // "auto", "cool", "heat", "dry", "fan"
int kb_mode_from_name(const char *name);        // -1 when not known

// Fan speed on one scale for every kind: 0 = automatic, 1 = quiet, then the
// numbered levels 1..10 as 2..11. A unit's caps say which of them it has.
typedef enum {
    KB_FAN_AUTO = 0,
    KB_FAN_QUIET = 1,
    KB_FAN_L1 = 2,
    KB_FAN_L2 = 3,
    KB_FAN_L3 = 4,
    KB_FAN_L4 = 5,
    KB_FAN_L5 = 6,
    KB_FAN_L10 = 11,                 // levels 6..9 lie between (Dyson has ten)
} kb_fan_t;

#define KB_FAN_MAX_LEVELS 10
#define KB_FAN_LEVEL(n) ((uint8_t)(KB_FAN_L1 + (n) - 1)) // n = 1..KB_FAN_MAX_LEVELS

const char *kb_fan_name(uint8_t fan);            // "auto", "quiet", "1".."10"
int kb_fan_from_name(const char *name);          // -1 when not known

typedef enum {
    KB_COMPRESSOR_UNKNOWN = 0,
    KB_COMPRESSOR_RUNNING,
    KB_COMPRESSOR_STOPPED,
} kb_compressor_t;

// What a unit is doing right now, derived from its state (kb_activity()).
typedef enum {
    KB_ACT_OFF = 0,
    KB_ACT_IDLE,
    KB_ACT_HEATING,
    KB_ACT_COOLING,
    KB_ACT_DRYING,
    KB_ACT_FAN,
} kb_activity_t;

const char *kb_activity_name(kb_activity_t a);   // "off", "idle", "heating", ...

// On/off extras. Climate: Daikin's special modes and the adapter LED.
// Air purifier: nanoe. Dehumidifier: buzzer. Dyson: night mode, focused
// airflow (jet focus), continuous monitoring.
typedef enum {
    KB_FEAT_ECONO = 1u << 0,
    KB_FEAT_COMFORT = 1u << 1,
    KB_FEAT_STREAMER = 1u << 2,
    KB_FEAT_LED = 1u << 3,
    KB_FEAT_POWERFUL = 1u << 4,
    KB_FEAT_NANOE = 1u << 5,
    KB_FEAT_BUZZER = 1u << 6,
    KB_FEAT_NIGHT = 1u << 7,          // quieter, with the display dimmed
    KB_FEAT_FOCUS = 1u << 8,          // airflow in one narrow stream
    KB_FEAT_MONITOR = 1u << 9,        // keeps measuring the air while off
    KB_FEAT_COUNT_ = 10,
} kb_feature_t;

const char *kb_feature_name(uint32_t single_bit); // "econo", "comfort", ...
uint32_t kb_feature_from_name(const char *name);  // 0 when not known

#define KB_MAX_MODES 8
#define KB_MODE_NAME_LEN 24

// Current state of a unit. Unknown or absent values are NAN for floats and
// -1 for pm25 and pm10.
typedef struct {
    bool power;
    uint8_t mode;                     // climate: kb_mode_t; others: index into caps.mode_names
    float setpoint[KB_MODE_COUNT];    // climate: target °C per mode, NAN when the mode has none
    uint8_t fan;                      // kb_fan_t
    bool swing_v;
    bool swing_h;
    float room_temp;                  // °C (ventilator: indoor air)
    float outdoor_temp;               // °C (ventilator: outdoor air)
    float humidity;                   // current relative humidity, %
    float target_humidity;            // dehumidifier target, %
    kb_compressor_t compressor;
    uint32_t features;                // KB_FEAT_* bits that are on
    int32_t pm25;                     // µg/m³
    bool tank_full;                   // dehumidifier water tank
    float power_w;                    // live power draw, W
    int32_t pm10;                     // µg/m³
    float voc;                        // volatile organic compounds, an index 0..10 (Dyson's)
    float no2;                        // nitrogen dioxide, an index 0..10 (Dyson's)
    float hcho;                       // formaldehyde, mg/m³
    // Energy the unit has used, Wh. The total only grows: kb_core keeps it
    // from the unit's meter (kb_unit_set_energy), which may start again from
    // zero. Today and this month are by the unit's own calendar, as it
    // reports them.
    double energy_wh;
    float energy_today_wh;
    float energy_month_wh;
} kb_state_t;

// What a unit can do. Filled by the integration on every successful poll.
typedef struct {
    uint8_t modes;                    // climate: KB_MODE_BIT mask; others: number of mode_names
    char mode_names[KB_MAX_MODES][KB_MODE_NAME_LEN]; // non-climate kinds, UTF-8
    bool fan_control;                 // the fan speed can be set
    bool fan_auto;                    // KB_FAN_AUTO is offered
    bool fan_quiet;                   // KB_FAN_QUIET is offered
    uint8_t fan_levels;               // numbered levels offered, 0..KB_FAN_MAX_LEVELS
    bool swing_v;
    bool swing_h;
    bool room_temp;
    bool outdoor_temp;
    bool humidity;
    float setpoint_min;               // °C
    float setpoint_max;
    float setpoint_step;              // 0.5 or 1
    uint8_t target_humidity_min;      // %
    uint8_t target_humidity_max;
    uint8_t target_humidity_step;
    uint32_t features;                // KB_FEAT_* bits the unit has
    bool pm25;
    bool power_meter;
    bool pm10;
    bool voc;
    bool no2;
    bool hcho;
    // The unit meters its own energy use (energy_wh, and today's and this
    // month's when it keeps them), not one shared with other units, as an
    // outdoor unit's meter is on a multi-split system.
    bool energy;
    // A climate unit whose cool mode moves air without cooling it (Dyson's
    // Hot+Cool): the page calls it air rather than cooling, and shows no
    // target for it.
    bool cool_air;
    // A bathroom heater: a climate unit whose dry mode dries the room with
    // warm air and whose fan mode draws its air out. The page names them so.
    bool bath;
    bool no_target;                   // a climate unit without a target temperature
    // The parts a platform shows until the person chooses (kb_show_t);
    // show_default_set false keeps the parts shown before there was a
    // choice: the outdoor temperature and the air quality.
    bool show_default_set;
    uint32_t show_default;
    // The device's own names for parts the platforms show separately,
    // UTF-8, "" when it gives none: then each platform uses its own name.
    char name_fan[KB_MODE_NAME_LEN];      // the fan speed control
    char name_room[KB_MODE_NAME_LEN];     // the indoor temperature (ventilator)
    char name_outdoor[KB_MODE_NAME_LEN];  // the outdoor temperature
    char name_pm25[KB_MODE_NAME_LEN];
} kb_caps_t;

// Parts a platform may show for a unit beside its main service, each of
// which the person can turn off or on from the unit's page. Names are
// stored in unit documents ("show"): append, never rename.
typedef enum {
    KB_SHOW_OUTDOOR = 1u << 0,        // outdoor temperature sensor
    KB_SHOW_TEMP = 1u << 1,           // temperature sensor, for kinds whose main service has none
    KB_SHOW_HUMIDITY = 1u << 2,       // humidity sensor
    KB_SHOW_AIR = 1u << 3,            // air quality sensor
    KB_SHOW_NIGHT = 1u << 4,          // a switch for night mode
    KB_SHOW_FOCUS = 1u << 5,          // a switch for focused airflow
    KB_SHOW_MONITOR = 1u << 6,        // a switch for continuous monitoring
    KB_SHOW_COUNT_ = 7,
} kb_show_t;

const char *kb_show_name(uint32_t single_bit);  // "outdoor", "temp", "humidity", "air", "night", "focus", "monitor"
uint32_t kb_show_from_name(const char *name);   // 0 when not known
// The parts a unit has, from its kind and capabilities.
uint32_t kb_show_available(kb_kind_t kind, const kb_caps_t *caps);
// The parts shown: the unit's default, then the person's choices
// (`on`/`off`, KB_SHOW_* bits they set each way), within what it has.
uint32_t kb_show_effective(kb_kind_t kind, const kb_caps_t *caps, uint32_t on, uint32_t off);

// A change requested by a platform. Only fields named in `mask` apply.
// Changes that arrive while a request runs are merged into the next write.
typedef enum {
    KB_CHG_POWER = 1u << 0,
    KB_CHG_MODE = 1u << 1,
    KB_CHG_SETPOINT = 1u << 2,
    KB_CHG_FAN = 1u << 3,
    KB_CHG_SWING_V = 1u << 4,
    KB_CHG_SWING_H = 1u << 5,
    KB_CHG_FEATURES = 1u << 6,
    KB_CHG_TARGET_HUMIDITY = 1u << 7,
} kb_change_field_t;

typedef struct {
    uint32_t mask;
    bool power;
    uint8_t mode;
    float setpoint;
    int8_t setpoint_mode;             // the mode whose setpoint changes; -1 = the mode the unit is in after this change
    uint8_t fan;
    bool swing_v;
    bool swing_h;
    uint32_t feature_mask;            // which features change
    uint32_t feature_values;          // their new values
    float target_humidity;
} kb_change_t;

void kb_state_init(kb_state_t *st);   // everything unknown, power off
void kb_caps_init(kb_caps_t *caps);   // nothing supported, setpoints 16..32 step 0.5
void kb_change_init(kb_change_t *chg);

// Merge a later change into an earlier one: the later value wins per field.
void kb_change_merge(kb_change_t *into, const kb_change_t *later);

// A target temperature or humidity is usually turned through several values,
// on a page or in a home app, and only the last one is meant. A change of
// nothing else waits until no newer value came for KB_SETTLE_MS, but
// KB_SETTLE_MAX_MS at most, so a sender that never stops still gets through.
#define KB_SETTLE_MS 1200
#define KB_SETTLE_MAX_MS 3000

// When a change waiting for its unit goes out. first_ms: when it began to
// wait; last_ms: when it last changed. Anything but those targets (power, a
// mode, a fan speed) is due at once and takes a waiting target with it.
int64_t kb_change_due(const kb_change_t *chg, int64_t first_ms, int64_t last_ms);

// Apply a change to a state, as the unit should report it afterwards.
void kb_state_apply(kb_state_t *st, const kb_change_t *chg);

// The setpoint shown for the current mode, or NAN.
float kb_state_setpoint(const kb_state_t *st);

// What the unit is doing: compressor first, else room against target
// (climate), else from power and mode.
kb_activity_t kb_activity(kb_kind_t kind, const kb_state_t *st);

// Snap a setpoint into the unit's range and step.
float kb_caps_clamp_setpoint(const kb_caps_t *caps, float value);

// A climate unit that neither heats, cools nor chooses by itself: a
// bathroom heater that only ventilates and dries. HomeKit and Matter have
// to offer one of these for it all the same, and choosing it only switches
// the unit on.
bool kb_caps_air_only(const kb_caps_t *caps);

// An energy meter made into a total that only grows. A reading below half
// the one before means the meter started again (it rolled over, or counts
// per run or per month): what it had counted is kept in `base`. A smaller
// drop is taken for a misreading and ignored. `last` is NAN before the
// first reading.
typedef struct {
    double base;                      // Wh counted before the meter last started again
    double last;                      // the last reading, Wh
} kb_meter_t;

void kb_meter_init(kb_meter_t *m);
// The total for a reading (Wh), or NAN for a reading that isn't one.
double kb_meter_total(kb_meter_t *m, double reading);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a Xiaomi Home device can do, read from its MIoT specification, and
// its values to and from kb_core's state. Nothing here knows a model: the
// specification says which service and property each function is.
// No ESP-IDF headers; host-tested in test/host/test_mihome.c. Spec:
// docs/mihome-protocols.md#specifications.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

// The functions a unit may have. Their names are stored in unit documents:
// append, never rename one or move it.
typedef enum {
    XM_P_ON = 0,
    XM_P_MODE,
    XM_P_TARGET,                         // °C
    XM_P_TARGET_HUM,
    XM_P_FAN,
    XM_P_SWING_V,
    XM_P_SWING_H,
    XM_P_ROOM,
    XM_P_HUMIDITY,
    XM_P_PM25,
    XM_P_PM10,
    XM_P_HCHO,
    XM_P_FAULT,
    XM_P_ECO,
    XM_P_BUZZER,
    XM_P_LED,
    XM_P_OUTDOOR,
    XM_P_ENERGY,                         // kWh, a total
    XM_P_HEATING,                        // a bathroom heater's functions, one switch each
    XM_P_BLOW,
    XM_P_DRYER,
    XM_P_VENT,
    XM_P_COUNT,
} xm_prop_t;

#define XM_NONE INT16_MIN                // no such value
#define XM_MAX_SPEEDS 10
#define XM_MAX_MODES 12

typedef struct {
    int16_t value;
    uint8_t mode;                        // climate: kb_mode_t; other kinds: its place in the list
    char name[KB_MODE_NAME_LEN];         // other kinds: as the specification names it
} xm_mode_t;

// A device's specification, boiled down to what the bridge uses.
typedef struct {
    kb_kind_t kind;
    bool bath;                           // a bathroom heater: no switch, each function is one (KB_KIND_CLIMATE)
    bool heater;                         // a room heater: a switch and a target (KB_KIND_CLIMATE)
    struct {
        uint16_t siid, piid;             // 0: the unit doesn't have it
    } at[XM_P_COUNT];
    uint8_t n_modes;
    // At most KB_MAX_MODES of the other kinds. A bathroom heater may have
    // several values for one mode: the first is the one to set.
    xm_mode_t modes[XM_MAX_MODES];
    int16_t mode_off;                    // a bathroom heater's "Idle"
    int16_t mode_auto, mode_manual;      // non-climate: the modes the fan speed goes with
    int16_t fan_auto, fan_quiet;         // values of XM_P_FAN
    uint8_t n_speeds;
    int16_t speeds[XM_MAX_SPEEDS];       // from the slowest to the fastest
    int16_t tank_full;                   // the value of XM_P_FAULT
    float t_min, t_max, t_step;
    uint8_t h_min, h_max, h_step;
} xm_profile_t;

// Whether devices of this type ("urn:miot-spec-v2:device:fan:...") are
// listed at all, and as what: only those that treat the air of a room. A
// device without a type goes by its model's second part.
kb_kind_t xm_kind_of(const char *urn, const char *model);

// Reads a specification. False when the device has no switch the bridge
// can use, or is no air device.
bool xm_spec_parse(const cJSON *spec, const char *urn, xm_profile_t *out);

// The profile as it is kept in the unit document, and back. Raise
// XM_PROFILE_REV when xm_spec_parse finds more than it did: units then read
// their specification again.
#define XM_PROFILE_REV 1
cJSON *xm_profile_save(const xm_profile_t *p);
bool xm_profile_load(const cJSON *o, xm_profile_t *out, int *rev);

// Values as read. A property the device didn't answer is NAN.
typedef struct {
    double v[XM_P_COUNT];
    uint32_t absent;                     // by xm_prop_t: the device says that it has no such property
} xm_values_t;

void xm_values_init(xm_values_t *v);
// The properties to read, for get_properties: [{"did","siid","piid"}, ...],
// from number `from` on, at most `max`; *next is where to go on, or 0. NULL
// without memory.
cJSON *xm_read_params(const xm_profile_t *p, const char *did, int from, int max, int *next);
// Takes the answers in `result`; how many held a value.
int xm_values_take(const xm_profile_t *p, const cJSON *result, xm_values_t *v);
// Whether they say if the unit is on. A bathroom heater is off only when
// each of its functions is known not to run.
bool xm_values_enough(const xm_profile_t *p, const xm_values_t *v);

// kb_core's state and capabilities from them. `state` arrives with the last
// one; what the device didn't answer stays as it was.
void xm_to_kb(const xm_profile_t *p, const xm_values_t *v, kb_state_t *state, kb_caps_t *caps);
// The electricity meter's reading in Wh, or NAN.
double xm_energy_wh(const xm_profile_t *p, const xm_values_t *v);

// The mode a bathroom heater starts in when none was ever seen or chosen:
// the gentlest it has.
kb_mode_t xm_bath_first(const xm_profile_t *p);
// Whether a change asks for a mode the unit doesn't have. None of it may be
// sent then: what remains could start a heater that was asked to cool.
bool xm_mode_missing(const xm_profile_t *p, const kb_change_t *chg);
// The fields (KB_CHG_*) of a change that xm_write_params leaves out: a
// target where there is none, or for another mode than the unit is in,
// whose target is the same property.
uint32_t xm_left_out(const xm_profile_t *p, const kb_state_t *now, const kb_change_t *chg);
// A change as set_properties' parameters: [{"did","siid","piid","value"}, ...].
// An empty array when the unit has nothing of it. `seen`: values read just
// now, or NULL; a bathroom heater's functions are ended by them.
cJSON *xm_write_params(const xm_profile_t *p, const char *did, const kb_state_t *now, const kb_change_t *chg,
                       const xm_values_t *seen);
// Whether the device took each of `params`, by their numbers, or in their
// order when its answer names none; else what it said about the
// first it didn't take. `*later`: it took them, but carries one out only
// after its answer.
bool xm_write_ok(const cJSON *params, const cJSON *result, bool *later, char *why, size_t why_len);

#ifdef __cplusplus
}
#endif

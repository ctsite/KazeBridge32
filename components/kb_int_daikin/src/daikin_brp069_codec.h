// SPDX-License-Identifier: GPL-3.0-or-later
//
// The BRP069 family: BRP069 itself, AirBase (BRP15B61, every path under
// skyfi/, its own mode numbering and fan flags) and BRP072C (BRP069 over
// HTTPS). Replies are comma-separated key=value lists. Plain C, host-tested.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "daikin_kv.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BRP_BRP069 = 0,   // BRP069 and BRP072C
    BRP_AIRBASE,
} brp_dialect_t;

#define BRP_BASIC_INFO "common/basic_info"
#define BRP_CONTROL_INFO "aircon/get_control_info"
#define BRP_SENSOR_INFO "aircon/get_sensor_info"
#define BRP_MODEL_INFO "aircon/get_model_info"
#define BRP_SET_CONTROL "aircon/set_control_info"
#define BRP_SET_SPECIAL "aircon/set_special_mode"
#define BRP_SET_LED "common/set_led"
#define BRP_REGISTER "common/register_terminal"

// The resolution a unit takes setpoints in, learnt from its answers.
typedef enum {
    BRP_STEP_UNKNOWN = 0,
    BRP_STEP_HALF,    // a half degree was taken and read back: refusals are final
    BRP_STEP_WHOLE,   // a half degree was refused and the whole one taken
} brp_step_t;

// What basic_info and model_info say; they don't change, so they are read
// once (basic_info again now and then, for the LED).
typedef struct {
    char mac[13];
    char firmware[24];
    char model[32];
    bool led_known;
    bool led_on;
    // AirBase fan flags, '0'/'1'/'2', or 0 when not reported.
    char en_frate;
    char en_linear_zone;
    char en_frate_auto;
    char frate_steps;
} brp_static_t;

void brp_static_from(brp_dialect_t d, const dk_kv_t *basic, const dk_kv_t *model, brp_static_t *s);

// Fill state and caps from control and sensor info. `seen_running` keeps
// whether the compressor was ever seen running: only then does a 0 Hz
// reading mean stopped.
void brp_fill(brp_dialect_t d, const dk_kv_t *ctrl, const dk_kv_t *sensor, const brp_static_t *s, brp_step_t step,
              bool *seen_running, kb_state_t *st, kb_caps_t *caps);

// Wire mode codes.
int brp_mode_from_wire(brp_dialect_t d, const char *code);  // kb_mode_t, or -1
const char *brp_mode_to_wire(brp_dialect_t d, int mode);    // NULL when none
const char *brp_setpoint_key(brp_dialect_t d, int mode);   // "dt3"..., or NULL

// A small ordered set of query parameters.
#define BRP_PARAM_MAX 12
typedef struct {
    int n;
    char key[BRP_PARAM_MAX][12];
    char val[BRP_PARAM_MAX][24];
} brp_params_t;

void brp_params_set(brp_params_t *p, const char *key, const char *val);
const char *brp_params_get(const brp_params_t *p, const char *key);

// The set_control_info overrides for a change (features excluded). A mode
// change switches the unit on unless the change sets the power too.
// Returns how many; `why` names what of the change the unit can't do.
int brp_overrides(brp_dialect_t d, const dk_kv_t *ctrl, const brp_static_t *s, brp_step_t step, const kb_change_t *chg,
                  brp_params_t *ovr, char *why, size_t why_len);

// set_control_info needs the full state: the current control info with
// the overrides on top, and the unit's per-mode memory (dt/dh/dfr<mode>,
// AirBase auto<mode>) for what the change leaves out. Returns -1 and sends
// nothing when the control info lacks pow, mode or stemp.
int brp_build(brp_dialect_t d, const dk_kv_t *ctrl, const brp_params_t *ovr, brp_params_t *params);

// key=encoded&... in order; its length, or -1 when it doesn't fit.
int brp_query(const brp_params_t *p, char *out, size_t cap);

// After PARAM NG: whether to retry with a whole degree. Only for a
// setpoint-only change to a half degree strictly between 18 and 30, in a
// mode with a setpoint, on a unit not known to take half degrees.
bool brp_may_retry_whole(brp_dialect_t d, const dk_kv_t *ctrl, const brp_params_t *ovr, brp_step_t step);

// Whether the unit still shows what the refused command was built from
// (another controller may have changed it meanwhile).
bool brp_still_same(const dk_kv_t *before, const dk_kv_t *fresh, const brp_params_t *params);

// The setpoint rounded half up to a whole degree ("23.5" -> "24.0").
void brp_round_whole(brp_params_t *params);

// A setpoint write waiting for the read-back that settles the step.
typedef struct {
    bool pending;
    char mode[4];
    float stemp;
    bool retried;
} brp_learn_t;

brp_step_t brp_learn(brp_dialect_t d, const brp_learn_t *l, const dk_kv_t *ctrl, brp_step_t step);

// Special modes and the LED, each a request of its own.
typedef struct {
    const char *path;          // BRP_SET_SPECIAL or BRP_SET_LED, without the AirBase prefix
    char query[40];
} brp_feature_req_t;

uint32_t brp_features(const dk_kv_t *ctrl, const brp_static_t *s);
int brp_feature_requests(const dk_kv_t *ctrl, const brp_static_t *s, const kb_change_t *chg, brp_feature_req_t out[4],
                         char *why, size_t why_len);

// The setpoint as sent: "25.0", "25.5"; whole degrees when `whole`.
void brp_format_setpoint(float t, bool whole, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// MELCloud Home, Mitsubishi Electric's cloud for the MELCloud Home app:
// its account context and commands, and the mapping to kb_core's climate
// kind; the pieces of its web sign-in are in kb_core's kb_webauth.h. No
// ESP-IDF headers, so it builds in the host tests. Spec: docs/mitsubishi-electric-protocols.md, Part 2.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"
#include "kb_webauth.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MH_PROTOCOL "MELCloud Home"

// ---- The account context -----------------------------------------------------

#define MH_UNIT_ID_LEN 40
#define MH_MAC_LEN 13

// The cloud's modes, in the order of its digits (1 Heat … 5 Automatic).
typedef enum { MH_MODE_NONE = 0, MH_MODE_HEAT, MH_MODE_DRY, MH_MODE_COOL, MH_MODE_FAN, MH_MODE_AUTO } mh_mode_t;

#define MH_VANE_SWING 7 // vertical and horizontal; a vertical 6 reads as swing too

// One unit of the account: an air conditioner (air to air), or a heat pump
// (air to water), which is listed but not supported.
typedef struct {
    char id[MH_UNIT_ID_LEN];      // a UUID
    char mac[MH_MAC_LEN];         // the interface's MAC, 12 lowercase hex digits, or "" when the
                                  // identifier isn't one
    char name[64];
    bool atw;
    bool connected;

    bool have;                    // settings read
    bool power;
    mh_mode_t mode;
    float set_temp;               // NAN when absent
    float room_temp;
    int fan;                      // 0 auto, 1..5, -1 unknown
    int vane_v;                   // 0 auto, 1..5, 7 swing, -1 unknown
    int vane_h;                   // 0 auto, 1 left … 5 right, 7 swing, -1 unknown
    bool standby;
    bool in_error;
    char error_code[12];

    bool caps_known;
    bool heat, cool, dry, automatic, fan_auto, swing, air_dir, wide, half, energy_meter, multi_split;
    int fan_speeds;               // 1..5
    float cool_min, cool_max, heat_min, heat_max, auto_min, auto_max;
} mh_ata_t;

// Read /context: the air conditioners and heat pumps of the account's own
// and shared buildings, each once, at most `max`. Returns how many, or -1
// when it isn't a context.
int mh_context_parse(const char *json, mh_ata_t *units, int max);

// Fill kb_core's state and capabilities. `wide`: the unit has shown a
// horizontal vane position, so its left/right swing is offered. The fan
// speeds map as on the local interface: five are quiet and four levels.
void mh_to_kb(const mh_ata_t *u, bool wide, kb_state_t *state, kb_caps_t *caps);

// Commands. A change becomes up to two request bodies (one vane axis per
// request: both at once are ignored); `body[i]` are malloc'd JSON, NULL
// when unused. `pending_mode`: a mode asked for while the unit is off,
// which goes out with the next power-on (an off unit refuses a mode alone);
// updated in place. `last_vane` and `last_hvane`: where a stopped swing
// goes back to. `after` gets the unit as the command leaves it. Returns
// the KB_CHG_* bits it encodes, 0 when nothing is sent.
uint32_t mh_command(const mh_ata_t *cur, const kb_change_t *chg, mh_mode_t *pending_mode, int last_vane,
                    int last_hvane, char *body[2], mh_ata_t *after);

// Lay what a command asked for (`mask` of KB_CHG_* bits, values in `sent`)
// over a context that may not show it yet.
void mh_overlay(mh_ata_t *u, const mh_ata_t *sent, uint32_t mask);

// ---- Energy -----------------------------------------------------------------------

// The query of the hourly energy since `from` (Unix seconds, floored to the
// hour here) until `to`, both in UTC, as "from=…&to=…&interval=Hour&measure=…".
bool mh_energy_query(long long from, long long to, char *out, size_t cap);

// The sum of the hourly buckets in an energy answer, Wh; buckets of 100 kWh
// or more are skipped (a counter wrap the service sometimes reports).
// False when it isn't an energy answer.
bool mh_energy_sum(const char *json, double *wh);

#ifdef __cplusplus
}
#endif

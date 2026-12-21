// SPDX-License-Identifier: GPL-3.0-or-later
//
// Mitsubishi Electric Wi-Fi interfaces (MAC-5x7/5x8) on the local network:
// the plaintext of their /smart requests and replies, the air conditioner's
// own bus frames inside them, and the mapping to kb_core's climate kind.
// No ESP-IDF headers, so it builds in the host tests. Spec:
// docs/mitsubishi-electric-protocols.md, Part 3.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MELEC_INTEGRATION_ID "melec"
#define MELEC_BRAND "Mitsubishi Electric"
#define MELEC_PROTOCOL_LOCAL "Wi-Fi Interface"

#define MELEC_FRAME_LEN 22
#define MELEC_MAC_LEN 13 // 12 lowercase hex digits and a NUL
#define MELEC_SERIAL_LEN 24
#define MELEC_VER_LEN 16

// What a status reply says. Groups the reply lacks keep their have_* false.
typedef struct {
    char mac[MELEC_MAC_LEN];          // from <MAC>, "" when absent
    char serial[MELEC_SERIAL_LEN];
    char app_ver[MELEC_VER_LEN];      // the interface's firmware
    int rssi;                         // dBm, 0 when absent

    // 0xC9 capabilities (identify frame in PROFILECODE)
    bool caps_known;
    bool heat, dry, fan_mode, fan_auto, has_vane, has_swing, outdoor_sensor, ext_range;
    uint8_t fan_speeds;               // 1..5
    float cool_min, cool_max, heat_min, heat_max, auto_min, auto_max; // with ext_range

    // 0x02 settings
    bool have_settings;
    bool power;
    uint8_t mode_raw;
    float setpoint;                   // NAN when neither scale has one
    bool fine_setpoint;               // the unit uses the enhanced scale
    uint8_t fan_raw;                  // 0 auto, 1, 2, 3, 5, 6
    uint8_t vane_v;                   // 0 auto, 1..5, 7 swing
    uint8_t vane_h;                   // low nibble: 0 auto, 1..5, 6..9 splits, 12 swing

    // 0x03 temperatures
    bool have_temps;
    float room;                       // NAN when absent
    float outdoor;                    // NAN when absent or while the unit is off

    // 0x04 errors
    bool have_error;
    uint16_t error_code;              // 0x8000: none

    // 0x06 operation
    bool have_op;
    bool operating;                   // the compressor runs
    uint16_t power_w;
    uint16_t energy_100wh;            // a counter in 100 Wh steps

    // 0x09 run state
    bool have_run;
    uint8_t run_flags;                // 0x02 defrost, 0x04 preheat, 0x08 standby
    uint8_t auto_sub;                 // in auto: 2 heating, 3 cooling

    int bad_frames;                   // frames skipped for length or checksum
} melec_status_t;

// The status request's plaintext.
#define MELEC_STATUS_REQUEST "<CSV></CSV>"

// A frame's checksum over bytes 1..20.
uint8_t melec_checksum(const uint8_t f[MELEC_FRAME_LEN]);

// Parse a status reply's plaintext (<LSV>…</LSV>). false when it isn't one
// or carries no MAC: then it didn't come from an interface.
bool melec_status_parse(const char *xml, melec_status_t *st);

// Take a reply into the last known status group by group: a group missing
// from it (or skipped for its checksum) keeps its last values, and
// capabilities, once known, stay.
void melec_status_merge(melec_status_t *into, const melec_status_t *from);

// Climate mode of a raw mode byte: auto for 8 and its read-only variants.
kb_mode_t melec_mode_from_raw(uint8_t raw);

// Fill kb_core's state and capabilities. `wide_vane`: the unit has shown a
// horizontal vane position, so its left/right swing is offered.
void melec_to_kb(const melec_status_t *st, bool wide_vane, kb_state_t *state, kb_caps_t *caps);

// The raw fan values a unit with n speeds takes, in kb_core's order
// (quiet first when it has one): returns the count, 0 for none.
int melec_fan_values(uint8_t speeds, bool *quiet, uint8_t out[5]);

// Build the plaintext of a settings command for a change, from the last
// status. `vane_fixed` and `hvane_fixed`: the positions to return to when
// a swing stops (0 auto). Writes "<CSV><CODE><VALUE>hex</VALUE></CODE></CSV>"
// into out and the status the command asks for into `after` (setpoint as
// clamped and rounded). Returns what it encodes, as KB_CHG_* bits: 0 when
// the change touches nothing this unit takes.
uint16_t melec_command(const melec_status_t *cur, const kb_change_t *chg, uint8_t vane_fixed, uint8_t hvane_fixed,
                       char *out, size_t cap, melec_status_t *after);

// Lay the settings a command asked for (`mask` of KB_CHG_* bits, values in
// `sent`) over a status that may not show them yet. True when `st`
// already showed all of them.
bool melec_status_overlay(melec_status_t *st, const melec_status_t *sent, uint16_t mask);

#ifdef __cplusplus
}
#endif

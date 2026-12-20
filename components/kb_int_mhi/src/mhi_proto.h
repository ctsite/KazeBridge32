// SPDX-License-Identifier: GPL-3.0-or-later
//
// The WF-RAC module's local API, with no ESP-IDF dependency (host-tested in
// test/host/test_mhi.c): request envelopes, replies, the base64 airconStat
// blob (a CNS/SPI state block with set-bits, CRC16 per block) and the
// mapping to kb_core's climate kind. Spec: docs/mhi-wfrac-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MHI_INTEGRATION_ID "mhi"
#define MHI_BRAND "Mitsubishi Heavy Industries"
#define MHI_PROTOCOL "WF-RAC"
#define MHI_PORT 51443

#define MHI_ID_LEN 33     // airconId or macAddress as the module gives it
#define MHI_FW_LEN 16
#define MHI_UUID_LEN 37   // 36 characters: the module keeps no more
#define MHI_STATE_LEN 18
#define MHI_BLOB_B64_LEN 96 // a command blob: 2 x (18 + 5 + 2) bytes in base64

#define MHI_SETPOINT_MIN 18.0f
#define MHI_SETPOINT_MAX 30.0f

// Raw temperature byte to tenths of a degree Celsius (mhi_tables.c).
extern const int16_t MHI_INDOOR_TENTHS[256];
extern const int16_t MHI_OUTDOOR_TENTHS[256];

// ---- Blob primitives ------------------------------------------------------

// CRC16-CCITT: polynomial 0x1021, initial 0xFFFF, no reflection, no final XOR.
uint16_t mhi_crc16(const uint8_t *data, size_t len);

// Standard base64 with padding. encode returns the length written (without
// the NUL), 0 when `cap` is too small; decode returns the byte count, or -1
// for invalid input or too small an output.
size_t mhi_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap);
int mhi_b64_decode(const char *in, uint8_t *out, size_t cap);

// ---- State ----------------------------------------------------------------

typedef struct {
    uint8_t raw[MHI_STATE_LEN];  // the RECEIVE block's state bytes as reported
    bool power;
    bool mode_known;
    uint8_t mode;                // kb_mode_t
    float setpoint;              // °C, NAN when out of range
    bool fan_known;
    uint8_t fan;                 // kb_fan_t: auto or levels 1..4
    bool swing_v;
    uint8_t ud_pos;              // up/down position bits, 0..3
    bool lr_reported;            // state[12] != 1: this frame carries the left/right vanes
    bool swing_h;                // only meaningful on units that report left/right
    uint8_t lr_pos;              // left/right position, 0..6 (raw & 0x1F)
    bool entrust;                // 3D auto
    bool compressor;             // this indoor unit calls for the compressor
    bool defrost;
    uint8_t model;               // state[0] & 0x7F
    uint8_t error;               // state[6]
    float room_temp;             // °C: the indoor segment, else state[5]
    bool room_from_segment;
    float outdoor_temp;          // °C, NAN when not reported
    float energy_kwh;            // the per-run counter, NAN when not reported
} mhi_stat_t;

// Parse a decoded blob: skip the COMMAND block, read the RECEIVE block's
// state and its segments. False when it is too short to hold them.
bool mhi_stat_parse(const uint8_t *data, size_t len, mhi_stat_t *out);
bool mhi_stat_decode(const char *b64, mhi_stat_t *out);

// The error code as the app shows it: "00", "E<n>" or "M<nn>".
void mhi_error_label(uint8_t raw, char out[8]);

// Map to kb_core. `state` holds the last known values on entry; fields the
// frame doesn't carry keep them. `lr_capable`: the unit has reported its
// left/right vanes at least once (legacy-signature units never do).
void mhi_stat_to_kb(const mhi_stat_t *st, bool lr_capable, kb_state_t *state, kb_caps_t *caps);

// ---- Commands -------------------------------------------------------------

// Build the setAirconStat blob for `chg` on top of `cur`: a COMMAND block
// that sets value and set-bit of only the fields the change touches, then a
// RECEIVE block describing the state after it, each with the "nothing to
// send" trailer and its CRC. `ud_fixed` (0..3) and `lr_fixed` (0..6) are the
// vane positions to use when a swing is turned off. Writes base64 to `out`
// and returns its length; 0 when the change has nothing this unit takes;
// -1 when `out` is too small. `after`, when not NULL, receives `cur` with
// the change applied.
int mhi_command_build(const mhi_stat_t *cur, const kb_change_t *chg, uint8_t ud_fixed, uint8_t lr_fixed,
                      bool lr_capable, char *out, size_t cap, mhi_stat_t *after);

// ---- Envelopes and replies -----------------------------------------------

// A request body (malloc'd; NULL when out of memory). `contents` is taken
// (may be NULL, as for getDeviceInfo). `opemode` adds the top-level
// "opemode": 0 of a setAirconStat under account management V2.
char *mhi_request(const char *command, const char *api_ver, const char *device_id, const char *operator_id,
                  int64_t timestamp, cJSON *contents, bool opemode);

cJSON *mhi_contents_aircon(const char *aircon_id);                     // {airconId}
cJSON *mhi_contents_set(const char *aircon_id, const char *stat_b64);  // {airconId, airconStat}
cJSON *mhi_contents_account(const char *account_id, const char *aircon_id, const char *timezone);

typedef struct {
    cJSON *root;               // owned; free with mhi_reply_free
    int result;                // -1 when absent or unreadable
    const cJSON *contents;     // NULL when absent
} mhi_reply_t;

// Parse a reply body whatever its declared type or HTTP status. False when
// it is not a JSON object.
bool mhi_reply_parse(const char *body, mhi_reply_t *r);
void mhi_reply_free(mhi_reply_t *r);

typedef struct {
    char aircon_id[MHI_ID_LEN];
    char mac[MHI_ID_LEN];
} mhi_devinfo_t;

bool mhi_devinfo_read(const cJSON *contents, mhi_devinfo_t *out);

typedef struct {
    const char *stat;          // base64 airconStat, points into the reply
    char firm_type[MHI_FW_LEN];
    char wireless[MHI_FW_LEN]; // wireless.firmVer, "" when absent
    char mcu[MHI_FW_LEN];      // mcu.firmVer, "" when absent
    int64_t expires;           // the write lock's end, Unix seconds; 0 when absent
    int accounts;              // numOfAccount, -1 when absent
} mhi_statinfo_t;

bool mhi_statinfo_read(const cJSON *contents, mhi_statinfo_t *out);

// What a result code means for that command, in English.
const char *mhi_result_text(const char *command, int code);

// Whether setAirconStat's result means "refused for now" (the write lock,
// or the indoor unit declined).
bool mhi_result_write_refused(int code);

// ---- Identity and account management --------------------------------------

// The operator id (a 36-character UUID) and the device id (at most 36
// characters) this bridge sends, derived from its base MAC (12 hex).
void mhi_operator_id(const char *bridge_mac12, char out[MHI_UUID_LEN]);
void mhi_device_id(const char *bridge_mac12, char out[MHI_UUID_LEN]);

// The unit's local id from its airconId: lowercased; false when it holds
// anything but letters, digits, '-' or '_', or is empty or too long.
bool mhi_local_id(const char *aircon_id, char *out, size_t len);

// Account management V2 (writes and registration under the unit's MAC),
// from the firmware as the official app decides it: ZT units (model 3) by
// their wireless version (40 or later), others by their MCU version
// (140-199 or 220-299). Anything unreadable is V1.
bool mhi_account_v2(int model, const char *wireless, const char *mcu);

#ifdef __cplusplus
}
#endif

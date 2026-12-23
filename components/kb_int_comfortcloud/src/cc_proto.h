// SPDX-License-Identifier: GPL-3.0-or-later
//
// Messages of Panasonic Comfort Cloud's app service
// (accsmart.panasonic.com): the request key, error answers, the device
// list, an air conditioner's status, the translation to and from kb_core's
// climate kind, and command bodies. No ESP-IDF headers, so the host tests
// build it. See docs/comfort-cloud-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CC_INTEGRATION_ID "comfortcloud"
#define CC_BRAND "Panasonic Comfort Cloud"
#define CC_PROTOCOL_NAME "Comfort Cloud" // shown on the unit detail page

// The service's host. A bench build may point it elsewhere.
#ifndef CC_API_BASE
#define CC_API_BASE "https://accsmart.panasonic.com"
#endif
#define CC_PATH_LOGIN "/auth/v2/login"
#define CC_PATH_GROUP "/device/group"
#define CC_PATH_STATUS_NOW "/deviceStatus/now/" // what the service last heard
#define CC_PATH_STATUS_LIVE "/deviceStatus/"    // asks the unit
#define CC_PATH_CONTROL "/deviceStatus/control"

#define CC_LOGIN_BODY "{\"language\":0}"
// The app's version as every request states it: the service refuses one it
// takes for too old (4106), and the bridge then looks the current one up.
#define CC_APP_VERSION "5.1.2"
#define CC_VERSION_LEN 16
#define CC_VERSION_LOOKUP "https://itunes.apple.com/lookup?id=1348640525"

#define CC_GUID_LEN 96                   // a device's GUID, NUL included
#define CC_GUID_PATH_LEN (3 * CC_GUID_LEN)
#define CC_NAME_LEN 64
#define CC_MODEL_LEN 32

// ---- Requests --------------------------------------------------------------

#define CC_TIMESTAMP_LEN 20 // "2026-01-02 03:04:05" and a NUL
#define CC_KEY_LEN 68       // 67 characters and a NUL

// X-App-Timestamp for a Unix time, in UTC.
void cc_timestamp(int64_t unix_s, char out[CC_TIMESTAMP_LEN]);
// X-Cfc-Api-Key for the same time and the access token.
bool cc_api_key(int64_t unix_s, const char *access_token, char out[CC_KEY_LEN]);

// The local part of a unit's ID: 32 hex digits of the GUID's SHA-256.
bool cc_local_id(const char *guid, char out[33]);
// Whether a GUID can be used: printable ASCII, not too long.
bool cc_guid_ok(const char *guid);
// The device's serial number out of its GUID ("<model>+<serial>"), or the
// whole GUID when it is written another way.
const char *cc_guid_serial(const char *guid);
// A GUID as it goes into a URL's path. The app writes a '/' in it as 'f';
// `slash_encoded` percent-encodes it instead (see the spec).
bool cc_guid_path(const char *guid, bool slash_encoded, char *out, size_t cap);

// clientId in the answer to CC_PATH_LOGIN.
bool cc_client_id_parse(const char *json, char *out, size_t cap);

// Versions, "5.1.2": -1, 0 or 1 as a is lower than, equal to or higher
// than b; one that isn't a version is the lowest.
bool cc_version_ok(const char *v);
int cc_version_cmp(const char *a, const char *b);
// The app's version in Apple's lookup reply.
bool cc_version_parse(const char *json, char out[CC_VERSION_LEN]);

// ---- Answers -----------------------------------------------------------------

// What an answer means for the session, from its status and body.
typedef enum {
    CC_ANS_OK = 0,
    CC_ANS_VERSION,     // 4106: the stated app version is too old
    CC_ANS_TOKEN,       // the access token isn't accepted
    CC_ANS_TERMS,       // 4103: new terms, to be accepted in the app
    CC_ANS_LIMIT,       // HTTP 429
    CC_ANS_DENIED,      // this device or request isn't the account's to use
    CC_ANS_PATH,        // the gateway knows no such path: a GUID written wrong
    CC_ANS_NO_ANSWER,   // 5005: the service can't reach the unit
    CC_ANS_TROUBLE,     // anything else
} cc_answer_t;

// *code receives the service's own number, 0 for none.
cc_answer_t cc_answer(int http_status, const char *body, int *code);

// ---- Devices -------------------------------------------------------------------

// An air conditioner, as a status or the device list states it. -1 marks a
// field that wasn't there.
typedef struct {
    // "parameters"
    int operate;        // 0 off, 1 on
    int mode;           // CC_MODE_*
    int last_mode;      // with CC_MODE_FAN: 2 = nanoe on its own
    int fan;            // 0 automatic, 1..5
    int eco;            // 0 normal, 1 Powerful, 2 Quiet
    int fan_auto;       // which louvres move: 0 both, 1 none, 2 vertical, 3 horizontal
    int ud, lr;         // louvre positions
    int air_dir;        // 1 and 3: no horizontal louvres
    int nanoe;          // 0 none, 1 off, 2.. on
    int econavi;        // 0 none, 1 off, 2 on
    int eco_func;       // ecoFunctionData, the same values
    int iauto;          // iAUTO-X, the same values
    float set_temp;     // °C, NAN when not stated
    float inside, outside;
    // Beside them: what the unit has, 0 or 1.
    int has_auto, has_cool, has_heat, has_dry, has_fan;
    int has_quiet, has_powerful, has_lr, has_nanoe, has_econavi, has_eco_func;
    int fan_steps;      // fanSpeedMode, ducted and commercial units: 0, 3 or 5
    int fan_dirs;       // fanDirectionMode, the same: 0 none, 3 limited, 5 swing
    int temp_unit;      // 0 °C
    int64_t stamp_ms;   // "timestamp", 0 when absent
    int type;           // the list's deviceType, -1 unknown
} cc_ac_t;

#define CC_MODE_AUTO 0
#define CC_MODE_DRY 1
#define CC_MODE_COOL 2
#define CC_MODE_HEAT 3
#define CC_MODE_FAN 4
#define CC_MODE_NANOE 5   // nanoe on its own; read back as 4 with last_mode 2
#define CC_MODE_CLOTHES 6 // clothes drying

void cc_ac_init(cc_ac_t *ac);

typedef struct {
    char guid[CC_GUID_LEN];
    char name[CC_NAME_LEN];
    char model[CC_MODEL_LEN];
    bool ac;            // an air conditioner the bridge can run
    cc_ac_t st;         // its state, without temperatures and most of has_*
} cc_device_t;

// The devices of a CC_PATH_GROUP reply, at most `max`; *total counts the
// ones left out too. Returns how many were filled, -1 when it isn't a
// device list.
int cc_devices_parse(const char *json, cc_device_t *out, int max, int *total);

// A status reply. `type` is the device's type from the list.
bool cc_status_parse(const char *json, int type, cc_ac_t *out);

// ---- kb_core's climate kind ------------------------------------------------------

// What the bridge remembers of a unit beside its last status.
typedef struct {
    int on_fan, on_eco; // fan and eco while it last ran, -1 unknown
    int nanoe_on;       // the value nanoe had while on, 0 unknown
    int pending;        // a mode chosen while off, sent when it turns on; -1 none
} cc_mem_t;

void cc_mem_init(cc_mem_t *m);
// Take in a status that was read.
void cc_mem_seen(cc_mem_t *m, const cc_ac_t *ac);

void cc_to_state(const cc_ac_t *ac, const cc_mem_t *m, kb_state_t *state);
// `caps` arrives with what was known before: a temperature sensor stays
// once it gave a reading, also while the unit is off and gives none.
void cc_to_caps(const cc_ac_t *ac, kb_caps_t *caps);

// The parameters a command changed, for cc_overlay.
#define CC_P_OPERATE (1u << 0)
#define CC_P_MODE (1u << 1)
#define CC_P_TEMP (1u << 2)
#define CC_P_FAN (1u << 3)
#define CC_P_ECO (1u << 4)
#define CC_P_FAN_AUTO (1u << 5)
#define CC_P_UD (1u << 6)
#define CC_P_LR (1u << 7)
#define CC_P_NANOE (1u << 8)
#define CC_P_ECONAVI (1u << 9)
#define CC_P_ECO_FUNC (1u << 10)
#define CC_P_IAUTO (1u << 11)

typedef struct {
    char *body;     // the request, or NULL when nothing is to be sent; the caller frees it
    uint32_t sent;  // CC_P_*
    cc_ac_t after;  // the status as the command leaves it
    cc_mem_t mem;   // and what is remembered then
} cc_command_t;

// The request for a change. False when out of memory.
bool cc_command(const char *guid, const cc_ac_t *ac, const cc_mem_t *m, const kb_change_t *chg, cc_command_t *out);

// Lay the parameters of a command just sent over a status that may be
// older than it.
void cc_overlay(cc_ac_t *ac, const cc_ac_t *sent, uint32_t fields);

#ifdef __cplusplus
}
#endif

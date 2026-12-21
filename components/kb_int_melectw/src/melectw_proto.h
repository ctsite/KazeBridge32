// SPDX-License-Identifier: GPL-3.0-or-later
//
// Messages of the cloud behind Mitsubishi Electric Taiwan's air
// conditioner app (api.lifegearapp.com): the sign-in and renewal bodies,
// the reply envelope, the device lists, an air conditioner's status and
// the translation to and from kb_core's climate kind. No ESP-IDF headers,
// so the host tests build it. See docs/mitsubishi-electric-protocols.md.
//
// Replies name their keys in PascalCase ("DeviceId") and requests in
// camelCase ("deviceId"), so replies are read with cJSON_GetObjectItem,
// which ignores case.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#define ME_INTEGRATION_ID "melectw"
#define ME_BRAND "Mitsubishi Electric Taiwan"
#define ME_PROTOCOL_NAME "IoT Module"   // shown on the unit detail page
#define ME_API_HOST "api.lifegearapp.com"
#define ME_API_BASE "https://" ME_API_HOST "/api/app/"
#define ME_PATH_LOGIN "UserAuth/Login"
#define ME_PATH_REFRESH "UserAuth/RefreshToken"
#define ME_PATH_AC_LIST "UserDevice/GetAirConditionerDevices"
#define ME_PATH_OTHER_LIST "UserDevice/GetVentilationDevices"
#define ME_PATH_AC "UserDevice/GetAirConditioner/"
#define ME_PATH_AC_SET "UserDevice/UpdateAirConditioner"

#define ME_BRAND_TYPE 1                 // the platform's brands: 0 LifeGear, 1 Mitsubishi
#define ME_CODE_LEN 16
#define ME_DEVICE_ID_LEN 64             // the cloud's device id, NUL included
#define ME_LOCAL_ID_MAX 39              // KB_ID_LEN - 1 - strlen("melectw:")
#define ME_NAME_LEN 64
#define ME_LIST_MAX 8                   // entries kept of each list in a status

// Machine types of the platform's device lists.
#define ME_MACHINE_AC 6

// ---- Replies ---------------------------------------------------------------

// A reply: {"Status": {"Success", "Code", "Message"}, "Data": ...}.
typedef struct {
    bool has_status;                    // a Status object was there
    bool success;                       // Status.Success, or true when absent
    char code[ME_CODE_LEN];             // Status.Code, "" when absent
    const cJSON *data;                  // Data, NULL when absent; points into the parsed tree
    bool pascal;                        // the keys came in PascalCase ("Status", "Data")
} me_reply_t;

// Parse a reply. Returns the tree (the caller deletes it), or NULL when it
// isn't JSON.
cJSON *me_reply_parse(const char *text, me_reply_t *out);

// Whether a refusal means the access token is no longer good (code 401xx).
bool me_code_is_token(const char *code);

// Whether a refusal means the account belongs to no family (HTTP 403, code
// 40301, seen on the device lists of an account without devices). Devices
// live in a family, which the app asks a new account to create or join.
bool me_refusal_no_family(int http_status, const char *code);

// ---- Sign-in ---------------------------------------------------------------

// JSON bodies; the caller frees them (they hold secrets). NULL when out of
// memory. `device_key` is the bridge's own installation id (me_uuid),
// `version` the firmware version, sent as the "device's" system version.
char *me_login_body(const char *account, const char *password, const char *device_key, const char *version);
char *me_refresh_body(const char *refresh_token, const char *device_key);

// The tokens in a sign-in or renewal reply's Data, as malloc'd copies.
// *refresh is NULL when the reply carries none. false without an access
// token.
bool me_parse_tokens(const cJSON *data, char **access, char **refresh);

// HasGroup in a sign-in reply's Data: 1 in a family, 0 in none, -1 absent.
int me_parse_has_family(const cJSON *data);

// A random UUID string from 16 random bytes: "8-4-4-4-12" upper case.
void me_uuid(const uint8_t random[16], char out[37]);

// ---- Device lists ------------------------------------------------------------

typedef struct {
    char id[ME_DEVICE_ID_LEN];
    char name[ME_NAME_LEN];
    int status;                         // 1 on, 2 off, 0 offline, -1 absent
    int machine;                        // MachineType, -1 absent
} me_device_t;

// The entries of a device list's Data, at most `max`. Entries without an id
// or with one too long to keep are skipped.
int me_parse_devices(const cJSON *data, me_device_t *out, int max);

// The unit id's part after "melectw:", from the cloud's device id: letters,
// digits, '-' and '_' in lower case; a long id is cut and ends in a hash of
// the whole. "" when nothing is left.
void me_local_id(const char *device_id, char out[ME_LOCAL_ID_MAX + 1]);

// ---- Status ----------------------------------------------------------------

typedef struct {
    float min, max;                     // NAN when the list is absent
} me_range_t;

typedef struct {
    int status;                         // DeviceStatus: 1 on, 2 off, 0 offline, -1 absent
    int mode;                           // ACMode: 0 auto, 1 cool, 2 heat, 3 dry, 4 fan; -1 absent
    uint8_t mode_list;                  // ACModeList as bits of those values; 0 = absent
    float set_temp;                     // NAN when absent
    bool half;                          // SupportsHalfDegree
    me_range_t cool, heat, autom;       // from CoolingTempList, HeatingTempList, AutoTempList
    int wind;                           // WindSpeedMode, -1 absent
    int winds[ME_LIST_MAX];             // WindSpeedModeList
    int n_winds;
    int auto_air;                       // IsAutomaticAirVolume: 1, 0, -1 absent
    int dir;                            // WindDirectionMode: 0 auto, 1-5 positions, 6 swing; -1 absent
    int dirs[ME_LIST_MAX];              // WindDirectionModeList
    int n_dirs;
    char name[ME_NAME_LEN];             // DeviceName
    char model[32];                     // DeviceCode
} me_ac_t;

#define ME_DIR_SWING 6

void me_ac_init(me_ac_t *ac);

// Read GetAirConditioner's Data. false when it isn't an object.
bool me_parse_ac(const cJSON *data, me_ac_t *ac);

// Translate into kb_core's climate kind. Power comes from DeviceStatus
// (there is no other power key); 0 (offline) leaves it off.
void me_ac_to_kb(const me_ac_t *ac, kb_state_t *state, kb_caps_t *caps);

// ---- Commands ----------------------------------------------------------------

// The body of PUT UpdateAirConditioner for a change: the device id and
// the fields that change, nothing else. `last_dir` is the vane position
// the unit had before swinging (0 when not known), which switching swing
// off returns to. `after`, when given, gets the status as the command
// leaves it, so later commands and polls build on it. *body is NULL when
// the unit has nothing of the change. false when out of memory.
bool me_command_body(const char *device_id, const me_ac_t *ac, const kb_change_t *chg, int last_dir, char **body,
                     me_ac_t *after);

// SPDX-License-Identifier: GPL-3.0-or-later
//
// Messages of the Exosite home appliance cloud (the phone API of an
// Exosite "solution"): the sign-in body and reply, the WebSocket requests
// and replies, device state, and the translation to and from kb_core's
// kinds. No ESP-IDF headers, so the host tests build it. See
// docs/exosite-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#define EX_INTEGRATION_ID "exosite"
#define EX_PROTOCOL_NAME "Exosite" // shown on the unit detail page
#define EX_DEVICE_LEN 40           // a device id, NUL included (24 hex digits seen)
#define EX_LOCAL_ID_MAX 39         // KB_ID_LEN - 1 - strlen("exosite:")
#define EX_TOKEN_MAX 1024
#define EX_SESSION_PATH "/api:1/session"
#define EX_PHONE_PATH "/api:1/phone"

// The apps whose accounts the bridge signs in to, each an Exosite
// solution of its own. Sign-in tries them in order and keeps the first
// that takes the login.
typedef struct {
    const char *app;  // stored in the account document, never changes
    const char *host;
} ex_app_t;

extern const ex_app_t EX_APPS[];
extern const int EX_N_APPS;

// Host of a stored app name, or NULL when this version doesn't know it.
const char *ex_app_host(const char *app);

// The fields the bridge reads, as the phone API names them ("H00" is
// TaiSEIA service 0x00 of the appliance class).
typedef enum {
    EX_F_POWER = 0,       // H00: 0 off, 1 on
    EX_F_MODE,            // H01: operating mode (not used yet)
    EX_F_TIMER,           // H02: off timer, hours
    EX_F_TARGET_HUMIDITY, // H03: %
    EX_F_ROOM_TEMP,       // H06: °C, signed 8-bit
    EX_F_HUMIDITY,        // H07: %
    EX_F_TANK,            // H0A: 1 tank full
    EX_F_FAN,             // H0E: 0 auto, 1 low, 2 medium, 3 high
    EX_F_ERROR,           // H12: fault bits
    EX_F_COUNT,
} ex_field_t;

#define EX_FIELD_BIT(f) (1u << (f))

// The appliance class in profile.esh.device_id (TaiSEIA's numbering).
#define EX_CLASS_AIR_CONDITIONER 1
#define EX_CLASS_DEHUMIDIFIER 4

typedef struct {
    uint32_t has;               // EX_FIELD_BIT of the fields with a value
    int32_t v[EX_F_COUNT];
} ex_status_t;

typedef struct {
    char model[32];             // profile.esh.model, e.g. "HT016A"
    char brand[24];             // profile.esh.brand
    int cls;                    // profile.esh.device_id, -1 when absent
    char firmware[24];          // profile.module.firmware_version
    char mac[18];               // "a0:76:4e:..." from profile.module.mac_address, or ""
    int connected;              // 1 the appliance is online, 0 not, -1 unknown
    uint32_t fields;            // EX_FIELD_BIT of the fields the device declares
} ex_info_t;

typedef struct {
    char device[EX_DEVICE_LEN];
    char name[64];              // properties.displayName, the name set in the app
    bool owner;                 // the account owns it (else shared with it)
} ex_listed_t;

// ---- Sign-in -------------------------------------------------------------

// JSON body of POST /api:1/session; the caller frees it (it holds the
// password). NULL when out of memory.
char *ex_session_body(const char *email, const char *password);

// The token from the reply to POST /api:1/session. false when absent or
// longer than `len` - 1.
bool ex_session_token(const char *reply, char *token, size_t len);

// The expiry of a JWT ("exp", Unix seconds), or 0 when it can't be read.
int64_t ex_token_expiry(const char *token);

// ---- WebSocket requests (the caller frees the text) -------------------------

char *ex_req_login(int id, const char *token);
char *ex_req_list(int id);
char *ex_req_get(int id, const char *device);
// `data` is the set of fields to change, e.g. {"H00":1}; not consumed.
char *ex_req_set(int id, const char *device, const cJSON *data);

// ---- Incoming messages -------------------------------------------------------

typedef enum {
    EX_MSG_OTHER = 0,
    EX_MSG_REPLY,               // {"id":..,"status":"ok"|..,"response":..}
    EX_MSG_EVENT,               // {"event":..,"data":{..}}
} ex_msg_kind_t;

typedef struct {
    ex_msg_kind_t kind;
    int id;                     // replies: the request id, -1 when none
    bool ok;                    // replies: status "ok"
    int code;                   // replies: error code, 0 when none (100: invalid token)
    char name[24];              // "response" or "event"
    char device[EX_DEVICE_LEN]; // events: data.device
    const cJSON *data;          // borrowed from the parsed root
} ex_msg_t;

#define EX_CODE_INVALID_TOKEN 100

// Parse one WebSocket text message. On true, *root is the parsed tree the
// caller deletes (m->data points into it).
bool ex_parse_msg(const char *text, size_t len, cJSON **root, ex_msg_t *m);

// The devices of a lst_device reply's data array. Returns how many were
// written to `out` (at most `max`).
int ex_parse_devices(const cJSON *data, ex_listed_t *out, int max);

// Merge a "status" object into `st` (fields the bridge doesn't use are
// skipped; a get reply carries all of them, a device_change only those
// that changed).
void ex_merge_status(const cJSON *status, ex_status_t *st);

// A get reply's data: the profile, connection and declared fields into
// `info`, the status into `st` (replacing it).
void ex_parse_get(const cJSON *data, ex_info_t *info, ex_status_t *st);

// A device_change event's data.changes: merges the status into `st` and,
// when present, the connection state into *connected (1 or 0). Returns
// true when anything the bridge uses changed.
bool ex_parse_change(const cJSON *changes, ex_status_t *st, int *connected);

// ---- kb_core ----------------------------------------------------------------

// The kind of a device, from its appliance class.
kb_kind_t ex_kind(const ex_info_t *info);

// Whether the bridge can run this device: a dehumidifier with at least
// power and a target humidity.
bool ex_supported(const ex_info_t *info);

// The state and caps of a supported device. `state` and `caps` start
// from the values passed in.
void ex_to_kb(const ex_info_t *info, const ex_status_t *st, kb_state_t *state, kb_caps_t *caps);

// The fields to set for a change, added to `data` (an object). Returns
// how many were added; 0 when the change asks for nothing the device has.
int ex_change_to_set(const ex_info_t *info, const kb_change_t *chg, cJSON *data);

// The fault bits of H12 as English text, e.g. "fan failure, humidity
// sensor fault", into `buf`. Returns buf.
const char *ex_fault_text(uint32_t bits, char *buf, size_t len);

// The local part of a unit ID: the device id in lowercase.
void ex_local_id(const char *device, char out[EX_LOCAL_ID_MAX + 1]);

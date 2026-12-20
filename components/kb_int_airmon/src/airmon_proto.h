// SPDX-License-Identifier: GPL-3.0-or-later
//
// Messages of the AIRMON cloud (api.wificontrolbox.com and its MQTT
// broker): the sign-in bodies and replies, the access token's claims, the
// device list, unit status, and the translation to and from kb_core's
// climate kind. No ESP-IDF headers, so the host tests build it. See
// docs/airmon-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#define AM_INTEGRATION_ID "airmon"
#define AM_PROTOCOL_NAME "AIRMON"       // shown on the unit detail page
#define AM_API_HOST "api.wificontrolbox.com"
#define AM_MQTT_URI "mqtt://appbroker.wificontrolbox.com:1883"
#define AM_CLIENT_ID "cngP1ABZCe96KmyE" // the app's OAuth client id
#define AM_PATH_AUTH "/v1/users/auth"
#define AM_PATH_PROFILE "/v1/users"
#define AM_PATH_DEVICES "/v1/devices"
#define AM_PATH_DEVICE_MAC "/v1/devices/mac/"

#define AM_MAC_LEN 24                   // a MAC as the cloud writes it, NUL included
#define AM_LOCAL_ID_MAX 40              // KB_ID_LEN - 1 - strlen("airmon:")
#define AM_TOPIC_LEN 64

#define AM_SETPOINT_MIN 18.0f
#define AM_SETPOINT_MAX 30.0f

// ---- Sign-in -------------------------------------------------------------

// JSON bodies of POST /v1/users/auth; the caller frees them (they hold
// secrets). NULL when out of memory.
char *am_auth_body(const char *email, const char *password);
char *am_refresh_body(const char *refresh_token);

// The tokens of a reply to POST /v1/users/auth, as malloc'd copies.
// *refresh is NULL when the reply carries none. false when there is no
// access token.
bool am_parse_tokens(const char *reply, char **access, char **refresh);

// The "iat" and "exp" claims of a JWT (Unix seconds, 0 when absent).
// false when the token's payload can't be read.
bool am_jwt_times(const char *jwt, int64_t *iat, int64_t *exp);

// Whether the token's acl.all claim lists "devices/<mac>/#" for this MAC
// (hex digits compared without regard to case). false when the claim is
// missing or unreadable.
bool am_jwt_acl_covers(const char *jwt, const char *mac);

// Whether the token carries an acl.all claim at all.
bool am_jwt_has_acl(const char *jwt);

// The account's profile from GET /v1/users: its numeric id and email.
bool am_parse_profile(const char *reply, int64_t *id, char *email, size_t email_len);

// ---- Units ------------------------------------------------------------------

// The local part of a unit ID: the MAC's hex digits in lowercase.
void am_local_id(const char *mac, char out[AM_LOCAL_ID_MAX + 1]);

// "aa:bb:cc:dd:ee:ff" for a MAC of 12 hex digits, else "".
void am_mac_display(const char *mac, char out[18]);

// "devices/<mac>/<leaf>", leaf "status/json" or "control/json". false
// when it doesn't fit.
bool am_topic(char *out, size_t len, const char *mac, const char *leaf);

// The MAC of a status topic ("devices/<mac>/status/json"). false for any
// other topic.
bool am_topic_status_mac(const char *topic, size_t topic_len, char *mac, size_t mac_len);

typedef struct {
    int64_t id;                 // the device id, 0 when absent
    char mac[AM_MAC_LEN];
    char name[64];              // the name set in the app
    char model[32];
    char firmware[24];
    int online;                 // 1 online, 0 offline, -1 unknown
} am_device_t;

// The devices of a GET /v1/devices reply ({"devices":[...]}). Returns how
// many were written to `out` (at most `max`), -1 when the reply isn't one.
int am_parse_devices(const char *reply, am_device_t *out, int max);

// Whether a GET /v1/devices answer means the account has no devices: the
// service answers such an account at once with HTTP 504 and no body
// (seen 2026-12-20), where a gateway that really timed out would have
// taken its time and sent a page.
bool am_devices_none(int status, const char *body);

// A GET /v1/devices/mac/<mac> reply: the device's details into `dev`, a
// detached copy of its "status" object into *status (the caller deletes
// it) and roomTemperature into *room (NAN when absent). false when the
// reply has no status object.
bool am_parse_full(const char *reply, am_device_t *dev, cJSON **status, float *room);

// A message of a status topic: either {"status":{...}, ...} or the status
// object on its own. Returns a detached status object the caller deletes,
// or NULL when the message is neither; *room and *online receive
// roomTemperature and isOnline when the message has them (NAN and -1
// otherwise).
cJSON *am_parse_push(const char *payload, size_t len, float *room, int *online);

// Merge a status object into `into`: each key of `from` replaces or joins
// the one in `into`, so keys only ever seen once are kept. "action" is
// never taken over.
void am_status_merge(cJSON *into, const cJSON *from);

// A string value of a status, or NULL.
const char *am_status_str(const cJSON *status, const char *key);

// The key names of a status, comma separated, for the log.
void am_status_keys(const cJSON *status, char *buf, size_t len);

// The state and caps of a unit from its status and room temperature
// (NAN when unknown). `state` and `caps` start from scratch.
void am_to_kb(const cJSON *status, float room, kb_state_t *state, kb_caps_t *caps);

// ---- Commands ---------------------------------------------------------------

#define AM_MAX_MESSAGES 6

// The messages for a change: one per status key the change touches, in
// the order operation, operationMode, setPoint, fanSpeed, louverSwinging,
// leftRightSwing. Each is the whole status (every key kept) with this and
// the earlier keys changed, plus an "action" object naming the key and
// its new value, the account's profile id and the device id. A mode change
// also sets powerfulMode and energySaving to "NORMAL" and mode3DAuto to
// "OFF", as the app does. `current` is the last known state (for the mode
// a setpoint belongs to). Fills out[i] with malloc'd JSON text and keys[i]
// with the key's name; returns how many, 0 when the change asks for
// nothing this unit has, -1 when out of memory.
int am_change_messages(const cJSON *status, const kb_state_t *current, const kb_change_t *chg, int64_t user_id,
                       int64_t device_id, char *out[AM_MAX_MESSAGES], const char *keys[AM_MAX_MESSAGES]);

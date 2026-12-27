// SPDX-License-Identifier: GPL-3.0-or-later
//
// Messages of the cloud behind the SkyportHome app (Daikin's mini splits in
// North America): the bodies of the sign-in and the renewal, what an answer
// means, the account's list, one unit's reading and commands, and the
// translation to and from kb_core's climate kind. No ESP-IDF headers, so
// the host tests build it. See docs/skyporthome-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kb_kinds.h"

#define SK_INTEGRATION_ID "skyporthome"
#define SK_BRAND "Daikin SkyportHome"
#define SK_PROTOCOL_NAME "SkyportHome"  // shown on the unit detail page

#define SK_PATH_LOGIN "/users/auth/login"
#define SK_PATH_RENEW "/users/auth/token"
#define SK_PATH_DEVICES "/devices"
#define SK_PATH_DATA "/deviceData/"      // and the cloud's id of a unit

#define SK_CLOUD_ID_LEN 48              // the cloud's id, a UUID, NUL included
#define SK_LOCAL_ID_LEN 36              // the part after "skyporthome:", NUL included
#define SK_NAME_LEN 64
#define SK_TEXT_LEN 24
#define SK_WHY_LEN 40

// ---- Answers ----------------------------------------------------------------

typedef enum {
    SK_ANSWER_OK = 0,
    SK_ANSWER_REFUSED,                  // the login or the token isn't good
    SK_ANSWER_LIMITED,                  // too many requests or tries
    SK_ANSWER_APP,                      // the account needs something done in the app
    SK_ANSWER_OFFLINE,                  // the unit isn't connected to the cloud
    SK_ANSWER_UNCLEAR,                  // refused, for a reason not known here
    SK_ANSWER_DOWN,                     // no answer to the question: the service's own trouble
} sk_answer_t;

// What an answer means. The service gives HTTP 400 for a refused token, a
// malformed request and a unit that is offline alike, so the message in its
// body counts before the status. `why` gets that message, "" without one.
sk_answer_t sk_answer(int status, const char *body, char why[SK_WHY_LEN]);

// ---- Sign-in ----------------------------------------------------------------

// JSON bodies, malloc'd; they hold secrets. NULL when out of memory.
char *sk_login_body(const char *email, const char *password);
char *sk_renew_body(const char *email, const char *refresh);

typedef struct {
    char *access, *refresh;             // malloc'd; refresh is NULL when the answer has none
    int seconds;                        // how long the access token is good
} sk_tokens_t;

// false without an access token.
bool sk_parse_tokens(const char *body, sk_tokens_t *out);

// ---- The account's list ------------------------------------------------------

typedef struct {
    char id[SK_CLOUD_ID_LEN];
    char name[SK_NAME_LEN];
    char model[SK_TEXT_LEN];            // "DENEB", "ONEPLUS", …
    char firmware[SK_TEXT_LEN];
    bool mini;                          // an indoor unit this integration can read
} sk_device_t;

// The devices of GET /devices, at most `max`; *total counts all of them.
// -1 when the answer isn't a list.
int sk_parse_devices(const char *body, sk_device_t *out, int max, int *total);

// Whether an id can go into an address as it is.
bool sk_id_ok(const char *id);

// Unit ids by the cloud's id, for devices whose adapter can't be asked for
// its MAC address: listed, never added.
void sk_local_of_cloud(const char *cloud_id, char out[SK_LOCAL_ID_LEN]);

// ---- A unit ------------------------------------------------------------------

// The settings a command may change, in groups of one per kb_mode_t where
// the unit keeps one for each mode.
enum {
    SK_POWER = 0,
    SK_MODE,
    SK_ECONO,
    SK_POWERFUL,
    SK_SETPOINT,                        // + kb_mode_t; none for dry and fan
    SK_FAN = SK_SETPOINT + KB_MODE_COUNT,
    SK_VANE_V = SK_FAN + KB_MODE_COUNT,
    SK_VANE_H = SK_VANE_V + KB_MODE_COUNT,
    SK_SETTINGS = SK_VANE_H + KB_MODE_COUNT,
};

typedef struct {
    uint32_t has;                       // bit per setting
    float v[SK_SETTINGS];
} sk_settings_t;

#define SK_BIT(s) (1u << (s))

typedef struct {
    sk_settings_t set;                  // what the unit has, as it is now
    float room, humidity, outdoor;      // NAN when not given
    int active;                         // the unit is heating or cooling: 1, 0, -1 unknown
    char local[SK_LOCAL_ID_LEN];        // the adapter's MAC address, 12 lower-case hex digits, "" when not given
    char mac[18];                       // the same with colons
    char name[SK_NAME_LEN];             // as set in the app
    char firmware[SK_TEXT_LEN];
    char fault[8];                      // "" without one
} sk_unit_t;

// Read GET /deviceData/<id>. false when it isn't an indoor unit's reading.
bool sk_parse_unit(const char *body, sk_unit_t *out);

// What the readings don't tell at all times: the unit's mode, which reads
// "auto" while it is off, and where its vanes stood before they swung.
typedef struct {
    int8_t mode;                        // kb_mode_t, -1 unknown
    int8_t vane[2][KB_MODE_COUNT];      // [up and down, left and right], -1 unknown
} sk_memory_t;

void sk_memory_init(sk_memory_t *m);
// Take in a reading. true when the mode changed.
bool sk_remember(sk_memory_t *m, const sk_unit_t *u);
// The mode the unit is in, or comes back in when it is off; kb_mode_t.
int sk_mode(const sk_unit_t *u, const sk_memory_t *m);

// Translate into kb_core's climate kind. `cool_only`: leave out heating
// and auto, and their temperatures.
void sk_unit_to_kb(const sk_unit_t *u, const sk_memory_t *m, bool cool_only, kb_state_t *state, kb_caps_t *caps);

// ---- Commands ----------------------------------------------------------------

typedef enum {
    SK_PLAN_OK = 0,
    SK_PLAN_NOTHING,                    // nothing of it applies to this unit
    SK_PLAN_NO_MODE,                    // the unit doesn't have that mode
} sk_plan_t;

// The settings to write for a change. Only settings the unit's reading has
// are used: one it doesn't know gets the whole request refused.
sk_plan_t sk_plan(const sk_unit_t *u, const sk_memory_t *m, const kb_change_t *chg, sk_settings_t *out);

// The body of PUT /deviceData/<id>. false when it doesn't fit.
bool sk_write_body(const sk_settings_t *w, char *out, size_t cap);

// Lay settings over others.
void sk_lay(const sk_settings_t *w, sk_settings_t *over);
// Take in settings the cloud just accepted: the unit as it should be now,
// the mode it is in or comes back in, and `pending`, what the next readings
// have to show.
void sk_sent(sk_unit_t *u, sk_memory_t *m, const sk_settings_t *w, sk_settings_t *pending);
// Whether a reading shows all of `w`.
bool sk_shown(const sk_settings_t *w, const sk_settings_t *read);

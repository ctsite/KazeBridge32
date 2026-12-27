// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Daikin Onecta protocol, the part without network: the requests of the
// sign-in and what their answers mean, tokens, the account's list, the
// mapping to kb_core's kinds, and commands. Spec:
// docs/onecta-protocols.md. No ESP-IDF headers, so the host tests build it
// (test/host/test_onecta.c).

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_integration.h"
#include "kb_kinds.h"

#define OC_INTEGRATION_ID "onecta"
#define OC_BRAND "Daikin Onecta"
#define OC_PROTOCOL_NAME "Onecta"

#define OC_ID_LEN 48                    // a gateway's id, a UUID so far
#define OC_POINT_LEN 32                 // a management point's embeddedId
#define OC_LOCAL_LEN 17                 // 12 hex digits of a MAC address, or 16 of a hash
#define OC_WHY_LEN 40                   // a reason from the service, for the log
#define OC_CODE_LEN 512                 // an authorization code
#define OC_TOKEN_MAX 6144               // the longest token kept
#define OC_URL_CAP 4096                 // the longest request line written

// The identifiers of an app at the service: the site key of its sign-in
// page, and the client ID and secret it asks for tokens with.
typedef struct {
    const char *key, *client, *secret;
} oc_app_t;

// The part of them that can change while the bridge runs, as
// onecta-app.json has it: in the firmware, on the project's site, and
// beside the stored tokens. The highest revision counts. The site key and
// the hosts aren't in it, so whoever writes that file can stop the sign-in
// but never have the password sent somewhere else.
#define OC_CLIENT_MAX 64
#define OC_SECRET_MAX 160
typedef struct {
    int revision;
    char client[OC_CLIENT_MAX + 1], secret[OC_SECRET_MAX + 1];
} oc_ids_t;
bool oc_ids_get(const cJSON *o, oc_ids_t *ids);
bool oc_ids_parse(const char *json, oc_ids_t *ids);
cJSON *oc_ids_doc(const oc_ids_t *ids);

// ---- Sign-in ------------------------------------------------------------------

// The addresses of steps 1, 2 and 4. False when one doesn't fit.
bool oc_url_authorize(char *out, size_t cap, const char *base, const oc_app_t *app, const char *challenge,
                      const char *state);
bool oc_url_bootstrap(char *out, size_t cap, const char *base, const oc_app_t *app, const char *context);
bool oc_url_continue(char *out, size_t cap, const char *base, const oc_app_t *app, const char *context,
                     const char *login_token);
// The form of step 3. It holds the password: wipe it.
bool oc_login_form(char *out, size_t cap, const oc_app_t *app, const char *user, const char *password);
// The forms of the token requests, and their header "Basic …".
bool oc_code_form(char *out, size_t cap, const char *code, const char *verifier);
bool oc_renew_form(char *out, size_t cap, const char *refresh);
bool oc_basic(char *out, size_t cap, const oc_app_t *app);

// `context` from step 1's Location. False with the service's reason in
// `why` when there is none.
bool oc_context(const char *location, char *context, size_t cap, char why[OC_WHY_LEN]);
// Whether that Location says that the service doesn't know the app.
bool oc_unknown_app(const char *location);
// The code from step 4's Location, which must be the app's own address. A
// `state` that comes along must be the one sent.
bool oc_code(const char *location, const char *state, char *code, size_t cap, char why[OC_WHY_LEN]);

typedef enum {
    OC_LOGIN_OK = 0,
    OC_LOGIN_WRONG,                     // address or password
    OC_LOGIN_UNFINISHED,                // something is left to do in the Onecta app
    OC_LOGIN_LOCKED,                    // too many tries, or a CAPTCHA wanted
    OC_LOGIN_TWO_STEP,                  // a second factor, which the bridge can't answer
    OC_LOGIN_REFUSED,                   // the request or the account, for another reason
    OC_LOGIN_LATER,                     // the service has a problem
    OC_LOGIN_UNREADABLE,                // an answer without what it should have
} oc_login_t;

// Step 3's answer. *code: the service's errorCode, -1 when it isn't there.
// `token`: the login token, only with OC_LOGIN_OK.
oc_login_t oc_login_read(const char *body, long *code, char *token, size_t cap);

typedef enum {
    OC_TOKENS_OK = 0,
    OC_TOKENS_ENDED,                    // the refresh token (or the code) isn't taken any more
    OC_TOKENS_WITHDRAWN,                // the app's identifiers aren't: only a new firmware helps
    OC_TOKENS_LATER,                    // anything else: the tokens stay
} oc_tokens_t;

// The token endpoint's answer. The body's `error` decides before the
// status: made-up identifiers were answered with HTTP 403.
oc_tokens_t oc_tokens_class(int status, const char *body, bool has_access, char why[OC_WHY_LEN]);
// Seconds until a token with `expires_in` seconds is renewed.
int oc_renew_in(int expires_in);
// Seconds to wait after the nth failed renewal in a row (from 1).
int oc_renew_wait(int nth);

// ---- Request budget ---------------------------------------------------------------

// What the service says about its limits, as far as it does.
typedef struct {
    int day, day_left;                  // -1 when not stated
    int minute, minute_left;
    int retry_after;                    // seconds
} oc_limits_t;

void oc_limits_init(oc_limits_t *l);
// Take one header of an answer, in any case of letters.
void oc_limits_header(oc_limits_t *l, const char *name, const char *value);
// Seconds between two lists: 300, or 1800 when the day's limit is small or
// nearly used up.
int oc_list_every(const oc_limits_t *l);
// Seconds without any request after HTTP 429.
int oc_pause(const oc_limits_t *l);

// At most this many commands in any minute, unless the service says more
// are left.
#define OC_BURST 15
typedef struct {
    int64_t at[OC_BURST];               // ms, when the last ones went out, 0 never
    int next;
} oc_burst_t;

// Milliseconds a command has to wait now; 0: send it, and note that.
int oc_burst_wait(oc_burst_t *b, const oc_limits_t *l, int64_t now_ms);

// ---- Units ------------------------------------------------------------------------

// A fan speed or louver word a mode offers.
#define OC_FAN_AUTO 1u
#define OC_FAN_QUIET 2u
#define OC_FAN_FIXED 4u
#define OC_DIR_STOP 1u
#define OC_DIR_SWING 2u
#define OC_DIR_FIXED 4u

typedef struct {
    float value, min, max, step;
} oc_target_t;                          // value NAN: the mode has none

typedef struct {
    uint8_t words, now;                 // OC_FAN_*: offered, and the one in use (0 unknown)
    int8_t level, level_min, level_max; // of "fixed"; level_max 0: none
    uint8_t v_words, v_now, h_words, h_now; // OC_DIR_*
} oc_fan_t;

// The modes of air purifiers, in the order of their table.
#define OC_PURIFIER_MODES 7
#define OC_PURIFIER_MANUAL 0

typedef struct {
    char id[OC_ID_LEN];                 // the cloud's, for commands
    char point[OC_POINT_LEN];           // embeddedId of the main point
    char local[OC_LOCAL_LEN];           // the unit ID's part after "onecta:"
    char mac[KB_MAC_LEN];               // with colons, "" when not stated
    char name[KB_NAME_LEN];
    char model[KB_MODEL_LEN];
    char gateway[KB_MODEL_LEN];         // the adapter's model
    char firmware[KB_FW_LEN];
    kb_kind_t kind;                     // KB_KIND_UNKNOWN: one the bridge can't run
    bool hub;                           // no device of its own: not listed
    bool online;
    bool holiday;
    int8_t power;                       // 1, 0, -1 unknown
    // Air conditioners.
    uint8_t modes;                      // KB_MODE_BIT of the offered ones
    int8_t mode;                        // kb_mode_t, -1 unknown
    oc_target_t target[KB_MODE_COUNT];
    oc_fan_t fan[KB_MODE_COUNT];        // an air purifier's manual mode is fan[0]
    uint32_t feat, feat_on;             // KB_FEAT_*
    // Air purifiers: the offered modes by their place in the table.
    uint8_t n_air;
    uint8_t air[OC_PURIFIER_MODES];
    int8_t air_now;                     // place in `air`, -1 unknown
    float room, outdoor, humidity;      // NAN when not stated
    int32_t pm25, pm10;                 // -1 when not stated
} oc_unit_t;

// One object of the list. False when it isn't a gateway (no id).
bool oc_unit_read(const cJSON *gateway, oc_unit_t *u);

// Translate into kb_core's kinds. What a mode offers differs, but the
// capabilities are those of all modes together: the home apps build an
// accessory from them, and it must not change with the mode.
void oc_unit_to_kb(const oc_unit_t *u, kb_state_t *state, kb_caps_t *caps);

// ---- The list as it arrives ---------------------------------------------------------

// Cuts the list, one array of 5 to 11 KB for each gateway, into its
// objects while it is read, so that only one of them is held.
typedef struct oc_list oc_list_t;
typedef void (*oc_list_cb)(const char *object, size_t len, void *ctx);

// Objects longer than `max` are left out and counted.
oc_list_t *oc_list_new(size_t max, oc_list_cb cb, void *ctx);
// False when it is no list, or without memory: the rest is of no use.
bool oc_list_feed(oc_list_t *l, const char *data, size_t len);
// Whether the whole list came: half of one could lack units without a sign.
bool oc_list_whole(const oc_list_t *l);
size_t oc_list_bytes(const oc_list_t *l);
size_t oc_list_longest(const oc_list_t *l);
int oc_list_left_out(const oc_list_t *l);
void oc_list_free(oc_list_t *l);

// ---- Commands -----------------------------------------------------------------------

// What one request changes.
typedef enum {
    OC_SET_POWER = 0,                   // arg: 0 or 1
    OC_SET_MODE,                        // arg: kb_mode_t
    OC_SET_AIR,                         // arg: an air purifier's mode, by its place in the table
    OC_SET_TARGET,                      // number, of `mode`
    OC_SET_FAN,                         // arg: OC_FAN_*, of `mode`
    OC_SET_LEVEL,                       // number, of `mode`
    OC_SET_DIR_V,                       // arg: OC_DIR_*, of `mode`
    OC_SET_DIR_H,
    OC_SET_FEATURE,                     // arg: one KB_FEAT_* bit, with OC_FEATURE_ON or without
} oc_set_t;

#define OC_FEATURE_ON (1u << 31)

typedef struct {
    uint8_t set;                        // oc_set_t
    uint8_t mode;                       // kb_mode_t; 0 for an air purifier's manual mode
    bool air;                           // it is an air purifier's
    uint32_t arg;
    float number;
} oc_step_t;

#define OC_STEPS_MAX 12

typedef enum {
    OC_PLAN_OK = 0,                     // *n steps, 0 when the unit is as asked already
    OC_PLAN_NO_MODE,                    // the unit doesn't have the mode
    OC_PLAN_NOTHING,                    // nothing asked for that this unit has in its mode
} oc_plan_t;

// The requests for a change, in the order they go out: power on, mode,
// target, fan, louvers, special modes; power off alone. `fresh`: `u` is as
// the unit is now, so what it has already is left out. An older status may
// have been changed with the remote since, and then all that was asked for
// goes out.
oc_plan_t oc_plan(const oc_unit_t *u, const kb_change_t *chg, bool fresh, oc_step_t *steps, int *n);
bool oc_step_url(char *out, size_t cap, const char *base, const oc_unit_t *u, const oc_step_t *s);
bool oc_step_body(char *out, size_t cap, const oc_step_t *s);
// The unit as a step leaves it, and whether it is so already.
void oc_step_apply(oc_unit_t *u, const oc_step_t *s);
bool oc_step_done(const oc_unit_t *u, const oc_step_t *s);

typedef enum {
    OC_ANSWER_DONE = 0,
    OC_ANSWER_TOKEN,                    // the access token isn't taken
    OC_ANSWER_LIMITED,                  // too many requests
    OC_ANSWER_AGAIN,                    // the service's trouble: once more in a moment
    OC_ANSWER_REFUSED,                  // `why` says what for
} oc_answer_t;

oc_answer_t oc_answer(int status, const char *body, char why[OC_WHY_LEN]);

// The list may show the old values for minutes after a command. What a
// command changed stays as sent until a list read later agrees.
#define OC_OVERLAY_MS (180 * 1000)
typedef struct {
    int n;
    oc_step_t s[OC_STEPS_MAX];
    int64_t sent_ms;
} oc_overlay_t;

void oc_overlay_add(oc_overlay_t *o, const oc_step_t *steps, int n, int64_t now_ms);
// Lay it over a unit from a list asked for at `read_ms`. Steps the list
// agrees with are done; after OC_OVERLAY_MS the list has the last word.
void oc_overlay_lay(oc_overlay_t *o, oc_unit_t *u, int64_t read_ms, int64_t now_ms);

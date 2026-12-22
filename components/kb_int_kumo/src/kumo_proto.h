// SPDX-License-Identifier: GPL-3.0-or-later
//
// Mitsubishi Electric's kumo adapters (United States and Canada): what the
// two clouds and the adapter's local interface say and take, turned into
// one state, one set of capabilities and one kind of command. No ESP-IDF
// headers, so the host tests run all of it.
// Spec: docs/mitsubishi-comfort-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

// Both are permanent once released: the id is part of every unit ID, and
// the brand is what people know the integration by.
#define KM_INTEGRATION_ID "kumo"
#define KM_BRAND "Mitsubishi Electric US/Canada"

// How a unit is reached, as shown on its page.
#define KM_PROTOCOL_LOCAL "Kumo"
#define KM_PROTOCOL_US "Comfort"
#define KM_PROTOCOL_CA "kumo cloud"

// The app versions the clouds are told. v3 refuses a request without one.
#define KM_V3_APP_VERSION "3.2.4"
#define KM_V2_APP_VERSION "2.2.0"

#define KM_SERIAL_LEN 40
#define KM_SITE_LEN 40
#define KM_NAME_LEN 64
#define KM_MAC_LEN 13            // 12 lowercase hex digits
#define KM_PASS_LEN 64           // base64, 40 characters seen
#define KM_CRYPTO_LEN 48         // hex, 18 characters seen
#define KM_FW_LEN 24
#define KM_MODEL_LEN 32
#define KM_WORD_LEN 20
#define KM_TOKEN_LEN 65          // 64 hex digits
#define KM_LOCAL_ID_MAX 42       // KB_ID_LEN (48) less "kumo:" and the NUL

typedef enum {
    KM_FAN_UNKNOWN = 0,
    KM_FAN_AUTO,
    KM_FAN_SUPER_QUIET,
    KM_FAN_QUIET,
    KM_FAN_LOW,
    KM_FAN_POWERFUL,
    KM_FAN_SUPER_POWERFUL,
} km_fan_t;

typedef enum {
    KM_VANE_UNKNOWN = 0,
    KM_VANE_AUTO,
    KM_VANE_HORIZONTAL,
    KM_VANE_MIDHORIZONTAL,
    KM_VANE_MIDPOINT,
    KM_VANE_MIDVERTICAL,
    KM_VANE_VERTICAL,
    KM_VANE_SWING,
} km_vane_t;

// What a unit reports, whichever way it came. NAN, -1 and *_UNKNOWN stand
// for what a report leaves out or says in a word this code doesn't know.
typedef struct {
    bool power;
    int8_t mode;                 // kb_mode_t, -1 when off or not known
    int8_t prev_mode;            // the mode before, when the cloud says it
    float cool, heat;            // the two setpoints, °C
    float mid;                   // a target set for auto and not sent yet, else NAN
    float room, humidity;
    uint8_t fan;                 // km_fan_t
    uint8_t vane;                // km_vane_t
    bool pending_cool;           // v3: the unit itself still has another value
    bool pending_heat;
    bool connected;              // the cloud's opinion
    bool placeholder;            // v3 sent a stand-in record, not a reading
    int32_t silent_s;            // v2: seconds since the unit was heard, -1 when not given
    int64_t updated_s;           // v3: Unix time of the record, 0 when not given
    char odd[KM_WORD_LEN];       // a word not known, for the log
} km_state_t;

// A command. Only what `mask` names is sent.
typedef enum {
    KM_W_OFF = 1u << 0,
    KM_W_MODE = 1u << 1,         // and on
    KM_W_COOL = 1u << 2,
    KM_W_HEAT = 1u << 3,
    KM_W_FAN = 1u << 4,
    KM_W_VANE = 1u << 5,
    KM_W_MID = 1u << 6,          // a target for auto: held for an off unit, never sent as such
} km_want_bit_t;

typedef struct {
    uint8_t mask;
    bool unit_on;                // the unit is on: values may go without a mode
    uint8_t mode;                // kb_mode_t
    float cool, heat, mid;
    uint8_t fan;                 // km_fan_t
    uint8_t vane;                // km_vane_t
} km_want_t;

typedef struct {
    float min, max;              // NAN when not given
} km_range_t;

// What the unit's own profile says it can do.
typedef struct {
    bool dry, heat, vent;
    int8_t auto_flag;            // hasModeAuto: 1, 0, or -1 when not given
    uint8_t fans;                // numbered speeds as given
    bool fan_auto, vane_swing, dry_target;
    bool ranges;                 // the setpoint maps are there
    km_range_t cool_r, heat_r, auto_r;
} km_profile_t;

// What the person or the installer narrowed.
typedef struct {
    float min_cool, max_heat;    // NAN when not given
    int8_t auto_on;              // v2 autoModeEnabled: 1, 0, or -1 when not given
    bool auto_prevented;         // local autoModePrevention
    bool no_dry, no_heat;        // local userHasMode… is false
} km_limits_t;

// The two together.
typedef struct {
    uint8_t modes;               // KB_MODE_BIT mask
    uint8_t fans;                // 0 (none), 3, 4 or 5 speeds
    bool fan_auto, swing, dry_target, humidity;
    km_range_t cool, heat, autom;
} km_caps_t;

// One unit of an account.
typedef struct {
    char serial[KM_SERIAL_LEN];  // as the cloud writes it
    char name[KM_NAME_LEN];
    char mac[KM_MAC_LEN];
    char pass[KM_PASS_LEN];      // the pair for the local interface, or both ""
    char crypto[KM_CRYPTO_LEN];
    char fw[KM_FW_LEN];
    bool headless;               // a kumo station: no air conditioner
    bool gone;                   // no longer on the account; its pair is kept
    bool has_caps;
    km_caps_t caps;
} km_rec_t;

// ---- Text ---------------------------------------------------------------------------

// Copy, cut at a character's border when it is too long.
void km_copy(char *dst, size_t cap, const char *src);
// 12 lowercase hex digits from any usual spelling, or "".
void km_mac(const char *text, char out[KM_MAC_LEN]);
// Letters, digits, '-' and '_' only: what may go into a URL as it is.
bool km_url_safe(const char *id);
// The unit ID's part after "kumo:".
void km_local_id(const char *serial, char out[KM_LOCAL_ID_MAX + 1]);
// The last characters of a serial, for the log, which never gets it whole.
const char *km_tail(const char *serial);
// Unix time from "2026-01-02T03:04:05.678Z", 0 when it isn't one.
int64_t km_iso_time(const char *text);
// Parse a reply. Bytes that aren't UTF-8 are blanked first (names come
// padded with 0xFF), and nesting deeper than 16 is refused: the parser
// recurses. Changes `text`.
cJSON *km_json(char *text, size_t len);

// ---- The local interface's token ----------------------------------------------------------

typedef struct {
    uint8_t p[KM_PASS_LEN];
    size_t p_len;
    uint8_t c[9];
} km_key_t;

bool km_key_parse(const char *password, const char *crypto_serial, km_key_t *out);
bool km_token(const km_key_t *k, const char *body, size_t len, char out[KM_TOKEN_LEN]);

// ---- Sign-in ----------------------------------------------------------------------------

typedef enum {
    KM_SIGN_OK = 0,
    KM_SIGN_REFUSED,             // wrong email or password, or refused for being too fast
    KM_SIGN_LOCKED,              // refused for now, and said so
    KM_SIGN_COUNTRY,             // HTTP 500: what an account of the other country gets
    KM_SIGN_TROUBLE,
} km_sign_t;

char *km_sign_in_body(const char *user, const char *password, const char *app_version);
char *km_v3_refresh_body(const char *refresh);
// The tokens of a sign-in ({"token": {…}}) or a renewal (flat), malloc'd.
bool km_v3_tokens(const cJSON *root, char **access, char **refresh);
km_sign_t km_v3_sign_verdict(int http, const cJSON *root);
// How long a token lives, in seconds, or -1 when it doesn't say.
int32_t km_jwt_life(const char *token);

// ---- The US cloud (v3) --------------------------------------------------------------------

int km_v3_sites(const cJSON *root, char ids[][KM_SITE_LEN], int max);
// The zones' units, written to out[n…]; returns the new count.
int km_v3_zones(const cJSON *root, km_rec_t *out, int n, int max);
bool km_v3_device(const cJSON *root, km_state_t *st, char model[KM_MODEL_LEN]);
bool km_v3_limits(const cJSON *root, km_limits_t *lim, char mac[KM_MAC_LEN], char fw[KM_FW_LEN]);
char *km_v3_command(const char *serial, const km_want_t *w);
// The reason in an error reply, "" when there is none.
void km_v3_error(const cJSON *root, char *out, size_t cap);
#define KM_V3_NEEDS_MODE "modeRequiredWhenDeviceOff"

// ---- The Canadian cloud (v2) --------------------------------------------------------------

typedef enum { KM_V2_OK = 0, KM_V2_TOKEN, KM_V2_ODD } km_v2_t;

char *km_v2_query(const char *token, const char *serial);
char *km_v2_command(const char *token, const char *serial, const km_want_t *w);
km_v2_t km_v2_status(int http, const cJSON *root, km_state_t *st);
km_v2_t km_v2_taken(int http, const cJSON *root);

// ---- The local interface ------------------------------------------------------------------

typedef enum {
    KM_LOCAL_OK = 0,
    KM_LOCAL_SILENT,             // no connection, or no answer
    KM_LOCAL_REFUSED,            // device_authentication_error
    KM_LOCAL_MEMORY,             // serializer_error, __no_memory
    KM_LOCAL_VALUE,              // a value it doesn't take
    KM_LOCAL_ODD,                // an answer that isn't one
} km_local_t;

#define KM_LOCAL_STATUS "{\"c\":{\"indoorUnit\":{\"status\":{}}}}"
#define KM_LOCAL_PROFILE "{\"c\":{\"indoorUnit\":{\"profile\":{}}}}"
#define KM_LOCAL_ADAPTER "{\"c\":{\"adapter\":{\"status\":{}}}}"
#define KM_LOCAL_SENSOR "{\"c\":{\"sensors\":{\"0\":{}}}}"
#define KM_LOCAL_MHK2 "{\"c\":{\"mhk2\":{\"status\":{}}}}"

// Parse a reply: the object at r.<a>.<b> inside *root (free that one), or
// NULL with the reason. `why` names it for the log.
const cJSON *km_local_reply(char *text, size_t len, const char *a, const char *b, cJSON **root, km_local_t *res,
                            char *why, size_t why_len);
bool km_local_state(const cJSON *status, km_state_t *st);
void km_local_limits(const cJSON *adapter, km_limits_t *lim);
// From a sensor's or the wall thermostat's node; NAN when it has none.
float km_local_humidity(const cJSON *node);
// `fans`: a four-speed unit writes one of its words with a capital.
char *km_local_command(const km_want_t *w, int fans);

// ---- Capabilities and mapping --------------------------------------------------------------

void km_state_init(km_state_t *st);
void km_profile_init(km_profile_t *p);
void km_limits_init(km_limits_t *lim);
// v3 (an array of one) and the local interface (an object).
bool km_profile(const cJSON *root, km_profile_t *p);
void km_caps_make(const km_profile_t *p, const km_limits_t *lim, km_caps_t *caps);
// Before anything has been read: what most of these units have.
void km_caps_default(km_caps_t *caps);
cJSON *km_caps_to_json(const km_caps_t *caps);
bool km_caps_from_json(const cJSON *o, km_caps_t *caps);
bool km_caps_same(const km_caps_t *a, const km_caps_t *b);

uint8_t km_fan_to_kb(uint8_t fan, int fans);     // KM_FAN_* → kb_fan_t, 0xFF when not known
uint8_t km_fan_from_kb(uint8_t fan, int fans);
void km_to_kb(const km_state_t *st, const km_caps_t *caps, kb_state_t *state, kb_caps_t *kc);

// Auto is a band: the unit heats below `heat` and cools above `cool`, and
// the bridge shows and sets its middle. These two are each other's inverse
// on the half-degree grid (test_kumo.c), as long as the band fits `r`.
#define KM_BAND_MIN 1.5f
#define KM_BAND_NEW 2.0f
void km_band(float target, float width, km_range_t r, float *heat, float *cool);
float km_band_middle(float heat, float cool);

// ---- The account document's units --------------------------------------------------------------

// A local pair that a unit has answered to.
typedef struct {
    char serial[KM_SERIAL_LEN];
    char pass[KM_PASS_LEN];
    char crypto[KM_CRYPTO_LEN];
} km_pair_t;

// The "units" array to store after a sign-in: what the service lists now
// over what was stored. Pairs can't be fetched again everywhere, so none is
// lost: an empty one never replaces one, a proved one is never replaced by
// one that isn't, and a unit gone from the account keeps its entry.
cJSON *km_units_merge(const cJSON *old, const km_rec_t *recs, int n, const km_pair_t *proved, int n_proved, int max);
int km_units_read(const cJSON *units, km_rec_t *out, int max);

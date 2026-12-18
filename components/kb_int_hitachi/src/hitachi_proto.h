// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Hitachi (Taiwan) AirCloud Home cloud protocol: Cognito request bodies
// and replies, the device list, MQTT topics and payloads, and the mapping
// between the cloud's status fields and kb_core's climate kind. Pure C
// (kb_kinds.h, cJSON, libc) so the host tests cover all of it. The
// transport lives in hitachi_https.c and hitachi_session.c.
//
// Protocol notes: docs/hitachi-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- Backend coordinates (the vendor app's public constants) ----------------

#define HI_REGION "ap-northeast-1"
#define HI_COGNITO_IDP_HOST "cognito-idp." HI_REGION ".amazonaws.com"
#define HI_COGNITO_IDENTITY_HOST "cognito-identity." HI_REGION ".amazonaws.com"
#define HI_COGNITO_CLIENT_ID "7kfnjsb66ei1qt5s5gjv6j1lp6"
#define HI_COGNITO_USER_POOL_ID HI_REGION "_aTZeaievK"
#define HI_IOT_API_HOST "iot-api.jci-hitachi-smarthome.com"
#define HI_MQTT_HOST "a8kcu267h96in-ats.iot." HI_REGION ".amazonaws.com"
#define HI_MQTT_PATH "/mqtt"
#define HI_SIGV4_SERVICE "iotdevicegateway"

#define HI_TARGET_INITIATE_AUTH "AWSCognitoIdentityProviderService.InitiateAuth"
#define HI_TARGET_GET_USER "AWSCognitoIdentityProviderService.GetUser"
#define HI_TARGET_GET_CREDENTIALS "AWSCognitoIdentityService.GetCredentialsForIdentity"
#define HI_COGNITO_CONTENT_TYPE "application/x-amz-json-1.1"
#define HI_USER_AGENT "Dalvik/2.1.0"

#define HI_PROTOCOL_NAME "AirCloud Home" // shown on the unit detail page

// Device types in the device list.
#define HI_TYPE_CLIMATE 1
#define HI_TYPE_DEHUMIDIFIER 2
#define HI_TYPE_AIR_PURIFIER 3

// AWS IoT allows ThingNames of up to 128 characters. The cloud's own are
// "<region>:<identity UUID>_<number>", about 66.
#define HI_THING_LEN 129
#define HI_IDENTITY_LEN 64
#define HI_LOCAL_ID_MAX 39 // KB_ID_LEN - 1 - strlen("hitachi:")

// ---- Cognito ----------------------------------------------------------------

typedef enum {
    HI_AUTH_OK = 0,
    HI_AUTH_REJECTED,   // the login (or the refresh token) is not accepted
    HI_AUTH_THROTTLED,  // too many attempts; try again later
    HI_AUTH_CHALLENGE,  // the account wants an interactive step (new password, MFA)
    HI_AUTH_ERROR,      // anything else: server error, malformed reply
} hi_auth_result_t;

typedef struct {
    char *access_token;   // malloc'd
    char *id_token;       // malloc'd
    char *refresh_token;  // malloc'd; absent from a refresh reply
    int32_t expires_in;   // seconds
} hi_tokens_t;

void hi_tokens_free(hi_tokens_t *t);

// Request bodies (malloc'd JSON, NULL when out of memory).
char *hi_cognito_password_body(const char *user, const char *password);
char *hi_cognito_refresh_body(const char *refresh_token);
char *hi_cognito_get_user_body(const char *access_token);
char *hi_cognito_credentials_body(const char *identity_id, const char *id_token);

// Classify a Cognito error reply ({"__type": ..., "message": ...}). `err`
// receives a short English reason for the log and the account state.
hi_auth_result_t hi_cognito_error(int http_status, const char *body, char *err, size_t err_len);

// Parse an InitiateAuth reply. On HI_AUTH_OK fills `out` (the caller frees it
// with hi_tokens_free); otherwise classifies the error.
hi_auth_result_t hi_cognito_parse_auth(int http_status, const char *body, hi_tokens_t *out, char *err,
                                       size_t err_len);

typedef struct {
    char identity_id[HI_IDENTITY_LEN];      // custom:cognito_identity_id
    char host_identity_id[HI_IDENTITY_LEN]; // custom:host_identity_id: the account that owns the devices
} hi_identity_t;

// Parse a GetUser reply. False when the identity is missing.
bool hi_parse_get_user(const char *body, hi_identity_t *out);

// The signed-in account owns the devices (rather than having them shared).
bool hi_identity_is_host(const hi_identity_t *id);

typedef struct {
    char *access_key_id;  // malloc'd
    char *secret_key;     // malloc'd
    char *session_token;  // malloc'd
    int64_t expiration;   // Unix seconds, 0 when not given
} hi_aws_creds_t;

void hi_aws_creds_free(hi_aws_creds_t *c);

// Parse a GetCredentialsForIdentity reply.
bool hi_parse_credentials(const char *body, hi_aws_creds_t *out);

// ---- Device list ------------------------------------------------------------

typedef struct {
    char thing[HI_THING_LEN];  // ThingName as the cloud spells it: topics are case-sensitive
    char name[64];             // CustomDeviceName, UTF-8
    int type;                  // HI_TYPE_*; 0 when unknown
} hi_thing_info_t;

// Parse a GetAllDevice reply into `out`. Returns the number of things, or -1
// when the reply is not a device list. Things whose ThingName can't be used
// in a topic (missing, too long, or with '/', '+' or '#') are skipped and
// counted in `*skipped` when it is given.
int hi_parse_devices(const char *body, hi_thing_info_t *out, int max, int *skipped);

kb_kind_t hi_kind_for_type(int type);
bool hi_type_supported(int type);   // what this firmware can control: air conditioners

// The local part of the unit ID: the ThingName in lower case when it fits
// and uses only [a-z0-9._:-]; otherwise "x" and 16 hex digits of a 64-bit
// FNV-1a hash of the ThingName, which is just as stable.
void hi_local_id(const char *thing, char out[HI_LOCAL_ID_MAX + 1]);

// ---- MQTT -------------------------------------------------------------------

// "<host identity>/<thing>/<action>/<dir>". Returns false when it doesn't fit.
bool hi_topic(char *out, size_t len, const char *host_identity, const char *thing, const char *action,
              const char *dir);
// The one subscription: "<host identity>/+/+/response".
bool hi_topic_filter(char *out, size_t len, const char *host_identity);
// Split a received topic. True for "<x>/<thing>/<action>/response".
bool hi_topic_parse(const char *topic, size_t topic_len, char *thing, size_t thing_len, char *action,
                    size_t action_len);

// A status or registration request: {"Timestamp": <s>}. malloc'd.
char *hi_request_payload(int64_t timestamp);
// One control field: {"Condition": {...}, "TaskID": n, "Timestamp": s, "<field>": value}. malloc'd.
char *hi_control_payload(const char *thing, uint32_t task_id, int64_t timestamp, const char *field, int value);
// The TaskID of a control reply, or -1 when it carries none.
int64_t hi_parse_task_id(const char *json, size_t len);

// ---- Status -----------------------------------------------------------------

typedef enum {
    HI_ST_SWITCH = 0,
    HI_ST_MODE,
    HI_ST_SETPOINT,
    HI_ST_INDOOR_TEMP,
    HI_ST_HUMIDITY,
    HI_ST_PM25,
    HI_ST_FAN,
    HI_ST_QUICK,
    HI_ST_CLEAN_NOTIFICATION,
    HI_ST_CLEAN_SWITCH,
    HI_ST_COUNT,
} hi_status_field_t;

// The cloud's field name for a status field ("Switch", "Mode", ...).
const char *hi_status_field_name(hi_status_field_t f);

typedef struct {
    uint32_t present;            // bit (1 << hi_status_field_t) per field received
    int32_t v[HI_ST_COUNT];
} hi_status_t;

// Merge the fields of a status reply into `st` (later values win). False
// when the payload isn't a JSON object.
bool hi_parse_status(const char *json, size_t len, hi_status_t *st);

typedef struct {
    bool range_valid;
    uint8_t setpoint_min;        // °C, from the packed TemperatureSetting
    uint8_t setpoint_max;
    char model[32];
    char firmware[24];
} hi_registration_t;

// Merge a registration reply into `reg`.
bool hi_parse_registration(const char *json, size_t len, hi_registration_t *reg);

// Air conditioner modes as the cloud numbers them.
enum { HI_MODE_COOL = 0, HI_MODE_DRY = 1, HI_MODE_FAN = 2, HI_MODE_AUTO = 3, HI_MODE_HEAT = 4 };

int hi_mode_to_kb(int hi_mode);   // -1 when unknown
int hi_mode_from_kb(int kb_mode); // -1 when unknown

// Build kb_core's view of an air conditioner. `reg` may be NULL. QuickMode
// is offered as the Powerful feature only on the host (owner) account,
// which is the only one the cloud accepts it from.
void hi_status_to_kb(const hi_status_t *st, const hi_registration_t *reg, bool host_account, kb_state_t *state,
                     kb_caps_t *caps);

// ---- Changes ----------------------------------------------------------------

typedef struct {
    const char *field;           // the cloud's field name
    int value;
} hi_control_t;

#define HI_MAX_CONTROLS 6

// Translate a change into control messages, one field each, in the order to
// send them: power on first, power off last. Returns how many.
int hi_change_to_controls(const kb_state_t *current, const kb_caps_t *caps, const kb_change_t *chg,
                          hi_control_t *out, int max);

#ifdef __cplusplus
}
#endif

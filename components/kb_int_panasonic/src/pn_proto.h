// SPDX-License-Identifier: GPL-3.0-or-later
//
// Panasonic (Taiwan) protocol code that needs no ESP-IDF: the Smart App
// cloud's JSON, the per-model command lists, the TaiSEIA PDU the Wi-Fi
// module speaks locally, the module's SSDP and device.xml replies, and a
// lenient HTTP response parser. Only standard C, cJSON and kb_kinds.h, so
// the host tests build these files as they are.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PN_NONE 0xFF            // no command code (codes are 0x00..0x7F)
#define PN_MAX_STEPS 8          // fan speeds kept per command, slowest first
#define PN_MAX_HUM 8            // dehumidifier target humidity steps
#define PN_GWID_LEN 48
#define PN_AUTH_LEN 96
#define PN_NAME_LEN 64
#define PN_MTYPE_LEN 24
#define PN_MODEL_LEN 32
#define PN_MODULE_LEN 16
#define PN_FW_LEN 24
#define PN_IP_LEN 40
#define PN_PROFILE_VERSION 1

// Smart App DeviceType values. They equal the TaiSEIA SA type ids.
enum {
    PN_TYPE_CLIMATE = 1,
    PN_TYPE_FRIDGE = 2,
    PN_TYPE_WASHER = 3,
    PN_TYPE_DEHUMIDIFIER = 4,
    PN_TYPE_DRYER = 6,
    PN_TYPE_AIR_PURIFIER = 8,
    PN_TYPE_ERV = 14,
    PN_TYPE_FAN = 15,
    PN_TYPE_SMART_SWITCH = 17,
};

kb_kind_t pn_kind_for_type(int type); // KB_KIND_UNKNOWN for the types not supported

// ---- Strings and identifiers ---------------------------------------------

// Copy at most cap-1 bytes without cutting a UTF-8 sequence in half.
void pn_copy_utf8(char *dst, const char *src, size_t cap);

// The GWID as 12 lowercase hex digits when it is a MAC address (with or
// without ':' or '-'); false for the base64-like ids of built-in Wi-Fi models.
bool pn_gwid_mac(const char *gwid, char mac12[13]);

// "00000000ab01" -> "00:00:00:00:ab:01"
void pn_mac_colons(const char *mac12, char out[18]);

// ---- Status maps ----------------------------------------------------------

// Raw register values by command code (= TaiSEIA service id), as the module
// reports them locally or the cloud relays them.
typedef struct {
    uint8_t present[16];
    uint16_t value[128];
} pn_status_t;

void pn_status_clear(pn_status_t *st);
void pn_status_set(pn_status_t *st, uint8_t code, uint16_t value);
bool pn_status_has(const pn_status_t *st, uint8_t code);
uint16_t pn_status_get(const pn_status_t *st, uint8_t code);
int pn_status_count(const pn_status_t *st);

// ---- Command lists and per-unit profiles ---------------------------------

// A fan speed command: the automatic value, if any, and the manual steps
// ordered from slowest to fastest. A command with more steps than are kept
// keeps the slowest, the fastest and evenly spaced ones between.
typedef struct {
    uint8_t code;               // PN_NONE: no fan speed
    int16_t auto_value;         // -1: no automatic speed
    uint8_t n;
    int16_t steps[PN_MAX_STEPS];
} pn_fan_t;

// Climate louvres, and a fan's oscillation (on and off values).
typedef struct {
    uint8_t code;               // PN_NONE: no swing
    int16_t auto_value;         // the value that swings
    int16_t fixed_value;        // the value written to stop swinging
} pn_swing_t;

// Everything a unit needs from its model's command list, resolved once
// when it is found and kept in the unit document, so a unit works on the
// local network without asking the cloud.
typedef struct {
    uint8_t type;               // Smart App DeviceType
    bool from_list;             // resolved from the model's command list
    pn_fan_t fan;
    uint8_t mode_code;          // PN_NONE: no mode command
    uint8_t mode_n;             // non-climate kinds: named modes
    int16_t mode_values[KB_MAX_MODES];
    char mode_names[KB_MAX_MODES][KB_MODE_NAME_LEN];
    uint8_t climate_modes;      // climate: KB_MODE_BIT mask
    int8_t sp_min, sp_max;      // climate setpoint range, whole degrees
    uint8_t hum_code;           // dehumidifier target humidity
    uint8_t hum_n;
    int16_t hum_values[PN_MAX_HUM];
    uint8_t hum_pct[PN_MAX_HUM];
    pn_swing_t swing_v, swing_h;
    uint8_t nanoe;              // feature codes, PN_NONE when absent
    uint8_t powerful;
    uint8_t buzzer;
    bool buzzer_inverted;       // 0 means on
    uint8_t pm25;
    uint8_t outdoor;            // outdoor temperature reading (climate 0x21, ventilator 0x04/0x05)
    uint8_t indoor;             // ventilator: indoor temperature reading
} pn_profile_t;

// An enum command kept whole, in list order.
typedef struct {
    uint8_t code;               // PN_NONE: none
    uint8_t n;
    int16_t values[KB_MAX_MODES];
    char names[KB_MAX_MODES][KB_MODE_NAME_LEN];
} pn_enum_t;

// Collects what a profile needs while the commands of one model stream by.
typedef struct {
    int type;                   // DeviceType given with the command list, -1 unknown
    bool any;                   // at least one command seen
    uint32_t listed[4];         // codes that appear in the list
    bool fan02_ok, fan0e_ok, fan56_ok, fan_named_ok;
    pn_fan_t fan02, fan0e, fan56, fan_named;
    bool modes_ok;
    uint8_t mode_n;
    int16_t mode_values[KB_MAX_MODES];
    char mode_names[KB_MAX_MODES][KB_MODE_NAME_LEN];
    bool sp_ok;
    int8_t sp_min, sp_max;
    uint8_t hum_n;
    int16_t hum_values[PN_MAX_HUM];
    uint8_t hum_pct[PN_MAX_HUM];
    pn_swing_t swv, swh;
    uint8_t nanoe_named;
    uint8_t pm25_named;
    uint8_t pm25_37;            // climate 0x37 listed as a reading
    int8_t buzzer_inverted;     // -1 unknown
    // Ventilator: the first two enums named for a mode (ventilation or
    // operating mode), which may include the fan speed, and the enum at
    // 0x15. The mode is chosen from them once the fan speed is known.
    uint8_t vmode_named_n;
    pn_enum_t vmode_named[2];
    pn_enum_t vmode15;
    uint8_t temp_in, temp_out;  // readings at 0x04/0x05 named for a temperature
    // Fan: a speed listed as a range (Min/Max), named for air volume, or at
    // 0x02 when it is not a timer; and oscillation, from an on/off enum
    // named for oscillation (up and down: vertical, else horizontal), else
    // the one at 0x05. The labels are in pn_profile.c.
    bool fanr_ok, fanr_named;
    pn_fan_t fanr;
    pn_swing_t osc_h, osc_v, osc05;
} pn_model_acc_t;

void pn_acc_init(pn_model_acc_t *acc);
void pn_acc_add(pn_model_acc_t *acc, const cJSON *command); // one entry of a command list

// The profile for a model with the given DeviceType: from the collected
// command list when `acc` is not NULL and saw commands, else the fixed
// codes the reference uses for models without one.
void pn_profile_resolve(const pn_model_acc_t *acc, int type, pn_profile_t *out);
void pn_profile_default(int type, pn_profile_t *out);

// Fan speeds of an enum command, slowest first (quiet < standard < fastest).
bool pn_fan_from_command(const cJSON *command, pn_fan_t *out);

cJSON *pn_profile_to_json(const pn_profile_t *p);
// false when `j` is missing or from another profile version; `out` then
// holds the default profile for `type`.
bool pn_profile_from_json(const cJSON *j, int type, pn_profile_t *out);

// ---- Unit documents ---------------------------------------------------------

typedef struct {
    char gwid[PN_GWID_LEN];     // as the cloud spells it; sent in its headers
    char auth[PN_AUTH_LEN];
    char mac[13];               // lowercase, "" when the GWID isn't a MAC
    char ip[PN_IP_LEN];         // last address of the module, "" when none
    char model[PN_MODEL_LEN];
    char module[PN_MODULE_LEN];
    char fw[PN_FW_LEN];
    int type;
    pn_profile_t prof;
} pn_unit_cfg_t;

// The integration's object in a unit document.
cJSON *pn_unit_cfg_json(const pn_unit_cfg_t *u);
bool pn_unit_cfg_read(const cJSON *cfg, pn_unit_cfg_t *out); // false: no usable GWID

// ---- Kinds: status <-> kb_state ----------------------------------------------

typedef struct {
    uint8_t code;
    uint16_t value;
} pn_write_t;

// Codes asked of the cloud for one status read.
int pn_status_codes(const pn_profile_t *p, uint8_t *codes, int max);
// Whether a status carries any of those codes.
bool pn_status_useful(const pn_profile_t *p, const pn_status_t *st);

void pn_caps(const pn_profile_t *p, const pn_status_t *st, kb_caps_t *caps);
void pn_state(const pn_profile_t *p, const pn_status_t *st, kb_state_t *state);

// The writes for a change, in the order they are sent. Returns how many.
int pn_writes(const pn_profile_t *p, const kb_state_t *cur, const kb_change_t *chg, pn_write_t *out, int max);

// ---- TaiSEIA (local) -----------------------------------------------------------

#define PN_PDU_LEN 6
#define PN_SVC_ALL_STATES 0x08
#define PN_SVC_UNSUPPORTED 0x7F

uint8_t pn_xor(const uint8_t *data, size_t len);
void pn_pdu_make(uint8_t type, uint8_t service, uint16_t data, bool write, uint8_t out[PN_PDU_LEN]);

// The SetSaanet SOAP body for a PDU. Returns its length, 0 when it doesn't fit.
size_t pn_soap_body(const uint8_t *pdu, size_t pdu_len, char *out, size_t cap);

typedef enum {
    PN_RET_OK = 0,
    PN_RET_MISSING,             // no RetSaanetValue in the reply
    PN_RET_REJECTED,            // FFFFFFFFFFFF: the module refused the command
    PN_RET_INVALID,             // bad length or checksum
    PN_RET_UNSUPPORTED,         // service id 0x7F: the device lacks the service
} pn_ret_t;

pn_ret_t pn_ret_parse(const char *body, size_t len, uint8_t *raw, size_t cap, size_t *raw_len);
int pn_all_states_parse(const uint8_t *raw, size_t len, pn_status_t *st); // values found

// ---- Local network: SSDP, device.xml, HTTP -----------------------------------------

bool pn_ssdp_is_module(const char *reply, size_t len);

typedef struct {
    char mac[13];               // lowercase hex
    char model[PN_MODEL_LEN];   // module model, e.g. "CZ-T006"
    char firmware[PN_FW_LEN];
} pn_module_info_t;

bool pn_device_xml_parse(const char *xml, size_t len, pn_module_info_t *out); // true when a MAC was found

typedef struct {
    int status;
    const char *body;
    size_t body_len;
} pn_http_resp_t;

// Parse an HTTP response that may use bare LF line ends. `buf` is changed
// in place when the body is chunked. Returns 1 when complete, 0 when more
// data is needed (only while !eof), -1 when malformed.
int pn_http_parse(char *buf, size_t len, bool eof, pn_http_resp_t *out);

// ---- Cloud JSON ---------------------------------------------------------------------

bool pn_cloud_tokens(const char *body, size_t len, char *cp, size_t cp_cap, char *rt, size_t rt_cap);

typedef enum {
    PN_MSG_NONE = 0,
    PN_MSG_TOKEN,               // the token expired or is invalid: sign in again
    PN_MSG_OFFLINE,             // the device is offline or not answering
    PN_MSG_OTHER,
} pn_msg_t;

pn_msg_t pn_cloud_msg(const char *body, size_t len);
int pn_cloud_info_parse(const char *body, size_t len, pn_status_t *st); // -1 malformed
size_t pn_cloud_info_body(const uint8_t *codes, int n, char *out, size_t cap);
char *pn_cloud_login_body(const char *user, const char *password); // malloc'd

// ---- Streaming JSON splitter ----------------------------------------------------------

#define PN_JS_DEPTH 10
#define PN_JS_KEY 24

typedef struct {
    bool is_array;
    bool expect_key;
    int index;
    char key[PN_JS_KEY];        // the current member's key (objects)
} pn_js_frame_t;

typedef struct {
    // Whether to hand over the object that starts at `depth` whole.
    bool (*want)(void *ctx, const pn_js_frame_t *f, int depth);
    // A wanted object; json is NULL when it was larger than the buffer.
    void (*object)(void *ctx, const pn_js_frame_t *f, int depth, const char *json, size_t len);
    // A scalar outside wanted objects; strings come without quotes, escapes as sent.
    void (*scalar)(void *ctx, const pn_js_frame_t *f, int depth, const char *raw, size_t len, bool is_string);
    // The container f[depth - 1] closes.
    void (*end)(void *ctx, const pn_js_frame_t *f, int depth);
} pn_js_cb_t;

typedef struct {
    pn_js_cb_t cb;
    void *ctx;
    pn_js_frame_t f[PN_JS_DEPTH];
    int depth;
    int mode;
    bool is_key;
    bool esc;
    char tok[64];
    size_t tok_len;
    char *cap;                  // capture buffer
    size_t cap_size, cap_len;
    int nest;
    bool cap_str, cap_esc, cap_over, cap_discard;
    bool error;
} pn_jscan_t;

void pn_jscan_init(pn_jscan_t *s, const pn_js_cb_t *cb, void *ctx, char *buf, size_t buf_size);
void pn_jscan_feed(pn_jscan_t *s, const char *data, size_t len);

// ---- Device list (/UserGetRegisteredGwList2) ------------------------------------------

typedef struct {
    char gwid[PN_GWID_LEN];
    char auth[PN_AUTH_LEN];
    char name[PN_NAME_LEN];
    char model_type[PN_MTYPE_LEN];
    char model[PN_MODEL_LEN];
    char module[PN_MODULE_LEN];
    int type;
} pn_device_t;

typedef struct pn_devlist pn_devlist_t;

pn_devlist_t *pn_devlist_new(void);
void pn_devlist_feed(pn_devlist_t *d, const char *data, size_t len);
bool pn_devlist_ok(const pn_devlist_t *d);   // a device list arrived
int pn_devlist_count(const pn_devlist_t *d);
const pn_device_t *pn_devlist_get(const pn_devlist_t *d, int i);
// The device's profile; false when its model had no usable command list
// (out then holds the default profile).
bool pn_devlist_profile(const pn_devlist_t *d, const pn_device_t *dev, pn_profile_t *out);
void pn_devlist_free(pn_devlist_t *d);

#ifdef __cplusplus
}
#endif

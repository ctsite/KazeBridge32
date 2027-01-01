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
#define PN_GWID_LEN 96          // room for the longer ids of built-in Wi-Fi models
#define PN_AUTH_LEN 192
#define PN_LOCAL_ID_LEN 19      // a unit ID without "panasonic:"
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

// The unit ID without "panasonic:": the MAC address as pn_gwid_mac writes it
// or, for a GWID that is none, "gw" and 16 hex digits of a hash of it. Unit
// IDs never change, so neither may this rule.
void pn_local_id(const char *gwid, char out[PN_LOCAL_ID_LEN]);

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

// ---- Vocabulary -------------------------------------------------------------
//
// What a command list's names mean. The words are data (vocab/vocab.json),
// turned into a table at build time by vocab/vocab.py; the code names only
// the roles. A list whose names match none of the words is resolved by its
// codes alone (pn_profile.c).

typedef enum {
    // Command names
    PN_W_FAN_SPEED,
    PN_W_MODE,
    PN_W_TEMPERATURE,
    PN_W_INDOOR,
    PN_W_OUTDOOR,
    PN_W_TIMER,
    PN_W_OSCILLATION,
    PN_W_VERTICAL,
    PN_W_HORIZONTAL,
    PN_W_NANOE,
    PN_W_PM25,
    PN_W_PM25_LEVEL,
    // Value names
    PN_W_AUTO,
    PN_W_SWINGING,
    PN_W_OFF,
    PN_W_ON,
    PN_W_COUNT
} pn_role_t;

typedef struct {
    uint8_t role;               // pn_role_t
    bool exact;                 // the whole name, else a part of it
    const char *word;           // UTF-8; ASCII letters match in any case
} pn_word_t;

typedef struct {
    const char *word;           // a whole value name
    uint8_t rank;               // slow (1) to fast (255)
} pn_speed_word_t;

typedef struct {
    const pn_word_t *words;
    size_t n_words;
    const pn_speed_word_t *speeds;
    size_t n_speeds;
} pn_vocab_t;

// The vocabulary in use: NULL restores the one built from vocab.json.
// Tests swap in others; the firmware never does.
void pn_vocab_use(const pn_vocab_t *vocab);
bool pn_names(const char *name, pn_role_t role);
int pn_speed_rank(const char *name); // -1: not a known speed

// A fan speed command: the automatic value, if any, and the manual steps
// ordered from slowest to fastest. A command with more steps than are kept
// keeps the slowest, the fastest and evenly spaced ones between.
typedef struct {
    uint8_t code;               // PN_NONE: no fan speed
    int16_t auto_value;         // -1: no automatic speed
    uint8_t n;
    int16_t steps[PN_MAX_STEPS];
    bool ranked;                // ordered by the speed names, not the values (not stored)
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
    uint8_t outdoor;            // outdoor temperature reading (climate 0x21, ventilator 0x05)
    uint8_t indoor;             // ventilator: indoor temperature reading (0x04)
    // The command list's own names for the fan speed and the readings
    // above, UTF-8, "" when it has none. Home and Home Assistant show them
    // for the parts they list separately.
    char name_fan[KB_MODE_NAME_LEN];
    char name_indoor[KB_MODE_NAME_LEN];
    char name_outdoor[KB_MODE_NAME_LEN];
    char name_pm25[KB_MODE_NAME_LEN];
    bool by_codes;              // resolved by codes: the list's names matched no word
} pn_profile_t;

// An enum command kept whole, in list order.
typedef struct {
    uint8_t code;               // PN_NONE: none
    uint8_t n;
    int16_t values[KB_MAX_MODES];
    char names[KB_MAX_MODES][KB_MODE_NAME_LEN];
} pn_enum_t;

#define PN_NAMED_MAX 12         // command names kept per model, for the parts Home lists

// Collects what a profile needs while the commands of one model stream by.
// What a command does is read from its name when the vocabulary knows the
// name, else from its code (a TaiSEIA service id) and the DeviceType.
typedef struct {
    int type;                   // DeviceType given with the command list, -1 unknown
    char model_type[PN_MTYPE_LEN]; // set before resolving, for model rules
    bool any;                   // at least one command seen
    uint32_t listed[4];         // codes that appear in the list
    uint32_t readings[4];       // codes listed as readings (no parameters)
    bool fan01_ok, fan02_ok, fan0e_ok, fan56_ok;
    pn_fan_t fan01, fan02, fan0e, fan56;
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
    pn_enum_t vmode15;          // ventilator: the ventilation mode enum at 0x15
    bool fanr_ok;               // fan: a speed at 0x02 listed as a range (Min/Max)
    pn_fan_t fanr;
    pn_swing_t osc05;           // fan: the on/off oscillation enum at 0x05
    // Found by name
    int vocab_hits;             // command names that matched a word
    bool fan_named_ok;
    pn_fan_t fan_named;         // the enum named for the fan speed
    bool fanr_named;            // fanr was named for the fan speed
    uint8_t vmode_named_n;
    pn_enum_t vmode_named[2];   // enums named for a mode
    uint8_t temp_in, temp_out;  // readings at 0x04/0x05 named for a temperature
    pn_swing_t osc_h, osc_v;    // enums named for oscillation
    uint8_t nanoe_named;
    uint8_t pm25_named;
    int8_t buzzer_inverted;     // -1: no value of 0x18 named "on"
    uint8_t named_n;
    struct {
        uint8_t code;
        char name[KB_MODE_NAME_LEN];
    } named[PN_NAMED_MAX];      // command names, by code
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
// Copies an error reply's message (its StateMsg, or the body itself when it
// is plain text), cut short at a character boundary to fit `cap`, so an
// unknown refusal can be told apart in the log. Returns its length; 0 when
// the reply has none.
size_t pn_cloud_msg_text(const char *body, size_t len, char *out, size_t cap);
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
    bool cut;                   // gwid or auth didn't fit, so the cloud wouldn't know them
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

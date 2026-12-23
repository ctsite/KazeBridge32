// SPDX-License-Identifier: GPL-3.0-or-later
//
// Dyson fans, purifiers and Hot+Cool heaters: the parts of the protocol that
// need no ESP-IDF, so the host tests cover them. Spec:
// docs/dyson-protocols.md.
//
// Locally a unit is an MQTT 3.1 broker on TCP 1883 (no TLS). The user name
// is the serial number, the password the hash the account's manifest
// carries. Status arrives on <root>/<serial>/status/current, commands go to
// <root>/<serial>/command, both JSON.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DY_INTEGRATION_ID "dyson"
#define DY_BRAND "Dyson"
#define DY_PROTOCOL "Dyson"
#define DY_PORT 1883
#define DY_SERIAL_LEN 24
#define DY_ROOT_LEN 8
#define DY_PASS_LEN 100

// ---- Products --------------------------------------------------------------

enum {
    DY_LINK = 1u << 0,       // the Link generation: fmod for power and auto
    DY_HEAT = 1u << 1,       // a Hot+Cool heater: hmod, hmax, hsta
    DY_HUMID = 1u << 2,      // a humidifier (not controlled yet)
    DY_FAN_ONLY = 1u << 3,   // no filter and no automatic mode (HF1)
    DY_AUTO_FNSP = 1u << 4,  // auto must go with fnsp AUTO (HJ10)
};

typedef struct {
    const char *root;        // the type, with its variant letter when it has one
    const char *model;       // shown on the unit page
    uint32_t flags;
} dy_product_t;

// The product for a topic root ("438M", "527"), trying the bare type when
// the variant isn't listed; NULL when the bridge doesn't know it.
const dy_product_t *dy_product(const char *root);
kb_kind_t dy_kind(const dy_product_t *p);
// "Purifier" and what the type does to the air ("Purifier Hot+Cool"), as
// Dyson's app names its machines; "" for NULL.
const char *dy_product_name(const dy_product_t *p);
// Whether discovery lists an account's device: only Dyson's air devices,
// meaning a product type this table knows, or the manifest's category "ec"
// (environment care) for one it doesn't. `category` is empty for devices
// kept before it was stored, which then need a known type.
bool dy_listed(const char *category, const char *root);

// The serial and type from an mDNS instance name "<type>_<serial>".
bool dy_instance_parse(const char *instance, char *type, size_t type_len, char *serial, size_t serial_len);

// ---- MQTT 3.1 -----------------------------------------------------------------

enum {
    DY_MQ_CONNACK = 2,
    DY_MQ_PUBLISH = 3,
    DY_MQ_SUBACK = 9,
    DY_MQ_PINGRESP = 13,
};

// Packets built into buf; each returns its length, 0 when buf is too small.
size_t dy_mq_connect(uint8_t *buf, size_t cap, const char *client_id, const char *user, const char *pass,
                     uint16_t keepalive_s);
size_t dy_mq_subscribe(uint8_t *buf, size_t cap, uint16_t packet_id, const char *topic);
size_t dy_mq_publish(uint8_t *buf, size_t cap, const char *topic, const char *payload, size_t payload_len);
size_t dy_mq_pingreq(uint8_t *buf, size_t cap);
size_t dy_mq_disconnect(uint8_t *buf, size_t cap);

// One packet at the start of buf: 1 when whole (type, total length and
// where its body starts are set), 0 when more bytes are needed, -1 when it
// can't be a packet (a remaining length over 4 bytes).
int dy_mq_frame(const uint8_t *buf, size_t len, uint8_t *type, size_t *total, size_t *body_at);
// A PUBLISH body: its topic and payload, pointing into the body.
bool dy_mq_publish_parse(const uint8_t *hdr, const uint8_t *body, size_t body_len, const char **topic,
                         size_t *topic_len, const char **payload, size_t *payload_len);

// ---- State ---------------------------------------------------------------------

// What the unit last reported, kept between messages: STATE-CHANGE carries
// only what changed, the environment comes in a message of its own.
typedef struct {
    bool have_state;
    bool have_env;
    bool link;               // reported fmod
    bool power;
    bool auto_on;
    uint8_t speed;           // 1..10, 0 while unknown
    bool fan_moving;         // fnst
    bool osc_key, osc;       // oson reported, and its value
    bool osc_oi;             // the unit says OION/OIOF, not ON/OFF
    bool night_key, night;
    bool focus_key, focus;   // fdir, or ffoc on Link heaters
    bool focus_ffoc;
    bool monitor_key, monitor;
    bool heat_key, heat;     // hmod
    bool heating;            // hsta
    float hmax_c;            // target °C, NAN while unknown
    // Environment: NAN or -1 while a sensor warms up or is off; *_key says
    // the unit has the sensor at all, which decides the capabilities.
    bool temp_key, hum_key, pm25_key, pm10_key, voc_key, no2_key, hcho_key;
    float temp_c;
    float humidity;
    int32_t pm25, pm10;
    float voc, no2, hcho;
} dy_stat_t;

void dy_stat_init(dy_stat_t *s);

typedef enum {
    DY_MSG_OTHER = 0,
    DY_MSG_STATE,            // CURRENT-STATE or STATE-CHANGE
    DY_MSG_ENV,              // ENVIRONMENTAL-CURRENT-SENSOR-DATA
} dy_msg_t;

// Read one status message into s. Unknown messages and keys are ignored.
dy_msg_t dy_parse(const char *json, size_t len, dy_stat_t *s);

// The unit's state and capabilities for kb_core.
void dy_to_kb(const dy_stat_t *s, const dy_product_t *p, kb_state_t *st, kb_caps_t *caps);

// The STATE-SET for a change: the "data" object, or NULL when the change
// asks nothing of this unit. `on` is whether the unit is on now.
cJSON *dy_state_set_data(const dy_stat_t *s, const dy_product_t *p, const kb_change_t *c);
// The whole message, with the time given as "YYYY-MM-DDTHH:MM:SSZ".
char *dy_message(const char *msg, const char *time, cJSON *data);

// ---- Account manifest ----------------------------------------------------------

typedef struct {
    char serial[DY_SERIAL_LEN];
    char name[64];
    char root[DY_ROOT_LEN];
    char model[16];
    char category[12];       // "ec" (environment care), "robot", "light", ...
    char cred[256];          // localBrokerCredentials, base64, still encrypted
    char firmware[24];
} dy_device_t;

// Calls `each` for every device in a /v3/manifest answer; returns how many.
int dy_manifest_parse(const char *json, void (*each)(const dy_device_t *d, void *ctx), void *ctx);
// The MQTT password from decrypted credentials {"serial","apPasswordHash"}.
bool dy_cred_password(const char *plain, size_t len, char *pass, size_t pass_len);

#ifdef __cplusplus
}
#endif

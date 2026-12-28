// SPDX-License-Identifier: GPL-3.0-or-later
//
// Airzone's Local API without the network: HTTP replies, the JSON of zones,
// systems and web servers, and a zone to and from kb_core's climate kind.
// No ESP-IDF headers; host-tested in test/host/test_airzone.c. Spec:
// docs/airzone-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AZ_INTEGRATION_ID "airzone"
#define AZ_BRAND "Airzone"
#define AZ_PROTOCOL "Local API"
#define AZ_PORT 3000

#define AZ_MAC_LEN 13            // 12 lowercase hex digits
#define AZ_NAME_LEN 48
#define AZ_FW_LEN 16
#define AZ_MAKER_LEN 32
#define AZ_MODEL_LEN 32
#define AZ_TEXT_LEN 48
#define AZ_MAX_ID 32             // systems and zones count from 1 to this
#define AZ_MAX_ZONES 128         // read from one device, far more than a bridge has units
#define AZ_ALL_SYSTEMS 127       // asked for its systems

// ---- HTTP -----------------------------------------------------------------------

typedef enum {
    AZ_HTTP_MORE = 0,            // the reply isn't whole yet
    AZ_HTTP_DONE,
    AZ_HTTP_BAD,                 // not an HTTP reply
} az_http_state_t;

typedef struct {
    int status;
    char *body;                  // inside the buffer, NUL-terminated
    size_t len;
} az_http_reply_t;

// Look at the `len` bytes that have come so far; the buffer has room for one
// more, for the NUL. The reply ends by its length, its last chunk, the end
// of its JSON when it says neither, or the end of the connection (`closed`).
az_http_state_t az_http_parse(char *buf, size_t len, bool closed, az_http_reply_t *r);

// A whole request in one piece, or 0 when it doesn't fit: older devices
// don't understand one whose headers and body come apart.
size_t az_http_request(char *out, size_t n, const char *method, const char *path, const char *host, uint16_t port,
                       const char *json);

// ---- Replies --------------------------------------------------------------------

typedef enum {
    AZ_REFUSED_NOT = 0,          // no error in the reply
    AZ_REFUSED_ID,               // no such system or zone, or the device doesn't take this way of asking
    AZ_REFUSED_BUSY,             // "request malformed", also the answer to two requests at once
    AZ_REFUSED_METHOD,           // the firmware doesn't have this call
    AZ_REFUSED_OTHER,
} az_refusal_t;

// The error a reply carries, with its words in `text`.
az_refusal_t az_refusal(const cJSON *root, char *text, size_t n);

typedef struct {
    char mac[AZ_MAC_LEN];        // "" when it isn't one
    bool aidoo;                  // one air conditioner's controller, not a zone system's web server
    char fw[AZ_FW_LEN];
} az_server_t;

bool az_server_read(const cJSON *root, az_server_t *s);

typedef enum {
    AZ_TECH_UNKNOWN = 0,
    AZ_TECH_AIR,
    AZ_TECH_WATER,               // air to water heat pump
    AZ_TECH_RECOVERY,            // heat recovery ventilation
    AZ_TECH_HOT_WATER,
} az_tech_t;

typedef struct {
    uint8_t system;
    uint8_t tech;                // az_tech_t
    uint8_t type;                // 1..7, 0 when not told
    char maker[AZ_MAKER_LEN];    // the air conditioner's, as the controller names it: "Fujitsu 3 wires"
} az_system_t;

// The systems of a reply, at most `max`.
int az_systems_read(const cJSON *root, az_system_t *out, int max);

// Airzone's modes.
enum {
    AZ_MODE_STOP = 1,
    AZ_MODE_COOL,
    AZ_MODE_HEAT,
    AZ_MODE_FAN,
    AZ_MODE_DRY,
    AZ_MODE_AUX_HEAT,
    AZ_MODE_AUTO,
};

typedef struct {
    float min;
    float max;
} az_range_t;

// One zone. Temperatures are in the device's own unit, NAN when it doesn't
// tell one or tells an impossible one.
typedef struct {
    uint8_t system;
    uint8_t zone;
    char name[AZ_NAME_LEN];
    bool on;
    uint8_t mode;                // AZ_MODE_*, 0 when not told
    uint8_t modes;               // bit n: mode n can be chosen here. 0: another zone decides
    uint8_t master;              // the zone that decides the mode, 0 when not told
    bool fahrenheit;
    bool double_sp;              // Auto keeps between two targets
    float setpoint;
    float cool;
    float heat;
    az_range_t range;
    az_range_t cool_range;
    az_range_t heat_range;
    float step;
    float room;
    float outdoor;
    float humidity;
    uint8_t speeds;              // bit n: speed n can be chosen
    int8_t speed;                // -1 when not told
    int8_t swing_v;              // -1 when it has none
    int8_t swing_h;
    int8_t demand;               // whether the zone asks for air or heat now, -1 when not told
    bool recovery;               // a ventilator's fields
    bool water;                  // a water circuit, by its limits
    char error[AZ_TEXT_LEN];     // the first error it reports, or ""
} az_zone_t;

// The zones of a reply, at most `max` from `out` on, or only counted when
// that is NULL. Returns how many, or -1 when the reply isn't about zones.
int az_zones_read(const cJSON *root, az_zone_t *out, int max);

const az_zone_t *az_zone_find(const az_zone_t *zones, int n, int system, int zone);

// The zone that decides this one's mode: itself, the one it names, or the
// only one in its system that offers modes. NULL when the device doesn't say.
const az_zone_t *az_zone_master(const az_zone_t *zones, int n, const az_zone_t *z);

// The body that asks for zones (0: all) or, with zone -1, for a system.
void az_ask(char *out, size_t n, int system, int zone);

// "e84f25aabbcc-1-2": what follows "airzone:" in a unit's id. A device keeps
// its MAC address and its numbers, whatever it is called and wherever it is.
void az_local_id(const char *mac, int system, int zone, char *out, size_t n);

// The model, for the unit's page: "Aidoo Pro (Fujitsu 3 wires)", or the
// family a zone system belongs to.
void az_model(const az_server_t *s, const az_system_t *sys, char out[AZ_MODEL_LEN]);

// ---- kb_core's climate kind -------------------------------------------------------

// `state` and `caps` arrive with what was last known. What a unit can do
// only grows: a reading that leaves something out must not make the home
// apps build the accessory again.
void az_zone_to_kb(const az_zone_t *z, const az_zone_t *master, kb_state_t *state, kb_caps_t *caps);

typedef enum {
    AZ_PLAN_OK = 0,
    AZ_PLAN_NOT_MASTER,          // the mode belongs to another zone
    AZ_PLAN_STOPPED,             // that zone has stopped the system
    AZ_PLAN_NO_MODE,             // the unit doesn't have the mode
    AZ_PLAN_NO_MEM,
} az_plan_t;

// The requests a change takes: the mode and the switches, then the target,
// which belongs to the mode. `put` receives up to two objects, NULL where
// there is nothing to send; the caller frees them.
//
// `without_mode`: a mode that is another zone's to choose is left out, with
// the target meant for it, and the rest goes out; else it is
// AZ_PLAN_NOT_MASTER. `left_out` receives the KB_CHG_* fields that don't go
// out, a target of a mode the zone isn't in among them.
az_plan_t az_plan(const az_zone_t *z, const az_zone_t *master, const kb_state_t *current, const kb_change_t *c,
                  bool without_mode, cJSON *put[2], uint32_t *left_out);

// Bring a reading up to a request the device has confirmed: the next change
// is compared with it, and may come before the next reading.
void az_zones_confirm(az_zone_t *zones, int n, int system, int zone, const cJSON *put);

#ifdef __cplusplus
}
#endif

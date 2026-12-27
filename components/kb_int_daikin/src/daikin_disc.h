// SPDX-License-Identifier: GPL-3.0-or-later
//
// Discovery replies, unit identifiers and the unit's integration object
// ("cfg"). Plain C plus cJSON, host-tested.
//
// The cfg object of a Daikin unit (keys are permanent, never repurposed):
//   "ip"    string  address of the adapter, IP or host name
//   "port"  number  only when not the protocol's default port
//   "proto" string  "dsiot", "brp069", "airbase", "brp072c" or "skyfi";
//                   missing when not settled, then detected on first poll
//   "key"   string  BRP072C adapter key, 13 digits
//   "pass"  string  SkyFi password
//   "whole" bool    the unit refused a half-degree setpoint: whole degrees only
// Keys this firmware does not know are left as they are.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DK_PROTO_NONE = 0,
    DK_PROTO_DSIOT,
    DK_PROTO_BRP069,
    DK_PROTO_AIRBASE,
    DK_PROTO_BRP072C,
    DK_PROTO_SKYFI,
} dk_proto_t;

const char *dk_proto_key(dk_proto_t p);    // stored in cfg: "dsiot", ...
const char *dk_proto_label(dk_proto_t p);  // shown to people: "DSIOT", ...
dk_proto_t dk_proto_from_key(const char *key);
uint16_t dk_proto_default_port(dk_proto_t p);

#define DK_KEY_DIGITS 13
#define DK_PASS_MAX 64

// What a basic_info reply says (UDP discovery and GET /common/basic_info).
typedef struct {
    bool ok;                       // ret=OK
    char mac[13];                  // 12 lowercase hex digits, or ""
    char name[KB_NAME_LEN];        // decoded UTF-8
    char firmware[KB_FW_LEN];      // "1.14.88"
    bool secure;                   // en_secure=1: BRP072C, needs its key
    bool cloud_only;               // DGC adapter below firmware 2.8
    bool led_known;
    bool led_on;
} dk_basic_t;

// Parse a basic_info-style reply (it is copied, `text` is not changed).
bool dk_basic_parse(const char *text, size_t len, dk_basic_t *out);

// The cloud-only rule: protocol=DGC, adapter firmware below 2.8 and no
// en_secure=1.
bool dk_cloud_only(const char *protocol, const char *ver, const char *en_secure);

// The HTTP statuses an adapter answered with where the three protocols
// read and take commands, 0 for one that wasn't asked or didn't answer.
typedef struct {
    int dsiot;                     // POST /dsiot/multireq
    int brp;                       // aircon/get_control_info, or basic_info when that is missing already
    int airbase;                   // the same under skyfi/
} dk_seen_t;

// Cloud-only by what it does rather than by what it says: it answers, and
// none of the three is there (HTTP 404). Not every adapter without a local
// API says protocol=DGC (BRP069C8x), and its firmware number decides
// nothing.
bool dk_no_local_api(const dk_seen_t *seen);

// "00:11:22:AA:BB:CC" or "001122aabbcc" -> "001122aabbcc". False when it is
// not 12 hex digits.
bool dk_mac_norm(const char *in, char out[13]);

// "001122aabbcc" -> "00:11:22:aa:bb:cc".
void dk_mac_colons(const char *mac12, char out[KB_MAC_LEN]);

// "1_14_88" -> "1.14.88".
void dk_firmware(const char *ver, char *out, size_t cap);

// Unit IDs: "daikin:<mac>", and "daikin:skyfi-<host>" for SkyFi, whose
// adapters report no MAC. The host's dots become dashes; a port other than
// the default is appended ("-2001").
void dk_unit_id_mac(const char *mac12, char *out, size_t cap);
void dk_unit_id_skyfi(const char *host, uint16_t port, char *out, size_t cap);

// Split "host", "host:port" or "[v6]:port". Port 0 when not given.
bool dk_split_address(const char *address, char *host, size_t host_cap, uint16_t *port);

// The fallback name of a unit that reports none: "Daikin 7F41".
void dk_default_name(const char *mac12, char *out, size_t cap);

// ---- cfg ---------------------------------------------------------------------

typedef struct {
    char ip[KB_IP_LEN];
    uint16_t port;                 // 0 = the protocol's default
    dk_proto_t proto;              // DK_PROTO_NONE when missing or unknown
    bool proto_stored;             // "proto" is present (maybe a value this firmware doesn't know)
    char key[DK_KEY_DIGITS + 1];
    char pass[DK_PASS_MAX + 1];
    bool whole;
} dk_cfg_t;

// False when the object has no usable "ip".
bool dk_cfg_read(const cJSON *cfg, dk_cfg_t *out);

// Set one key, leaving every other key as it is.
void dk_cfg_set_str(cJSON *cfg, const char *key, const char *value);
void dk_cfg_set_num(cJSON *cfg, const char *key, double value);
void dk_cfg_set_bool(cJSON *cfg, const char *key, bool value);

// A new cfg for a candidate.
cJSON *dk_cfg_new(const char *ip, uint16_t port, dk_proto_t proto);

// Whether a reduced bridge runs this unit
// (docs/architecture.md#full-and-reduced-bridges): DSIOT, or no protocol
// yet, which the first poll then finds. A stored protocol this firmware
// doesn't know, a key or a password all mean another protocol.
bool dk_cfg_runs_reduced(const dk_cfg_t *c);

// Whether `s` is exactly 13 digits.
bool dk_key_valid(const char *s);

#ifdef __cplusplus
}
#endif

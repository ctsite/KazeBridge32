// SPDX-License-Identifier: GPL-3.0-or-later
//
// ECHONET Lite: frames, property maps, node identities, and the home air
// conditioner class (0x0130) to and from kb_core's climate kind. No ESP-IDF
// headers; host-tested. Spec: docs/echonet-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EL_INTEGRATION_ID "echonet"
#define EL_BRAND "ECHONET Lite"
#define EL_PROTOCOL "ECHONET Lite"

#define EL_PORT 3610
#define EL_GROUP "224.0.23.0"

// Objects: class group, class, instance.
#define EL_OBJ_CONTROLLER 0x05FF01u  // what the bridge is
#define EL_OBJ_NODE 0x0EF001u        // the node profile every node has
#define EL_CLASS(obj) ((uint16_t)((obj) >> 8))
#define EL_CLASS_AC 0x0130u          // home air conditioner
#define EL_CLASS_VENT 0x0133u        // ventilation fan
#define EL_CLASS_AC_VENT 0x0134u     // air conditioning ventilation fan
#define EL_CLASS_PURIFIER 0x0135u    // air cleaner

typedef enum {
    EL_SETC = 0x61,
    EL_GET = 0x62,
    EL_SET_RES = 0x71,
    EL_GET_RES = 0x72,
    EL_INF = 0x73,
    EL_INFC = 0x74,
    EL_INFC_RES = 0x7A,
    EL_SETC_SNA = 0x51,
    EL_GET_SNA = 0x52,
} el_esv_t;

// Properties of every object, and of the node profile.
#define EL_EPC_ID 0x83
#define EL_EPC_MAKER 0x8A
#define EL_EPC_PRODUCT 0x8C
#define EL_EPC_SERIAL 0x8D
#define EL_EPC_SET_MAP 0x9E
#define EL_EPC_GET_MAP 0x9F
#define EL_EPC_INSTANCES 0xD6

// ---- Frames -------------------------------------------------------------------

typedef struct {
    uint8_t epc;
    uint8_t len;
    const uint8_t *data;       // into the frame
} el_prop_t;

typedef struct {
    uint16_t tid;
    uint32_t from;             // SEOJ
    uint32_t to;               // DEOJ
    uint8_t esv;
    uint8_t count;             // properties
    const uint8_t *props;      // the encoded properties, checked by el_parse
    size_t props_len;
} el_frame_t;

// False for anything but a whole frame of format 1. Points into `buf`.
bool el_parse(const uint8_t *buf, size_t len, el_frame_t *f);
// Walk the properties: start with *pos = 0.
bool el_next(const el_frame_t *f, size_t *pos, el_prop_t *out);
bool el_find(const el_frame_t *f, uint8_t epc, el_prop_t *out);

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;                // 0 once something didn't fit
} el_build_t;

void el_begin(el_build_t *b, uint8_t *buf, size_t cap, uint16_t tid, uint32_t from, uint32_t to, uint8_t esv);
void el_add(el_build_t *b, uint8_t epc, const uint8_t *data, uint8_t len);

// ---- Property maps ---------------------------------------------------------------

typedef struct {
    uint8_t bits[16];          // EPC 0x80 + i is bit i
} el_map_t;

bool el_map_read(const uint8_t *data, size_t len, el_map_t *map);
bool el_map_has(const el_map_t *map, uint8_t epc);

// ---- Nodes ------------------------------------------------------------------------

#define EL_NODE_ID_LEN 17
#define EL_LOCAL_ID_LEN 22

// Whether the 17 bytes of 0x83 tell this node from others for good: some
// report zeros, and only those starting with FE are the maker's own.
bool el_node_id_ok(const uint8_t *id, size_t len);
// The local part of a unit's ID, which never changes: a hash of the node's
// 17 bytes, or "m" and its MAC address where they say nothing, then the
// object's class and instance ("-3001": its group is always 01). With the
// integration's name it fits Matter's UniqueID (32 characters), so units of
// one node keep apart there too.
bool el_local_id(const uint8_t *node_id, size_t node_len, const uint8_t mac[6], uint32_t obj, char out[EL_LOCAL_ID_LEN]);

// The objects in an instance list (0xD6) that are for the air, of which the
// bridge runs the home air conditioners. Returns how many, at most `cap`.
#define EL_NODE_OBJS 8
int el_air_objects(const el_prop_t *p, uint32_t *out, int cap);

// The maker's name for its code (0x8A), "" when it isn't in the table.
const char *el_maker(uint32_t code);
#define EL_MAKER_PANASONIC 0x00000Bu
uint32_t el_maker_code(const el_prop_t *p); // 0 when it isn't one
// The text of 0x8C or 0x8D, trimmed; "" for one that names nothing
// (blank, unprintable, or a placeholder such as "CS-0000OOOO").
void el_text(const el_prop_t *p, char *out, size_t n);

// ---- Home air conditioner -----------------------------------------------------------

// What a unit last said. Raw bytes are 0 when it hasn't, or doesn't have them.
typedef struct {
    bool have_power;
    bool power;
    uint8_t mode;              // B0
    uint8_t fan;               // A0
    uint8_t dir;               // A1, automatic louvres
    uint8_t swing;             // A3
    uint8_t vpos;              // A4, vertical louvre
    uint8_t saving;            // 8F
    uint8_t speed;             // B2, normal/high speed/silent
    float target;              // B3, NAN = none now
    float room;                // BB
    float outdoor;             // BE
    float humidity;            // BA
    float power_w;             // 84
    double energy_wh;          // 85, NAN = none
} el_ac_t;

// The properties of the class the bridge reads, those a unit has in its
// Get map written to `out` (at most EL_AC_POLL_MAX). Returns how many.
#define EL_AC_POLL_MAX 14
int el_ac_poll_list(const el_map_t *get, uint8_t *out);

void el_ac_init(el_ac_t *ac);
// Take what a Get answer or a notification says; properties refused (no
// data) or of another length leave the last value.
void el_ac_take(el_ac_t *ac, const el_frame_t *f);
void el_ac_to_kb(const el_ac_t *ac, const el_map_t *get, const el_map_t *set, uint32_t maker, kb_state_t *state,
                 kb_caps_t *caps);

typedef struct {
    uint8_t epc;
    uint8_t value;
} el_set_t;

// The writes for a change, in the order they are sent (at most
// EL_AC_SET_MAX). `vpos` is the louvre position to go back to when the
// swing ends, 0 = unknown. Returns how many.
#define EL_AC_SET_MAX 9
int el_ac_sets(const el_ac_t *cur, const el_map_t *set, uint32_t maker, uint8_t vpos, const kb_change_t *chg,
               el_set_t out[EL_AC_SET_MAX]);
// The state after the unit accepted one of them.
void el_ac_apply(el_ac_t *ac, const el_set_t *s);

#ifdef __cplusplus
}
#endif

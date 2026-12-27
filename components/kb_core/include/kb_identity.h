// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a unit is, as the home apps show it: the model, the serial number
// and the firmware version, from what the device said
// (docs/homekit-matter.md#device-details). Plain C, without ESP-IDF, so it
// is tested on the host.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// At most n - 1 bytes of s, never cutting a UTF-8 character in two.
void kb_utf8_cut(char *out, size_t n, const char *s);

// HomeKit's Firmware Revision is "x[.y[.z]]", numbers only. The first run
// of up to three numbers in a device's own version, without leading zeros:
// "3.12.3" as it is, "ECG2PF.02.04.003.0005" as "2.4.3". false, and "",
// when the version holds none.
bool kb_fw_numeric(const char *version, char *out, size_t n);

// The model, else the protocol: false then, as the protocol says how the
// unit is reached at the moment, not what it is. HomeKit refuses a model or
// a serial number of a single character, so one counts as unknown.
bool kb_model_text(const char *model, const char *protocol, char *out, size_t n);

// The device's serial number, else its MAC address, else its part of the
// unit ID.
void kb_serial_text(const char *serial, const char *mac, const char *unit_id, char *out, size_t n);

// Whether two entries are one device on the home network: the same MAC
// address, or the same IP address at the same time. A device may state
// another MAC than the one it sends from, so two that differ say nothing.
bool kb_same_device(const char *mac_a, const char *ip_a, const char *mac_b, const char *ip_b);

// One entry of the list of found devices, or a unit already added, as far as
// listing a device once goes (docs/architecture.md#one-device-two-integrations).
typedef struct {
    const char *mac, *ip;
    bool yields;                  // its integration speaks a standard (kb_integration_t.yields)
    bool works;                   // can be added as it is; for a unit: it is answering
    bool unusable;                // its integration can't control it at all, whatever a person enters
    bool cloud;                   // reached through a vendor cloud
    bool kept;                    // added already, or a person entered its address: always listed
} kb_listing_t;

// Whether `other` lists the device of `c` in its place.
bool kb_listed_by(const kb_listing_t *c, const kb_listing_t *other);

#ifdef __cplusplus
}
#endif

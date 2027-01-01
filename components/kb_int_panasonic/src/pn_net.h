// SPDX-License-Identifier: GPL-3.0-or-later
//
// Transport for the Panasonic integration: the Wi-Fi module on the local
// network (pn_lan.c) and the Smart App cloud (pn_cloud.c).

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "pn_proto.h"

#define PN_INTEGRATION_ID "panasonic"

// ---- Local network ---------------------------------------------------------------

typedef enum {
    PN_LOCAL_OK = 0,
    PN_LOCAL_TRANSPORT,          // no answer: the module is off or moved
    PN_LOCAL_REFUSED,            // it answered but refused or didn't understand
    PN_LOCAL_STRANGE,            // something answered, without a TaiSEIA reply
} pn_local_t;

void pn_lan_init(void);

// Read every register in one ALL_STATES request.
pn_local_t pn_lan_read(const char *ip, pn_status_t *st, char *why, size_t why_len);

// Write one register. `type` is the Smart App DeviceType.
pn_local_t pn_lan_write(const char *ip, uint8_t type, uint8_t code, uint16_t value, char *why, size_t why_len);

// GET /device.xml from one address.
bool pn_lan_device_xml(const char *ip, uint32_t timeout_ms, pn_module_info_t *out);

// SSDP M-SEARCH, then /device.xml of every module that answered; the
// results go to a bridge-wide table. With `force` false, a scan runs at
// most once a minute and otherwise only the table is read.
void pn_lan_scan(uint32_t budget_ms, bool force);

// The address of the module with this MAC (12 lowercase hex digits) from
// the table, without scanning.
bool pn_lan_lookup(const char *mac12, char *ip, size_t ip_len, pn_module_info_t *info);

// ---- Cloud -------------------------------------------------------------------------

void pn_cloud_init(void);

// Signed in, or an account document is stored.
bool pn_cloud_available(void);

// Sign in with these credentials and keep the tokens.
// ESP_ERR_INVALID_ARG: the login was rejected.
esp_err_t pn_cloud_sign_in(const char *user, const char *password, char *err, size_t err_len);

// Fetch the device list with every model's command list into `dl`, waiting
// at most `gate_ms` for the cloud task. `meanwhile(arg)`, when given, runs
// in the caller while the request is under way (discovery scans the LAN).
esp_err_t pn_cloud_devlist(pn_devlist_t *dl, uint32_t gate_ms, void (*meanwhile)(void *), void *arg, char *err,
                           size_t err_len);

// Read registers. With `poll` set, the request is dropped instead of
// waiting when the cloud is busy or paused: ESP_ERR_NOT_FINISHED.
esp_err_t pn_cloud_read(const char *gwid, const char *auth, const uint8_t *codes, int n, pn_status_t *st, bool poll,
                        char *err, size_t err_len);

// Write one register.
esp_err_t pn_cloud_write(const char *gwid, const char *auth, uint8_t code, uint16_t value, char *err, size_t err_len);

void pn_cloud_start(void);
void pn_cloud_stop(void);

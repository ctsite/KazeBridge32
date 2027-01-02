// SPDX-License-Identifier: GPL-3.0-or-later
//
// Xiaomi's account and cloud: the sign-in on Xiaomi's own page, the session
// and its renewal, the device lists, properties, and the public
// specifications (miot-spec.org). Everything over HTTPS runs in one task of
// this integration, except the sign-in, which waits in kb_core's.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "xm_proto.h"
#include "xm_spec.h"

// Creates the locks; called once before anything else.
void xm_cloud_init(void);

// kb_integration_t's account functions.
esp_err_t xm_cloud_link(cJSON *doc, char *err, size_t err_len);
esp_err_t xm_cloud_start(cJSON *doc);
void xm_cloud_stop(void);
bool xm_cloud_signed_in(void);
// Another number after each sign-out: what was begun for one account
// doesn't count for the next.
uint32_t xm_cloud_account(void);

// The air devices of the account on `region`'s server, at most `max`;
// *others counts the account's other devices. ESP_ERR_NOT_FINISHED when the
// cloud is busy.
esp_err_t xm_cloud_devices(const char *region, xm_device_t *out, int max, int *n, int *others, char *err,
                           size_t err_len);

// What a device type can do, from its public specification.
// ESP_ERR_NOT_SUPPORTED: nothing the bridge can control.
esp_err_t xm_cloud_spec(const char *urn, xm_profile_t *out, char *err, size_t err_len);

// Reads or sets properties: `params` as xm_read_params or xm_write_params
// make them (consumed). *result is the array that answers them.
esp_err_t xm_cloud_props(const char *region, bool set, cJSON *params, cJSON **result, char *err, size_t err_len);

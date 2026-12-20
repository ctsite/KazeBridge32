// SPDX-License-Identifier: GPL-3.0-or-later
//
// The AIRMON cloud session: sign-in and tokens, the REST reads (device
// list, one unit's state), and the MQTT connection that receives state
// pushes and carries commands, plus the per-unit calls kb_core makes.
// kb_int_airmon.c only wires these into kb_integration_t.

#pragma once

#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct am_unit am_unit_t;

// Account. sign_in checks the login and stores the refresh token; start
// runs the session for that login, stop ends it and forgets the login.
esp_err_t am_sign_in(const char *user, const char *password, char *err, size_t err_len);
esp_err_t am_session_start(const char *user, const char *password);
void am_session_stop(void);

// Report the account's devices (see kb_integration_t.discover).
esp_err_t am_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t). `mac` is the MAC as the cloud writes it,
// `device_id` the device's id (0 when not known yet).
esp_err_t am_unit_open(kb_unit_t *unit, const char *mac, int64_t device_id, am_unit_t **out);
void am_unit_close(am_unit_t *u);
esp_err_t am_unit_poll(am_unit_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t am_unit_apply(am_unit_t *u, const kb_state_t *current, const kb_change_t *chg);

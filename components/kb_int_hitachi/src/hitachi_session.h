// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Hitachi cloud session: Cognito sign-in and refresh, the device list,
// AWS credentials and the permanent MQTT-over-WebSocket connection to AWS
// IoT, plus the per-unit calls kb_core makes. kb_int_hitachi.c only wires
// these into kb_integration_t.

#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

#define HI_INTEGRATION_ID "hitachi"

typedef struct hi_unit hi_unit_t;

// Account. sign_in checks the login with Cognito and stores the refresh
// token; start runs the session task, stop ends it and forgets the login.
esp_err_t hi_sign_in(const char *user, const char *password, char *err, size_t err_len);
esp_err_t hi_session_start(const char *user, const char *password);
void hi_session_stop(void);

// Report the account's devices (see kb_integration_t.discover).
esp_err_t hi_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t). `thing` is the ThingName from the unit's cfg.
esp_err_t hi_unit_open(kb_unit_t *unit, const char *thing, hi_unit_t **out);
void hi_unit_close(hi_unit_t *u);
esp_err_t hi_unit_poll(hi_unit_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t hi_unit_apply(hi_unit_t *u, const kb_state_t *current, const kb_change_t *chg);

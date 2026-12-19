// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Exosite cloud session: sign-in, the token, and the permanent
// WebSocket to the phone API that lists the devices, reads them, receives
// their changes and sends commands, plus the per-unit calls kb_core makes.
// kb_int_exosite.c only wires these into kb_integration_t.

#pragma once

#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct ex_unit ex_unit_t;

// Account. sign_in tries the known apps' solutions in turn, stores the
// token and puts the app that took the login in `doc` ("app"); start runs
// the session task for that app, stop ends it and forgets the login.
esp_err_t ex_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len);
esp_err_t ex_session_start(const char *user, const char *password, const char *app);
void ex_session_stop(void);

// Report the account's devices (see kb_integration_t.discover).
esp_err_t ex_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t). `device` is the device id from the unit's cfg.
esp_err_t ex_unit_open(kb_unit_t *unit, const char *device, ex_unit_t **out);
void ex_unit_close(ex_unit_t *u);
esp_err_t ex_unit_poll(ex_unit_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t ex_unit_apply(ex_unit_t *u, const kb_state_t *current, const kb_change_t *chg);

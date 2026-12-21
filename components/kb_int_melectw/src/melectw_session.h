// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Mitsubishi Electric Taiwan cloud session: sign-in and tokens, the
// device lists, one unit's status and commands, all over HTTPS from one
// task of this integration. kb_int_melectw.c only wires these into
// kb_integration_t.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct me_unit me_unit_t;

// Create the session's locks; called once before anything else.
void me_session_init(void);

// Account. sign_in checks the login, stores the tokens and puts the
// bridge's installation id in `doc`; start runs the session for the stored
// login, stop ends it and forgets the tokens.
esp_err_t me_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len);
esp_err_t me_session_start(const cJSON *doc);
void me_session_stop(void);

// Report the account's devices (see kb_integration_t.discover).
esp_err_t me_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t). `device_id` is the cloud's id.
esp_err_t me_unit_open(kb_unit_t *unit, const char *device_id, me_unit_t **out);
void me_unit_close(me_unit_t *u);
esp_err_t me_unit_poll(me_unit_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t me_unit_apply(me_unit_t *u, const kb_change_t *chg);

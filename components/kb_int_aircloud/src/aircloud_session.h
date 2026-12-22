// SPDX-License-Identifier: GPL-3.0-or-later
//
// The airCloud Go session: sign-in, tokens, the unit list shared by all
// units of a family, what each model can do, and commands, all over HTTPS
// from one task of this integration. kb_int_aircloud.c only wires these
// into kb_integration_t.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct ag_handle ag_handle_t;

// Create the session's locks; called once before anything else.
void ag_session_init(void);

// Account. sign_in tries the two clouds, stores the tokens and puts the
// cloud that took the login in `doc`; start runs the session from the
// stored tokens, stop ends it and forgets them.
esp_err_t ag_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len);
esp_err_t ag_session_start(const cJSON *doc);
void ag_session_stop(void);

// Report the account's units (see kb_integration_t.discover).
esp_err_t ag_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t).
esp_err_t ag_unit_open(kb_unit_t *unit, ag_handle_t **out);
void ag_unit_close(ag_handle_t *u);
esp_err_t ag_unit_poll(ag_handle_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t ag_unit_apply(ag_handle_t *u, const kb_change_t *chg);

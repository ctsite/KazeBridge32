// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Onecta session: sign-in, tokens, the account's list shared by all its
// units, and commands, all over HTTPS from one task of this integration.
// kb_int_onecta.c only wires these into kb_integration_t.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct oc_handle oc_handle_t;

// Whether this build has the identifiers it signs in with.
bool oc_session_possible(void);

// Create the session's locks; called once before anything else.
void oc_session_init(void);

// Account. sign_in stores the tokens; start runs the session from the
// stored ones, stop ends it and forgets them.
esp_err_t oc_sign_in(const char *user, const char *password, char *err, size_t err_len);
esp_err_t oc_session_start(void);
void oc_session_stop(void);

// Report the account's units (see kb_integration_t.discover).
esp_err_t oc_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t).
esp_err_t oc_unit_open(kb_unit_t *unit, oc_handle_t **out);
void oc_unit_close(oc_handle_t *u);
esp_err_t oc_unit_poll(oc_handle_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t oc_unit_apply(oc_handle_t *u, const kb_change_t *chg);

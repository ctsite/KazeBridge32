// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Comfort Cloud session: the sign-in, the tokens, the device list,
// each unit's reads and commands, all over HTTPS from one task of this
// integration. kb_int_comfortcloud.c only wires these into
// kb_integration_t.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct cc_unit cc_unit_t;

// Create the session's locks; called once before anything else.
void cc_session_init(void);

// Account. sign_in walks the service's sign-in, or goes on with it once the
// person has the code; start runs the session on the stored tokens, stop
// ends it and forgets them.
esp_err_t cc_sign_in(const char *user, const char *password, const char *code, char *err, size_t err_len);
esp_err_t cc_session_start(void);
void cc_session_stop(void);

// Report the account's devices (see kb_integration_t.discover).
esp_err_t cc_discover(kb_found_cb found, void *ctx);

// Units (see kb_integration_t). `cfg` holds the device's GUID and type.
esp_err_t cc_unit_open(kb_unit_t *unit, const cJSON *cfg, cc_unit_t **out);
void cc_unit_close(cc_unit_t *u);
esp_err_t cc_unit_poll(cc_unit_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t cc_unit_apply(cc_unit_t *u, const kb_change_t *chg);

// SPDX-License-Identifier: GPL-3.0-or-later
//
// The SkyportHome session: sign-in, tokens, the account's list, the units'
// readings and commands, all over HTTPS from one task of this integration.
// kb_int_skyporthome.c only wires these into kb_integration_t.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

typedef struct sk_handle sk_handle_t;

// Create the session's locks; called once before anything else.
void sk_session_init(void);

// Account. sign_in stores the refresh token; start runs the session from
// the stored one, stop ends it and forgets the tokens.
esp_err_t sk_sign_in(const char *user, const char *password, char *err, size_t err_len);
esp_err_t sk_session_start(void);
void sk_session_stop(void);

// Report the account's devices (see kb_integration_t.discover).
esp_err_t sk_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// Units (see kb_integration_t). `cfg` is the unit's own object, which the
// handle uses until it is closed: "id", the cloud's id, and "mode", the
// mode the unit was last on in.
esp_err_t sk_unit_open(kb_unit_t *unit, cJSON *cfg, sk_handle_t **out);
void sk_unit_close(sk_handle_t *u);
esp_err_t sk_unit_poll(sk_handle_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t sk_unit_apply(sk_handle_t *u, const kb_change_t *chg);

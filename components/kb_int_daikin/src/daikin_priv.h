// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared between the integration glue and the per-protocol files.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "daikin_disc.h"
#include "daikin_http.h"
#include "esp_err.h"
#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// Polling, commands and discovery log under "poll", transport errors
// under "http".
#define DK_TAG "poll"

// Least time between two requests to one adapter.
#define DK_GAP_BRP_MS 150      // BRP069 family
#define DK_GAP_DSIOT_MS 500    // dsiot controllers answer bursts with HTTP 429
#define DK_GAP_SKYFI_MS 300

typedef struct {
    kb_unit_t *unit;
    cJSON *cfg;              // the unit document's "cfg" object
    dk_cfg_t c;              // what cfg says
    char mac[13];            // the adapter MAC the unit id names; "" for SkyFi
    int fails;               // failed polls in a row
    bool mismatch;           // another adapter answered at the address
    int64_t rediscovered_us; // when the adapter was last looked for
    dk_proto_t proto;        // the protocol in use (c.proto, or detected)
    void *p;                 // that protocol's state
} dk_unit_t;

uint32_t dk_timeout_ms(void);
size_t dk_max_reply(void);
uint32_t dk_gap_ms(dk_proto_t p);

// A session to the unit's adapter. NULL when out of memory (the error is set).
dk_http_t *dk_session(dk_unit_t *u, bool tls, bool with_uuid);

// The X-Daikin-uuid this bridge registers with BRP072C adapters:
// 32 hex digits, the same on every start.
void dk_uuid(char out[33]);

// Check the MAC an adapter reports against the unit's. False (with the
// error set) when another adapter answers at the unit's address.
bool dk_check_mac(dk_unit_t *u, const char *reported);

// Copy an HTTP body into a fresh NUL-terminated heap string.
char *dk_strdup_n(const char *s, size_t n);

// dsiot (daikin_dsiot.c)
esp_err_t dk_dsiot_poll(dk_unit_t *u, kb_state_t *st, kb_caps_t *caps);
esp_err_t dk_dsiot_apply(dk_unit_t *u, const kb_state_t *cur, const kb_change_t *chg);
void dk_dsiot_free(dk_unit_t *u);
// Identify a dsiot adapter at `h` (adp_i, adp_d). ESP_ERR_NOT_FOUND when
// what answers is not one; *rate_limited when it answered 429 (which only
// dsiot does). *status: the HTTP status, 0 without an answer.
typedef struct {
    char mac[13];
    char name[KB_NAME_LEN];
    char firmware[KB_FW_LEN];
} dk_ident_t;
esp_err_t dk_dsiot_ident(dk_http_t *h, dk_ident_t *out, bool *rate_limited, int *status);

// BRP069, AirBase, BRP072C (daikin_brp069.c)
esp_err_t dk_brp_poll(dk_unit_t *u, kb_state_t *st, kb_caps_t *caps);
esp_err_t dk_brp_apply(dk_unit_t *u, const kb_state_t *cur, const kb_change_t *chg);
void dk_brp_free(dk_unit_t *u);
// Whether a BRP069 (or, with `airbase`, an AirBase) adapter answers its
// control info at `h`; fills `out` from its basic_info when it does. The
// second request is not started after `deadline_us` (0: none). *status: the
// HTTP status of the last answer, 0 without one (dk_seen_t).
esp_err_t dk_brp_ident(dk_http_t *h, bool airbase, int64_t deadline_us, dk_ident_t *out, bool *secure,
                       bool *cloud_only, int *status);
// Register this bridge's uuid with a BRP072C adapter. ESP_ERR_INVALID_ARG
// when the adapter rejects the key.
esp_err_t dk_brp_register(dk_http_t *h, const char *key, char *err, size_t err_len);

// SkyFi (daikin_skyfi.c)
esp_err_t dk_skyfi_poll(dk_unit_t *u, kb_state_t *st, kb_caps_t *caps);
esp_err_t dk_skyfi_apply(dk_unit_t *u, const kb_state_t *cur, const kb_change_t *chg);
void dk_skyfi_free(dk_unit_t *u);
// Try a password: ESP_OK when ac.cgi answers with the state,
// ESP_ERR_INVALID_ARG when it answers without, another error when nothing
// answers.
esp_err_t dk_skyfi_check(dk_http_t *h, const char *pass, char *err, size_t err_len);

#ifdef __cplusplus
}
#endif

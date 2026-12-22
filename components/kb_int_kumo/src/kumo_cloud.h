// SPDX-License-Identifier: GPL-3.0-or-later
//
// The account's session with Mitsubishi's cloud: Comfort (v3) in the United
// States, kumo cloud (v2) in Canada. The rest of the integration sees one
// service: sign in, list the units, read them, send a command.
//
// All requests run in one task that exists while there is something to do.
// Units don't wait for it: they ask for a reading (kc_ask) and fetch it at a
// later poll (kc_get), and one connection serves the readings of all units
// that are due about the same time. Units are named by their serial, never
// by a pointer, so nothing here outlives a unit.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kumo_model.h"

#define KC_MAX_UNITS CONFIG_KB_INT_KUMO_MAX_UNITS

void kc_init(void);

// ---- Account (see kb_integration_t) ------------------------------------------------------

esp_err_t kc_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len);
esp_err_t kc_start(const cJSON *doc);
void kc_stop(void);
bool kc_signed_in(void);
// Which service the account is at. Only while signed in.
km_via_t kc_via(void);

// ---- The account's units -----------------------------------------------------------------

// What the service lists now (kc_recs_free); asks it when the last list isn't
// fresh. When it can't be asked, the units known from the last sign-in,
// with *stored set.
esp_err_t kc_list(uint32_t timeout_ms, km_rec_t **out, int *n, bool *stored);
// One unit's record, with its local pair, by serial (any case). False when
// the account doesn't have it.
bool kc_rec(const char *serial, km_rec_t *out);
// All of them, malloc'd (kc_recs_free): those gone from the account
// included, and open units the account doesn't have (`gone` as well), for
// their local pairs. A pair that a unit has answered to goes before the
// account's.
km_rec_t *kc_recs(int *n);
void kc_recs_free(km_rec_t *recs, int n);
// Changes whenever the records may have (a sign-in, a sign-out, a renewal).
uint32_t kc_gen(void);

// ---- Open units ---------------------------------------------------------------------------

// need_caps: nothing is known of what the unit can do, so its profile is
// read before its first reading.
esp_err_t kc_open(const char *serial, bool need_caps);
void kc_close(const char *serial);
// The unit answered to this pair on the network: a later sign-in won't
// replace it. NULL when it no longer does.
void kc_proved(const char *serial, const char *mac, const char *pass, const char *crypto);

// Have the unit read. Others that are reached through the cloud and whose
// reading is older than half a minute are read with it, unless `alone`.
void kc_ask(const char *serial, bool alone);

typedef struct {
    bool pending;                // asked for, and not there yet
    uint32_t seq;                // counts readings and failures; 0 for none yet
    int64_t at_ms;
    bool ok;                     // `st` holds a reading; otherwise `err` says why not
    km_state_t st;
    char err[64];
    char model[KM_MODEL_LEN];
    uint32_t caps_seq;           // 0 for none yet
    km_caps_t caps;
    char mac[KM_MAC_LEN];        // "" when not known
    char fw[KM_FW_LEN];
} kc_reading_t;
bool kc_get(const char *serial, kc_reading_t *out);

// Send a command. `plan` runs in the session's task while the caller waits
// here, so it may use what belongs to the caller; it gets a reading made for
// this command when `read_first` was asked for, else NULL.
typedef km_plan_t (*kc_plan_fn)(void *ctx, const km_state_t *fresh, km_want_t *out, char *err, size_t err_len);

typedef enum {
    KC_SENT = 0,
    KC_KEPT,                     // the plan had nothing to send
    KC_IS_OFF,                   // refused because the unit is off
} kc_done_t;

// ESP_OK with *done and what was sent in *want; ESP_ERR_NOT_SUPPORTED when
// the plan refused; ESP_ERR_INVALID_ARG when the service refused the values.
esp_err_t kc_command(const char *serial, bool read_first, kc_plan_fn plan, void *ctx, km_want_t *want,
                     kc_done_t *done, char *err, size_t err_len);

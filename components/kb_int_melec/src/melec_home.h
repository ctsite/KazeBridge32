// SPDX-License-Identifier: GPL-3.0-or-later
//
// The MELCloud Home session of the Mitsubishi Electric integration: the
// account's sign-in and tokens, its context (every unit's settings, read
// at most once a minute and shared), commands and energy, all over HTTPS
// from one task of its own. A unit reaches it only when its interface
// can't be reached on the local network (MAC-597 has no local port, and
// it is the fallback for the others). Spec:
// docs/mitsubishi-electric-protocols.md, Part 2.

#pragma once

#include <stdbool.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

#define MH_ID_LEN 40 // a unit's id in the cloud: a UUID

typedef struct mh_unit mh_unit_t;

// Create the session's locks; called once before anything else.
void mh_init(void);

// Account (see kb_integration_t). sign_in walks the service's sign-in pages
// with the user name and password and keeps the tokens; start runs the
// session for the stored account, stop ends it and forgets the tokens.
esp_err_t mh_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len);
esp_err_t mh_start(const cJSON *doc);
void mh_stop(void);

// Whether an account is signed in (or stored, before kb_core starts it).
bool mh_signed_in(void);

// Report the account's units (see kb_integration_t.discover).
esp_err_t mh_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx);

// The cloud id of the unit whose interface has this MAC (12 lowercase hex
// digits), from the account's context; reads it when the last one is
// older than a minute. False when the account has none.
bool mh_find(const char *mac, char id[MH_ID_LEN]);

// The cloud half of a unit. poll reads the shared context (fetching it
// when it is older than a minute, and the day's energy every quarter of
// an hour); apply sends a command. Both fill or keep the kb_core state as
// the local path does.
// `meter`: the unit's energy comes from the cloud (it was added from the
// account), so poll reports it; otherwise poll leaves energy alone, since
// the interface's own counter is another meter and the two can't be mixed.
esp_err_t mh_unit_open(kb_unit_t *unit, const char *id, bool meter, mh_unit_t **out);
void mh_unit_close(mh_unit_t *u);
esp_err_t mh_unit_poll(mh_unit_t *u, kb_state_t *state, kb_caps_t *caps);
esp_err_t mh_unit_apply(mh_unit_t *u, const kb_change_t *chg);

// The day's energy of a unit whose meter is the cloud's while it is polled
// on the local network: read every quarter of an hour, when signed in.
void mh_unit_energy(mh_unit_t *u, kb_state_t *state, kb_caps_t *caps);

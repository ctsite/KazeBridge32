// SPDX-License-Identifier: GPL-3.0-or-later
//
// SkyFi (ducted, HTTP on port 2000): the password is the first query
// parameter, replies are '&'-separated key=value lists. ac.cgi is the
// state; set.cgi takes the whole state back and answers with the new one.
// Plain C, host-tested.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "daikin_kv.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SKYFI_STATE "ac.cgi"
#define SKYFI_SET "set.cgi"

// A state answer, which ac.cgi and set.cgi both return.
bool skyfi_is_state(const dk_kv_t *kv);

void skyfi_fill(const dk_kv_t *kv, kb_state_t *st, kb_caps_t *caps);

// The set.cgi parameters (without pass) for a change against the current
// state: "p=1&t=24.0&f=5&m=8", or just "p=0" to switch off. Returns the
// length, 0 when the change has nothing SkyFi can set, -1 when the state
// lacks what the write needs. `why` names what was left out. A mode change
// switches the unit on unless the change says otherwise; while the unit
// stays off, setpoint and fan changes are not sent.
int skyfi_build_set(const dk_kv_t *cur, const kb_change_t *chg, char *query, size_t cap, char *why, size_t why_len);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// The adapter's own interface on the home network: signed PUT requests over
// plain HTTP. It takes one connection at a time and has little memory, so
// every request has a connection of its own and is repeated once at most.

#pragma once

#include <stdint.h>

#include "cJSON.h"
#include "kb_integration.h"
#include "kumo_proto.h"

// Ask or tell the adapter something. On KM_LOCAL_OK, *node is the object at
// r.<a>.<b> of the answer, inside *root, which the caller frees; otherwise
// both are NULL and `why` says what happened. A connection that failed and a
// refused token are normal now and then, so either is repeated after a
// second, unless `once`; an adapter that doesn't answer in time isn't asked
// again. All of it takes budget_ms at most.
km_local_t kl_request(const char *address, const km_key_t *key, const char *body, uint32_t budget_ms, bool once,
                      const char *a, const char *b, cJSON **root, const cJSON **node, char *why, size_t why_len);

// Whether a kumo adapter is at an address, by its refusal of an unsigned
// request. `mac` gets its MAC address, 12 hex digits, or "" when it can't be
// had (it is on another subnet).
bool kl_identify(const char *address, uint32_t timeout_ms, char mac[KM_MAC_LEN], char *why, size_t why_len);

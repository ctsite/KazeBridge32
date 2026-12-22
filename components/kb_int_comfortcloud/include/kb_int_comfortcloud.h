// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_comfortcloud: Panasonic air conditioners on the Comfort Cloud app
// (Europe, Oceania and much of Asia; the Taiwanese app is kb_int_panasonic).
// No local protocol is known, so every unit is reached through the cloud,
// which the session polls sparingly (it has no push channel, and it blocks
// accounts that ask too much).
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("comfortcloud"). Only built with CONFIG_KB_INT_COMFORTCLOUD.
const kb_integration_t *kb_int_comfortcloud(void);

#ifdef __cplusplus
}
#endif

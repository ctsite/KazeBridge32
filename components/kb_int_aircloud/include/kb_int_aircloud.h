// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_aircloud: Hitachi room air conditioners registered in the
// airCloud Go app or its Japanese counterpart, through the app's account.
// They have no local interface, so every unit is reached through the
// cloud, which the session polls. The Taiwanese app of a similar name uses
// another cloud: kb_int_hitachi.
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("aircloud"). Only built with CONFIG_KB_INT_AIRCLOUD.
const kb_integration_t *kb_int_aircloud(void);

#ifdef __cplusplus
}
#endif

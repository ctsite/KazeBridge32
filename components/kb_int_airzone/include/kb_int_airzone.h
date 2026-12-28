// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_airzone: air conditioners of any make with an Airzone Aidoo Pro
// controller, and the zones of an Airzone system, over the devices' Local
// API on the home network. main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("airzone"). Only built with CONFIG_KB_INT_AIRZONE.
const kb_integration_t *kb_int_airzone(void);

#ifdef __cplusplus
}
#endif

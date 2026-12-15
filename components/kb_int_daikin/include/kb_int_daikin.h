// SPDX-License-Identifier: GPL-3.0-or-later
//
// Daikin air conditioners on their local Wi-Fi adapters: dsiot, BRP069,
// AirBase, BRP072C (HTTPS, with the adapter key) and SkyFi (with its
// password). Built when CONFIG_KB_INT_DAIKIN is set.

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration, for kb_core_register().
const kb_integration_t *kb_int_daikin(void);

#ifdef __cplusplus
}
#endif

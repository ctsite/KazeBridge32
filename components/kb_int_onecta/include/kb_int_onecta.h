// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_onecta: Daikin air conditioners and air purifiers registered in
// the Onecta app (Europe, the Middle East and Africa), through the app's
// account. It is for the adapters without a local interface, such as
// BRP069C4x; a unit that kb_int_daikin reaches on the home network is
// listed there alone.
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("onecta"). Only built with CONFIG_KB_INT_ONECTA. NULL in
// a build without the identifiers the bridge signs in with (OC_APP_KEY).
const kb_integration_t *kb_int_onecta(void);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_skyporthome: Daikin mini splits in North America registered in the
// SkyportHome app, through the app's cloud. A unit whose adapter answers on
// the home network belongs to kb_int_daikin. main/ registers it with
// kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("skyporthome"). Only built with CONFIG_KB_INT_SKYPORTHOME.
const kb_integration_t *kb_int_skyporthome(void);

#ifdef __cplusplus
}
#endif

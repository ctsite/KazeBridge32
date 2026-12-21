// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_melectw: Mitsubishi Electric air conditioners in Taiwan with the
// IoT module of Mitsubishi Electric Taiwan's app, through the app's
// account. No local protocol is known, so every unit is reached through
// the cloud, which the session polls (it has no push channel).
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("melectw"). Only built with CONFIG_KB_INT_MELECTW.
const kb_integration_t *kb_int_melectw(void);

#ifdef __cplusplus
}
#endif

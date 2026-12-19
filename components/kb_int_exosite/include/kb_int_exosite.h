// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_exosite: appliances on the Exosite home appliance cloud, through
// the account of the vendor's app (HOTAI Smart Home first). The cloud
// lists the account's devices, pushes their changes over a WebSocket and
// takes commands there; no local protocol is known, so every unit is
// reached through the cloud. main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("exosite"). Only built with CONFIG_KB_INT_EXOSITE.
const kb_integration_t *kb_int_exosite(void);

#ifdef __cplusplus
}
#endif

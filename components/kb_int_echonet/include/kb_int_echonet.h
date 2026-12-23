// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_echonet: home air conditioners that speak ECHONET Lite, the
// Japanese standard for home appliances, on the local network. Found by
// multicast or by address, whoever makes them; the first target is
// Panasonic's Eolia. main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("echonet"). Only built with CONFIG_KB_INT_ECHONET.
const kb_integration_t *kb_int_echonet(void);

#ifdef __cplusplus
}
#endif

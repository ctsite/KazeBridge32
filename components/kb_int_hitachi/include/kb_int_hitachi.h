// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_hitachi: Hitachi (Taiwan) air conditioners through the AirCloud
// Home cloud (AWS Cognito sign-in, AWS IoT MQTT over WebSocket). There is no
// known local protocol, so every unit is reached through the cloud.
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("hitachi"). Only built with CONFIG_KB_INT_HITACHI.
const kb_integration_t *kb_int_hitachi(void);

#ifdef __cplusplus
}
#endif

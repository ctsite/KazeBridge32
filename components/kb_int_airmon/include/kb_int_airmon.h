// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_airmon: Mitsubishi Heavy Industries air conditioners with the
// AIRMON Wi-Fi module (Taiwan), through the account of the vendor's app.
// The cloud lists the account's units and reports their state over REST;
// state changes and commands travel over the vendor's MQTT broker. No
// local protocol is known, so every unit is reached through the cloud.
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("airmon"). Only built with CONFIG_KB_INT_AIRMON.
const kb_integration_t *kb_int_airmon(void);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_melec: Mitsubishi Electric air conditioners through their Wi-Fi
// interface (MAC-5x7 and MAC-5x8) on the local network, added by address.
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("melec"). Only built with CONFIG_KB_INT_MELEC.
const kb_integration_t *kb_int_melec(void);

#ifdef __cplusplus
}
#endif

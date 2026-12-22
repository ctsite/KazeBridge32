// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_kumo: Mitsubishi Electric air conditioners in the United States and
// Canada with a kumo adapter, through the Comfort or KUMO Cloud account and,
// where the account gives their local passwords, on the local network.
// main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("kumo"). Only built with CONFIG_KB_INT_KUMO.
const kb_integration_t *kb_int_kumo(void);

#ifdef __cplusplus
}
#endif

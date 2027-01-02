// SPDX-License-Identifier: GPL-3.0-or-later
//
// Xiaomi Home (Mi Home) as a kb_core integration. Only main/ includes this.

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("mihome"). Only built with CONFIG_KB_INT_MIHOME.
const kb_integration_t *kb_int_mihome(void);

#ifdef __cplusplus
}
#endif

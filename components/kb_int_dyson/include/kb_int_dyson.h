// SPDX-License-Identifier: GPL-3.0-or-later
//
// Dyson fans, purifiers and Hot+Cool heaters, reached on the local network
// with what the Dyson account gives once (docs/dyson-protocols.md).
#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

const kb_integration_t *kb_int_dyson(void);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_homekit: the HAP bridge, one bridged accessory per unit
// (docs/homekit-matter.md#homekit).

#pragma once

#include "kb_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

const kb_platform_t *kb_homekit_platform(void);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_matter: a Matter aggregator, one bridged endpoint per unit
// (docs/homekit-matter.md#matter).

#pragma once

#include "kb_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

const kb_platform_t *kb_matter_platform(void);

#ifdef __cplusplus
}
#endif

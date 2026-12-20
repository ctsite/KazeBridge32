// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_mhi: Mitsubishi Heavy Industries air conditioners with a WF-RAC
// Wi-Fi module (the Smart M-Air app's), on the local network. Found by
// mDNS (_beaver._tcp) or by address, read and controlled through the
// module's local HTTP(S) API. main/ registers it with kb_core_register().

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

// The integration ("mhi"). Only built with CONFIG_KB_INT_MHI.
const kb_integration_t *kb_int_mhi(void);

#ifdef __cplusplus
}
#endif

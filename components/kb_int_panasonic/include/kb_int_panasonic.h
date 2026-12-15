// SPDX-License-Identifier: GPL-3.0-or-later
//
// Panasonic (Taiwan) integration: units of a Panasonic Smart App account,
// reached on the local network through their CZ-T006/T007 Wi-Fi module
// (TaiSEIA) and through Panasonic's cloud when the module can't be reached.
// main/ registers it with kb_core_register(kb_int_panasonic()).

#pragma once

#include "kb_integration.h"

#ifdef __cplusplus
extern "C" {
#endif

const kb_integration_t *kb_int_panasonic(void);

#ifdef __cplusplus
}
#endif

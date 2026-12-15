// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_web: the web UI, the JSON API and the WebSocket on port 80
// (docs/http-api.md).

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t kb_web_start(void);

// The admin password was cleared (button hold): end every session.
void kb_web_end_sessions(void);

#ifdef __cplusplus
}
#endif

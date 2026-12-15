// SPDX-License-Identifier: GPL-3.0-or-later
//
// UDP discovery: "DAIKIN_UDP/common/basic_info" broadcast to port 30050,
// which dsiot, BRP069, AirBase and BRP072C adapters answer with their
// basic_info.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// One reply: the sender's IPv4 address and the reply text (NUL-terminated).
// Return true to end the scan early.
typedef bool (*dk_udp_cb)(const char *ip, const char *text, size_t len, void *ctx);

// Send three probes over `duration_ms` (broadcast, or to `unicast`, an
// IPv4 address, when not NULL) and report every reply; a sender may answer
// each probe. One scan runs at a time: waits up to `lock_wait_ms` for
// another to end, else ESP_ERR_INVALID_STATE. The socket is closed before
// it returns.
esp_err_t dk_udp_scan(const char *unicast, uint32_t duration_ms, uint32_t lock_wait_ms, dk_udp_cb cb, void *ctx);

#ifdef __cplusplus
}
#endif

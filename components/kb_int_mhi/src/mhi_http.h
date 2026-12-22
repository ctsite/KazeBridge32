// SPDX-License-Identifier: GPL-3.0-or-later
//
// One POST to a WF-RAC module's /beaver/command/<name>, on a connection
// of its own that closes with the answer. Over HTTPS it holds a bridge-wide
// TLS slot for the request and checks no certificate: the modules present
// self-signed ones.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int status;      // HTTP status
    char *body;      // NUL-terminated, malloc'd; free with mhi_http_reply_free
    size_t len;
} mhi_http_reply_t;

// ESP_OK for any HTTP answer, whatever its status. Otherwise
// ESP_ERR_TIMEOUT, ESP_FAIL (no connection), KB_ERR_TLS (reached over TLS,
// but no secure connection could be agreed on), ESP_ERR_INVALID_RESPONSE
// (connected, but no HTTP answer), ESP_ERR_INVALID_SIZE, ESP_ERR_NO_MEM or
// ESP_ERR_INVALID_STATE (no TLS slot), with the reason in `err`. `quiet`
// logs failures at debug level (detection, where they are expected).
esp_err_t mhi_http_post(const char *host, uint16_t port, bool tls, const char *command, const char *json,
                        uint32_t timeout_ms, bool quiet, mhi_http_reply_t *reply, char *err, size_t err_len);

void mhi_http_reply_free(mhi_http_reply_t *reply);

#ifdef __cplusplus
}
#endif

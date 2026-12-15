// SPDX-License-Identifier: GPL-3.0-or-later
//
// HTTP(S) to one adapter. A session lasts one poll, one command or one
// probe: it keeps the gap between its own requests, collects each reply
// into one bounded buffer and, over TLS, holds a bridge-wide TLS slot and
// its connection until it is freed.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dk_http dk_http_t;

typedef struct {
    const char *host;       // IP or host name (copied)
    uint16_t port;          // 0: 80, or 443 with tls
    bool tls;               // HTTPS without certificate checks (the adapters' certificates are self-signed)
    const char *uuid;       // X-Daikin-uuid header, or NULL (copied)
    uint32_t timeout_ms;    // per connect and per read
    uint32_t gap_ms;        // least time between two requests of the session
    size_t max_reply;       // larger replies fail
    bool quiet;             // failures are expected (probing): log them at debug level
} dk_http_opts_t;

// No network yet. NULL when out of memory.
dk_http_t *dk_http_new(const dk_http_opts_t *opts);

// Closes the connection and gives the TLS slot back.
void dk_http_free(dk_http_t *h);

// The reply of the last request, valid until the next request.
typedef struct {
    int status;             // HTTP status
    char *body;             // NUL-terminated
    size_t len;
} dk_reply_t;

// GET `path` (which may carry a query), or POST `json` to it when not NULL.
// ESP_OK for any HTTP answer, whatever its status. Otherwise:
// ESP_ERR_TIMEOUT, ESP_FAIL (no connection), ESP_ERR_INVALID_RESPONSE
// (connected, but no HTTP answer), ESP_ERR_INVALID_SIZE (reply over
// max_reply), ESP_ERR_NO_MEM, ESP_ERR_INVALID_STATE (no TLS slot);
// `err` then has the reason ("Timeout after 20 s"). `log_path` is what the
// log shows for the request, so it never carries a key or password; NULL
// logs `path` up to its query.
esp_err_t dk_http_request(dk_http_t *h, const char *path, const char *json, const char *log_path, dk_reply_t *reply,
                          char *err, size_t err_len);

// Wait until the session's gap has passed since its last request.
void dk_http_wait_gap(dk_http_t *h);

// Shorten the timeout of the requests that follow (never lengthens it).
void dk_http_cap_timeout(dk_http_t *h, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

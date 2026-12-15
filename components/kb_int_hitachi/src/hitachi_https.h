// SPDX-License-Identifier: GPL-3.0-or-later
//
// One HTTPS POST with a JSON body, for Cognito and the vendor's device
// list. The caller holds a kb_core TLS slot around it.

#pragma once

#include <stddef.h>

#include "esp_err.h"

typedef struct {
    const char *name;
    const char *value;
} hi_header_t;

// POST `body` to https://<host><path>. On ESP_OK, *status holds the HTTP
// status and *resp a malloc'd, NUL-terminated body (possibly empty), which
// the caller frees. ESP_ERR_INVALID_SIZE when the reply is longer than
// `max_resp`; other errors when the exchange failed. The handshake runs on
// the caller's stack.
esp_err_t hi_https_post(const char *host, const char *path, const hi_header_t *headers, int n_headers,
                        const char *body, size_t max_resp, int timeout_ms, int *status, char **resp);

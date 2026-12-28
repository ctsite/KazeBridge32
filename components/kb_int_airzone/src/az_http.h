// SPDX-License-Identifier: GPL-3.0-or-later
//
// One request to a device's Local API, on a connection of its own. Not
// esp_http_client: it sends the headers and the body apart, which older
// devices don't understand (docs/airzone-protocols.md#transport).

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// `path` follows "/api/v1/"; `json` is the body or NULL. ESP_OK with the
// parsed answer in `reply`, whatever its HTTP status, which the caller
// frees. Otherwise the reason is in `err`: ESP_FAIL (no connection),
// ESP_ERR_TIMEOUT, ESP_ERR_INVALID_RESPONSE (no JSON, or the connection
// closed without an answer), ESP_ERR_INVALID_SIZE or ESP_ERR_NO_MEM.
esp_err_t az_http(const char *ip, uint16_t port, const char *method, const char *path, const char *json,
                  uint32_t timeout_ms, cJSON **reply, char *err, size_t err_len);

// The IPv4 address of a host name, or of an address as it is.
esp_err_t az_resolve(const char *host, char *ip, size_t n);

#ifdef __cplusplus
}
#endif

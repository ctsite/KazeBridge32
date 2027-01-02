// SPDX-License-Identifier: GPL-3.0-or-later
//
// A Xiaomi Home device on the local network (miIO, UDP port 54321).

#pragma once

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include "cJSON.h"
#include "esp_err.h"
#include "xm_proto.h"

typedef struct {
    int sock;
    struct sockaddr_in to;
    xm_lan_head_t head;                  // as the device last said
    int64_t at_us;
    uint32_t id;
    uint8_t token[XM_TOKEN_LEN];
} xm_lan_t;

// Asks the device at `ip` for its clock, which every request needs.
// ESP_ERR_TIMEOUT: nothing answered. ESP_ERR_NOT_FOUND: another device
// (`did`, its number) has the address now.
esp_err_t xm_lan_connect(xm_lan_t *l, const char *ip, uint64_t did, const uint8_t token[XM_TOKEN_LEN]);
void xm_lan_close(xm_lan_t *l);

// One request; `params` is consumed. *result is the answer's.
// ESP_ERR_TIMEOUT: no answer. ESP_ERR_INVALID_RESPONSE: one under another
// token. ESP_ERR_NOT_SUPPORTED: the device doesn't know the method, so it is
// one that only the cloud can speak to. ESP_FAIL: it refused, and `err` has
// its words.
esp_err_t xm_lan_request(xm_lan_t *l, const char *method, cJSON *params, cJSON **result, char *err, size_t err_len);

// Where the device with that number is, asking everybody on the network.
esp_err_t xm_lan_find(uint64_t did, uint32_t timeout_ms, char *ip, size_t ip_len);

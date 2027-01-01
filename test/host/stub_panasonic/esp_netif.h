// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_panasonic_unit.c: no interface, so SSDP goes out
// on the default one.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef struct esp_netif esp_netif_t;
typedef struct {
    struct {
        uint32_t addr;
    } ip;
} esp_netif_ip_info_t;
static inline esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key)
{
    (void)key;
    return NULL;
}
static inline esp_err_t esp_netif_get_ip_info(esp_netif_t *netif, esp_netif_ip_info_t *info)
{
    (void)netif;
    (void)info;
    return ESP_FAIL;
}

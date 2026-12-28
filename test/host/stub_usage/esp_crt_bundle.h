// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_usage_choice.c, which defines what is only declared here.
#pragma once
#include "esp_err.h"
static inline esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void)conf;
    return ESP_OK;
}

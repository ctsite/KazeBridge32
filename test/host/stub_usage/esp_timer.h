// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_usage_choice.c, which defines what is only declared here.
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct {
    void (*callback)(void *arg);
    const char *name;
} esp_timer_create_args_t;
typedef const esp_timer_create_args_t *esp_timer_handle_t;
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us);
esp_err_t esp_timer_stop(esp_timer_handle_t t);
int64_t esp_timer_get_time(void);

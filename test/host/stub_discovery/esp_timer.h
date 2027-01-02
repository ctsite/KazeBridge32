// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_discovery.c: a clock that is a variable, and timers
// that never ring.
#pragma once
#include <stdint.h>
#include "esp_err.h"
extern int64_t stub_now_us;
typedef int *esp_timer_handle_t;
typedef struct {
    void (*callback)(void *arg);
    void *arg;
    const char *name;
} esp_timer_create_args_t;
static inline int64_t esp_timer_get_time(void)
{
    return stub_now_us;
}
static inline esp_err_t esp_timer_create(const esp_timer_create_args_t *t, esp_timer_handle_t *out)
{
    static int timer;
    (void)t;
    *out = &timer;
    return ESP_OK;
}
#define esp_timer_stop(t) ((void)(t))
#define esp_timer_start_once(t, us) ((void)(t), (void)(us))

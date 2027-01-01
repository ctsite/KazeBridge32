// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the tests of Panasonic units: a delay moves the clock,
// and the cloud task never runs, the test calls its work.
#pragma once
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
typedef int *TaskHandle_t;
static inline void vTaskDelay(TickType_t ticks)
{
    stub_now_us += (int64_t)ticks * 1000;
}
#define vTaskDelete(task) ((void)(task))
#define xTaskCreate(fn, name, stack, arg, priority, out) ((void)(fn), (void)(out), pdPASS)
#define ulTaskNotifyTake(clear, ticks) (0u)
#define xTaskNotifyGive(task) ((void)(task))

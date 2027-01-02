// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_account_link.c: a task runs when the test says so.
#pragma once
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
typedef int *TaskHandle_t;
int stub_task_create(void (*fn)(void *), void *arg);
#define xTaskCreate(fn, name, stack, arg, priority, out) ((void)(stack), (void)(out), stub_task_create(fn, arg))
#define vTaskDelete(task) ((void)(task))
static inline void vTaskDelay(TickType_t ticks)
{
    stub_now_us += (int64_t)ticks * 1000;
}

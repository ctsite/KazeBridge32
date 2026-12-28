// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_usage_choice.c, which defines what is only declared here.
#pragma once
typedef void (*TaskFunction_t)(void *arg);
int xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack, void *arg, unsigned priority, void *out);
void vTaskDelete(void *task);
void vTaskDelay(unsigned ticks);

// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_usage_choice.c, which defines what is only declared here.
#pragma once
typedef int *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t m, unsigned ticks);
int xSemaphoreGive(SemaphoreHandle_t m);

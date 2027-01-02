// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_mihome_cloud.c: one thread, in which waking the
// cloud task does its job at once.
#pragma once
#include "../../stub_panasonic/freertos/task.h"
void test_cloud_job(void);
#undef xTaskNotifyGive
#define xTaskNotifyGive(task) test_cloud_job()
#define uxTaskGetStackHighWaterMark(task) 0u

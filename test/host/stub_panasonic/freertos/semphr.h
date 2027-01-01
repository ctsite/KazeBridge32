// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the tests of Panasonic units: one thread, no waiting.
#pragma once
typedef struct {
    int unused;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
#define xSemaphoreCreateMutexStatic(buf) (buf)
#define xSemaphoreCreateBinaryStatic(buf) (buf)
#define xSemaphoreTake(s, ticks) ((void)(s), (void)(ticks), pdTRUE)
#define xSemaphoreGive(s) ((void)(s), pdTRUE)

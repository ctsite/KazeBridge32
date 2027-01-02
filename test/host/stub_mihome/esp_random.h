// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the Xiaomi Home tests: numbers that only count up.
#pragma once
#include <stddef.h>
#include <stdint.h>
static inline uint32_t esp_random(void)
{
    static uint32_t n = 1000;
    return n += 7;
}
static inline void esp_fill_random(void *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        ((uint8_t *)buf)[i] = (uint8_t)esp_random();
    }
}

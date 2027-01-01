// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for the tests of Panasonic units: their clock is a variable.
#pragma once
#include <stdint.h>
extern int64_t stub_now_us;
static inline int64_t esp_timer_get_time(void)
{
    return stub_now_us;
}

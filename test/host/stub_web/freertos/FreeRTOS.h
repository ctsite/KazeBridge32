// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for FreeRTOS's critical sections: counted, so that a test
// can see that nothing slow is done inside one.
#pragma once
extern int stub_critical;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(m) ((void)(m), stub_critical++)
#define taskEXIT_CRITICAL(m) ((void)(m), stub_critical--)

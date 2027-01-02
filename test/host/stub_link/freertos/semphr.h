// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for test_account_link.c: one thread, so the lock only
// counts whether everybody who took it gave it back, and lets the test look
// each time it is free, which is when the page could.
#pragma once
typedef int *SemaphoreHandle_t;
extern int stub_locked;
void stub_unlocked(void);
#define xSemaphoreTakeRecursive(s, ticks) ((void)(s), (void)(ticks), stub_locked++)
#define xSemaphoreGiveRecursive(s) ((void)(s), --stub_locked ? (void)0 : stub_unlocked())

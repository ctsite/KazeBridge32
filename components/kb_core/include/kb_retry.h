// SPDX-License-Identifier: GPL-3.0-or-later
// The wait of an account's session task before it tries its service again.
#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "kb_integration.h"

// Waits `seconds`, until `stop` is set in `ev`, or until the bridge is back
// on its network, whichever comes first. The last returns true: whatever
// failed before probably failed for want of a network, so the next failure
// should count as the first.
static inline bool kb_retry_wait(EventGroupHandle_t ev, EventBits_t stop, uint32_t seconds)
{
    uint32_t ups = kb_core_network_ups();
    TickType_t from = xTaskGetTickCount(), all = pdMS_TO_TICKS(seconds * 1000);
    for (TickType_t gone = 0; gone < all; gone = xTaskGetTickCount() - from) {
        TickType_t left = all - gone, slice = pdMS_TO_TICKS(2000);
        if (xEventGroupWaitBits(ev, stop, pdFALSE, pdFALSE, left < slice ? left : slice) & stop) {
            return false;
        }
        if (kb_core_network_ups() != ups) {
            return true;
        }
    }
    return false;
}

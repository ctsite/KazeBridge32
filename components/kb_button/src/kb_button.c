// SPDX-License-Identifier: GPL-3.0-or-later
//
// The button: held for 10 seconds, it clears the admin password. The
// Wi-Fi network, the units and the pairing stay.

#include "kb_button.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_settings.h"
#include "sdkconfig.h"

#define HOLD_MS 10000
#define TICK_MS 100

static void (*s_cleared)(void);

static void button_task(void *arg)
{
    (void)arg;
    int held = 0;
    bool done = false;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        bool down = gpio_get_level(CONFIG_KB_BUTTON_GPIO) == 0;
        if (!down) {
            if (held >= 1000 && !done) {
                ESP_LOGI("boot", "Button released after %d s; hold 10 s to clear the admin password", held / 1000);
            }
            held = 0;
            done = false;
            continue;
        }
        held += TICK_MS;
        if (held >= HOLD_MS && !done) {
            done = true;
            if (kb_settings_erase("admin") == ESP_OK) {
                ESP_LOGW("boot", "Button held 10 s: admin password cleared");
                if (s_cleared) {
                    s_cleared();
                }
            }
        }
    }
}

void kb_button_start(void (*cleared)(void))
{
    s_cleared = cleared;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_KB_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        return;
    }
    xTaskCreate(button_task, "kb_button", 2560, NULL, 2, NULL);
}

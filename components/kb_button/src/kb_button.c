// SPDX-License-Identifier: GPL-3.0-or-later
//
// The button: held for 10 seconds, it clears the admin password (or the
// choice to go without one), and the callback returns the IP address to
// automatic. The Wi-Fi network, the units and the pairing stay.

#include "kb_button.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "kb_settings.h"
#include "sdkconfig.h"

#define HOLD_MS 10000
#define TICK_MS 100

static void (*s_cleared)(void);
static int s_held;
static bool s_done;

// Read every TICK_MS by a timer rather than a task of its own, which
// would keep a stack for a button that is almost never pressed.
static void button_tick(void *arg)
{
    (void)arg;
    bool down = gpio_get_level(CONFIG_KB_BUTTON_GPIO) == 0;
    if (!down) {
        if (s_held >= 1000 && !s_done) {
            ESP_LOGI("boot", "Button released after %d s; hold 10 s to clear the admin password and IP settings",
                     s_held / 1000);
        }
        s_held = 0;
        s_done = false;
        return;
    }
    s_held += TICK_MS;
    if (s_held >= HOLD_MS && !s_done) {
        s_done = true;
        if (kb_settings_erase("admin") == ESP_OK) {
            ESP_LOGW("boot", "Button held 10 s: admin password cleared");
            if (s_cleared) {
                s_cleared();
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
    const esp_timer_create_args_t t = {.callback = button_tick, .name = "kb_button"};
    esp_timer_handle_t timer;
    if (esp_timer_create(&t, &timer) == ESP_OK) {
        esp_timer_start_periodic(timer, TICK_MS * 1000);
    }
}

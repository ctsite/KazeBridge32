// SPDX-License-Identifier: GPL-3.0-or-later
//
// Improv Wi-Fi over the serial console, so the web installer can hand the
// network over right after flashing (docs/setup-flow.md#wi-fi-from-the-installer).
//
// Packet: "IMPROV", version 1, type, length, data, checksum (the low byte
// of the sum of everything before it). Log lines share the port; each
// packet goes out in one write so a log line never splits it.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_net_priv.h"
#include "sdkconfig.h"

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG || CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#define IMPROV_USB 1
#else
#define IMPROV_USB 0
#endif
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#define IMPROV_UART 0
#else
#define IMPROV_UART 1
#endif

// The port a request came in on; the answer goes back there.
typedef enum {
    CH_UART = 0,
    CH_USB = 1,
} channel_t;

static const char *TAG = "wifi";

enum {
    T_STATE = 0x01,
    T_ERROR = 0x02,
    T_RPC = 0x03,
    T_RPC_RESULT = 0x04,
};
enum {
    ST_READY = 0x02,
    ST_PROVISIONING = 0x03,
    ST_PROVISIONED = 0x04,
};
enum {
    E_NONE = 0x00,
    E_INVALID_RPC = 0x01,
    E_UNKNOWN_RPC = 0x02,
    E_UNABLE_TO_CONNECT = 0x03,
    E_UNKNOWN = 0xFF,
};
enum {
    C_WIFI_SETTINGS = 0x01,
    C_CURRENT_STATE = 0x02,
    C_DEVICE_INFO = 0x03,
    C_SCAN = 0x04,
};

static char s_name[40];
static char s_version[32];
static char s_chip[16];
static volatile bool s_provisioning;
static volatile channel_t s_ch;          // where the current request came from
static volatile channel_t s_provision_ch; // where the Wi-Fi settings came from
static bool s_started;
// Recursive: a join that fails at once reports its result from inside the
// request that started it.
static SemaphoreHandle_t s_rpc_lock;

static void out(const uint8_t *data, size_t len)
{
#if IMPROV_USB
    if (s_ch == CH_USB) {
        usb_serial_jtag_write_bytes(data, len, pdMS_TO_TICKS(100));
        return;
    }
#endif
#if IMPROV_UART
    uart_write_bytes(UART_NUM_0, data, len);
#endif
}

static void send_packet(uint8_t type, const uint8_t *data, uint8_t len)
{
    uint8_t buf[6 + 3 + 255 + 2];
    memcpy(buf, "IMPROV", 6);
    buf[6] = 1;
    buf[7] = type;
    buf[8] = len;
    memcpy(buf + 9, data, len);
    uint8_t sum = 0;
    for (int i = 0; i < 9 + len; i++) {
        sum += buf[i];
    }
    buf[9 + len] = sum;
    buf[10 + len] = '\n';
    out(buf, 11 + len);
}

static void send_state(uint8_t state)
{
    send_packet(T_STATE, &state, 1);
}

static void send_error(uint8_t err)
{
    send_packet(T_ERROR, &err, 1);
}

// An RPC result: the command, the length of what follows, then strings
// each preceded by their length.
static void send_result(uint8_t cmd, const char *const *strings, int n)
{
    uint8_t buf[255];
    size_t p = 2;
    for (int i = 0; i < n; i++) {
        size_t l = strlen(strings[i]);
        if (l > 64) {
            l = 64;
        }
        if (p + 1 + l > sizeof(buf)) {
            break;
        }
        buf[p++] = (uint8_t)l;
        memcpy(buf + p, strings[i], l);
        p += l;
    }
    buf[0] = cmd;
    buf[1] = (uint8_t)(p - 2);
    send_packet(T_RPC_RESULT, buf, (uint8_t)p);
}

static void send_url(uint8_t cmd)
{
    char ip[16], url[32];
    if (kb_net_sta_ip(ip, sizeof(ip))) {
        snprintf(url, sizeof(url), "http://%s/", ip);
        const char *s[] = {url};
        send_result(cmd, s, 1);
    } else {
        send_result(cmd, NULL, 0);
    }
}

void net_improv_on_result(bool ok)
{
    if (!s_provisioning) {
        return;
    }
    xSemaphoreTakeRecursive(s_rpc_lock, portMAX_DELAY);
    s_ch = s_provision_ch;
    s_provisioning = false;
    if (ok) {
        send_state(ST_PROVISIONED);
        send_url(C_WIFI_SETTINGS);
    } else {
        send_error(E_UNABLE_TO_CONNECT);
        send_state(ST_READY);
    }
    xSemaphoreGiveRecursive(s_rpc_lock);
}

static void handle_rpc(const uint8_t *d, uint8_t len)
{
    if (len < 2 || d[1] != len - 2) {
        send_error(E_INVALID_RPC);
        return;
    }
    uint8_t cmd = d[0];
    const uint8_t *data = d + 2;
    uint8_t dlen = d[1];
    switch (cmd) {
    case C_WIFI_SETTINGS: {
        if (dlen < 1 || data[0] + 1 > dlen) {
            send_error(E_INVALID_RPC);
            return;
        }
        uint8_t sl = data[0];
        if (sl == 0 || sl > 32 || sl + 2 > dlen || data[sl + 1] + sl + 2 > dlen || data[sl + 1] > 63) {
            send_error(E_INVALID_RPC);
            return;
        }
        char ssid[33] = {0}, pass[64] = {0};
        memcpy(ssid, data + 1, sl);
        uint8_t pl = data[sl + 1];
        memcpy(pass, data + sl + 2, pl);
        ESP_LOGI(TAG, "Network received from the installer");
        send_error(E_NONE);
        send_state(ST_PROVISIONING);
        s_provision_ch = s_ch;
        s_provisioning = true;
        if (kb_net_join(ssid, pass) != ESP_OK) {
            s_provisioning = false;
            send_error(E_UNABLE_TO_CONNECT);
            send_state(ST_READY);
        }
        memset(pass, 0, sizeof(pass));
        break;
    }
    case C_CURRENT_STATE:
        if (kb_net_connected()) {
            send_state(ST_PROVISIONED);
            send_url(C_CURRENT_STATE);
        } else {
            send_state(s_provisioning ? ST_PROVISIONING : ST_READY);
        }
        break;
    case C_DEVICE_INFO: {
        const char *s[] = {s_name, s_version, s_chip, kb_net_display_name()};
        send_result(C_DEVICE_INFO, s, 4);
        break;
    }
    case C_SCAN: {
        // A blocking scan: the installer waits for the list.
        wifi_scan_config_t cfg = {.show_hidden = false};
        uint16_t n = 0;
        if (esp_wifi_scan_start(&cfg, true) == ESP_OK) {
            esp_wifi_scan_get_ap_num(&n);
        }
        if (n > 20) {
            n = 20;
        }
        wifi_ap_record_t *recs = n ? calloc(n, sizeof(*recs)) : NULL;
        if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
            for (int i = 0; i < n; i++) {
                if (!recs[i].ssid[0]) {
                    continue;
                }
                bool dup = false;
                for (int j = 0; j < i && !dup; j++) {
                    dup = strcmp((char *)recs[j].ssid, (char *)recs[i].ssid) == 0;
                }
                if (dup) {
                    continue;
                }
                char rssi[8];
                snprintf(rssi, sizeof(rssi), "%d", recs[i].rssi);
                const char *s[] = {(const char *)recs[i].ssid, rssi,
                                   recs[i].authmode == WIFI_AUTH_OPEN ? "NO" : "YES"};
                send_result(C_SCAN, s, 3);
            }
        } else {
            esp_wifi_clear_ap_list();
        }
        free(recs);
        send_result(C_SCAN, NULL, 0);
        break;
    }
    default:
        send_error(E_UNKNOWN_RPC);
        break;
    }
}

static int in(channel_t ch, uint8_t *buf, size_t len)
{
#if IMPROV_USB
    if (ch == CH_USB) {
        return usb_serial_jtag_read_bytes(buf, len, pdMS_TO_TICKS(200));
    }
#endif
#if IMPROV_UART
    return uart_read_bytes(UART_NUM_0, buf, len, pdMS_TO_TICKS(200));
#else
    return 0;
#endif
}

static void improv_task(void *arg)
{
    channel_t ch = (channel_t)(intptr_t)arg;
    uint8_t pkt[6 + 3 + 256 + 1];
    size_t have = 0;
    uint8_t chunk[64];
    while (true) {
        int n = in(ch, chunk, sizeof(chunk));
        for (int i = 0; i < n; i++) {
            uint8_t b = chunk[i];
            if (have < 6) {
                if (b == (uint8_t)"IMPROV"[have]) {
                    pkt[have++] = b;
                } else {
                    have = b == 'I' ? 1 : 0;
                    if (have) {
                        pkt[0] = b;
                    }
                }
                continue;
            }
            pkt[have++] = b;
            if (have == 7 && b != 1) {
                have = 0; // unknown version
                continue;
            }
            if (have >= 9 && have == (size_t)(10 + pkt[8])) {
                uint8_t sum = 0;
                for (size_t k = 0; k < have - 1; k++) {
                    sum += pkt[k];
                }
                xSemaphoreTakeRecursive(s_rpc_lock, portMAX_DELAY);
                s_ch = ch;
                if (sum == pkt[have - 1] && pkt[7] == T_RPC) {
                    handle_rpc(pkt + 9, pkt[8]);
                } else if (sum != pkt[have - 1]) {
                    send_error(E_INVALID_RPC);
                }
                xSemaphoreGiveRecursive(s_rpc_lock);
                have = 0;
            }
        }
    }
}

void kb_net_improv_start(const char *firmware_name, const char *firmware_version, const char *chip)
{
    if (s_started) {
        return;
    }
    strlcpy(s_name, firmware_name, sizeof(s_name));
    strlcpy(s_version, firmware_version, sizeof(s_version));
    strlcpy(s_chip, chip, sizeof(s_chip));
    s_rpc_lock = xSemaphoreCreateRecursiveMutex();
    s_started = true;
#if IMPROV_UART
    if (uart_is_driver_installed(UART_NUM_0) || uart_driver_install(UART_NUM_0, 512, 1024, 0, NULL, 0) == ESP_OK) {
        // Logs go through the driver too, so a packet and a log line never mix.
        uart_vfs_dev_use_driver(UART_NUM_0);
        xTaskCreate(improv_task, "kb_improv", 3584, (void *)(intptr_t)CH_UART, 3, NULL);
    }
#endif
#if IMPROV_USB
    // The chip's own USB port (ESP32-S3, ESP32-C6 boards without a
    // USB-to-serial chip).
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
        usb_serial_jtag_vfs_use_driver();
#endif
        xTaskCreate(improv_task, "kb_improv_usb", 3584, (void *)(intptr_t)CH_USB, 3, NULL);
    }
#endif
}

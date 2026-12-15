// SPDX-License-Identifier: GPL-3.0-or-later
//
// UDP discovery on lwIP sockets.

#include "daikin_udp.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "poll";

#define PROBE "DAIKIN_UDP/common/basic_info"
#define DEST_PORT 30050
// Some adapters only answer probes from this port; any port otherwise.
#define SOURCE_PORT 30000
#define PROBE_SENDS 3
#define PROBE_INTERVAL_MS 1200
#define REPLY_MAX 1024

static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_lock_init = portMUX_INITIALIZER_UNLOCKED;

static bool take_lock(uint32_t wait_ms)
{
    if (!s_lock) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        if (!m) {
            return false;
        }
        taskENTER_CRITICAL(&s_lock_init);
        if (!s_lock) {
            s_lock = m;
            m = NULL;
        }
        taskEXIT_CRITICAL(&s_lock_init);
        if (m) {
            vSemaphoreDelete(m);
        }
    }
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
}

static int open_socket(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        return -1;
    }
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    struct sockaddr_in local = {
        .sin_family = AF_INET,
        .sin_port = htons(SOURCE_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(s, (struct sockaddr *)&local, sizeof(local)) != 0) {
        local.sin_port = 0;
        if (bind(s, (struct sockaddr *)&local, sizeof(local)) != 0) {
            close(s);
            return -1;
        }
    }
    struct timeval tv = {.tv_sec = 0, .tv_usec = 100000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return s;
}

// The limited broadcast, plus the home network's directed broadcast for
// routers that filter the former.
static int targets(uint32_t out[2])
{
    int n = 0;
    out[n++] = htonl(INADDR_BROADCAST);
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (sta && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr && info.netmask.addr) {
        uint32_t directed = info.ip.addr | ~info.netmask.addr;
        if (directed != out[0]) {
            out[n++] = directed;
        }
    }
    return n;
}

static void send_probes(int s, uint32_t unicast)
{
    uint32_t to[2];
    int n = 1;
    if (unicast) {
        to[0] = unicast;
    } else {
        n = targets(to);
    }
    for (int i = 0; i < n; i++) {
        struct sockaddr_in dest = {
            .sin_family = AF_INET,
            .sin_port = htons(DEST_PORT),
            .sin_addr.s_addr = to[i],
        };
        // A failed send to one target is not fatal.
        sendto(s, PROBE, strlen(PROBE), 0, (struct sockaddr *)&dest, sizeof(dest));
    }
}

esp_err_t dk_udp_scan(const char *unicast, uint32_t duration_ms, uint32_t lock_wait_ms, dk_udp_cb cb, void *ctx)
{
    uint32_t target = 0;
    if (unicast) {
        struct in_addr a;
        if (!inet_aton(unicast, &a)) {
            return ESP_ERR_INVALID_ARG;
        }
        target = a.s_addr;
    }
    if (!take_lock(lock_wait_ms)) {
        return ESP_ERR_INVALID_STATE;
    }
    char *buf = malloc(REPLY_MAX + 1);
    int s = buf ? open_socket() : -1;
    if (s < 0) {
        ESP_LOGW(TAG, "Daikin discovery: no socket (errno %d)", errno);
        free(buf);
        xSemaphoreGive(s_lock);
        return buf ? ESP_FAIL : ESP_ERR_NO_MEM;
    }
    int64_t start = esp_timer_get_time();
    int64_t end = start + (int64_t)duration_ms * 1000;
    int sent = 0;
    while (esp_timer_get_time() < end) {
        int64_t now = esp_timer_get_time();
        if (sent < PROBE_SENDS && now >= start + (int64_t)sent * PROBE_INTERVAL_MS * 1000) {
            send_probes(s, target);
            sent++;
        }
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int n = recvfrom(s, buf, REPLY_MAX, 0, (struct sockaddr *)&from, &from_len);
        if (n <= 0) {
            continue;
        }
        if (target && from.sin_addr.s_addr != target) {
            continue;
        }
        buf[n] = '\0';
        char ip[16];
        inet_ntoa_r(from.sin_addr, ip, sizeof(ip));
        if (cb(ip, buf, (size_t)n, ctx)) {
            break;
        }
    }
    close(s);
    free(buf);
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

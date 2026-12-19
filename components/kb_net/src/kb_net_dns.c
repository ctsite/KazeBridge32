// SPDX-License-Identifier: GPL-3.0-or-later
//
// Captive DNS on the setup hotspot: every A query is answered with the
// hotspot's own address, so phones open the setup page as a captive
// portal. AAAA and other types get an empty answer.

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_net_priv.h"
#include "lwip/sockets.h"

static const char *TAG = "wifi";

static volatile bool s_run;
static TaskHandle_t s_task;
// Orders a start against a task that is stopping: the task either takes
// the start back up, or has closed its socket and gone before the start
// opens a new one, so port 53 is free to bind.
static SemaphoreHandle_t s_mutex;
static StaticSemaphore_t s_mutex_buf;

static bool serve(int sock, uint8_t *buf, size_t size)
{
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    int n = recvfrom(sock, buf, size, 0, (struct sockaddr *)&from, &flen);
    if (n < 12) {
        return false;
    }
    // Only standard queries with one question.
    if ((buf[2] & 0x80) || ((buf[2] >> 3) & 0x0F) != 0 || buf[4] != 0 || buf[5] != 1) {
        return false;
    }
    int p = 12;
    while (p < n && buf[p] != 0) {
        p += buf[p] + 1;
    }
    if (p + 5 > n) {
        return false;
    }
    uint16_t qtype = (uint16_t)(buf[p + 1] << 8 | buf[p + 2]);
    int qend = p + 5;
    buf[2] = 0x84 | (buf[2] & 0x01); // response, authoritative, keep RD
    buf[3] = 0x80;                   // RA, no error
    buf[6] = 0;
    buf[7] = 0; // answers
    buf[8] = buf[9] = buf[10] = buf[11] = 0;
    int len = qend;
    esp_netif_ip_info_t ip;
    if (qtype == 1 && esp_netif_get_ip_info(g_net.ap, &ip) == ESP_OK && len + 16 <= (int)size) {
        buf[7] = 1;
        uint8_t ans[16] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4};
        memcpy(&ans[12], &ip.ip.addr, 4);
        memcpy(buf + len, ans, sizeof(ans));
        len += sizeof(ans);
    }
    sendto(sock, buf, len, 0, (struct sockaddr *)&from, flen);
    return true;
}

static void dns_task(void *arg)
{
    int sock = (int)(intptr_t)arg;
    uint8_t buf[512];
    while (true) {
        while (s_run) {
            serve(sock, buf, sizeof(buf));
        }
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        if (s_run) {
            // Started again while stopping: carry on.
            xSemaphoreGive(s_mutex);
            continue;
        }
        close(sock);
        s_task = NULL;
        xSemaphoreGive(s_mutex);
        break;
    }
    vTaskDelete(NULL);
}

void net_dns_start(void)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_task) {
        s_run = true; // still stopping: it carries on
        xSemaphoreGive(s_mutex);
        return;
    }
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        xSemaphoreGive(s_mutex);
        ESP_LOGW(TAG, "Captive DNS: no socket");
        return;
    }
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY)};
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(g_net.ap, &ip) == ESP_OK) {
        addr.sin_addr.s_addr = ip.ip.addr;
    }
    struct timeval tv = {.tv_sec = 1};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGW(TAG, "Captive DNS: bind failed");
        close(sock);
        xSemaphoreGive(s_mutex);
        return;
    }
    s_run = true;
    if (xTaskCreate(dns_task, "kb_dns", 3072, (void *)(intptr_t)sock, 3, &s_task) != pdPASS) {
        s_task = NULL;
        s_run = false;
        close(sock);
    }
    xSemaphoreGive(s_mutex);
}

void net_dns_stop(void)
{
    s_run = false; // the task closes its socket within a second
}

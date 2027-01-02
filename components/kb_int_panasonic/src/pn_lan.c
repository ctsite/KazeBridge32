// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Panasonic Wi-Fi module (CZ-T006/T007) on the local network: SSDP
// discovery, and a small HTTP client on plain sockets. The module's server
// ends lines with a bare LF, which a strict HTTP parser may refuse, so the
// client uses its own tolerant parser (pn_http_parse).

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "pn_net.h"

#define LOCAL_PORT 57223
#define CONNECT_TIMEOUT_MS 2000
#define ANSWER_MS 3000
#define READ_ANSWER_MS 5000 // to a status request, as in the reference
#define BUF_SIZE 2048
#define XML_BUF_SIZE 3072
#define SSDP_ADDR "239.255.255.250"
#define SSDP_PORT 1900
#define SCAN_COOLDOWN_US (60LL * 1000 * 1000)
#define MAX_HOSTS 8
#define TABLE_SIZE 8

static const char *TAG = "http";
static const char *TAG_POLL = "poll";

typedef struct {
    char mac[13];
    char ip[16];
    char model[16];
    char fw[16];
} found_t;

static found_t s_table[TABLE_SIZE];
static int s_n_table;
static int64_t s_last_scan_us = -SCAN_COOLDOWN_US;
static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;

void pn_lan_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    }
}

// ---- HTTP over a raw socket ----------------------------------------------------

static int connect_to(const char *ip, uint32_t timeout_ms, uint32_t answer_ms)
{
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LOCAL_PORT);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        return -1;
    }
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) {
        return -1;
    }
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags | O_NONBLOCK);
    int r = connect(s, (struct sockaddr *)&addr, sizeof(addr));
    if (r != 0 && errno != EINPROGRESS) {
        close(s);
        return -1;
    }
    if (r != 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
        int soerr = 0;
        socklen_t len = sizeof(soerr);
        if (select(s + 1, NULL, &wfds, NULL, &tv) <= 0 || getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &len) != 0 ||
            soerr != 0) {
            close(s);
            return -1;
        }
    }
    fcntl(s, F_SETFL, flags & ~O_NONBLOCK);
    struct timeval tv = {.tv_sec = answer_ms / 1000, .tv_usec = (answer_ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return s;
}

// Send `req_len` bytes of `buf` and read the response into the same buffer.
// Returns false on a transport failure, with `connected` telling which.
static bool http_exchange(const char *ip, char *buf, size_t req_len, size_t cap, uint32_t connect_ms,
                          uint32_t answer_ms, pn_http_resp_t *resp, bool *connected)
{
    int s = connect_to(ip, connect_ms, answer_ms);
    *connected = s >= 0;
    if (s < 0) {
        ESP_LOGD(TAG, "%s:%d: no connection", ip, LOCAL_PORT);
        return false;
    }
    size_t sent = 0;
    while (sent < req_len) {
        int n = send(s, buf + sent, req_len - sent, 0);
        if (n <= 0) {
            close(s);
            return false;
        }
        sent += (size_t)n;
    }
    size_t len = 0;
    int parsed = 0;
    for (;;) {
        if (len + 1 >= cap) {
            parsed = pn_http_parse(buf, len, true, resp); // full: take what we have
            break;
        }
        int n = recv(s, buf + len, cap - 1 - len, 0);
        if (n < 0) {
            parsed = len ? pn_http_parse(buf, len, true, resp) : -1;
            break;
        }
        if (n == 0) {
            parsed = pn_http_parse(buf, len, true, resp);
            break;
        }
        len += (size_t)n;
        parsed = pn_http_parse(buf, len, false, resp);
        if (parsed != 0) {
            break;
        }
    }
    close(s);
    if (parsed != 1) {
        ESP_LOGD(TAG, "%s:%d: no usable HTTP response", ip, LOCAL_PORT);
    }
    return parsed == 1;
}

// ---- TaiSEIA --------------------------------------------------------------------

static pn_local_t saanet(const char *ip, uint32_t answer_ms, const uint8_t pdu[PN_PDU_LEN], uint8_t *raw, size_t cap,
                         size_t *raw_len, char *why, size_t why_len)
{
    char *buf = malloc(BUF_SIZE);
    if (!buf) {
        snprintf(why, why_len, "out of memory");
        return PN_LOCAL_TRANSPORT;
    }
    char body[512];
    size_t blen = pn_soap_body(pdu, PN_PDU_LEN, body, sizeof(body));
    int n = snprintf(buf, BUF_SIZE,
                     "POST /SmartHome/Control HTTP/1.1\r\n"
                     "Host: %s:%d\r\n"
                     "Content-Type: text/xml; charset=\"utf-8\"\r\n"
                     "SOAPACTION: \"urn:schemas-upnp-org:service:SwitchPower:1#SetSaanet\"\r\n"
                     "Content-Length: %u\r\n"
                     "Connection: close\r\n\r\n%s",
                     ip, LOCAL_PORT, (unsigned)blen, body);
    pn_http_resp_t resp;
    bool connected;
    pn_local_t res;
    if (!blen || n <= 0 || n >= BUF_SIZE) {
        snprintf(why, why_len, "request too long");
        res = PN_LOCAL_REFUSED;
    } else if (!http_exchange(ip, buf, (size_t)n, BUF_SIZE, CONNECT_TIMEOUT_MS, answer_ms, &resp, &connected)) {
        snprintf(why, why_len, connected ? "no answer from %s" : "no connection to %s", ip);
        res = PN_LOCAL_TRANSPORT;
    } else {
        pn_ret_t r = pn_ret_parse(resp.body, resp.body_len, raw, cap, raw_len);
        switch (r) {
        case PN_RET_OK:
            res = PN_LOCAL_OK;
            break;
        case PN_RET_REJECTED:
            snprintf(why, why_len, "command refused");
            res = PN_LOCAL_REFUSED;
            break;
        case PN_RET_UNSUPPORTED:
            snprintf(why, why_len, "service not supported");
            res = PN_LOCAL_REFUSED;
            break;
        case PN_RET_INVALID:
            snprintf(why, why_len, "invalid TaiSEIA reply");
            res = PN_LOCAL_REFUSED;
            break;
        default:
            snprintf(why, why_len, "HTTP %d without a TaiSEIA reply", resp.status);
            res = PN_LOCAL_STRANGE;
            break;
        }
    }
    free(buf);
    return res;
}

pn_local_t pn_lan_read(const char *ip, pn_status_t *st, char *why, size_t why_len)
{
    uint8_t pdu[PN_PDU_LEN], raw[400];
    size_t rl;
    pn_pdu_make(0x00, PN_SVC_ALL_STATES, 0xFFFF, false, pdu);
    pn_local_t r = saanet(ip, READ_ANSWER_MS, pdu, raw, sizeof(raw), &rl, why, why_len);
    if (r == PN_LOCAL_OK) {
        pn_all_states_parse(raw, rl, st);
    }
    return r;
}

pn_local_t pn_lan_write(const char *ip, uint8_t type, uint8_t code, uint16_t value, char *why, size_t why_len)
{
    uint8_t pdu[PN_PDU_LEN], raw[32];
    size_t rl;
    pn_pdu_make(type, code, value, true, pdu);
    return saanet(ip, ANSWER_MS, pdu, raw, sizeof(raw), &rl, why, why_len);
}

bool pn_lan_device_xml(const char *ip, uint32_t timeout_ms, pn_module_info_t *out)
{
    char *buf = malloc(XML_BUF_SIZE);
    if (!buf) {
        return false;
    }
    int n = snprintf(buf, XML_BUF_SIZE,
                     "GET /device.xml HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n", ip, LOCAL_PORT);
    pn_http_resp_t resp;
    bool connected;
    bool ok = http_exchange(ip, buf, (size_t)n, XML_BUF_SIZE, timeout_ms, ANSWER_MS, &resp, &connected) &&
              resp.status == 200 && pn_device_xml_parse(resp.body, resp.body_len, out);
    free(buf);
    return ok;
}

// ---- SSDP and the module table --------------------------------------------------------

static void table_drop(int i)
{
    s_n_table--;
    memmove(&s_table[i], &s_table[i + 1], sizeof(s_table[0]) * (size_t)(s_n_table - i));
}

static void table_put(const char *ip, const pn_module_info_t *info)
{
    // One address a module and one module an address: DHCP may have given
    // either to another.
    for (int i = s_n_table - 1; i >= 0; i--) {
        if (strcmp(s_table[i].mac, info->mac) == 0 || strcmp(s_table[i].ip, ip) == 0) {
            table_drop(i);
        }
    }
    if (s_n_table == TABLE_SIZE) {
        table_drop(0);
    }
    found_t *f = &s_table[s_n_table++];
    strlcpy(f->mac, info->mac, sizeof(f->mac));
    strlcpy(f->ip, ip, sizeof(f->ip));
    strlcpy(f->model, info->model, sizeof(f->model));
    strlcpy(f->fw, info->firmware, sizeof(f->fw));
}

static void set_multicast_if(int s)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr) {
        struct in_addr a = {.s_addr = ip.ip.addr};
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &a, sizeof(a));
    }
}

// Addresses of the hosts whose SSDP answers look like a module.
static int ssdp_search(uint32_t wait_ms, char hosts[MAX_HOSTS][16])
{
    static const char *const TARGETS[] = {
        "urn:schemas-upnp-org:service:SwitchPower:1",
        "urn:schemas-upnp-org:device:airconditonDevice:1",
    };
    int n = 0;
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        ESP_LOGW(TAG_POLL, "Panasonic: no socket for SSDP");
        return 0;
    }
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = 0, .sin_addr.s_addr = htonl(INADDR_ANY)};
    char *buf = malloc(768);
    if (!buf || bind(s, (struct sockaddr *)&local, sizeof(local)) != 0) {
        free(buf);
        close(s);
        return 0;
    }
    set_multicast_if(s);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(SSDP_PORT)};
    inet_pton(AF_INET, SSDP_ADDR, &to.sin_addr);
    // Each search target twice: UDP answers get lost.
    for (int round = 0; round < 2; round++) {
        for (size_t t = 0; t < sizeof(TARGETS) / sizeof(TARGETS[0]); t++) {
            int len = snprintf(buf, 768,
                               "M-SEARCH * HTTP/1.1\r\nHOST: %s:%d\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n",
                               SSDP_ADDR, SSDP_PORT, TARGETS[t]);
            sendto(s, buf, (size_t)len, 0, (struct sockaddr *)&to, sizeof(to));
        }
    }
    int64_t end = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    for (;;) {
        int64_t left = end - esp_timer_get_time();
        if (left <= 0) {
            break;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        struct timeval tv = {.tv_sec = (time_t)(left / 1000000), .tv_usec = (suseconds_t)(left % 1000000)};
        if (select(s + 1, &rfds, NULL, NULL, &tv) <= 0) {
            break;
        }
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int r = recvfrom(s, buf, 767, 0, (struct sockaddr *)&from, &fl);
        if (r <= 0 || !pn_ssdp_is_module(buf, (size_t)r)) {
            continue;
        }
        char ip[16];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        bool known = false;
        for (int i = 0; i < n && !known; i++) {
            known = strcmp(hosts[i], ip) == 0;
        }
        if (!known && n < MAX_HOSTS) {
            strlcpy(hosts[n++], ip, 16);
        }
    }
    free(buf);
    close(s);
    return n;
}

void pn_lan_scan(uint32_t budget_ms, bool force)
{
    int64_t start = esp_timer_get_time();
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(budget_ms)) != pdTRUE) {
        return; // another unit is scanning; its results will do
    }
    if (!force && start - s_last_scan_us < SCAN_COOLDOWN_US) {
        xSemaphoreGive(s_lock);
        return;
    }
    s_last_scan_us = start;
    char hosts[MAX_HOSTS][16];
    uint32_t wait = budget_ms > 4000 ? 2500 : budget_ms * 5 / 8;
    int n = ssdp_search(wait, hosts);
    int found = 0;
    for (int i = 0; i < n; i++) {
        int64_t left_ms = (int64_t)budget_ms - (esp_timer_get_time() - start) / 1000;
        if (left_ms < 300) {
            break;
        }
        pn_module_info_t info;
        if (pn_lan_device_xml(hosts[i], left_ms > 1500 ? 1500 : (uint32_t)left_ms, &info)) {
            table_put(hosts[i], &info);
            found++;
        }
    }
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG_POLL, "Panasonic: %d module(s) answered on the local network", found);
}

bool pn_lan_lookup(const char *mac12, char *ip, size_t ip_len, pn_module_info_t *info)
{
    bool ok = false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        return false;
    }
    for (int i = 0; i < s_n_table; i++) {
        if (strcmp(s_table[i].mac, mac12) == 0) {
            strlcpy(ip, s_table[i].ip, ip_len);
            if (info) {
                memset(info, 0, sizeof(*info));
                strlcpy(info->mac, s_table[i].mac, sizeof(info->mac));
                strlcpy(info->model, s_table[i].model, sizeof(info->model));
                strlcpy(info->firmware, s_table[i].fw, sizeof(info->firmware));
            }
            ok = true;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    return ok;
}

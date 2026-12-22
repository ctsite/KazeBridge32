// SPDX-License-Identifier: GPL-3.0-or-later
//
// See kumo_local.h.

#include "kumo_local.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/etharp.h"
#include "lwip/sockets.h"

#define CONNECT_MS 3000
#define ANSWER_MS 8000
#define REPEAT_MS 1000
#define LEAST_MS 500              // no attempt with less time than this
#define FIRST_BUFFER 1024
#define MAX_REPLY 8192            // a profile is about 1 KB

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// The MAC address behind a connection, from what the network stack has just
// learned to make it. Its table belongs to the network task, so it is read
// there.
typedef struct {
    struct netif *netif;
    ip4_addr_t ip;
    uint8_t mac[6];
} arp_t;

static esp_err_t arp_read(void *ctx)
{
    arp_t *a = ctx;
    struct eth_addr *eth;
    const ip4_addr_t *ip;
    if (etharp_find_addr(a->netif, &a->ip, &eth, &ip) < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(a->mac, eth->addr, sizeof(a->mac));
    return ESP_OK;
}

static void peer_mac(esp_http_client_handle_t c, char mac[KM_MAC_LEN])
{
    mac[0] = '\0';
    struct sockaddr_storage peer;
    socklen_t len = sizeof(peer);
    int sock = esp_http_client_get_socket(c);
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    arp_t a = {.netif = sta ? esp_netif_get_netif_impl(sta) : NULL};
    if (sock < 0 || !a.netif || getpeername(sock, (struct sockaddr *)&peer, &len) != 0 ||
        peer.ss_family != AF_INET) {
        return;
    }
    a.ip.addr = ((struct sockaddr_in *)&peer)->sin_addr.s_addr;
    if (esp_netif_tcpip_exec(arp_read, &a) == ESP_OK) {
        snprintf(mac, KM_MAC_LEN, "%02x%02x%02x%02x%02x%02x", a.mac[0], a.mac[1], a.mac[2], a.mac[3], a.mac[4],
                 a.mac[5]);
    }
}

typedef enum { SEND_OK = 0, SEND_NO_CONNECTION, SEND_NO_ANSWER, SEND_ODD } send_t;

// The time left until `end`, at most `most`.
static int left_ms(int64_t end, int most)
{
    int64_t left = end - now_ms();
    return left < 1 ? 1 : left < most ? (int)left : most;
}

// One request, over by end_ms. On SEND_OK, *text is the answer (malloc'd,
// NUL-terminated).
static send_t put(const char *address, const char *token, const char *body, int64_t end_ms, char **text, size_t *len,
                  char *mac, char *why, size_t why_len)
{
    *text = NULL;
    *len = 0;
    char url[32 + KB_IP_LEN + KM_TOKEN_LEN];
    snprintf(url, sizeof(url), "http://%s/api?m=%s", address, token);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_PUT,
        .timeout_ms = left_ms(end_ms, CONNECT_MS),
        .disable_auto_redirect = true,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        snprintf(why, why_len, "Out of memory");
        return SEND_ODD;
    }
    esp_http_client_set_header(c, "Accept", "application/json, text/plain, */*");
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_header(c, "Connection", "close");
    int blen = (int)strlen(body);
    send_t r = SEND_OK;
    if (esp_http_client_open(c, blen) != ESP_OK) {
        r = SEND_NO_CONNECTION;
    }
    if (r == SEND_OK) {
        // From here on the adapter thinks.
        end_ms = now_ms() + left_ms(end_ms, ANSWER_MS);
        esp_http_client_set_timeout_ms(c, left_ms(end_ms, ANSWER_MS));
        if (mac) {
            peer_mac(c, mac);
        }
        // An adapter that is busy closes the connection without an answer.
        if (esp_http_client_write(c, body, blen) != blen) {
            r = SEND_NO_CONNECTION;
        } else {
            int64_t h = esp_http_client_fetch_headers(c);
            r = h == -ESP_ERR_HTTP_EAGAIN ? SEND_NO_ANSWER : h < 0 ? SEND_NO_CONNECTION : SEND_OK;
        }
    }
    if (r == SEND_OK && esp_http_client_get_status_code(c) != 200) {
        snprintf(why, why_len, "HTTP %d", esp_http_client_get_status_code(c));
        r = SEND_ODD;
    }
    char *buf = NULL;
    size_t cap = 0, n = 0;
    while (r == SEND_OK) {
        if (n + 1 >= cap) {
            char *b = cap < MAX_REPLY ? realloc(buf, cap ? cap * 2 : FIRST_BUFFER) : NULL;
            if (!b) {
                snprintf(why, why_len, cap < MAX_REPLY ? "Out of memory" : "Answer too long");
                r = SEND_ODD;
                break;
            }
            buf = b;
            cap = cap ? cap * 2 : FIRST_BUFFER;
        }
        esp_http_client_set_timeout_ms(c, left_ms(end_ms, ANSWER_MS));
        int got = esp_http_client_read(c, buf + n, (int)(cap - 1 - n));
        if (got > 0) {
            n += (size_t)got;
        }
        if (got == 0 || (got < 0 && esp_http_client_is_complete_data_received(c))) {
            break;
        }
        if (got < 0 || now_ms() >= end_ms) {
            r = SEND_NO_ANSWER;
        }
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    if (r != SEND_OK) {
        free(buf);
        if (r == SEND_NO_CONNECTION || r == SEND_NO_ANSWER) {
            snprintf(why, why_len, r == SEND_NO_ANSWER ? "No answer" : "No connection");
        }
        return r;
    }
    buf[n] = '\0';
    *text = buf;
    *len = n;
    return SEND_OK;
}

km_local_t kl_request(const char *address, const km_key_t *key, const char *body, uint32_t budget_ms, bool once,
                      const char *a, const char *b, cJSON **root, const cJSON **node, char *why, size_t why_len)
{
    *root = NULL;
    *node = NULL;
    char token[KM_TOKEN_LEN];
    if (!km_token(key, body, strlen(body), token)) {
        snprintf(why, why_len, "No token");
        return KM_LOCAL_ODD;
    }
    km_local_t res = KM_LOCAL_SILENT;
    int64_t end = now_ms() + budget_ms;
    for (int attempt = 0; attempt < (once ? 1 : 2); attempt++) {
        if (attempt) {
            if (now_ms() + REPEAT_MS + LEAST_MS > end) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(REPEAT_MS));
        }
        char *text;
        size_t len;
        send_t s = put(address, token, body, end, &text, &len, NULL, why, why_len);
        if (s == SEND_NO_CONNECTION) {
            res = KM_LOCAL_SILENT;
            continue;
        }
        if (s != SEND_OK) {
            res = s == SEND_ODD ? KM_LOCAL_ODD : KM_LOCAL_SILENT;
            break;
        }
        *node = km_local_reply(text, len, a, b, root, &res, why, why_len);
        free(text);
        if (res != KM_LOCAL_REFUSED) {
            break;
        }
    }
    if (!*node) {
        cJSON_Delete(*root);
        *root = NULL;
    }
    return res;
}

bool kl_identify(const char *address, uint32_t timeout_ms, char mac[KM_MAC_LEN], char *why, size_t why_len)
{
    char *text;
    size_t len;
    mac[0] = '\0';
    if (put(address, "0", KM_LOCAL_STATUS, now_ms() + timeout_ms, &text, &len, mac, why, why_len) != SEND_OK) {
        return false;
    }
    cJSON *root;
    km_local_t res;
    km_local_reply(text, len, "indoorUnit", "status", &root, &res, why, why_len);
    free(text);
    cJSON_Delete(root);
    return res == KM_LOCAL_REFUSED || res == KM_LOCAL_MEMORY || res == KM_LOCAL_OK;
}

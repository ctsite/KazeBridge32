// SPDX-License-Identifier: GPL-3.0-or-later
//
// See xm_lan.h and docs/mihome-protocols.md#on-the-local-network.

#include "xm_lan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arpa/inet.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "sys/socket.h"
#include "unistd.h"

#define HELLO_TRIES 3
#define HELLO_MS 700
#define REQUEST_TRIES 2
#define REQUEST_MS 2500

static uint64_t did_of(const xm_lan_head_t *h)
{
    return (uint64_t)h->did_high << 32 | h->did;
}

// One packet from `s` within `ms`, or 0.
static size_t receive(int s, uint8_t *buf, size_t cap, int64_t until_us, struct sockaddr_in *from)
{
    int64_t left = until_us - esp_timer_get_time();
    if (left <= 0) {
        return 0;
    }
    struct timeval tv = {.tv_sec = left / 1000000, .tv_usec = left % 1000000 + 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    socklen_t n = sizeof(*from);
    ssize_t got = recvfrom(s, buf, cap, 0, (struct sockaddr *)from, &n);
    return got > 0 ? (size_t)got : 0;
}

static esp_err_t hello(xm_lan_t *l, uint64_t did)
{
    uint8_t pkt[XM_LAN_HEAD];
    for (int i = 0; i < HELLO_TRIES; i++) {
        xm_lan_hello(pkt);
        if (sendto(l->sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&l->to, sizeof(l->to)) < 0) {
            return ESP_ERR_TIMEOUT;      // no route: the bridge is off its network
        }
        int64_t until = esp_timer_get_time() + HELLO_MS * 1000;
        struct sockaddr_in from;
        size_t n;
        while ((n = receive(l->sock, pkt, sizeof(pkt), until, &from)) > 0) {
            xm_lan_head_t h;
            if (from.sin_addr.s_addr != l->to.sin_addr.s_addr || !xm_lan_head(pkt, n, &h)) {
                continue;
            }
            if (did_of(&h) != did) {
                return ESP_ERR_NOT_FOUND;
            }
            l->head = h;
            l->at_us = esp_timer_get_time();
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t xm_lan_connect(xm_lan_t *l, const char *ip, uint64_t did, const uint8_t token[XM_TOKEN_LEN])
{
    memset(l, 0, sizeof(*l));
    l->sock = -1;
    l->to.sin_family = AF_INET;
    l->to.sin_port = htons(XM_LAN_PORT);
    if (inet_pton(AF_INET, ip, &l->to.sin_addr) != 1) {
        return ESP_ERR_TIMEOUT;
    }
    l->sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (l->sock < 0) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(l->token, token, XM_TOKEN_LEN);
    // Devices leave out a request with a number they have just seen.
    l->id = esp_random() % 1000000 + 1;
    esp_err_t e = hello(l, did);
    if (e != ESP_OK) {
        xm_lan_close(l);
    }
    return e;
}

void xm_lan_close(xm_lan_t *l)
{
    if (l->sock >= 0) {
        close(l->sock);
        l->sock = -1;
    }
    memset(l->token, 0, sizeof(l->token));
}

// The answer with `id`: ESP_ERR_NOT_FINISHED when it is another's.
static esp_err_t read_answer(xm_lan_t *l, const uint8_t *pkt, size_t n, uint32_t id, cJSON **result, char *err,
                             size_t err_len)
{
    xm_lan_head_t h;
    if (!xm_lan_head(pkt, n, &h) || n == XM_LAN_HEAD) {
        return ESP_ERR_NOT_FINISHED;     // a late answer to a hello
    }
    char *json = xm_lan_open(l->token, pkt, n);
    if (!json) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *o = cJSON_Parse(json);
    free(json);
    const cJSON *i = cJSON_GetObjectItemCaseSensitive(o, "id");
    if (!o || !cJSON_IsNumber(i) || i->valuedouble != id) {
        cJSON_Delete(o);
        return ESP_ERR_NOT_FINISHED;
    }
    esp_err_t e = ESP_OK;
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, "error");
    *result = x ? NULL : cJSON_DetachItemFromObjectCaseSensitive(o, "result");
    if (!*result) {
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(x, "code");
        const char *m = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(x, "message"));
        int code = cJSON_IsNumber(c) ? c->valueint : 0;
        snprintf(err, err_len, "error %d, %.32s", code, m ? m : "no reason");
        e = code == -32601 ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL;
    }
    cJSON_Delete(o);
    return e;
}

esp_err_t xm_lan_request(xm_lan_t *l, const char *method, cJSON *params, cJSON **result, char *err, size_t err_len)
{
    *result = NULL;
    cJSON *o = cJSON_CreateObject();
    cJSON *id = cJSON_AddNumberToObject(o, "id", 0);
    cJSON_AddStringToObject(o, "method", method);
    uint8_t *buf = malloc(XM_LAN_MAX);
    if (!o || !id || !params || !buf) {
        cJSON_Delete(o);
        cJSON_Delete(params);
        free(buf);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(o, "params", params);
    esp_err_t e = ESP_ERR_TIMEOUT;
    bool strange = false;                // something came that our token doesn't open
    for (int i = 0; i < REQUEST_TRIES && e == ESP_ERR_TIMEOUT && !strange; i++) {
        uint32_t n_id = ++l->id;
        cJSON_SetNumberValue(id, n_id);
        char *json = cJSON_PrintUnformatted(o);
        xm_lan_head_t h = l->head;
        h.stamp += (uint32_t)((esp_timer_get_time() - l->at_us) / 1000000) + 1;
        size_t n = json ? xm_lan_seal(l->token, &h, json, buf, XM_LAN_MAX) : 0;
        free(json);
        if (!n) {
            snprintf(err, err_len, "out of memory");
            e = ESP_ERR_NO_MEM;
            break;
        }
        if (sendto(l->sock, buf, n, 0, (struct sockaddr *)&l->to, sizeof(l->to)) < 0) {
            break;
        }
        int64_t until = esp_timer_get_time() + REQUEST_MS * 1000;
        struct sockaddr_in from;
        while ((n = receive(l->sock, buf, XM_LAN_MAX, until, &from)) > 0) {
            if (from.sin_addr.s_addr != l->to.sin_addr.s_addr || from.sin_port != l->to.sin_port) {
                continue;
            }
            esp_err_t got = read_answer(l, buf, n, n_id, result, err, err_len);
            strange = strange || got == ESP_ERR_INVALID_RESPONSE;
            if (got != ESP_ERR_NOT_FINISHED && got != ESP_ERR_INVALID_RESPONSE) {
                e = got;
                break;
            }
        }
    }
    cJSON_Delete(o);
    free(buf);
    if (e == ESP_ERR_TIMEOUT) {
        snprintf(err, err_len, strange ? "answers under another token" : "no answer");
        e = strange ? ESP_ERR_INVALID_RESPONSE : e;
    }
    return e;
}

esp_err_t xm_lan_find(uint64_t did, uint32_t timeout_ms, char *ip, size_t ip_len)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        return ESP_ERR_NO_MEM;
    }
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(XM_LAN_PORT), .sin_addr.s_addr = htonl(INADDR_BROADCAST)};
    esp_err_t e = ESP_ERR_NOT_FOUND;
    int64_t end = esp_timer_get_time() + timeout_ms * 1000LL;
    for (int i = 0; i < 2 && e != ESP_OK; i++) {
        uint8_t pkt[XM_LAN_HEAD];
        xm_lan_hello(pkt);
        sendto(s, pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to));
        int64_t until = i ? end : esp_timer_get_time() + timeout_ms * 500LL;
        struct sockaddr_in from;
        size_t n;
        while ((n = receive(s, pkt, sizeof(pkt), until, &from)) > 0) {
            xm_lan_head_t h;
            if (xm_lan_head(pkt, n, &h) && did_of(&h) == did) {
                inet_ntop(AF_INET, &from.sin_addr, ip, ip_len);
                e = ESP_OK;
                break;
            }
        }
    }
    close(s);
    return e;
}

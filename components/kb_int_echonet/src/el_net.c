// SPDX-License-Identifier: GPL-3.0-or-later

#include "el_net.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/etharp.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#define RX_STACK 4096 // 2104 used on an ESP32-S3
#define RX_PRIO 5
#define RX_WAIT_MS 500
#define TURN_MS 30000            // the most a request waits for others to its node
#define SEND_MAX 96
#define MULTICAST_TTL 4

static const char *TAG = "poll";

// Someone waiting for an answer: one from `addr` and `obj` into `reply`,
// or any number from node profiles into `seen`.
typedef struct wait {
    struct wait *next;
    uint16_t tid;
    in_addr_t addr;              // 0 = from anyone
    uint32_t obj;
    SemaphoreHandle_t done;
    el_reply_t *reply;
    bool got;
    el_seen_t *seen;
    int n_seen;
    int cap;
} wait_t;

static SemaphoreHandle_t s_life;  // s_users, and the socket's coming and going
static SemaphoreHandle_t s_lock;  // s_waits, and what the heard callback reads
static SemaphoreHandle_t s_ended;
static el_heard_cb s_heard;
static wait_t *s_waits;
static int s_users;
static int s_sock = -1;
static bool s_joined;            // the receiving task's
static atomic_bool s_stop;
static uint16_t s_tid;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void el_net_init(el_heard_cb heard)
{
    static StaticSemaphore_t life, lock, ended;
    if (!s_life) {
        s_life = xSemaphoreCreateMutexStatic(&life);
        s_lock = xSemaphoreCreateMutexStatic(&lock);
        s_ended = xSemaphoreCreateBinaryStatic(&ended);
        s_tid = (uint16_t)esp_random();
    }
    s_heard = heard;
}

static in_addr_t sta_addr(void)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    return sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK ? ip.ip.addr : 0;
}

static esp_err_t send_to(in_addr_t addr, const uint8_t *frame, size_t len)
{
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(EL_PORT), .sin_addr.s_addr = addr};
    return sendto(s_sock, frame, len, 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)len ? ESP_OK : ESP_FAIL;
}

// ---- Receiving ------------------------------------------------------------------

// A node's answer to a search. Its two properties may come in two answers,
// and an answer twice.
static void take_seen(wait_t *w, const char *ip, const el_frame_t *f)
{
    el_seen_t *s = NULL;
    for (int i = 0; i < w->n_seen && !s; i++) {
        if (!strcmp(w->seen[i].ip, ip)) {
            s = &w->seen[i];
        }
    }
    if (!s) {
        if (w->n_seen == w->cap) {
            return;
        }
        s = &w->seen[w->n_seen++];
        memset(s, 0, sizeof(*s));
        strlcpy(s->ip, ip, sizeof(s->ip));
    }
    el_prop_t p;
    if (el_find(f, EL_EPC_ID, &p) && p.len == EL_NODE_ID_LEN) {
        memcpy(s->id, p.data, p.len);
        s->id_len = p.len;
    }
    if (el_find(f, EL_EPC_INSTANCES, &p) && p.len) {
        s->n_objs = (uint8_t)el_air_objects(&p, s->objs, EL_NODE_OBJS);
        s->have_objs = true;
        w->got = true;
        if (w->addr) {
            xSemaphoreGive(w->done);
        }
    }
}

static void take(in_addr_t addr, const uint8_t *buf, size_t len)
{
    el_frame_t f;
    if (!el_parse(buf, len, &f)) {
        return;
    }
    char ip[EL_IP_LEN];
    inet_ntop(AF_INET, &addr, ip, sizeof(ip));
    if (f.esv == EL_INFC && (f.to == EL_OBJ_CONTROLLER || f.to == EL_OBJ_NODE)) {
        // It repeats itself until this is confirmed.
        uint8_t out[SEND_MAX];
        el_build_t b;
        el_begin(&b, out, sizeof(out), f.tid, f.to, f.from, EL_INFC_RES);
        size_t pos = 0;
        el_prop_t p;
        while (el_next(&f, &pos, &p)) {
            el_add(&b, p.epc, NULL, 0);
        }
        if (b.len) {
            send_to(addr, out, b.len);
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (f.esv == EL_INF || f.esv == EL_INFC) {
        s_heard(ip, &f);
    } else if ((f.esv & 0xF0) == 0x70 || (f.esv & 0xF0) == 0x50) {
        for (wait_t *w = s_waits; w; w = w->next) {
            if (w->tid != f.tid || w->obj != f.from || (w->addr && w->addr != addr)) {
                continue;
            }
            if (w->seen) {
                take_seen(w, ip, &f);
            } else if (!w->got && len <= sizeof(w->reply->buf)) {
                memcpy(w->reply->buf, buf, len);
                w->got = el_parse(w->reply->buf, len, &w->reply->f);
                xSemaphoreGive(w->done);
            }
            break;
        }
    }
    xSemaphoreGive(s_lock);
}

// Notifications come by multicast. The home network only: the hotspot has
// none of these devices. A unit may start before the bridge has its
// address, so this is tried until it works; the membership then lasts
// through a change of address.
static void join(void)
{
    in_addr_t sta = sta_addr();
    if (s_joined || !sta) {
        return;
    }
    struct ip_mreq m = {.imr_multiaddr.s_addr = inet_addr(EL_GROUP), .imr_interface.s_addr = sta};
    s_joined = setsockopt(s_sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof(m)) == 0;
}

static void rx_task(void *arg)
{
    uint8_t *buf = arg;
    while (!atomic_load(&s_stop)) {
        join();
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s_sock, buf, EL_FRAME_MAX + 1, 0, (struct sockaddr *)&from, &fl);
        if (n > 0 && n <= EL_FRAME_MAX) {
            take(from.sin_addr.s_addr, buf, (size_t)n);
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            vTaskDelay(pdMS_TO_TICKS(RX_WAIT_MS));
        }
    }
    free(buf);
    xSemaphoreGive(s_ended);
    vTaskDelete(NULL);
}

// ---- The socket -------------------------------------------------------------------

static esp_err_t open_socket(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) {
        ESP_LOGW(TAG, "ECHONET Lite: no socket");
        return ESP_FAIL;
    }
    struct sockaddr_in local = {
        .sin_family = AF_INET, .sin_port = htons(EL_PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
    struct timeval tv = {.tv_sec = 0, .tv_usec = RX_WAIT_MS * 1000};
    uint8_t ttl = MULTICAST_TTL, loop = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
    uint8_t *buf = malloc(EL_FRAME_MAX + 1);
    if (!buf || bind(s, (struct sockaddr *)&local, sizeof(local)) != 0) {
        ESP_LOGW(TAG, "ECHONET Lite: port %d can't be used", EL_PORT);
        free(buf);
        close(s);
        return ESP_FAIL;
    }
    s_sock = s;
    s_joined = false;
    atomic_store(&s_stop, false);
    if (xTaskCreate(rx_task, "echonet", RX_STACK, buf, RX_PRIO, NULL) != pdPASS) {
        free(buf);
        close(s);
        s_sock = -1;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t el_net_use(void)
{
    xSemaphoreTake(s_life, portMAX_DELAY);
    esp_err_t e = s_users ? ESP_OK : open_socket();
    if (e == ESP_OK) {
        s_users++;
    }
    xSemaphoreGive(s_life);
    return e;
}

void el_net_done(void)
{
    xSemaphoreTake(s_life, portMAX_DELAY);
    if (--s_users == 0) {
        atomic_store(&s_stop, true);
        xSemaphoreTake(s_ended, portMAX_DELAY);
        close(s_sock);
        s_sock = -1;
    }
    xSemaphoreGive(s_life);
}

// ---- Asking -----------------------------------------------------------------------

// With the lock held.
static void add_wait(wait_t *w)
{
    if (++s_tid == 0) {
        s_tid = 1;
    }
    w->tid = s_tid;
    w->next = s_waits;
    s_waits = w;
}

static void end_wait(wait_t *w)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (wait_t **p = &s_waits; *p; p = &(*p)->next) {
        if (*p == w) {
            *p = w->next;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    vSemaphoreDelete(w->done);
}

static bool node_busy(in_addr_t addr)
{
    for (const wait_t *w = s_waits; w; w = w->next) {
        if (w->addr == addr) {
            return true;
        }
    }
    return false;
}

// Take the node's turn and join the waiting.
static bool start_wait(wait_t *w)
{
    int64_t until = now_ms() + TURN_MS;
    for (;;) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool free_now = !w->addr || !node_busy(w->addr);
        if (free_now) {
            add_wait(w);
        }
        xSemaphoreGive(s_lock);
        if (free_now || now_ms() > until) {
            return free_now;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

esp_err_t el_net_ask(const char *ip, uint32_t obj, uint8_t esv, const el_prop_t *props, int n, el_reply_t *reply,
                     uint32_t timeout_ms)
{
    StaticSemaphore_t sem;
    wait_t w = {.obj = obj, .reply = reply};
    if (inet_pton(AF_INET, ip, &w.addr) != 1 || !w.addr) {
        return ESP_ERR_INVALID_ARG;
    }
    w.done = xSemaphoreCreateBinaryStatic(&sem);
    if (!start_wait(&w)) {
        vSemaphoreDelete(w.done);
        return ESP_ERR_TIMEOUT;
    }
    uint8_t out[SEND_MAX];
    el_build_t b;
    el_begin(&b, out, sizeof(out), w.tid, EL_OBJ_CONTROLLER, obj, esv);
    for (int i = 0; i < n; i++) {
        el_add(&b, props[i].epc, props[i].data, props[i].len);
    }
    esp_err_t e = b.len ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_SIZE;
    // Twice: datagrams get lost. A write says what to be, not what to
    // change, so one that arrives twice does no harm.
    for (int round = 0; round < 2 && e == ESP_ERR_TIMEOUT; round++) {
        if (send_to(w.addr, out, b.len) != ESP_OK) {
            e = ESP_FAIL;
        } else if (xSemaphoreTake(w.done, pdMS_TO_TICKS(timeout_ms / 2)) == pdTRUE) {
            e = ESP_OK;
        }
    }
    end_wait(&w);
    return e == ESP_OK && !w.got ? ESP_FAIL : e;
}

int el_net_search(const char *ip, uint32_t timeout_ms, el_seen_t *out, int cap)
{
    StaticSemaphore_t sem;
    wait_t w = {.obj = EL_OBJ_NODE, .seen = out, .cap = cap};
    if (ip && (inet_pton(AF_INET, ip, &w.addr) != 1 || !w.addr)) {
        return 0;
    }
    w.done = xSemaphoreCreateBinaryStatic(&sem);
    if (!start_wait(&w)) {
        vSemaphoreDelete(w.done);
        return 0;
    }
    uint8_t frame[SEND_MAX];
    el_build_t b;
    el_begin(&b, frame, sizeof(frame), w.tid, EL_OBJ_CONTROLLER, EL_OBJ_NODE, EL_GET);
    el_add(&b, EL_EPC_ID, NULL, 0);
    el_add(&b, EL_EPC_INSTANCES, NULL, 0);
    if (!ip) {
        struct in_addr sta = {.s_addr = sta_addr()};
        setsockopt(s_sock, IPPROTO_IP, IP_MULTICAST_IF, &sta, sizeof(sta));
    }
    bool answered = false;
    for (int round = 0; round < 2 && !answered; round++) {
        send_to(ip ? w.addr : inet_addr(EL_GROUP), frame, b.len);
        answered = xSemaphoreTake(w.done, pdMS_TO_TICKS(timeout_ms / 2)) == pdTRUE;
    }
    end_wait(&w);
    return w.n_seen;
}

// The network stack's table belongs to its own task, so it is read there.
typedef struct {
    struct netif *netif;
    ip4_addr_t ip;
    uint8_t *mac;
} arp_t;

static esp_err_t arp_read(void *ctx)
{
    arp_t *a = ctx;
    struct eth_addr *eth;
    const ip4_addr_t *ip;
    if (etharp_find_addr(a->netif, &a->ip, &eth, &ip) < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(a->mac, eth->addr, 6);
    return ESP_OK;
}

bool el_net_mac(const char *ip, uint8_t mac[6])
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    arp_t a = {.netif = sta ? esp_netif_get_netif_impl(sta) : NULL, .mac = mac};
    return a.netif && inet_pton(AF_INET, ip, &a.ip.addr) == 1 && esp_netif_tcpip_exec(arp_read, &a) == ESP_OK;
}

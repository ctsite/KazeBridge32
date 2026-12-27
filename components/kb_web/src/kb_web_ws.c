// SPDX-License-Identifier: GPL-3.0-or-later
//
// /api/ws: JSON events pushed to the open pages. Producers (units, the
// log, Wi-Fi, MQTT, OTA) only queue a small record; one task builds the
// JSON and sends it, so nothing waits on a slow browser but this task.

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kb_log.h"
#include "kb_mqtt.h"
#include "kb_net.h"
#include "kb_ota.h"
#include "kb_web_priv.h"
#include "lwip/sockets.h"

static const char *TAG = "http";

#define MAX_CLIENTS 4
#define BRIDGE_EVERY_MS 10000

typedef enum {
    EV_UNIT,
    EV_UNITS,
    EV_DISCOVERY,
    EV_ACCOUNT,
    EV_WIFI,
    EV_MQTT,
    EV_OTA,
} ev_type_t;

typedef struct {
    uint8_t type;
    char id[KB_ID_LEN];
} ev_t;

typedef struct {
    int fd;
    bool wifi_only; // someone on the setup hotspot, who hasn't signed in
} client_t;

static client_t s_clients[MAX_CLIENTS];
static int s_count;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_queue;
static TaskHandle_t s_task;
static volatile bool s_log_pending;
static volatile bool s_overflow;
static uint32_t s_log_sent;

static bool have_clients(void)
{
    return s_count > 0;
}

static void push(ev_type_t type, const char *id)
{
    if (!s_queue || !have_clients()) {
        return;
    }
    ev_t ev = {.type = (uint8_t)type};
    if (id) {
        strlcpy(ev.id, id, sizeof(ev.id));
    }
    if (xQueueSend(s_queue, &ev, 0) != pdTRUE) {
        s_overflow = true;
        xTaskNotifyGive(s_task);
    }
}

static void add_client(int fd, bool wifi_only)
{
    taskENTER_CRITICAL(&s_mux);
    bool known = false;
    for (int i = 0; i < s_count; i++) {
        known |= s_clients[i].fd == fd;
    }
    int evict = -1;
    bool first = s_count == 0;
    if (!known) {
        if (s_count == MAX_CLIENTS) {
            evict = s_clients[0].fd;
            memmove(&s_clients[0], &s_clients[1], sizeof(client_t) * (MAX_CLIENTS - 1));
            s_count--;
        }
        s_clients[s_count++] = (client_t){.fd = fd, .wifi_only = wifi_only};
    }
    taskEXIT_CRITICAL(&s_mux);
    if (evict >= 0) {
        httpd_sess_trigger_close(g_web, evict);
    }
    if (first && s_task) {
        xTaskNotifyGive(s_task); // it sleeps while nobody listens
    }
}

void ws_close_fd(int fd)
{
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_count; i++) {
        if (s_clients[i].fd == fd) {
            memmove(&s_clients[i], &s_clients[i + 1], sizeof(client_t) * (size_t)(s_count - i - 1));
            s_count--;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
}

// Sessions ended: every page connects again, and is let in or not anew.
void ws_close_all(void)
{
    client_t all[MAX_CLIENTS];
    taskENTER_CRITICAL(&s_mux);
    int n = s_count;
    memcpy(all, s_clients, sizeof(client_t) * (size_t)n);
    s_count = 0;
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < n; i++) {
        httpd_sess_trigger_close(g_web, all[i].fd);
    }
}

// Takes msg. Only Wi-Fi progress (wifi) goes to those without a session.
// The version that can be installed as an update, or null.
static void add_update(cJSON *o)
{
    char update[32];
    kb_ota_update(update, sizeof(update));
    if (update[0]) {
        cJSON_AddStringToObject(o, "update", update);
    } else {
        cJSON_AddNullToObject(o, "update");
    }
}

static void send_to(bool wifi, cJSON *msg)
{
    char *text = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    if (!text) {
        return;
    }
    client_t to[MAX_CLIENTS];
    int n;
    taskENTER_CRITICAL(&s_mux);
    n = s_count;
    memcpy(to, s_clients, sizeof(client_t) * (size_t)n);
    taskEXIT_CRITICAL(&s_mux);
    httpd_ws_frame_t frame = {
        .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)text, .len = strlen(text), .final = true};
    for (int i = 0; i < n; i++) {
        if (to[i].wifi_only && !wifi) {
            continue;
        }
        if (httpd_ws_get_fd_info(g_web, to[i].fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_close_fd(to[i].fd); // gone, and the number may be another request's by now
        } else if (httpd_ws_send_data(g_web, to[i].fd, &frame) != ESP_OK) {
            // Nothing is sent to it again, so close it: a page still there
            // connects anew, and one that vanished gives its socket back.
            ESP_LOGI(TAG, "A page took no more live updates; its connection is closed");
            ws_close_fd(to[i].fd);
            httpd_sess_trigger_close(g_web, to[i].fd);
        }
    }
    free(text);
}

static cJSON *typed(const char *type)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", type);
    return o;
}

// ---- Log lines -------------------------------------------------------------------

typedef struct {
    cJSON *batch[16];
    int n;
    uint32_t last;
} log_out_t;

static bool log_visit(const kb_log_line_t *line, void *arg)
{
    log_out_t *o = arg;
    char t[9];
    kb_log_format_time(line, t);
    cJSON *m = typed("log");
    cJSON_AddNumberToObject(m, "seq", line->seq);
    cJSON_AddStringToObject(m, "t", t);
    char lv[2] = {line->level, 0};
    cJSON_AddStringToObject(m, "lv", lv);
    cJSON_AddStringToObject(m, "tag", line->tag);
    cJSON_AddStringToObject(m, "msg", line->msg);
    o->batch[o->n++] = m;
    o->last = line->seq;
    return o->n < 16;
}

static void send_logs(void)
{
    // Lines are copied out under the log's lock, then sent without it.
    while (s_log_sent < kb_log_last_seq()) {
        log_out_t out = {.n = 0};
        kb_log_since(s_log_sent, log_visit, &out);
        if (out.n == 0) {
            s_log_sent = kb_log_last_seq();
            break;
        }
        s_log_sent = out.last;
        for (int i = 0; i < out.n; i++) {
            send_to(false, out.batch[i]);
        }
    }
}

static void on_log(void *ctx)
{
    (void)ctx;
    if (!s_log_pending && have_clients() && s_task) {
        s_log_pending = true;
        xTaskNotifyGive(s_task);
    }
}

// ---- Events ----------------------------------------------------------------------------

static void send_event(const ev_t *ev)
{
    switch (ev->type) {
    case EV_UNIT: {
        kb_unit_info_t *u = malloc(sizeof(*u));
        if (u && kb_core_unit_find(ev->id, u)) {
            cJSON *m = typed("unit");
            cJSON_AddItemToObject(m, "unit", json_unit_summary(u));
            send_to(false, m);
        }
        free(u);
        break;
    }
    case EV_UNITS:
        send_to(false, typed("units"));
        break;
    case EV_DISCOVERY: {
        cJSON *m = typed("discovery");
        cJSON_AddBoolToObject(m, "running", kb_core_discover_running());
        send_to(false, m);
        break;
    }
    case EV_ACCOUNT:
        for (int i = 0; i < kb_core_integration_count(); i++) {
            const kb_integration_t *in = kb_core_integration_get(i);
            if (!in->account) {
                continue;
            }
            cJSON *m = typed("account");
            cJSON_AddStringToObject(m, "integration", in->id);
            cJSON_AddStringToObject(m, "state", kb_account_state_name(kb_core_account_state(in->id, NULL, 0)));
            send_to(false, m);
        }
        break;
    case EV_WIFI: {
        cJSON *m = typed("wifi");
        cJSON_AddStringToObject(m, "phase", kb_wifi_phase_name(kb_net_phase()));
        const char *e = kb_wifi_error_name(kb_net_error());
        if (e) {
            cJSON_AddStringToObject(m, "error", e);
        } else {
            cJSON_AddNullToObject(m, "error");
        }
        const char *ssid = kb_net_join_ssid();
        if (ssid[0]) {
            cJSON_AddStringToObject(m, "ssid", ssid);
        } else {
            cJSON_AddNullToObject(m, "ssid");
        }
        char ip[16];
        if (kb_net_sta_ip(ip, sizeof(ip))) {
            cJSON_AddStringToObject(m, "ip", ip);
        } else {
            cJSON_AddNullToObject(m, "ip");
        }
        send_to(true, m);
        break;
    }
    case EV_MQTT: {
        cJSON *m = typed("mqtt");
        cJSON_AddStringToObject(m, "state", kb_mqtt_state_name(kb_mqtt_state()));
        const char *e = kb_mqtt_error();
        if (e) {
            cJSON_AddStringToObject(m, "error", e);
        } else {
            cJSON_AddNullToObject(m, "error");
        }
        send_to(false, m);
        break;
    }
    case EV_OTA: {
        cJSON *m = kb_ota_progress_json();
        cJSON_AddStringToObject(m, "type", "ota");
        add_update(m);
        send_to(false, m);
        break;
    }
    }
}

static void send_bridge(void)
{
    cJSON *m = typed("bridge");
    cJSON_AddNumberToObject(m, "heap_free", esp_get_free_heap_size());
    cJSON_AddNumberToObject(m, "heap_min", esp_get_minimum_free_heap_size());
    int rssi = kb_net_rssi();
    if (rssi) {
        cJSON_AddNumberToObject(m, "rssi", rssi);
    } else {
        cJSON_AddNullToObject(m, "rssi");
    }
    cJSON_AddNumberToObject(m, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    send_to(false, m);
}

static void ws_task(void *arg)
{
    (void)arg;
    int64_t next_bridge = esp_timer_get_time() / 1000 + BRIDGE_EVERY_MS;
    bool had_clients = false;
    while (true) {
        ev_t ev;
        int64_t now = esp_timer_get_time() / 1000;
        TickType_t wait = pdMS_TO_TICKS(next_bridge > now ? next_bridge - now : 0);
        if (xQueueReceive(s_queue, &ev, 0) == pdTRUE) {
            if (have_clients()) {
                send_event(&ev);
            }
        } else if (!have_clients()) {
            // Nothing is queued without clients; the first one wakes it.
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        } else {
            ulTaskNotifyTake(pdTRUE, wait < pdMS_TO_TICKS(250) ? wait : pdMS_TO_TICKS(250));
        }
        bool has = have_clients();
        if (has && !had_clients) {
            // A first client gets the lines logged from now on.
            s_log_sent = kb_log_last_seq();
            next_bridge = esp_timer_get_time() / 1000 + BRIDGE_EVERY_MS;
        }
        had_clients = has;
        if (s_overflow) {
            s_overflow = false;
            xQueueReset(s_queue);
            send_to(false, typed("units"));
        }
        if (s_log_pending) {
            s_log_pending = false;
            if (have_clients()) {
                send_logs();
            }
        }
        if (!have_clients()) {
            s_log_sent = kb_log_last_seq();
        }
        now = esp_timer_get_time() / 1000;
        if (now >= next_bridge) {
            next_bridge = now + BRIDGE_EVERY_MS;
            if (have_clients()) {
                send_bridge();
            }
        }
    }
}

// ---- Sources --------------------------------------------------------------------------

static void on_core(kb_event_t ev, const char *unit_id, void *ctx)
{
    (void)ctx;
    switch (ev) {
    case KB_EV_STATE:
    case KB_EV_HEALTH:
        push(EV_UNIT, unit_id);
        break;
    case KB_EV_UNITS:
        push(EV_UNITS, NULL);
        break;
    case KB_EV_DISCOVERY:
        push(EV_DISCOVERY, NULL);
        break;
    case KB_EV_ACCOUNT:
        push(EV_ACCOUNT, NULL);
        break;
    }
}

static void on_net(void *ctx)
{
    (void)ctx;
    push(EV_WIFI, NULL);
}

static void on_mqtt(void *ctx)
{
    (void)ctx;
    push(EV_MQTT, NULL);
}

static void on_ota(void *ctx)
{
    (void)ctx;
    push(EV_OTA, NULL);
}

void ws_init(void)
{
    // They warn of every page that goes away without a word, and of every
    // one refused, which tries again and again.
    esp_log_level_set("httpd_ws", ESP_LOG_ERROR);
    esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
    s_queue = xQueueCreate(24, sizeof(ev_t));
    s_log_sent = kb_log_last_seq();
    xTaskCreate(ws_task, "kb_ws", 4096, NULL, 4, &s_task);
    kb_core_subscribe(on_core, NULL);
    kb_net_add_listener(on_net, NULL);
    kb_mqtt_set_listener(on_mqtt, NULL);
    kb_ota_set_listener(on_ota, NULL);
    kb_log_set_notify(on_log, NULL);
}

// ---- The handler ----------------------------------------------------------------------

// A browser lets any site open a WebSocket to any address and read what
// comes, so one opened by another site's page is refused. Other programs send
// no Origin and need the session like everyone.
static bool same_origin(httpd_req_t *req)
{
    char origin[96], host[80];
    esp_err_t err = httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    if (err == ESP_ERR_NOT_FOUND) {
        return true;
    }
    if (err != ESP_OK || httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    const char *at = strstr(origin, "://");
    return at && strcasecmp(at + 3, host) == 0;
}

// Before the handshake: refuse here when the page may not listen. Events go
// to sessions, and Wi-Fi progress during setup to the hotspot's screens too.
static bool s_admit_wifi_only; // for ws_welcome, which follows on the same task

esp_err_t ws_admit(httpd_req_t *req)
{
    bool hotspot = kb_net_is_hotspot_client(web_client_ip(req));
    bool bad_host;
    bool signed_in = web_signed_in(req, hotspot, &bad_host);
    if (bad_host || !same_origin(req) || (!(web_setup_mode() && hotspot) && !signed_in)) {
        return ESP_FAIL;
    }
    s_admit_wifi_only = !signed_in;
    return ESP_OK;
}

// After it. The server doesn't call the handler for the handshake itself.
esp_err_t ws_welcome(httpd_req_t *req)
{
    // Live updates are sent on the server's only task. A page that went out
    // of reach with its buffer full must not hold up every other request
    // for the server's ten seconds: it is closed after this and connects
    // again when it is back.
    int fd = httpd_req_to_sockfd(req);
    struct timeval tv = {.tv_sec = 2};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    add_client(fd, s_admit_wifi_only);
    cJSON *hello = typed("hello");
    cJSON_AddNumberToObject(hello, "seq", kb_log_last_seq());
    if (!s_admit_wifi_only) {
        add_update(hello); // found while this page was away
    }
    char *text = cJSON_PrintUnformatted(hello);
    cJSON_Delete(hello);
    if (text) {
        httpd_ws_frame_t frame = {
            .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)text, .len = strlen(text), .final = true};
        httpd_ws_send_frame(req, &frame);
        free(text);
    }
    if (s_count == 1) {
        s_log_sent = kb_log_last_seq();
    }
    return ESP_OK;
}

esp_err_t ws_handler(httpd_req_t *req)
{
    // The page sends nothing but pings and close; read and drop.
    httpd_ws_frame_t frame = {0};
    esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
    if (err != ESP_OK) {
        return err;
    }
    if (frame.len >= 512) {
        return ESP_FAIL;
    }
    if (frame.len > 0) {
        uint8_t buf[512];
        frame.payload = buf;
        httpd_ws_recv_frame(req, &frame, frame.len);
    }
    if (frame.type == HTTPD_WS_TYPE_CLOSE) {
        ws_close_fd(httpd_req_to_sockfd(req));
    }
    return ESP_OK;
}

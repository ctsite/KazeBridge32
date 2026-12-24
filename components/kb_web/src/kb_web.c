// SPDX-License-Identifier: GPL-3.0-or-later
//
// The HTTP server on port 80: the one-file web UI, captive-portal
// redirects on the setup hotspot, the JSON API and the WebSocket.

#include "kb_web.h"

#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_net.h"
#include "kb_settings.h"
#include "kb_web_priv.h"
#include "lwip/sockets.h"

static const char *TAG = "http";

httpd_handle_t g_web;

extern const uint8_t page_start[] asm("_binary_index_html_gz_start");
extern const uint8_t page_end[] asm("_binary_index_html_gz_end");

// ---- Responses ---------------------------------------------------------------

const char *web_status_line(int status)
{
    switch (status) {
    case 200:
        return "200 OK";
    case 202:
        return "202 Accepted";
    case 204:
        return "204 No Content";
    case 302:
        return "302 Found";
    case 400:
        return "400 Bad Request";
    case 401:
        return "401 Unauthorized";
    case 403:
        return "403 Forbidden";
    case 404:
        return "404 Not Found";
    case 405:
        return "405 Method Not Allowed";
    case 409:
        return "409 Conflict";
    case 410:
        return "410 Gone";
    case 423:
        return "423 Locked";
    case 413:
        return "413 Payload Too Large";
    case 429:
        return "429 Too Many Requests";
    case 502:
        return "502 Bad Gateway";
    case 503:
        return "503 Service Unavailable";
    case 504:
        return "504 Gateway Timeout";
    default:
        return "500 Internal Server Error";
    }
}

esp_err_t web_json(httpd_req_t *req, int status, cJSON *body)
{
    char *text = body ? cJSON_PrintUnformatted(body) : NULL;
    cJSON_Delete(body);
    httpd_resp_set_status(req, web_status_line(status));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, text ? text : "{}", HTTPD_RESP_USE_STRLEN);
    free(text);
    return err;
}

esp_err_t web_json_part(httpd_req_t *req, const char *before, cJSON *body, const char *after)
{
    char *text = body ? cJSON_PrintUnformatted(body) : NULL;
    cJSON_Delete(body);
    esp_err_t err = ESP_OK;
    if (before && before[0]) {
        err = httpd_resp_send_chunk(req, before, HTTPD_RESP_USE_STRLEN);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, text ? text : "null", HTTPD_RESP_USE_STRLEN);
    }
    if (err == ESP_OK && after && after[0]) {
        err = httpd_resp_send_chunk(req, after, HTTPD_RESP_USE_STRLEN);
    }
    free(text);
    return err;
}

esp_err_t web_error(httpd_req_t *req, int status, const char *code)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "error", code);
    return web_json(req, status, o);
}

esp_err_t web_text(httpd_req_t *req, const char *text)
{
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, text ? text : "", HTTPD_RESP_USE_STRLEN);
}

// ---- Requests ----------------------------------------------------------------

#define BODY_TIME_US (20 * 1000000LL)

char *web_read_body(httpd_req_t *req, size_t max, size_t *len)
{
    size_t total = req->content_len;
    if (total == 0 || total > max) {
        return NULL;
    }
    char *buf = malloc(total + 1);
    if (!buf) {
        return NULL;
    }
    size_t got = 0;
    int timeouts = 0;
    // The server has one task: a body that trickles in must not hold it.
    int64_t until = esp_timer_get_time() + BODY_TIME_US;
    while (got < total) {
        if (esp_timer_get_time() > until) {
            free(buf);
            return NULL;
        }
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) {
            continue;
        }
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        got += (size_t)r;
    }
    buf[total] = '\0';
    if (len) {
        *len = total;
    }
    return buf;
}

cJSON *web_read_json(httpd_req_t *req)
{
    char *text = web_read_body(req, WEB_MAX_JSON_BODY, NULL);
    if (!text) {
        return NULL;
    }
    cJSON *o = cJSON_Parse(text);
    free(text);
    if (o && !cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

// Asked on every request, so the answer is kept until a setting changes.
// Generation and answer share one word, which tasks read and write whole:
// two words could pair one task's answer with another's generation.
bool web_setup_mode(void)
{
    static volatile uint32_t cached; // generation << 2 | 2 (valid) | answer
    uint32_t gen = kb_settings_generation() & 0x3fffffffu;
    uint32_t c = cached;
    if ((c & 2) && c >> 2 == gen) {
        return c & 1;
    }
    cJSON *doc = kb_settings_load("setup");
    if (!doc && kb_settings_exists("setup")) {
        return false; // no memory to read it: no reason to open setup, nor to keep this answer
    }
    bool done = doc && kb_json_bool(doc, "done", false);
    cJSON_Delete(doc);
    cached = gen << 2 | 2 | (done ? 0 : 1);
    return !done;
}

uint32_t web_client_ip(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &len) != 0) {
        return 0;
    }
    if (ss.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&ss)->sin_addr.s_addr;
    }
#if CONFIG_LWIP_IPV6
    if (ss.ss_family == AF_INET6) {
        // An IPv4 client on the dual-stack socket: ::ffff:a.b.c.d
        uint32_t v4;
        memcpy(&v4, &((struct sockaddr_in6 *)&ss)->sin6_addr.s6_addr[12], 4);
        return v4;
    }
#endif
    return 0;
}

// ---- The page and captive redirects ---------------------------------------------

// The bridge's names: the hotspot address, its address on the network, and
// its hostname with or without a domain (.local, or the router's, as in
// kazebridge32-7f3a.lan).
static bool host_is_ours(httpd_req_t *req)
{
    char host[64] = "";
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return true;
    }
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = '\0';
    }
    if (strcmp(host, "192.168.4.1") == 0) {
        return true;
    }
    char ip[16];
    if (kb_net_sta_ip(ip, sizeof(ip)) && strcmp(host, ip) == 0) {
        return true;
    }
    char name[48];
    kb_net_hostname(name, sizeof(name));
    if (strcasecmp(host, name) == 0) {
        return true;
    }
    char *dot = strchr(name, '.');
    size_t n = dot ? (size_t)(dot - name) : strlen(name);
    return strncasecmp(host, name, n) == 0 && (host[n] == '\0' || host[n] == '.');
}

bool web_signed_in(httpd_req_t *req, bool hotspot, bool *bad_host)
{
    *bad_host = false;
    if (auth_admin() != WEB_ADMIN_DECLINED) {
        return auth_session_valid(req);
    }
    // No cookie to rely on: a page that rebinds its own name to the
    // bridge's address must not get in.
    if (!host_is_ours(req)) {
        *bad_host = true;
        return false;
    }
    return !hotspot;
}

static esp_err_t redirect_to_setup(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t page_handler(httpd_req_t *req)
{
    bool hotspot = kb_net_is_hotspot_client(web_client_ip(req));
    char path[32];
    size_t n = strcspn(req->uri, "?#");
    if (n >= sizeof(path)) {
        n = sizeof(path) - 1;
    }
    memcpy(path, req->uri, n);
    path[n] = '\0';

    // A phone checking for a captive portal asks some other host; send it
    // to the setup page so the portal browser opens.
    if (hotspot && !host_is_ours(req)) {
        return redirect_to_setup(req);
    }
    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
        httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
        httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
        // The browser asks each time, and gets the page again only when the
        // firmware, and so perhaps the page, is another.
        char tag[24] = "\"", had[64];
        esp_app_get_elf_sha256(tag + 1, sizeof(tag) - 2);
        strcat(tag, "\"");
        httpd_resp_set_hdr(req, "ETag", tag);
        if (httpd_req_get_hdr_value_str(req, "If-None-Match", had, sizeof(had)) == ESP_OK && strstr(had, tag) != NULL) {
            httpd_resp_set_status(req, "304 Not Modified");
            return httpd_resp_send(req, NULL, 0);
        }
        return httpd_resp_send(req, (const char *)page_start, page_end - page_start);
    }
    if (hotspot) {
        return redirect_to_setup(req);
    }
    if (strcmp(path, "/favicon.ico") == 0) {
        httpd_resp_set_status(req, "204 No Content");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "Not found", HTTPD_RESP_USE_STRLEN);
}

// ---- The API -------------------------------------------------------------------------

static esp_err_t api_handler(httpd_req_t *req)
{
    web_ctx_t ctx = {.req = req};
    ctx.client_ip = web_client_ip(req);
    ctx.hotspot = kb_net_is_hotspot_client(ctx.client_ip);
    ctx.setup = web_setup_mode();
    bool bad_host;
    ctx.session = web_signed_in(req, ctx.hotspot, &bad_host);
    if (bad_host) {
        return web_error(req, 403, "host");
    }

    static char path[160];
    // Each request runs on the server task, one at a time, so one buffer
    // serves them all.
    size_t n = strcspn(req->uri + 5, "?#");
    if (n >= sizeof(path)) {
        return web_error(req, 404, "not_found");
    }
    memcpy(path, req->uri + 5, n);
    path[n] = '\0';
    ctx.path = path;

    if (req->method != HTTP_GET && req->method != HTTP_OPTIONS) {
        char hdr[4] = "";
        if (httpd_req_get_hdr_value_str(req, "X-KazeBridge", hdr, sizeof(hdr)) != ESP_OK || strcmp(hdr, "1") != 0) {
            return web_error(req, 403, "csrf");
        }
    }
    esp_err_t err = api_dispatch(&ctx);
    return err;
}

static esp_err_t on_open(httpd_handle_t hd, int fd)
{
    (void)hd;
    (void)fd;
    return ESP_OK;
}

static void on_close(httpd_handle_t hd, int fd)
{
    (void)hd;
    ws_close_fd(fd);
    close(fd);
}

// Most people stop once their devices show up in the Home app, so setup
// also ends by itself when the first controller pairs (with the admin
// password created, which the setup flow asks for before pairing).
static void setup_watch_task(void *arg)
{
    (void)arg;
    while (web_setup_mode()) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        if (json_controllers() > 0 && web_finish_setup("a controller paired") == ESP_OK) {
            break;
        }
    }
    vTaskDelete(NULL);
}

esp_err_t kb_web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.ctrl_port = 32768;
    cfg.max_open_sockets = 7;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 10240;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.open_fn = on_open;
    cfg.close_fn = on_close;
    cfg.recv_wait_timeout = 10;
    cfg.send_wait_timeout = 10;
    esp_err_t err = httpd_start(&g_web, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Web server failed to start: %s", esp_err_to_name(err));
        return err;
    }
    const httpd_uri_t ws = {.uri = "/api/ws",
                            .method = HTTP_GET,
                            .handler = ws_handler,
                            .is_websocket = true,
                            .ws_pre_handshake_cb = ws_admit,
                            .ws_post_handshake_cb = ws_welcome};
    httpd_register_uri_handler(g_web, &ws);
    static const httpd_method_t methods[] = {HTTP_GET, HTTP_POST, HTTP_PUT, HTTP_PATCH, HTTP_DELETE};
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
        const httpd_uri_t api = {.uri = "/api/*", .method = methods[i], .handler = api_handler};
        httpd_register_uri_handler(g_web, &api);
    }
    const httpd_uri_t page = {.uri = "/*", .method = HTTP_GET, .handler = page_handler};
    httpd_register_uri_handler(g_web, &page);
    ws_init();
    if (web_setup_mode()) {
        xTaskCreate(setup_watch_task, "kb_setupw", 4096, NULL, 2, NULL);
    }
    ESP_LOGI(TAG, "Web server on port 80");
    return ESP_OK;
}

void kb_web_end_sessions(void)
{
    auth_admin_forget();
    auth_end_all();
}

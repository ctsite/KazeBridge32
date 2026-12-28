// SPDX-License-Identifier: GPL-3.0-or-later
//
// One request to a device's Local API. See az_http.h.

#include "az_http.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "az_proto.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

static const char *TAG = "http";

#define CONNECT_MS 5000
#define REQUEST_MAX 512          // the longest body is a change of a handful of values
#define FIRST_BUFFER 2048
// A zone is about 1.2 KB, and 32 of them may come at once. The buffer goes
// to PSRAM from 4 KB on.
#define MAX_REPLY (64 * 1024)

static uint32_t left(int64_t deadline_us)
{
    int64_t ms = (deadline_us - esp_timer_get_time()) / 1000;
    return ms > 0 ? (uint32_t)ms : 0;
}

// Wait until the socket can be read (or written). False when time is up.
static bool ready(int fd, bool write, uint32_t ms)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    return select(fd + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv) > 0;
}

static int dial(const char *ip, uint16_t port, uint32_t ms)
{
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (inet_pton(AF_INET, ip, &to.sin_addr) != 1) {
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int error = 0;
    socklen_t n = sizeof(error);
    if (connect(fd, (struct sockaddr *)&to, sizeof(to)) != 0 &&
        (errno != EINPROGRESS || !ready(fd, true, ms) || getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) != 0 ||
         error)) {
        close(fd);
        return -1;
    }
    return fd;
}

// The whole answer, in a buffer the caller frees whatever comes back.
static esp_err_t receive(int fd, int64_t deadline, char **buf, az_http_reply_t *r, char *err, size_t err_len)
{
    size_t len = 0, cap = FIRST_BUFFER;
    *buf = malloc(cap);
    if (!*buf) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    for (;;) {
        if (len + 1 >= cap) {
            if (cap >= MAX_REPLY) {
                snprintf(err, err_len, "Reply over %u KB", MAX_REPLY / 1024);
                return ESP_ERR_INVALID_SIZE;
            }
            char *more = realloc(*buf, cap * 2);
            if (!more) {
                snprintf(err, err_len, "Out of memory");
                return ESP_ERR_NO_MEM;
            }
            *buf = more;
            cap *= 2;
        }
        uint32_t ms = left(deadline);
        if (!ms || !ready(fd, false, ms)) {
            snprintf(err, err_len, len ? "The answer broke off" : "No answer");
            return ESP_ERR_TIMEOUT;
        }
        int n = recv(fd, *buf + len, cap - len - 1, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        len += n > 0 ? (size_t)n : 0;
        az_http_state_t s = len ? az_http_parse(*buf, len, n <= 0, r) : AZ_HTTP_BAD;
        if (s == AZ_HTTP_DONE) {
            return ESP_OK;
        }
        if (s == AZ_HTTP_BAD || n <= 0) {
            snprintf(err, err_len, len ? "Not an answer of the Local API" : "Closed without an answer");
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
}

esp_err_t az_http(const char *ip, uint16_t port, const char *method, const char *path, const char *json,
                  uint32_t timeout_ms, cJSON **reply, char *err, size_t err_len)
{
    *reply = NULL;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    char url[48];
    snprintf(url, sizeof(url), "/api/v1/%s", path);
    char *req = malloc(REQUEST_MAX);
    size_t n = req ? az_http_request(req, REQUEST_MAX, method, url, ip, port, json) : 0;
    if (!n) {
        free(req);
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    int fd = dial(ip, port, timeout_ms < CONNECT_MS ? timeout_ms : CONNECT_MS);
    if (fd < 0) {
        free(req);
        snprintf(err, err_len, "Connection failed");
        return ESP_FAIL;
    }
    // One call, so that it leaves in one segment.
    int sent = send(fd, req, n, 0);
    free(req);
    char *buf = NULL;
    az_http_reply_t r = {0};
    esp_err_t e = ESP_ERR_INVALID_RESPONSE;
    if (sent == (int)n) {
        e = receive(fd, deadline, &buf, &r, err, err_len);
    } else {
        snprintf(err, err_len, "Connection failed");
        e = ESP_FAIL;
    }
    close(fd);
    if (e == ESP_OK) {
        *reply = cJSON_ParseWithLength(r.body, r.len);
        if (!*reply) {
            snprintf(err, err_len, "HTTP %d without JSON", r.status);
            e = ESP_ERR_INVALID_RESPONSE;
        }
    }
    free(buf);
    ESP_LOGD(TAG, "%s: %s %s: %s", ip, method, path, e == ESP_OK ? "answered" : err);
    return e;
}

esp_err_t az_resolve(const char *host, char *ip, size_t n)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        return ESP_ERR_NOT_FOUND;
    }
    const char *s = inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ip, n);
    freeaddrinfo(res);
    return s ? ESP_OK : ESP_FAIL;
}

// SPDX-License-Identifier: GPL-3.0-or-later
//
// HTTPS POST for the Hitachi integration. See hitachi_https.h.

#include "hitachi_https.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "hitachi_proto.h"

static const char *TAG = "cloud";

esp_err_t hi_https_post(const char *host, const char *path, const hi_header_t *headers, int n_headers,
                        const char *body, size_t max_resp, int timeout_ms, int *status, char **resp)
{
    *status = 0;
    *resp = NULL;
    char url[128];
    if (snprintf(url, sizeof(url), "https://%s%s", host, path) >= (int)sizeof(url)) {
        return ESP_ERR_INVALID_ARG;
    }
    // One header line must fit the transmit buffer whole, and the bearer
    // token of the device list call is over a kilobyte.
    size_t longest = 0;
    for (int i = 0; i < n_headers; i++) {
        size_t n = strlen(headers[i].name) + strlen(headers[i].value) + 8;
        if (n > longest) {
            longest = n;
        }
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = HI_USER_AGENT,
        .buffer_size = 1024,
        .buffer_size_tx = longest + 256 > 1024 ? (int)(longest + 256) : 1024,
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < n_headers; i++) {
        esp_http_client_set_header(c, headers[i].name, headers[i].value);
    }
    size_t body_len = body ? strlen(body) : 0;
    esp_err_t err = esp_http_client_open(c, (int)body_len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s: connect failed: %s", host, esp_err_to_name(err));
        esp_http_client_cleanup(c);
        return err;
    }
    size_t sent = 0;
    while (sent < body_len) {
        int n = esp_http_client_write(c, body + sent, (int)(body_len - sent));
        if (n <= 0) {
            ESP_LOGW(TAG, "%s: write failed", host);
            esp_http_client_cleanup(c);
            return ESP_FAIL;
        }
        sent += (size_t)n;
    }
    int64_t content_length = esp_http_client_fetch_headers(c);
    if (content_length < 0) {
        ESP_LOGW(TAG, "%s: no reply", host);
        esp_http_client_cleanup(c);
        return ESP_FAIL;
    }
    if (content_length > (int64_t)max_resp) {
        esp_http_client_cleanup(c);
        return ESP_ERR_INVALID_SIZE;
    }
    size_t cap = content_length > 0 ? (size_t)content_length + 1 : 1024;
    char *buf = malloc(cap);
    if (!buf) {
        esp_http_client_cleanup(c);
        return ESP_ERR_NO_MEM;
    }
    size_t len = 0;
    err = ESP_OK;
    for (;;) {
        if (content_length > 0 && len >= (size_t)content_length) {
            break;
        }
        if (len + 1 >= cap) {
            // Chunked replies come without a length: grow up to the limit.
            if (cap > max_resp) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            size_t ncap = cap * 2 > max_resp + 1 ? max_resp + 1 : cap * 2;
            char *nb = realloc(buf, ncap);
            if (!nb) {
                err = ESP_ERR_NO_MEM;
                break;
            }
            buf = nb;
            cap = ncap;
        }
        int n = esp_http_client_read(c, buf + len, (int)(cap - 1 - len));
        if (n < 0) {
            err = ESP_FAIL;
            break;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    *status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (err != ESP_OK) {
        free(buf);
        return err;
    }
    buf[len] = '\0';
    *resp = buf;
    return ESP_OK;
}

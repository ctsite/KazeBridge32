// SPDX-License-Identifier: GPL-3.0-or-later
//
// HTTP(S) requests to WF-RAC modules, on esp_http_client. See mhi_http.h.

#include "mhi_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "kb_integration.h"
#include "kb_tls_local.h"

static const char *TAG = "http";

#define MAX_REPLY 4096
#define FIRST_BUFFER 1024
// How long a request waits for a TLS slot another unit holds.
#define TLS_SLOT_WAIT_MS 15000

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
    bool no_mem;
    bool chunked;
} collect_t;

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    collect_t *c = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value &&
        strcasecmp(evt->header_key, "Transfer-Encoding") == 0 && strcasecmp(evt->header_value, "chunked") == 0) {
        c->chunked = true;
        return ESP_OK;
    }
    if (evt->event_id != HTTP_EVENT_ON_DATA || evt->data_len <= 0 || c->overflow || c->no_mem) {
        return ESP_OK;
    }
    size_t n = (size_t)evt->data_len;
    if (c->len + n > MAX_REPLY) {
        c->overflow = true;
        return ESP_OK;
    }
    if (c->len + n + 1 > c->cap) {
        size_t cap = c->cap ? c->cap : FIRST_BUFFER;
        while (cap < c->len + n + 1) {
            cap *= 2;
        }
        if (cap > MAX_REPLY + 1) {
            cap = MAX_REPLY + 1;
        }
        char *b = realloc(c->buf, cap);
        if (!b) {
            c->no_mem = true;
            return ESP_OK;
        }
        c->buf = b;
        c->cap = cap;
    }
    memcpy(c->buf + c->len, evt->data, n);
    c->len += n;
    c->buf[c->len] = '\0';
    return ESP_OK;
}

void mhi_http_reply_free(mhi_http_reply_t *reply)
{
    if (reply) {
        free(reply->body);
        memset(reply, 0, sizeof(*reply));
    }
}

// mbedTLS's error when the connection ended in a failed handshake, else 0.
static int handshake_error(esp_http_client_handle_t h)
{
    int code = 0;
    if (esp_http_client_get_and_clear_last_tls_error(h, &code, NULL) != ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED) {
        return 0;
    }
    return code < 0 ? -code : code;
}

esp_err_t mhi_http_post(const char *host, uint16_t port, bool tls, const char *command, const char *json,
                        uint32_t timeout_ms, bool quiet, mhi_http_reply_t *reply, char *err, size_t err_len)
{
    memset(reply, 0, sizeof(*reply));
    if (err && err_len) {
        err[0] = '\0';
    }
    char url[128];
    bool v6 = strchr(host, ':') != NULL;
    snprintf(url, sizeof(url), "%s://%s%s%s:%u/beaver/command/%s", tls ? "https" : "http", v6 ? "[" : "", host,
             v6 ? "]" : "", (unsigned)port, command);

    if (tls && !kb_core_tls_acquire(TLS_SLOT_WAIT_MS)) {
        snprintf(err, err_len, "No TLS slot free");
        ESP_LOGI(TAG, "%s: %s: no TLS slot free", host, command);
        return ESP_ERR_INVALID_STATE;
    }
    collect_t c = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = (int)timeout_ms,
        .disable_auto_redirect = true,
        .event_handler = on_event,
        .user_data = &c,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
        .keep_alive_enable = false,
    };
    if (tls) {
        // Self-signed certificates, not checked, and an old TLS stack on
        // the module, which knows only the RSA key exchange.
        cfg.transport_type = HTTP_TRANSPORT_OVER_SSL;
        cfg.skip_cert_common_name_check = true;
        cfg.tls_version = ESP_HTTP_CLIENT_TLS_VER_TLS_1_2;
        cfg.crt_bundle_attach = kb_tls_local_attach;
    }
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) {
        if (tls) {
            kb_core_tls_release();
        }
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    // One request per connection: the module serves one connection at a
    // time, so it must not be kept.
    esp_http_client_set_header(h, "Connection", "close");
    esp_http_client_set_header(h, "Content-Type", "application/json");
    esp_http_client_set_header(h, "Accept", "application/json");
    esp_http_client_set_post_field(h, json, (int)strlen(json));

    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_http_client_perform(h);
    int64_t elapsed = esp_timer_get_time() - t0;
    int tls_code = tls && e == ESP_ERR_HTTP_CONNECT ? handshake_error(h) : 0;
    int status = esp_http_client_get_status_code(h);
    if ((e == ESP_ERR_HTTP_INCOMPLETE_DATA || e == ESP_ERR_HTTP_CONNECTION_CLOSED) && status > 0 && !c.chunked &&
        esp_http_client_get_content_length(h) < 0) {
        // A reply without a length ends when the module closes the
        // connection: it is all there.
        e = ESP_OK;
    }
    esp_http_client_cleanup(h);
    if (tls) {
        kb_core_tls_release();
    }

    esp_err_t ret = ESP_OK;
    if (e == ESP_OK && c.no_mem) {
        e = ESP_ERR_NO_MEM;
    }
    if (e == ESP_OK && c.overflow) {
        snprintf(err, err_len, "Reply over %u KB", (unsigned)(MAX_REPLY / 1024));
        ret = ESP_ERR_INVALID_SIZE;
    } else if (e == ESP_ERR_NO_MEM) {
        snprintf(err, err_len, "Out of memory");
        ret = ESP_ERR_NO_MEM;
    } else if (e != ESP_OK) {
        if (e == ESP_ERR_HTTP_EAGAIN || e == ESP_ERR_HTTP_READ_TIMEOUT ||
            elapsed >= (int64_t)timeout_ms * 1000 - 200000) {
            snprintf(err, err_len, "Timeout after %u s", (unsigned)((timeout_ms + 500) / 1000));
            ret = ESP_ERR_TIMEOUT;
        } else if (tls_code) {
            ret = kb_core_tls_error(tls_code, err, err_len);
        } else if (e == ESP_ERR_HTTP_CONNECT) {
            snprintf(err, err_len, "Connection failed");
            ret = ESP_FAIL;
        } else {
            snprintf(err, err_len, "No answer (%s)", esp_err_to_name(e));
            ret = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (ret != ESP_OK) {
        free(c.buf);
        if (quiet) {
            ESP_LOGD(TAG, "%s: %s over %s: %s", host, command, tls ? "HTTPS" : "HTTP", err);
        } else {
            ESP_LOGI(TAG, "%s: %s over %s: %s", host, command, tls ? "HTTPS" : "HTTP", err);
        }
        return ret;
    }
    if (!c.buf) {
        c.buf = calloc(1, 1);
        if (!c.buf) {
            snprintf(err, err_len, "Out of memory");
            return ESP_ERR_NO_MEM;
        }
    }
    reply->status = status;
    reply->body = c.buf;
    reply->len = c.len;
    if (status != 200 && !quiet) {
        ESP_LOGI(TAG, "%s: %s: HTTP %d", host, command, status);
    }
    return ESP_OK;
}
